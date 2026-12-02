#include "uvc_out.hpp"

#include <cstdlib>
#include <cstring>

#include "hardware/gpio.h"
#include "hardware/sync.h"
#include "pico/multicore.h"
#include "tusb.h"

using lcdtap::pico2::JPEG_ENC_STRIPE_ROWS;
using lcdtap::pico2::JpegSink;

// ---------------------------------------------------------------------------
// Tuning
// ---------------------------------------------------------------------------

// OSD key handling / LED tick on Core 0.
static constexpr uint32_t FRAME_TICK_MS = 33;

// YUY2: how far the producer may run ahead of the USB consumer. Kept small
// so the picture is converted shortly before it is sent (less tearing and
// latency) while still covering several 1 ms payloads.
static constexpr uint32_t YUY2_LOOKAHEAD_BYTES = 8u * 1024u;

// MJPEG quality adaptation: drop by this much when a frame does not fit the
// ring, creep back up after a run of frames that did.
static constexpr uint8_t JPEG_QUALITY_MIN = 10;
static constexpr uint8_t JPEG_QUALITY_DROP = 10;
static constexpr uint8_t JPEG_QUALITY_RAISE = 2;
static constexpr uint32_t JPEG_QUALITY_RAISE_FRAMES = 30;

// ---------------------------------------------------------------------------
// Module state
// ---------------------------------------------------------------------------

// Backend instance; nullptr while UVC is not the selected output interface.
// The TinyUSB callbacks are linked in every mode and check this.
static UvcOutState* sState = nullptr;

// Stream request from the PC (VS_COMMIT), set in USB task context.
static volatile uint32_t sCommitGen = 0;
static volatile uint8_t sCommitFormat = UVC_FORMAT_YUY2;

static inline uint32_t nowMs() { return to_ms_since_boot(get_absolute_time()); }

// ---------------------------------------------------------------------------
// Frame size
// ---------------------------------------------------------------------------

void uvcFrameSizeForConfig(const lcdtap::LcdTapConfig& cfg, uint16_t* width,
                           uint16_t* height) {
  // Mirrors ControllerBase::calcScaleParams(): the source region is the trim
  // rectangle clipped to the buffer. AUTO trim starts empty and grows as the
  // host draws, so it cannot define a size at boot; the full buffer is used
  // and the library scales the trimmed region into it.
  int32_t w = cfg.buffWidth;
  int32_t h = cfg.buffHeight;
  if (cfg.trimMode == lcdtap::TrimMode::CUSTOM) {
    int32_t tw = cfg.trimWidth;
    int32_t th = cfg.trimHeight;
    if (cfg.trimX + tw > cfg.buffWidth) tw = cfg.buffWidth - cfg.trimX;
    if (cfg.trimY + th > cfg.buffHeight) th = cfg.buffHeight - cfg.trimY;
    if (tw > 0 && th > 0) {
      w = tw;
      h = th;
    }
  }
  if ((cfg.outputRotation & 1u) != 0) {
    const int32_t t = w;
    w = h;
    h = t;
  }
  if (w < UVC_MIN_WIDTH) w = UVC_MIN_WIDTH;
  if (h < UVC_MIN_HEIGHT) h = UVC_MIN_HEIGHT;
  // YUY2 packs pixel pairs, so the width must be even; keep both even.
  w = (w + 1) & ~1;
  h = (h + 1) & ~1;
  if (w > UVC_MAX_WIDTH) w = UVC_MAX_WIDTH;
  if (h > UVC_MAX_HEIGHT) h = UVC_MAX_HEIGHT;
  *width = static_cast<uint16_t>(w);
  *height = static_cast<uint16_t>(h);
}

bool uvcFrameSizeStale(const lcdtap::LcdTapConfig& cfg) {
  uint16_t w, h, curW, curH;
  uvcFrameSizeForConfig(cfg, &w, &h);
  uvcUsbGetFrameSize(&curW, &curH);
  return w != curW || h != curH;
}

// ---------------------------------------------------------------------------
// Core 1: producer
// ---------------------------------------------------------------------------

// SRAM-resident so the park busy-wait never touches flash.
static void __no_inline_not_in_flash_func(uvcParkPoint)(UvcOutState* s) {
  if (s->parkReq) {
    s->parked = true;
    while (s->parkReq) tight_loop_contents();
    s->parked = false;
  }
}

static inline void fillLine(UvcOutState* s, uint16_t y, uint16_t* dst) {
  s->inst->fillScanline(y, dst);
  if (s->fillCb) s->fillCb(y, dst, s->fillUser);
}

// RGB565 -> YUY2 (BT.601 limited range), with the 5/6-bit to 8-bit expansion
// folded into the coefficients. numPixels must be even.
static void __not_in_flash_func(rgb565ToYuy2)(const uint16_t* src, uint8_t* dst,
                                              uint32_t numPixels) {
  for (uint32_t i = 0; i < numPixels; i += 2u) {
    const uint32_t p0 = src[i], p1 = src[i + 1u];
    const int32_t r0 = static_cast<int32_t>(p0 >> 11);
    const int32_t g0 = static_cast<int32_t>((p0 >> 5) & 0x3Fu);
    const int32_t b0 = static_cast<int32_t>(p0 & 0x1Fu);
    const int32_t r1 = static_cast<int32_t>(p1 >> 11);
    const int32_t g1 = static_cast<int32_t>((p1 >> 5) & 0x3Fu);
    const int32_t b1 = static_cast<int32_t>(p1 & 0x1Fu);
    const int32_t rs = r0 + r1, gs = g0 + g1, bs = b0 + b1;
    dst[0] = static_cast<uint8_t>(
        16 + ((543 * r0 + 522 * g0 + 206 * b0 + 128) >> 8));
    dst[1] =
        static_cast<uint8_t>(128 + ((-313 * rs - 300 * gs + 921 * bs) >> 9));
    dst[2] = static_cast<uint8_t>(
        16 + ((543 * r1 + 522 * g1 + 206 * b1 + 128) >> 8));
    dst[3] =
        static_cast<uint8_t>(128 + ((921 * rs - 380 * gs - 148 * bs) >> 9));
    dst += 4;
  }
}

// Produce one YUY2 scanline into the ring, if there is room for it.
static void stepYuy2(UvcOutState* s) {
  const uint32_t lineBytes = static_cast<uint32_t>(s->width) * 2u;

  // The consumer pads with filler when it overtakes the producer (e.g. while
  // Core 1 was parked); bytes it has already passed are skipped below so the
  // stream stays aligned to the frame grid.
  const int32_t ahead = static_cast<int32_t>(s->wr - s->rd);
  uint32_t limit = s->ringSize - lineBytes;
  if (limit > YUY2_LOOKAHEAD_BYTES) limit = YUY2_LOOKAHEAD_BYTES;
  if (ahead > 0 && static_cast<uint32_t>(ahead) > limit) return;

  fillLine(s, s->line, s->stripe);
  rgb565ToYuy2(s->stripe, s->yuy2Line, s->width);

  const uint8_t* src = s->yuy2Line;
  uint32_t n = lineBytes;
  const int32_t behind = static_cast<int32_t>(s->rd - s->wr);
  if (behind > 0) {
    const uint32_t skip =
        (static_cast<uint32_t>(behind) < n) ? static_cast<uint32_t>(behind) : n;
    src += skip;
    n -= skip;
    s->wr += skip;
  }
  if (n != 0) {
    const uint32_t idx = s->wr & s->ringMask;
    const uint32_t first = (s->ringSize - idx < n) ? (s->ringSize - idx) : n;
    memcpy(s->ring + idx, src, first);
    memcpy(s->ring, src + first, n - first);
    s->wr += n;
  }
  s->wrPub = s->wr;

  if (++s->line >= s->height) s->line = 0;
}

// JpegSink::refill for the ring: wait for the USB side to drain data, or
// give up when the stream restarts or the frame can never fit.
static bool uvcSinkRefill(JpegSink* sink) {
  UvcOutState* s = static_cast<UvcOutState*>(sink->user);
  while (true) {
    if (!s->streamActive || s->ackGen != s->startGen) return false;
    const uint32_t rd = s->rd;
    const uint32_t used = sink->wr - rd;
    if (used < s->ringSize) {
      sink->space = s->ringSize - used;
      return true;
    }
    // Full although every earlier frame has been consumed: this frame alone
    // is larger than the ring.
    if (rd == s->frameStart) {
      s->overflowed = true;
      return false;
    }
    uvcParkPoint(s);
  }
}

// Encode one MCU row (8 scanlines) of the current MJPEG frame, or publish a
// finished frame. Bounded work per call so the park request is honoured
// quickly; the encoder may additionally block in uvcSinkRefill().
static void stepMjpeg(UvcOutState* s) {
  if (s->encWaitPublish) {
    // At most one finished frame is queued; meanwhile nothing new is encoded
    // so the picture that is sent next is as fresh as possible.
    if (s->pendLen != 0) return;
    s->pendStart = s->frameStart;
    s->pendLen = s->encLen;
    s->frameStart += s->encLen;
    s->encWaitPublish = false;
    return;
  }

  if (!s->encActive) {
    if (s->enc->quality != s->quality) {
      lcdtap::pico2::jpegEncSetQuality(s->enc, s->quality);
    }
    s->sink.base = s->ring;
    s->sink.mask = s->ringMask;
    s->sink.wr = s->frameStart;
    s->sink.space = 0;
    s->sink.refill = uvcSinkRefill;
    s->sink.user = s;
    s->sink.aborted = false;
    s->overflowed = false;
    s->line = 0;
    lcdtap::pico2::jpegEncBegin(s->enc, &s->sink, s->width, s->height);
    s->encActive = true;
  }

  uint32_t rows = static_cast<uint32_t>(s->height) - s->line;
  if (rows > JPEG_ENC_STRIPE_ROWS) rows = JPEG_ENC_STRIPE_ROWS;
  for (uint32_t r = 0; r < rows; r++) {
    fillLine(s, static_cast<uint16_t>(s->line + r), s->stripe + r * s->width);
  }
  lcdtap::pico2::jpegEncStripe(s->enc, s->stripe, s->width, rows);
  s->line = static_cast<uint16_t>(s->line + rows);

  const bool done = (s->line >= s->height);
  const bool ok = done ? lcdtap::pico2::jpegEncEnd(s->enc) : !s->sink.aborted;
  if (!ok) {
    // Restart (handled by the caller on the next step) or overflow.
    s->encActive = false;
    if (s->overflowed) {
      s->quality = (s->quality > JPEG_QUALITY_MIN + JPEG_QUALITY_DROP)
                       ? static_cast<uint8_t>(s->quality - JPEG_QUALITY_DROP)
                       : JPEG_QUALITY_MIN;
      s->goodFrames = 0;
    }
    return;
  }
  if (done) {
    s->encActive = false;
    s->encLen = s->sink.wr - s->frameStart;
    s->lastJpegBytes = s->encLen;
    s->encWaitPublish = true;
    if (++s->goodFrames >= JPEG_QUALITY_RAISE_FRAMES) {
      s->goodFrames = 0;
      if (s->quality < s->cfg.jpegQuality) {
        const uint32_t q = s->quality + JPEG_QUALITY_RAISE;
        s->quality = static_cast<uint8_t>(
            q > s->cfg.jpegQuality ? s->cfg.jpegQuality : q);
      }
    }
  }
}

static void uvcCore1Step(UvcOutState* s) {
  const uint32_t gen = s->startGen;
  if (s->ackGen != gen) {
    // (Re)start: Core 0 does not look at the ring until this is acknowledged.
    s->prodFormat = s->reqFormat;
    s->wr = 0;
    s->wrPub = 0;
    s->pendLen = 0;
    s->frameStart = 0;
    s->line = 0;
    s->encActive = false;
    s->encWaitPublish = false;
    s->overflowed = false;
    s->quality = s->cfg.jpegQuality;
    s->goodFrames = 0;
    s->ackGen = gen;
    return;
  }
  if (!s->streamActive) return;
  if (s->prodFormat == UVC_FORMAT_MJPEG) {
    stepMjpeg(s);
  } else {
    stepYuy2(s);
  }
}

// SRAM-resident loop shell; the step itself is flash code but only runs
// while not parked.
static void __not_in_flash_func(uvcCore1Main)() {
  UvcOutState* s = sState;
  while (true) {
    uvcParkPoint(s);
    uvcCore1Step(s);
  }
}

// ---------------------------------------------------------------------------
// Core 0: USB side
// ---------------------------------------------------------------------------

// Exclusion against the USB task context (tud_task() runs from an IRQ on this
// core). Only interrupts below the top priority are held off: the bus input
// handles its CS / RST edges in a priority-0 GPIO IRQ that has to run within
// a few hundred nanoseconds (it resets the SPI capture state machine between
// transactions; served late, it lands inside the next transaction and
// destroys a byte of it - issue 0015). Everything the USB stack runs from,
// the USB IRQ, its worker IRQ and the timer alarms, uses lower priorities.
static inline uint32_t usbTaskLock() {
#if defined(__ARM_ARCH_8M_MAIN__)
  uint32_t prev;
  pico_default_asm_volatile("mrs %0, basepri" : "=r"(prev));
  // One priority step below the top (RP2350 implements 4 priority bits).
  const uint32_t mask = 0x10u;
  pico_default_asm_volatile("msr basepri, %0" : : "r"(mask));
  return prev;
#else
  return save_and_disable_interrupts();
#endif
}

static inline void usbTaskUnlock(uint32_t state) {
#if defined(__ARM_ARCH_8M_MAIN__)
  pico_default_asm_volatile("msr basepri, %0" : : "r"(state));
#else
  restore_interrupts(state);
#endif
}

// Hand the next frame to TinyUSB if one is ready. Runs either in USB task
// context or from the main loop under usbTaskLock(); both are on Core 0
// (stdio_usb runs tud_task() from an IRQ there), so they never overlap.
static void tryStartFrame(UvcOutState* s) {
  if (s->txBusy || !s->streamActive || s->ackGen != s->startGen) return;

  uint32_t size;
  if (s->txFormat == UVC_FORMAT_MJPEG) {
    size = s->pendLen;
    if (size == 0) return;
    s->frameBase = s->pendStart;
    s->pendLen = 0;
  } else {
    if (s->wrPub == s->nextYuy2Base) return;  // nothing produced yet
    s->frameBase = s->nextYuy2Base;
    size = s->yuy2FrameBytes;
  }

  // Set before the call: tud_video_n_frame_xfer() requests the first payload
  // synchronously.
  s->txBusy = true;
  if (!tud_video_n_frame_xfer(0, 0, nullptr, size)) {
    s->txBusy = false;
    // A dropped MJPEG frame must still be released from the ring.
    if (s->txFormat == UVC_FORMAT_MJPEG) s->rd = s->frameBase + size;
    return;
  }
  if (s->txFormat != UVC_FORMAT_MJPEG) s->nextYuy2Base += size;
}

static void startStream(UvcOutState* s, uint8_t format, bool txDropped) {
  const uint32_t irq = usbTaskLock();
  if (txDropped) {
    // The PC reopened the stream: TinyUSB has abandoned any frame in flight.
    s->txBusy = false;
    s->txDiscard = false;
  } else if (s->txBusy) {
    // The frame in flight refers to ring contents that are about to be
    // reset; let it run out with blank payloads.
    s->txDiscard = true;
  }
  s->rd = 0;
  s->nextYuy2Base = 0;
  s->txFormat = format;
  s->reqFormat = format;
  s->startGen = s->startGen + 1u;
  s->streamActive = true;
  usbTaskUnlock(irq);
}

void uvcOutProcess(UvcOutState* s) {
  if (!tud_video_n_streaming(0, 0)) {
    if (s->streamActive) {
      const uint32_t irq = usbTaskLock();
      s->streamActive = false;
      s->txBusy = false;
      s->txDiscard = false;
      usbTaskUnlock(irq);
    }
    return;
  }

  const uint32_t commit = sCommitGen;
  if (!s->streamActive || commit != s->commitSeen) {
    s->commitSeen = commit;
    startStream(s, sCommitFormat, /*txDropped=*/true);
    return;
  }
  if (s->ackGen != s->startGen || s->txBusy) return;

  const uint32_t irq = usbTaskLock();
  tryStartFrame(s);
  usbTaskUnlock(irq);
}

// ---------------------------------------------------------------------------
// TinyUSB video class callbacks (USB task context on Core 0)
// ---------------------------------------------------------------------------

extern "C" {

void __not_in_flash_func(tud_video_prepare_payload_cb)(
    uint_fast8_t /*ctlIdx*/, uint_fast8_t /*stmIdx*/,
    tud_video_payload_request_t* request) {
  UvcOutState* s = sState;
  uint8_t* dst = static_cast<uint8_t*>(request->buf);
  const uint32_t n = static_cast<uint32_t>(request->length);
  if (s == nullptr || !s->txBusy || s->txDiscard) {
    memset(dst, 0, n);
    return;
  }

  const uint32_t pos = s->frameBase + static_cast<uint32_t>(request->offset);
  uint32_t copy = n;
  if (s->txFormat != UVC_FORMAT_MJPEG) {
    // The YUY2 producer runs alongside the transfer and can fall behind.
    int32_t avail = static_cast<int32_t>(s->wrPub - pos);
    if (avail < 0) avail = 0;
    if (static_cast<uint32_t>(avail) < n) {
      copy = static_cast<uint32_t>(avail);
      // Black filler, keeping the Y/C byte phase of the frame.
      for (uint32_t i = copy; i < n; i++) {
        dst[i] = ((request->offset + i) & 1u) ? 0x80u : 0x10u;
      }
      s->underrunCount = s->underrunCount + 1u;
    }
  }
  if (copy != 0) {
    const uint32_t idx = pos & s->ringMask;
    const uint32_t first =
        (s->ringSize - idx < copy) ? (s->ringSize - idx) : copy;
    memcpy(dst, s->ring + idx, first);
    memcpy(dst + first, s->ring, copy - first);
  }
  s->rd = pos + n;
}

void tud_video_frame_xfer_complete_cb(uint_fast8_t /*ctlIdx*/,
                                      uint_fast8_t /*stmIdx*/) {
  UvcOutState* s = sState;
  if (s == nullptr) return;
  if (s->txDiscard) {
    s->txDiscard = false;
  } else if (s->txBusy) {
    s->framesSent = s->framesSent + 1u;
  }
  s->txBusy = false;
  tryStartFrame(s);
}

int tud_video_commit_cb(uint_fast8_t /*ctlIdx*/, uint_fast8_t /*stmIdx*/,
                        video_probe_and_commit_control_t const* parameters) {
  // The camera interface is always present, but it only works while UVC is
  // the selected output interface. The commit request is already stalled in
  // that case (see usb_descriptors.cpp); this is the backstop.
  if (sState == nullptr) return VIDEO_ERROR_NOT_READY;
  sCommitFormat = (parameters->bFormatIndex == UVC_FORMAT_MJPEG)
                      ? UVC_FORMAT_MJPEG
                      : UVC_FORMAT_YUY2;
  sCommitGen = sCommitGen + 1u;
  return VIDEO_ERROR_NONE;
}

}  // extern "C"

// ---------------------------------------------------------------------------
// Public API
// ---------------------------------------------------------------------------

bool uvcOutInit(UvcOutState* s, lcdtap::LcdTap* inst, UvcFillCallback fillCb,
                void* fillUser, const UvcOutConfig& cfg, uint16_t width,
                uint16_t height, uint8_t* ring, uint32_t ringBytes) {
  if (width > UVC_MAX_WIDTH || height > UVC_MAX_HEIGHT) return false;
  if ((width & 1u) != 0 || width == 0 || height == 0) return false;

  memset(static_cast<void*>(s), 0, sizeof(*s));
  s->inst = inst;
  s->fillCb = fillCb;
  s->fillUser = fillUser;
  s->cfg = cfg;
  s->width = width;
  s->height = height;
  s->yuy2FrameBytes = static_cast<uint32_t>(width) * height * 2u;

  // Only the selected output backend is ever initialized, so these come from
  // the heap, the same RAM the HSTX / composite line buffers use in their
  // modes. The own ring is allocated even when a larger one is lent, because
  // the loan can be revoked at any time.
  s->ownRing = static_cast<uint8_t*>(malloc(UVC_DEFAULT_RING_BYTES));
  s->stripe = static_cast<uint16_t*>(malloc(
      static_cast<size_t>(JPEG_ENC_STRIPE_ROWS) * width * sizeof(uint16_t)));
  s->yuy2Line = static_cast<uint8_t*>(malloc(static_cast<size_t>(width) * 2u));
  s->enc = static_cast<lcdtap::pico2::JpegEnc*>(
      malloc(sizeof(lcdtap::pico2::JpegEnc)));
  if (!s->ownRing || !s->stripe || !s->yuy2Line || !s->enc) return false;

  // A lent ring is only worth using when it is larger than the own one and
  // has a power-of-two size (positions are masked, not wrapped).
  if (ring != nullptr && ringBytes > UVC_DEFAULT_RING_BYTES &&
      (ringBytes & (ringBytes - 1u)) == 0) {
    s->ring = ring;
    s->ringSize = ringBytes;
  } else {
    s->ring = s->ownRing;
    s->ringSize = UVC_DEFAULT_RING_BYTES;
  }
  s->ringMask = s->ringSize - 1u;

  s->quality = cfg.jpegQuality;
  lcdtap::pico2::jpegEncInit(s->enc, cfg.jpegQuality);
  s->commitSeen = sCommitGen;
  s->nextFrameMs = nowMs();

  gpio_init(cfg.ledPin);
  gpio_set_dir(cfg.ledPin, GPIO_OUT);
  return true;
}

bool uvcOutIsEnabled() { return sState != nullptr; }

void uvcOutLaunchCore1(UvcOutState* s) {
  sState = s;
  multicore_launch_core1(uvcCore1Main);
}

bool uvcOutConsumeNewFrame(UvcOutState* s) {
  const uint32_t now = nowMs();
  if (static_cast<int32_t>(now - s->nextFrameMs) < 0) return false;
  s->nextFrameMs = now + FRAME_TICK_MS;
  ++s->frameCount;
  if (s->cfg.ledToggleFrames != 0 &&
      s->frameCount % s->cfg.ledToggleFrames == 0) {
    gpio_xor_mask(1u << s->cfg.ledPin);
  }
  return true;
}

void uvcOutFlashAcquire(UvcOutState* s) {
  s->parkReq = true;
  while (!s->parked) tight_loop_contents();
}

void uvcOutFlashRelease(UvcOutState* s) {
  s->parkReq = false;
  while (s->parked) tight_loop_contents();
}

void uvcOutRevokeLentRing(UvcOutState* s) {
  if (s->ring == s->ownRing) return;
  // Park the producer so nothing writes through the old pointer, switch, and
  // restart the stream so both sides resynchronize on the new ring.
  uvcOutFlashAcquire(s);
  const uint32_t irq = usbTaskLock();
  s->ring = s->ownRing;
  s->ringSize = UVC_DEFAULT_RING_BYTES;
  s->ringMask = UVC_DEFAULT_RING_BYTES - 1u;
  usbTaskUnlock(irq);
  if (s->streamActive) startStream(s, s->txFormat, /*txDropped=*/false);
  uvcOutFlashRelease(s);
}
