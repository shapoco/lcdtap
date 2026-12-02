#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <initializer_list>

#include "hardware/gpio.h"
#include "hardware/i2c.h"
#include "hardware/watchdog.h"
#include "pico/stdlib.h"

#include "lcdtap/lcdtap.hpp"
#include "lcdtap/osd.hpp"
#include "lcdtap/pico2/bus_input.hpp"
#include "lcdtap/pico2/composite_out.hpp"
#include "lcdtap/pico2/i2c_slave.hpp"
#include "lcdtap/pico2/spi_slave.hpp"
#include "lcdtap/pico2/splash.hpp"
#include "lcdtap/pico2/stats.hpp"
#include "lcdtap/pico2/sys_clock.hpp"
#include "lcdtap/pico2/video_backend.hpp"

#include "config.h"
#include "flash_config.hpp"
#include "output_interface.hpp"
#include "splash.hpp"
#include "uart_intf.hpp"
#include "uvc_out.hpp"

static_assert(PIN_SPI_CS == SPI_CS_PIN,
              "PIN_SPI_CS mismatch with spi_4line_mode0.pio");
static_assert(PIN_SPI_SCLK == SPI_SCLK_PIN,
              "PIN_SPI_SCLK mismatch with spi_4line_mode0.pio");
static_assert(PIN_SPI_MOSI + 1u == PIN_SPI_DC,
              "DC must be MOSI+1 for 'in pins, 2'");
static_assert(PIN_CVBS_PWM == 7u,
              "PIN_CVBS_PWM mismatch with COMPOSITE_DAC_PWM_GPIO7");
static_assert(static_cast<int>(lcdtap::MAX_BUS_TYPE) ==
                  static_cast<int>(lcdtap::BusType::SPI_3LINE),
              "this board has no parallel bus pins: build the library with "
              "LCDTAP_MAX_BUS_TYPE=2");

// =============================================================================
// Memory pool — owned by the LcdTap framebuffer.
// Always returns the pool start; safe because only one allocation exists at
// a time. poolFree is a no-op: the pool is reused on the next alloc call.
//
// In UVC mode the tail of the pool that the framebuffer does not need is lent
// to the UVC backend as its stream ring (see main()). If the framebuffer
// later grows into that region the loan is revoked first.
// =============================================================================
static uint8_t memPool[MEM_POOL_SIZE];

// Size of the live framebuffer allocation.
static size_t gPoolAllocBytes = 0;
// Offset at which the lent tail begins; 0 = nothing is lent.
static size_t gPoolLentFrom = 0;

static void poolRevokeLentTail();

static void *poolAlloc(size_t size) {
  size = (size + 3u) & ~3u;
  if (size > sizeof(memPool)) return nullptr;
  if (gPoolLentFrom != 0 && size > gPoolLentFrom) poolRevokeLentTail();
  gPoolAllocBytes = size;
  return memPool;
}

static void poolFree(void *ptr) { (void)ptr; }

// =============================================================================
// SPI ring buffer  (word = [bit8: DCX, bits7:0: data byte])
// DMA alignment constraint: must be aligned to its own byte size.
// =============================================================================
static uint32_t
    __attribute__((aligned(SPI_RING_BUF_BYTES))) spiRingBuf[SPI_RING_BUF_WORDS];

// =============================================================================
// I2C ring buffer  (same word format as SPI ring buffer)
// =============================================================================
static uint32_t i2cRingBuf[I2C_RING_BUF_WORDS];

// =============================================================================
// Interface selection
// =============================================================================
static lcdtap::BusType gCurrentIface = lcdtap::BusType::SPI_4LINE;
static bool gIfaceActive = false;

// =============================================================================
// LcdTap instance
// =============================================================================
static lcdtap::LcdTap *gInst = nullptr;

// OSD instance for runtime configuration
static lcdtap::Osd gOsd;

// =============================================================================
// Module state
// =============================================================================
static lcdtap::pico2::SpiSlaveState gSpi;
static lcdtap::pico2::I2cSlaveState gI2c;
static lcdtap::pico2::CompositeOutState gCvbs;
static UvcOutState gUvc;

static void poolRevokeLentTail() {
  uvcOutRevokeLentRing(&gUvc);
  gPoolLentFrom = 0;
}

// =============================================================================
// Video backend selection
// Init keeps its real signatures (see video_backend.hpp); only the
// steady-state operations are dispatched indirectly.
// =============================================================================
static const VideoBackend BACKEND_UVC = {
    [](void *s) { uvcOutLaunchCore1((UvcOutState *)s); },
    [](void *s) { return uvcOutConsumeNewFrame((UvcOutState *)s); },
    [](void *s) { uvcOutFlashAcquire((UvcOutState *)s); },
    [](void *s) { uvcOutFlashRelease((UvcOutState *)s); },
};

static const VideoBackend BACKEND_COMPOSITE = {
    [](void *s) {
      lcdtap::pico2::compositeOutLaunchCore1(
          (lcdtap::pico2::CompositeOutState *)s);
    },
    [](void *s) {
      return lcdtap::pico2::compositeOutConsumeNewFrame(
          (lcdtap::pico2::CompositeOutState *)s);
    },
    [](void *s) {
      lcdtap::pico2::compositeOutFlashAcquire(
          (lcdtap::pico2::CompositeOutState *)s);
    },
    [](void *s) {
      lcdtap::pico2::compositeOutFlashRelease(
          (lcdtap::pico2::CompositeOutState *)s);
    },
};

static const VideoBackend *gVideo = &BACKEND_UVC;
static void *gVideoState = &gUvc;

// Currently active output interface (mirror of ConfigFile). Fixed at boot:
// a change is saved and applied by rebooting.
static OutputInterface gOutputIf = OutputInterface::UVC;

// =============================================================================
// OSD user items
// =============================================================================

// User item IDs must be >= OSD_USER_ITEM_ID_BASE so they never collide with
// the library's system items.
static constexpr uint16_t OSD_ITEM_ID_OUTPUT_IF =
    lcdtap::OSD_USER_ITEM_ID_BASE + 0u;

static void onOsdMenuOpen(lcdtap::Osd *osd, void * /*userData*/) {
  lcdtap::OsdMenuItem out = {};
  out.id = OSD_ITEM_ID_OUTPUT_IF;
  out.isAction = false;
  out.config.type = lcdtap::ValueType::ENUM;
  out.config.name = "Output Interface";
  out.config.unit = "";
  out.config.options = OUTPUT_INTERFACE_NAMES;
  out.config.min = 0;
  out.config.max = OUTPUT_INTERFACE_COUNT - 1;
  out.config.step = 1;
  out.config.value = static_cast<int16_t>(gOutputIf);
  // Every output works with every input bus, so the item is never gated.
  out.config.enableKeyId = -1;
  out.isEnabled = true;

  // Insert before the anchor setting; the UART parameter list uses the same
  // anchor, so both orders match.
  uint16_t insertId =
      lcdtap::OSD_ITEM_ID_SYS_BASE + static_cast<int16_t>(HOST_PARAM_ANCHOR);
  osd->insertItem(osd->getItemIndexById(insertId), out);
}

static bool onOsdActionActivated(lcdtap::Osd * /*osd*/,
                                 const lcdtap::OsdMenuItem * /*item*/,
                                 lcdtap::LcdTap & /*lcdtap*/,
                                 void * /*userData*/) {
  return false;
}

// =============================================================================
// Input bus switching context (shared helper in pico2_common)
// =============================================================================
// Mutable: switchInterface() refreshes the I2C slave address from the live
// LcdTap config before each switch. The parallel pin fields are unused
// (noParallel).
static lcdtap::pico2::BusInputContext gBusCtx = {
    &gSpi,
    &gI2c,
    {I2C_INST, PIN_I2C_SDA, PIN_I2C_SCL, I2C_SLAVE_ADDR},
    i2cRingBuf,
    I2C_RING_BUF_WORDS,
    /*pinParWr=*/0u,
    /*pinParDataBase=*/0u,
    /*pinPar2csCs1=*/0u,
    /*parWrInvert=*/false,
    /*noParallel=*/true,
};

// =============================================================================
// GPIO interrupt handler  (RST pin; CS pin in the SPI modes)
// =============================================================================
static void __not_in_flash_func(gpioIrqHandler)(uint gpio, uint32_t events) {
  if (gpio == PIN_SPI_CS) {
    if (events & GPIO_IRQ_EDGE_RISE) {
      lcdtap::pico2::spiSlaveResetSm(&gSpi);
    }
  } else if (gpio == PIN_RST && gInst) {
    if (events & GPIO_IRQ_EDGE_FALL) {
      gInst->inputReset(true);
      lcdtap::pico2::spiSlaveResetSm(&gSpi);
    }
    gInst->inputReset(!gpio_get(PIN_RST));
  }
}

// =============================================================================
// Interface switching (teardown current, setup new)
// Also used as a callback from uartIfInit().
// =============================================================================
static void switchInterface(lcdtap::BusType newIface) {
  if (gInst) {
    gBusCtx.i2cCfg.slaveAddr = gInst->getConfig().i2cSlaveAddr;
  }
  lcdtap::pico2::busInputSwitch(gBusCtx, gInst, &gCurrentIface, &gIfaceActive,
                                newIface);
}

// =============================================================================
// Flash-safe saveConfig wrapper
// Pauses Core 1 at a safe boundary before the flash write so that Core 1
// cannot access flash-resident code during erase/program.
// =============================================================================
static void saveConfigSafe(const ConfigFile &cfg) {
  gVideo->flashAcquire(gVideoState);
  saveConfig(cfg);
  gVideo->flashRelease(gVideoState);
}

// =============================================================================
// OSD overlay for Core 1 (called after LcdTap::fillScanline)
// =============================================================================
// SRAM-resident: runs per scanline on Core 1; everything it calls
// (getOutputScreenSize, Osd::fillScanline) is SRAM-resident via
// lcdtap/hot.hpp, keeping the whole per-line fill path off the flash.
static void __not_in_flash_func(xiaoFillScanline)(uint16_t scanY, uint16_t *buf,
                                                  void * /*userData*/) {
  uint16_t screenW, screenH;
  gInst->getOutputScreenSize(&screenW, &screenH);
  uint16_t yStart = (screenH - lcdtap::OSD_HEIGHT) / 2;
  uint16_t yEnd = yStart + lcdtap::OSD_HEIGHT;
  uint16_t xStart = (screenW - lcdtap::OSD_WIDTH) / 2;
  if (yStart <= scanY && scanY < yEnd) {
    gOsd.fillScanline(scanY - yStart, buf + xStart);
  }
}

// =============================================================================
// Read key inputs; returns OSD_KEY_XXX bitmask.
// All keys are active-low with internal pull-ups.
// =============================================================================
static uint8_t readKeys() {
  uint8_t keys = 0;
  if (!gpio_get(PIN_KEY_UP)) keys |= lcdtap::OSD_KEY_UP;
  if (!gpio_get(PIN_KEY_DOWN)) keys |= lcdtap::OSD_KEY_DOWN;
  if (!gpio_get(PIN_KEY_LEFT)) keys |= lcdtap::OSD_KEY_LEFT;
  if (!gpio_get(PIN_KEY_RIGHT)) keys |= lcdtap::OSD_KEY_RIGHT;
  if (!gpio_get(PIN_KEY_ENTER)) keys |= lcdtap::OSD_KEY_ENTER;
  return keys;
}

// =============================================================================
// Statistics: counters of the active video backend. The output interface is
// fixed at boot (a change reboots), so gOutputIf names the running backend.
// =============================================================================
static void statsTxCounters(uint32_t *underruns, uint32_t *frames,
                            void * /*ctx*/) {
  if (outputInterfaceIsComposite(gOutputIf)) {
    *underruns = gCvbs.underrunCount;
    *frames = gCvbs.frame;
  } else {
    // Underrun = YUY2 payloads padded because the producer fell behind.
    *underruns = gUvc.underrunCount;
    *frames = gUvc.framesSent;
  }
}

// =============================================================================
// main
// =============================================================================
int main() {
  // -------------------------------------------------------------------------
  // 1. Key inputs
  // -------------------------------------------------------------------------
  for (uint pin :
       {PIN_KEY_UP, PIN_KEY_DOWN, PIN_KEY_LEFT, PIN_KEY_RIGHT, PIN_KEY_ENTER}) {
    gpio_init(pin);
    gpio_set_dir(pin, GPIO_IN);
    gpio_pull_up(pin);
  }
  sleep_ms(1);

  // -------------------------------------------------------------------------
  // 1b. Read flash config. Holding the LEFT key at boot starts with the
  //     default settings instead (UVC output, 4-line SPI ST7789).
  // -------------------------------------------------------------------------
  ConfigFile savedCfg = {};
  bool hasSavedCfg;
  if (!gpio_get(PIN_KEY_LEFT)) {
    hasSavedCfg = false;
  } else {
    hasSavedCfg = loadConfig(&savedCfg);
  }

  // -------------------------------------------------------------------------
  // 1c. Resolve the video backend.
  //     Must happen before clock init: NTSC and PAL each need their own
  //     clk_sys so that the sample rate is an exact integer division of it.
  // -------------------------------------------------------------------------
  if (hasSavedCfg) {
    gOutputIf = outputInterfaceSanitize(
        static_cast<OutputInterface>(savedCfg.outputInterface));
  }

  const lcdtap::pico2::CompositeTiming *cvbsTiming = nullptr;
  if (gOutputIf == OutputInterface::NTSC) {
    cvbsTiming = &lcdtap::pico2::COMPOSITE_TIMING_NTSC_J_240P;
  } else if (gOutputIf == OutputInterface::PAL) {
    cvbsTiming = &lcdtap::pico2::COMPOSITE_TIMING_PAL_B_288P;
  }
  const bool uvc = (cvbsTiming == nullptr);

  // -------------------------------------------------------------------------
  // 2. Clock init
  //    UVC  : PLL_USB → clk_sys=312MHz
  //    NTSC : PLL_SYS → clk_sys=315.0MHz (÷22 = 4x fsc)
  //    PAL  : PLL_SYS → clk_sys=319.2MHz (÷18 = 4x fsc)
  //    clk_usb stays at 48 MHz in every mode, so the serial port (and the
  //    camera interface, which then refuses to stream) is always present.
  // -------------------------------------------------------------------------
  if (cvbsTiming != nullptr) {
    lcdtap::pico2::compositeOutClockInit(cvbsTiming);
    gVideo = &BACKEND_COMPOSITE;
    gVideoState = &gCvbs;
  } else {
    lcdtap::pico2::sysClockInit312();
  }

  // -------------------------------------------------------------------------
  // 3. LED
  // -------------------------------------------------------------------------
  gpio_init(PIN_LED);
  gpio_set_dir(PIN_LED, GPIO_OUT);
  gpio_put(PIN_LED, 0);

  // -------------------------------------------------------------------------
  // 4. RST input (pull-up; active low from the SPI master)
  // -------------------------------------------------------------------------
  gpio_init(PIN_RST);
  gpio_set_dir(PIN_RST, GPIO_IN);
  gpio_pull_up(PIN_RST);

  // -------------------------------------------------------------------------
  // 5. LcdTap init
  //    The saved dviWidth/dviHeight are always overridden: the output raster
  //    follows the selected backend (composite: the active picture area;
  //    UVC: the LCD geometry, see below).
  // -------------------------------------------------------------------------
  lcdtap::LcdTapConfig cfg;
  lcdtap::getDefaultConfig(lcdtap::ControllerFamily::ST7789, &cfg);
  cfg.buffWidth = LCDTAP_LCD_SIZE_W;
  cfg.buffHeight = LCDTAP_LCD_SIZE_H;
  cfg.scaleMode = lcdtap::ScaleMode::FIT;
  if (hasSavedCfg) {
    cfg = savedCfg.libConfig;
  }
  if (cvbsTiming != nullptr) {
    cfg.dviWidth = static_cast<uint16_t>(cvbsTiming->hActivePixels);
    cfg.dviHeight = static_cast<uint16_t>(cvbsTiming->vActiveLines);
  }

  // UVC: the camera frame follows the LCD framebuffer instead of a fixed
  // video mode. The size is computed in every mode because the camera
  // interface is always part of the USB descriptors.
  uint16_t uvcW, uvcH;
  uvcFrameSizeForConfig(cfg, &uvcW, &uvcH);
  if (uvc) {
    cfg.dviWidth = uvcW;
    cfg.dviHeight = uvcH;
  }

  lcdtap::HostInterface host;
  host.alloc = poolAlloc;
  host.free = poolFree;
  host.log = nullptr;
  host.userData = nullptr;

  lcdtap::LcdTap inst(cfg, host);
  if (inst.getStatus() != lcdtap::Status::OK) panic("LcdTap init failed");

  gInst = &inst;
  // The constructor normalizes the config (bus type limit, character LCD
  // geometry), so take the bus from the live config.
  gCurrentIface = inst.getConfig().busInterface;

  // Settle the camera frame size on the live config. It has to be known
  // before USB starts (step 10).
  {
    lcdtap::LcdTapConfig live = inst.getConfig();
    uvcFrameSizeForConfig(live, &uvcW, &uvcH);
    if (uvc && (live.dviWidth != uvcW || live.dviHeight != uvcH)) {
      live.dviWidth = uvcW;
      live.dviHeight = uvcH;
      if (inst.updateConfig(live) != lcdtap::Status::OK) {
        panic("LcdTap UVC frame size update failed");
      }
    }
    uvcUsbSetFrameSize(uvcW, uvcH);
  }

  // Show the splash image immediately, before the SPI/I2C master has sent
  // any commands. A real reset (RST) or the master's own SLPOUT/DISPON
  // sequence will naturally take over from here.
  {
    const lcdtap::LcdTapConfig live = inst.getConfig();
    lcdtap::pico2::drawSplash(
        gInst->getFramebuf(), live.buffWidth, live.buffHeight,
        live.outputRotation, lcdtap::pico2::splashImage,
        lcdtap::pico2::SPLASH_WIDTH, lcdtap::pico2::SPLASH_HEIGHT);
  }
  gInst->setDisplayOn(true);

  // -------------------------------------------------------------------------
  // 5b. OSD init
  // -------------------------------------------------------------------------
  lcdtap::OsdConfig osdCfg;
  lcdtap::getDefaultOsdConfig(&osdCfg);
  osdCfg.onMenuOpen = onOsdMenuOpen;
  osdCfg.onActionActivated = onOsdActionActivated;
  osdCfg.getStats = [](lcdtap::StatEntry *out, int maxCount, void *) {
    return lcdtap::pico2::statsCollect(out, maxCount);
  };
  osdCfg.onStatsReset = [](void *) { lcdtap::pico2::statsReset(); };
  osdCfg.userData = nullptr;
  gOsd.init(osdCfg);

  // -------------------------------------------------------------------------
  // 6. RST interrupt
  // -------------------------------------------------------------------------
  gpio_set_irq_enabled_with_callback(PIN_RST,
                                     GPIO_IRQ_EDGE_FALL | GPIO_IRQ_EDGE_RISE,
                                     /*enabled=*/true, &gpioIrqHandler);
  irq_set_priority(IO_IRQ_BANK0, 0x00);

  // -------------------------------------------------------------------------
  // 7. Input slave (PIO + DMA for SPI, I2C1 for I2C)
  // -------------------------------------------------------------------------
  gSpi.cfg = {SPI_PIO,      SPI_SM,     PIN_SPI_CS,       PIN_SPI_SCLK,
              PIN_SPI_MOSI, PIN_SPI_DC, SPI_RING_BUF_LOG2};
  gSpi.ringBuf = spiRingBuf;
  gSpi.ringWords = SPI_RING_BUF_WORDS;
  gSpi.inst = &inst;
  gSpi.dmaCh = -1;
  gSpi.pioProgram = nullptr;

  switchInterface(gCurrentIface);

  // -------------------------------------------------------------------------
  // 8. Launch Core 1 (fillScanline + OSD overlay + video output)
  // -------------------------------------------------------------------------
  if (cvbsTiming != nullptr) {
    lcdtap::pico2::CompositeOutConfig cvbsCfg = {
        PIN_LED, LED_TOGGLE_FRAMES, &lcdtap::pico2::COMPOSITE_DAC_PWM_GPIO7,
        static_cast<lcdtap::pico2::CompositeChromaMode>(CVBS_CHROMA_MODE)};
    if (!lcdtap::pico2::compositeOutInit(&gCvbs, cvbsTiming, &inst,
                                         xiaoFillScanline, nullptr, cvbsCfg)) {
      panic("composite output init failed");
    }
    lcdtap::pico2::compositeOutLaunchCore1(&gCvbs);
  } else {
    // Lend the part of the framebuffer pool the framebuffer does not use as
    // the stream ring: the larger the ring, the more of the next MJPEG frame
    // can be encoded while the previous one is still on the wire. The ring
    // sits at the end of the pool and its size must be a power of two.
    const size_t tailBytes = MEM_POOL_SIZE - gPoolAllocBytes;
    uint32_t ringBytes = UVC_LENT_RING_MAX_BYTES;
    while (ringBytes > tailBytes) ringBytes >>= 1;
    uint8_t *ring = nullptr;
    if (ringBytes > UVC_DEFAULT_RING_BYTES) {
      ring = memPool + (MEM_POOL_SIZE - ringBytes);
    } else {
      ringBytes = 0;
    }
    UvcOutConfig uvcCfg = {PIN_LED, LED_TOGGLE_FRAMES, UVC_JPEG_QUALITY};
    if (!uvcOutInit(&gUvc, &inst, xiaoFillScanline, nullptr, uvcCfg, uvcW, uvcH,
                    ring, ringBytes)) {
      panic("UVC output init failed");
    }
    uvcOutLaunchCore1(&gUvc);
    // From here on poolAlloc() revokes the loan before the framebuffer can
    // grow into it (needs the Core 1 loop running for the park handshake).
    if (ring != nullptr) gPoolLentFrom = MEM_POOL_SIZE - ringBytes;
  }

  // -------------------------------------------------------------------------
  // 9. Debug statistics aggregator
  // -------------------------------------------------------------------------
  lcdtap::pico2::StatsSources statsSrc = {&inst, &gCurrentIface,  &gSpi,
                                          &gI2c, statsTxCounters, nullptr};
  lcdtap::pico2::statsInit(statsSrc);

  // -------------------------------------------------------------------------
  // 10. USB (CDC serial interface + camera)
  // -------------------------------------------------------------------------
  uartIfInit(&inst, &gCurrentIface, &gOutputIf, switchInterface,
             saveConfigSafe);

  // -------------------------------------------------------------------------
  // 11. Main loop (Core 0)
  //     Core 1 handles fillScanline + video output; Core 0 drains the
  //     SPI/I2C ring buffers continuously without timer preemption.
  //     consumeNewFrame returns true once per frame boundary.
  // -------------------------------------------------------------------------
  while (true) {
    lcdtap::pico2::busInputProcess(gBusCtx, gCurrentIface);
    uartIfProcess();

    // UVC stream supervision: follows the PC opening/closing the camera and
    // hands finished frames to the USB stack.
    if (uvc) uvcOutProcess(&gUvc);

    // A UART client changed a setting that needs a reboot; do it once the
    // response has been flushed so the host sees the acknowledgement.
    if (uartIfRebootPending() && uartIfRespIdle()) {
      sleep_ms(20);
      watchdog_reboot(0, 0, 10);
      while (true) tight_loop_contents();
    }

    if (gVideo->consumeNewFrame(gVideoState)) {
      uint64_t nowMs =
          static_cast<uint64_t>(to_ms_since_boot(get_absolute_time()));
      lcdtap::pico2::statsTick(nowMs);
      gInst->tick(static_cast<uint32_t>(nowMs));
      uint8_t action = gOsd.update(nowMs, *gInst, readKeys());
      if (action == lcdtap::OSD_ACTION_APPLY) {
        const lcdtap::LcdTapConfig applied = gInst->getConfig();

        const lcdtap::OsdMenuItem *outIfItem = nullptr;
        gOsd.getItemById(OSD_ITEM_ID_OUTPUT_IF, &outIfItem);
        const OutputInterface newOutIf =
            outIfItem ? outputInterfaceSanitize(static_cast<OutputInterface>(
                            outIfItem->config.value))
                      : gOutputIf;

        ConfigFile toSave = {};
        toSave.libConfig = applied;
        toSave.outputInterface = static_cast<uint8_t>(newOutIf);
        saveConfigSafe(toSave);

        // Reboot when the output interface changes, because clk_sys differs
        // between all three modes. With UVC running, a geometry change that
        // alters the camera frame size needs one too: the size is part of
        // the USB descriptors, which the PC only reads at enumeration.
        if (newOutIf != gOutputIf ||
            (newOutIf == OutputInterface::UVC && uvcFrameSizeStale(applied))) {
          watchdog_reboot(0, 0, 50);
          while (true) tight_loop_contents();
        }
        // Re-init unconditionally: even with the bus type unchanged, an
        // I2C-address change must reach the slave peripheral.
        switchInterface(applied.busInterface);
      }
    }
  }
}
