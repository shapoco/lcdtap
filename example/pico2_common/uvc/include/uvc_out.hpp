#pragma once

#include <cstdint>

#include "pico/stdlib.h"

#include "lcdtap/lcdtap.hpp"
#include "lcdtap/pico2/jpeg_enc.hpp"

// USB Video Class (webcam) output backend.
//
// The device always enumerates as CDC + reset + UVC (see usb_descriptors.cpp)
// so its USB identity never changes with the settings; the camera only
// delivers frames while UVC is the selected output interface. With any other
// output selected the stream request is refused.
//
// The frame size follows the LCD framebuffer (after trim and rotation) and
// is fixed at enumeration, so a change needs a re-enumeration (reboot). It is
// never smaller than the OSD so the menu stays usable on tiny panels.
//
// Two formats are offered and the PC picks one: uncompressed YUY2 and MJPEG.
// USB Full-Speed carries about 1 MB/s, so YUY2 is limited to ~6.6 fps at
// 320x240, while MJPEG is limited by the encoder instead.
//
// Core 1 produces the stream (fillScanline + OSD overlay, then either YUY2
// conversion or JPEG encoding) into a byte ring. Core 0 hands the ring
// contents to TinyUSB one isochronous payload at a time from the USB task
// context. For MJPEG, frames are laid out back to back in the ring, so the
// encoder already works on the next frame while the previous one is still
// being transmitted, without needing two full frame buffers.

// Overlay callback, same shape as the other backends' fill callback: invoked
// after LcdTap::fillScanline for each generated output line.
using UvcFillCallback = void (*)(uint16_t scanY, uint16_t* buf, void* userData);

// Largest frame dimension (= the largest LCD buffer dimension).
static constexpr uint16_t UVC_MAX_WIDTH = 480;
static constexpr uint16_t UVC_MAX_HEIGHT = 480;

// The frame is never smaller than the OSD (lcdtap::OSD_WIDTH x OSD_HEIGHT).
static constexpr uint16_t UVC_MIN_WIDTH = 320;
static constexpr uint16_t UVC_MIN_HEIGHT = 240;

// Ring the backend allocates for itself, used when the caller has nothing
// larger to lend. Like the other backends' line buffers it comes from the
// heap at init, so the outputs (only one of which ever runs) share that RAM.
static constexpr uint32_t UVC_DEFAULT_RING_BYTES = 32u * 1024u;

// Format indices as numbered in the UVC descriptor (bFormatIndex).
static constexpr uint8_t UVC_FORMAT_YUY2 = 1;
static constexpr uint8_t UVC_FORMAT_MJPEG = 2;

struct UvcOutConfig {
  uint ledPin;
  uint32_t ledToggleFrames;  // LED toggles every N frame ticks (~33ms each)
  uint8_t jpegQuality;       // 1..100; lowered automatically on ring overflow
};

struct UvcOutState {
  lcdtap::LcdTap* inst;
  UvcFillCallback fillCb;
  void* fillUser;
  UvcOutConfig cfg;
  uint16_t width, height;
  uint32_t yuy2FrameBytes;

  // Stream ring. Positions are free-running byte counts; index = pos & mask.
  uint8_t* ring;
  uint32_t ringSize;
  uint32_t ringMask;
  uint8_t* ownRing;  // heap ring (UVC_DEFAULT_RING_BYTES)

  // Work buffers (heap). stripe holds the source scanlines of one JPEG MCU
  // row, `width` pixels each; row 0 doubles as the YUY2 source line.
  uint16_t* stripe;
  uint8_t* yuy2Line;

  // ---- Written by Core 0 (USB task context and main loop) ----
  volatile uint32_t rd;        // everything below this position is consumed
  volatile uint32_t startGen;  // bumped to (re)start the producer
  volatile uint8_t reqFormat;  // format for the next start
  volatile bool streamActive;  // producer may run
  uint32_t commitSeen;         // last commit generation acted upon
  uint8_t txFormat;            // format of the stream being transmitted
  bool txBusy;                 // a frame transfer is in flight
  bool txDiscard;              // in-flight frame predates a restart
  uint32_t frameBase;          // ring position of the frame in flight
  uint32_t nextYuy2Base;       // ring position of the next YUY2 frame

  // ---- Written by Core 1 (producer) ----
  volatile uint32_t ackGen;     // == startGen once the restart is done
  volatile uint32_t wrPub;      // YUY2: produced up to here
  volatile uint32_t pendStart;  // MJPEG: finished frame waiting for USB
  volatile uint32_t pendLen;    // MJPEG: its length (0 = none); Core 0 clears
  uint8_t prodFormat;
  uint32_t wr;          // producer write position
  uint32_t frameStart;  // MJPEG: start of the frame being encoded
  uint16_t line;        // next source line to produce
  bool encActive;       // MJPEG: a frame is open in the encoder
  bool encWaitPublish;  // MJPEG: frame finished, waiting for pendLen == 0
  uint32_t encLen;
  uint8_t quality;      // current JPEG quality
  uint32_t goodFrames;  // frames since the last quality change
  bool overflowed;      // refill() aborted because the frame did not fit
  lcdtap::pico2::JpegSink sink;
  lcdtap::pico2::JpegEnc* enc;  // heap

  // ---- Statistics (monotonic) ----
  volatile uint32_t framesSent;     // complete frames handed to the PC
  volatile uint32_t underrunCount;  // YUY2 payloads padded with filler
  volatile uint32_t lastJpegBytes;  // size of the last encoded frame

  // Frame tick (~33ms) for OSD key handling and LED blink on Core 0
  uint32_t nextFrameMs;
  uint32_t frameCount;

  // Cooperative flash park handshake with the Core 1 producer loop
  volatile bool parkReq;
  volatile bool parked;
};

// Frame size the camera would have for a given LcdTap configuration:
// trimmed (CUSTOM trim only; AUTO grows at runtime) and rotated buffer size,
// clamped to the OSD size and rounded up to even numbers.
void uvcFrameSizeForConfig(const lcdtap::LcdTapConfig& cfg, uint16_t* width,
                           uint16_t* height);

// True when cfg would give a different frame size than the one the device
// enumerated with, i.e. a reboot is needed for the camera to follow it.
bool uvcFrameSizeStale(const lcdtap::LcdTapConfig& cfg);

// Set up the backend. `ring`/`ringBytes` is an optional larger stream buffer
// (power-of-two size); pass nullptr/0 to use the backend's own ring.
// width/height must be the size given to uvcUsbSetFrameSize() and to LcdTap as
// dviWidth/dviHeight.
bool uvcOutInit(UvcOutState* s, lcdtap::LcdTap* inst, UvcFillCallback fillCb,
                void* fillUser, const UvcOutConfig& cfg, uint16_t width,
                uint16_t height, uint8_t* ring, uint32_t ringBytes);

// Start the producer loop on Core 1.
void uvcOutLaunchCore1(UvcOutState* s);

// ~33ms tick; also drives the LED. Same contract as the other backends'
// consumeNewFrame: returns true once per tick.
bool uvcOutConsumeNewFrame(UvcOutState* s);

// Park/resume Core 1 in an SRAM busy-wait around flash writes.
void uvcOutFlashAcquire(UvcOutState* s);
void uvcOutFlashRelease(UvcOutState* s);

// Stream supervision; call every main-loop iteration on Core 0. Starts and
// stops the producer as the PC opens/closes the camera and kicks off frame
// transfers. Cheap when idle.
void uvcOutProcess(UvcOutState* s);

// True once the backend is running, i.e. UVC is the selected output
// interface. The USB layer uses it to refuse stream requests otherwise.
bool uvcOutIsEnabled();

// Stop using a lent ring and fall back to the backend's own one. Safe to call
// at any time from Core 0 thread context; the stream restarts cleanly. No-op if
// the own ring is already in use.
void uvcOutRevokeLentRing(UvcOutState* s);

// ---- usb_descriptors.cpp ----

// Frame size to advertise. Must be called before USB is initialized
// (stdio_init_all); the configuration descriptor is built from it.
void uvcUsbSetFrameSize(uint16_t width, uint16_t height);
void uvcUsbGetFrameSize(uint16_t* width, uint16_t* height);
