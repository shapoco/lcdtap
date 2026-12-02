#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <initializer_list>

#include "hardware/gpio.h"
#include "hardware/watchdog.h"
#include "pico/stdlib.h"

#include "lcdtap/lcdtap.hpp"
#include "lcdtap/osd.hpp"
#include "lcdtap/pico2/bus_input.hpp"
#include "lcdtap/pico2/composite_out.hpp"
#include "lcdtap/pico2/hstx_out.hpp"
#include "lcdtap/pico2/i2c_slave.hpp"
#include "lcdtap/pico2/spi_slave.hpp"
#include "lcdtap/pico2/stats.hpp"
#include "lcdtap/pico2/video_backend.hpp"

#include "composite_dac_kind.hpp"
#include "config.h"
#include "displaylink_out.hpp"
#include "dvi_720p_rate.hpp"
#include "flash_config.hpp"
#include "lcdtap/pico2/splash.hpp"
#include "output_interface.hpp"
#include "parallel_8bit.pio.h"
#include "spi_3line_mode0.pio.h"
#include "splash.hpp"
#include "uart_intf.hpp"
#include "uvc_out.hpp"

static_assert(PIN_SPI_CS == SPI_CS_PIN,
              "PIN_SPI_CS mismatch with spi_4line_mode0.pio");
static_assert(PIN_SPI_SCLK == SPI_SCLK_PIN,
              "PIN_SPI_SCLK mismatch with spi_4line_mode0.pio");
static_assert(PIN_SPI_MOSI + 1u == PIN_SPI_DC,
              "DC must be MOSI+1 for 'in pins, 2'");
static_assert(PIN_SPI_CS == PAR_CS_PIN,
              "PIN_SPI_CS mismatch with parallel_8bit.pio PAR_CS_PIN");
static_assert(PIN_PAR_CS == PAR_CS_PIN,
              "PIN_PAR_CS mismatch with parallel_8bit.pio PAR_CS_PIN");
static_assert(PIN_PAR_WR == PAR_WR_PIN,
              "PIN_PAR_WR mismatch with parallel_8bit.pio PAR_WR_PIN");
static_assert(PIN_PAR_DC == PIN_PAR_DATA_BASE + 8u,
              "PIN_PAR_DC must be PAR_DATA_BASE+8 for 'in pins, 9'");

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
// SPI/Parallel ring buffer  (word = [bit8: DCX, bits7:0: data byte])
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
static lcdtap::pico2::HstxOutState gHstx;
static lcdtap::pico2::CompositeOutState gCvbs;
static DisplaylinkOutState gDl;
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
static const VideoBackend BACKEND_HSTX = {
    [](void *s) {
      lcdtap::pico2::hstxOutLaunchCore1((lcdtap::pico2::HstxOutState *)s);
    },
    [](void *s) {
      return lcdtap::pico2::hstxOutConsumeNewFrame(
          (lcdtap::pico2::HstxOutState *)s);
    },
    [](void *s) {
      lcdtap::pico2::hstxOutFlashAcquire((lcdtap::pico2::HstxOutState *)s);
    },
    [](void *s) {
      lcdtap::pico2::hstxOutFlashRelease((lcdtap::pico2::HstxOutState *)s);
    },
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

static const VideoBackend BACKEND_DISPLAYLINK = {
    [](void *s) { displaylinkOutLaunchCore1((DisplaylinkOutState *)s); },
    [](void *s) {
      return displaylinkOutConsumeNewFrame((DisplaylinkOutState *)s);
    },
    [](void *s) { displaylinkOutFlashAcquire((DisplaylinkOutState *)s); },
    [](void *s) { displaylinkOutFlashRelease((DisplaylinkOutState *)s); },
};

static const VideoBackend BACKEND_UVC = {
    [](void *s) { uvcOutLaunchCore1((UvcOutState *)s); },
    [](void *s) { return uvcOutConsumeNewFrame((UvcOutState *)s); },
    [](void *s) { uvcOutFlashAcquire((UvcOutState *)s); },
    [](void *s) { uvcOutFlashRelease((UvcOutState *)s); },
};

static const VideoBackend *gVideo = &BACKEND_HSTX;
static void *gVideoState = &gHstx;

// Currently active output interface and composite DAC (mirror ConfigFile).
static OutputInterface gOutputIf = OutputInterface::DVI_D;
static CompositeDacKind gCvbsDac = CompositeDacKind::PWM;
// Stored 720p refresh rate (mirror of ConfigFile). The rate actually running
// can differ: 480p ignores it and the RIGHT-key boot override forces 30 Hz.
static Dvi720pRate gDvi720pRate = Dvi720pRate::HZ_60;

// =============================================================================
// OSD user items
// =============================================================================

// User item IDs must be >= OSD_USER_ITEM_ID_BASE so they never collide with
// the library's system items.
static constexpr uint16_t OSD_ITEM_ID_OUTPUT_IF =
    lcdtap::OSD_USER_ITEM_ID_BASE + 0u;
static constexpr uint16_t OSD_ITEM_ID_CVBS_DAC =
    lcdtap::OSD_USER_ITEM_ID_BASE + 1u;
static constexpr uint16_t OSD_ITEM_ID_DVI_720P_RATE =
    lcdtap::OSD_USER_ITEM_ID_BASE + 2u;

static void onOsdMenuOpen(lcdtap::Osd *osd, void * /*userData*/) {
  // Called after initMenuItems() has populated every system item, so Apply
  // already exists and can be used as an anchor.
  const int16_t busKeyId = lcdtap::OSD_ITEM_ID_SYS_BASE +
                           static_cast<int16_t>(lcdtap::Configs::BUS_INTERFACE);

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
  // enableKeyId is auto-offset from Configs to OSD id only for system items
  // (osd.cpp initMenuItems), so a user item must supply a resolved id.
  // Composite needs pins the parallel bus already owns.
  out.config.enableKeyId = busKeyId;
  out.config.enableKeyValueMin = static_cast<int16_t>(lcdtap::BusType::I2C);
  out.config.enableKeyValueMax =
      static_cast<int16_t>(lcdtap::BusType::SPI_3LINE);
  // insertItem() does not run updateItemEnables(), so seed isEnabled here.
  out.isEnabled = (gCurrentIface < lcdtap::BusType::PARALLEL);

  lcdtap::OsdMenuItem dac = {};
  dac.id = OSD_ITEM_ID_CVBS_DAC;
  dac.isAction = false;
  dac.config.type = lcdtap::ValueType::ENUM;
  dac.config.name = "Video DAC Type";
  dac.config.unit = "";
  dac.config.options = COMPOSITE_DAC_KIND_NAMES;
  dac.config.min = 0;
  dac.config.max = COMPOSITE_DAC_KIND_COUNT - 1;
  dac.config.step = 1;
  dac.config.value = static_cast<int16_t>(gCvbsDac);
  // Gated on SPI rather than on the Output item: the library allows one
  // enable key per item, so it gates on the axis where a wrong value is a
  // hardware conflict (the R-2R ladder covers the I2C pins) rather than the
  // axis where it is merely inert (DVI-D). compositeDacSanitize() cleans up
  // the inert case at Apply.
  dac.config.enableKeyId = OSD_ITEM_ID_OUTPUT_IF;
  dac.config.enableKeyValueMin = static_cast<int16_t>(OutputInterface::NTSC);
  dac.config.enableKeyValueMax = static_cast<int16_t>(OutputInterface::PAL);
  dac.isEnabled = compositeDacAllowed(CompositeDacKind::R2R, gCurrentIface);

  lcdtap::OsdMenuItem rate = {};
  rate.id = OSD_ITEM_ID_DVI_720P_RATE;
  rate.isAction = false;
  rate.config.type = lcdtap::ValueType::ENUM;
  rate.config.name = "720p Refresh Rate";
  rate.config.unit = "";
  rate.config.options = DVI_720P_RATE_NAMES;
  rate.config.min = 0;
  rate.config.max = DVI_720P_RATE_COUNT - 1;
  rate.config.step = 1;
  rate.config.value = static_cast<int16_t>(gDvi720pRate);
  // Deliberately not gated on the Output item: that item is itself disabled
  // on the parallel buses, and the cascade would grey this one out exactly
  // where DVI-D is the only output. With another output selected the value
  // is inert and merely stored.
  rate.config.enableKeyId = -1;
  rate.isEnabled = true;

  // Insert before the anchor setting. Each insert shifts the anchor down by
  // one, so it has to be looked up again every time. The UART parameter list
  // uses the same anchor, so both orders match.
  uint16_t insertId =
      lcdtap::OSD_ITEM_ID_SYS_BASE + static_cast<int16_t>(HOST_PARAM_ANCHOR);
  osd->insertItem(osd->getItemIndexById(insertId), out);
  osd->insertItem(osd->getItemIndexById(insertId), dac);
  osd->insertItem(osd->getItemIndexById(insertId), rate);
}

static bool onOsdActionActivated(lcdtap::Osd *osd,
                                 const lcdtap::OsdMenuItem *item,
                                 lcdtap::LcdTap &lcdtap, void * /*userData*/) {
  return false;
}

// =============================================================================
// Input bus switching context (shared helper in pico2_common)
// =============================================================================
// Mutable: switchInterface() refreshes the I2C slave address and the
// parallel WR# inversion from the live LcdTap config before each switch.
static lcdtap::pico2::BusInputContext gBusCtx = {
    &gSpi,
    &gI2c,
    {i2c0, PIN_I2C_SDA, PIN_I2C_SCL, I2C_SLAVE_ADDR},
    i2cRingBuf,
    I2C_RING_BUF_WORDS,
    PIN_PAR_WR,
    PIN_PAR_DATA_BASE,
    PIN_PAR2CS_CS1,
    /*parWrInvert=*/false,
};

// =============================================================================
// GPIO interrupt handler  (RST pin; CS pin for SPI/Parallel modes)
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
    const lcdtap::LcdTapConfig cfg = gInst->getConfig();
    gBusCtx.i2cCfg.slaveAddr = cfg.i2cSlaveAddr;
    // The ST7032 parallel host is a 6800-style bus (E latches on the falling
    // edge); every other supported controller writes 8080-style.
    gBusCtx.parWrInvert =
        (cfg.controllerFamily == lcdtap::ControllerFamily::ST7032);
  }
  // PARALLEL_2CS repurposes the RST pin as the CS1 input: keep the RST IRQ
  // off across the switch and restore the pin only when it is RST again.
  gpio_set_irq_enabled(PIN_RST, GPIO_IRQ_EDGE_FALL | GPIO_IRQ_EDGE_RISE, false);
  lcdtap::pico2::busInputSwitch(gBusCtx, gInst, &gCurrentIface, &gIfaceActive,
                                newIface);
  if (newIface != lcdtap::BusType::PARALLEL_2CS) {
    gpio_init(PIN_RST);
    gpio_set_dir(PIN_RST, GPIO_IN);
    gpio_pull_up(PIN_RST);
    gpio_set_irq_enabled(PIN_RST, GPIO_IRQ_EDGE_FALL | GPIO_IRQ_EDGE_RISE,
                         true);
  }
}

// =============================================================================
// Flash-safe saveConfig wrapper
// Pauses Core 1 at a safe boundary before the flash write so that Core 1
// cannot access flash-resident code (fillScanline, OSD) during erase/program.
// =============================================================================
static void saveConfigSafe(const ConfigFile &cfg) {
  gVideo->flashAcquire(gVideoState);
  saveConfig(cfg);
  gVideo->flashRelease(gVideoState);
}

// =============================================================================
// Dispatch to the active ring buffer processor
// =============================================================================
static void processInputBuf() {
  lcdtap::pico2::busInputProcess(gBusCtx, gCurrentIface);
}

// =============================================================================
// OSD overlay for Core 1 (called after LcdTap::fillScanline)
// =============================================================================
// SRAM-resident: runs per scanline on Core 1; everything it calls
// (getOutputScreenSize, Osd::fillScanline) is SRAM-resident via
// lcdtap/hot.hpp, keeping the whole per-line fill path off the flash.
static void __not_in_flash_func(universalFillScanline)(uint16_t scanY,
                                                       uint16_t *buf,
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
  switch (gOutputIf) {
    case OutputInterface::NTSC:
    case OutputInterface::PAL:
      *underruns = gCvbs.underrunCount;
      *frames = gCvbs.frame;
      break;
    case OutputInterface::DISPLAY_LINK:
      // The adapter self-refreshes; there is no line-synchronous underrun.
      *underruns = 0;
      *frames = gDl.frameCount;
      break;
    case OutputInterface::UVC:
      // Underrun = YUY2 payloads padded because the producer fell behind.
      *underruns = gUvc.underrunCount;
      *frames = gUvc.framesSent;
      break;
    default:
      *underruns = gHstx.underrunCount;
      *frames = gHstx.frame;
      break;
  }
}

// =============================================================================
// main
// =============================================================================
int main() {
  // -------------------------------------------------------------------------
  // 1. Read boot-time configuration GPIOs and initialize key inputs
  // -------------------------------------------------------------------------
  for (uint pin :
       {PIN_KEY_UP, PIN_KEY_DOWN, PIN_KEY_LEFT, PIN_KEY_RIGHT, PIN_KEY_ENTER}) {
    gpio_init(pin);
    gpio_set_dir(pin, GPIO_IN);
    gpio_pull_up(pin);
  }

  gpio_init(PIN_CFG_OUT_RESO_SEL);
  gpio_set_dir(PIN_CFG_OUT_RESO_SEL, GPIO_IN);
  gpio_pull_up(PIN_CFG_OUT_RESO_SEL);
  sleep_ms(1);

  const bool dvi720p =
      !gpio_get(PIN_CFG_OUT_RESO_SEL);  // LOW=720p (active-low)

  const uint16_t lcdW = LCDTAP_LCD_SIZE_W;
  const uint16_t lcdH = LCDTAP_LCD_SIZE_H;

  // -------------------------------------------------------------------------
  // 1b. Read flash config — check for USB mass storage boot mode
  // -------------------------------------------------------------------------
  ConfigFile savedCfg = {};
  bool hasSavedCfg;
  if (!gpio_get(PIN_KEY_LEFT)) {
    // If left key is pressed at boot time, start with default settings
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
    // Sanitize against a config written by an older build, a hand-crafted
    // flash image, or a bus/output combination that is no longer legal.
    gOutputIf = outputInterfaceSanitize(
        static_cast<OutputInterface>(savedCfg.outputInterface),
        savedCfg.libConfig.busInterface);
    gCvbsDac = compositeDacSanitize(
        static_cast<CompositeDacKind>(savedCfg.compositeDac),
        savedCfg.libConfig.busInterface);
    gDvi720pRate =
        dvi720pRateSanitize(static_cast<Dvi720pRate>(savedCfg.dvi720pRate));
  }

  const lcdtap::pico2::CompositeTiming *cvbsTiming = nullptr;
  if (gOutputIf == OutputInterface::NTSC) {
    cvbsTiming = &lcdtap::pico2::COMPOSITE_TIMING_NTSC_J_240P;
  } else if (gOutputIf == OutputInterface::PAL) {
    cvbsTiming = &lcdtap::pico2::COMPOSITE_TIMING_PAL_B_288P;
  }
  const bool displayLink = (gOutputIf == OutputInterface::DISPLAY_LINK);
  const bool uvc = (gOutputIf == OutputInterface::UVC);

  // DVI-D timing. Holding the RIGHT key at boot selects the alt 720p30 timing
  // (319.2 MHz CVT-RB) for monitors that reject the standard 480 MHz one; it
  // also overrides the 60 Hz setting (the default), which makes it the way
  // back from 60 Hz on a monitor (or a board) that cannot take it. DisplayLink
  // only borrows the DVI-D clock setup and must stay at 312 MHz, so 60 Hz is
  // limited to real DVI-D output.
  const struct dvi_timing *timing = &dvi_timing_640x480p_60hz;
  bool dvi720p60 = false;
  if (dvi720p) {
    if (!gpio_get(PIN_KEY_RIGHT)) {
      timing = &dvi_timing_1280x720p_reduced_30hz_alt;
    } else if (gOutputIf == OutputInterface::DVI_D &&
               gDvi720pRate == Dvi720pRate::HZ_60) {
      timing = &dvi_timing_1280x720p_cea_60hz;
      dvi720p60 = true;
    } else {
      timing = &dvi_timing_1280x720p_reduced_30hz;
    }
  }

  // -------------------------------------------------------------------------
  // 2. Clock init
  //    DVI-D : PLL_USB → clk_sys=312MHz; PLL_SYS → clk_hstx=bit_clk/2
  //    DVI-D 720p60 : PLL_SYS → clk_sys=clk_hstx=372MHz (pixel clock ÷5)
  //    NTSC  : PLL_SYS → clk_sys=315.000MHz (÷22 = 4x fsc, exact)
  //    PAL   : PLL_SYS → clk_sys=301.500MHz (÷17 = 4x fsc, +46 ppm)
  //    Composite ignores PIN_CFG_OUT_RESO_SEL and the RIGHT-key timing
  //    override; those only select between DVI-D modes. DisplayLink reuses the
  //    DVI-D clock setup: the PIO USB host needs clk_sys to be a multiple of 12
  //    MHz and 312 MHz qualifies, clk_usb stays at 48 MHz for the CDC
  //    interface, and the (unused) HSTX clock is harmless. PIN_CFG_OUT_RESO_SEL
  //    selects the adapter mode instead: HIGH = 1280x720, LOW = 1920x1080.
  //    UVC also reuses the DVI-D clock setup for its 312 MHz clk_sys and
  //    48 MHz clk_usb; it ignores PIN_CFG_OUT_RESO_SEL.
  // -------------------------------------------------------------------------
  if (cvbsTiming != nullptr) {
    lcdtap::pico2::compositeOutClockInit(cvbsTiming);
    gVideo = &BACKEND_COMPOSITE;
    gVideoState = &gCvbs;
  } else {
    if (dvi720p60) {
      lcdtap::pico2::hstxOutClockInit372(timing);
    } else {
      lcdtap::pico2::hstxOutClockInit(timing);
    }
    if (displayLink) {
      gVideo = &BACKEND_DISPLAYLINK;
      gVideoState = &gDl;
    } else if (uvc) {
      gVideo = &BACKEND_UVC;
      gVideoState = &gUvc;
    }
  }

  // -------------------------------------------------------------------------
  // 3. LED
  // -------------------------------------------------------------------------
  gpio_init(PIN_LED);
  gpio_set_dir(PIN_LED, GPIO_OUT);
  gpio_put(PIN_LED, 0);

  // -------------------------------------------------------------------------
  // 4. RST input (pull-up; active low from SPI/Parallel master)
  // -------------------------------------------------------------------------
  gpio_init(PIN_RST);
  gpio_set_dir(PIN_RST, GPIO_IN);
  gpio_pull_up(PIN_RST);

  // Output raster size. The saved dviWidth/dviHeight are always overridden
  // below, so this must follow the selected backend or composite would run
  // with DVI geometry. DisplayLink maps the DVI mode pin to the adapter
  // modes (480p slot -> 720p, 720p slot -> 1080p; 1080p needs DL-165/195
  // and falls back to 720p at connect time otherwise).
  uint32_t outW = cvbsTiming ? (uint32_t)cvbsTiming->hActivePixels
                             : (uint32_t)timing->h_active_pixels;
  uint32_t outH = cvbsTiming ? (uint32_t)cvbsTiming->vActiveLines
                             : (uint32_t)timing->v_active_lines;
  if (displayLink) {
    outW = dvi720p ? 1920u : 1280u;
    outH = dvi720p ? 1080u : 720u;
  }

  // -------------------------------------------------------------------------
  // 6. LcdTap init
  // -------------------------------------------------------------------------
  lcdtap::LcdTapConfig cfg;
  lcdtap::getDefaultConfig(lcdtap::ControllerFamily::ST7789, &cfg);
  cfg.buffWidth = lcdW;
  cfg.buffHeight = lcdH;
  cfg.scaleMode = lcdtap::ScaleMode::FIT;
  cfg.dviWidth = static_cast<uint16_t>(outW);
  cfg.dviHeight = static_cast<uint16_t>(outH);

  if (hasSavedCfg) {
    savedCfg.libConfig.dviWidth = cfg.dviWidth;
    savedCfg.libConfig.dviHeight = cfg.dviHeight;
    cfg = savedCfg.libConfig;
    gCurrentIface = cfg.busInterface;
  }

  // UVC: the camera frame follows the LCD framebuffer instead of a fixed
  // video mode, so the "output raster" is derived from the LCD geometry.
  // The size is computed in every mode because the camera interface is
  // always part of the USB descriptors.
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

  // The constructor normalizes the config (e.g. character LCDs derive their
  // buffer size from the text geometry), so settle the camera frame size on
  // the live config. It has to be known before USB starts (step 11).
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
  lcdtap::pico2::drawSplash(gInst->getFramebuf(), cfg.buffWidth, cfg.buffHeight,
                            cfg.outputRotation, lcdtap::pico2::splashImage,
                            lcdtap::pico2::SPLASH_WIDTH,
                            lcdtap::pico2::SPLASH_HEIGHT);
  gInst->setDisplayOn(true);

  // -------------------------------------------------------------------------
  // 6b. OSD init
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
  // 7. RST interrupt
  // -------------------------------------------------------------------------
  gpio_set_irq_enabled_with_callback(PIN_RST,
                                     GPIO_IRQ_EDGE_FALL | GPIO_IRQ_EDGE_RISE,
                                     /*enabled=*/true, &gpioIrqHandler);
  irq_set_priority(IO_IRQ_BANK0, 0x00);

  // -------------------------------------------------------------------------
  // 8. Pre-initialize gSpi common fields so switchInterface can use them for
  //    any SPI variant (4-line, 3-line, parallel) without re-specifying them.
  // -------------------------------------------------------------------------
  gSpi.cfg = {SPI_PIO,      SPI_SM,     PIN_SPI_CS,       PIN_SPI_SCLK,
              PIN_SPI_MOSI, PIN_SPI_DC, SPI_RING_BUF_LOG2};
  gSpi.ringBuf = spiRingBuf;
  gSpi.ringWords = SPI_RING_BUF_WORDS;
  gSpi.inst = &inst;
  gSpi.dmaCh = -1;
  gSpi.pioProgram = nullptr;

  // -------------------------------------------------------------------------
  // 9. Input slave PIO + DMA (after dvi_init so DVI claims its channels first)
  // -------------------------------------------------------------------------
  switchInterface(gCurrentIface);

  // -------------------------------------------------------------------------
  // 10. Launch Core 1 (fillScanline + OSD overlay + video output)
  // -------------------------------------------------------------------------
  if (cvbsTiming != nullptr) {
    // Hardware safety: in PARALLEL mode GPIO3-11 are data/DC lines driven by
    // the external host controller, and both DACs live inside that range
    // (the R-2R ladder on GPIO5-11, the PWM pin on GPIO10 = D[7]), so
    // neither may be enabled there. outputInterfaceSanitize() already covers
    // this; the check stays because the failure mode is an output-vs-output
    // conflict, not a blank screen.
    if (gCurrentIface >= lcdtap::BusType::PARALLEL) {
      panic("composite output is not available on the parallel buses");
    }
    const lcdtap::pico2::CompositeDacProfile *dac =
        (gCvbsDac == CompositeDacKind::R2R)
            ? &lcdtap::pico2::COMPOSITE_DAC_R2R_GPIO5
            : &lcdtap::pico2::COMPOSITE_DAC_PWM_GPIO10;
    lcdtap::pico2::CompositeOutConfig cvbsCfg = {
        PIN_LED, LED_TOGGLE_FRAMES, dac,
        static_cast<lcdtap::pico2::CompositeChromaMode>(CVBS_CHROMA_MODE)};
    if (!lcdtap::pico2::compositeOutInit(&gCvbs, cvbsTiming, &inst,
                                         universalFillScanline, nullptr,
                                         cvbsCfg)) {
      panic("composite output init failed");
    }
    lcdtap::pico2::compositeOutLaunchCore1(&gCvbs);
  } else if (displayLink) {
    // Hardware safety: GPIO10/11 (USB D+/D-) are parallel-bus D[7] and D/C#
    // lines driven by the external host controller.
    // outputInterfaceSanitize() already covers this; the check stays because
    // the failure mode is driving against an external output.
    if (gCurrentIface >= lcdtap::BusType::PARALLEL) {
      panic("DisplayLink output is not available on the parallel buses");
    }
    inst.setDirtyTracking(true);
    DisplaylinkOutConfig dlCfg = {PIN_LED,
                                  LED_TOGGLE_FRAMES,
                                  USB_PIO_INDEX,
                                  PIN_USB_DP,
                                  PIN_USB_DM,
                                  static_cast<uint16_t>(outW),
                                  static_cast<uint16_t>(outH)};
    if (!displaylinkOutInit(&gDl, &inst, universalFillScanline, nullptr,
                            dlCfg)) {
      panic("displaylink output init failed");
    }
    displaylinkOutLaunchCore1(&gDl);
  } else if (uvc) {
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
    if (!uvcOutInit(&gUvc, &inst, universalFillScanline, nullptr, uvcCfg, uvcW,
                    uvcH, ring, ringBytes)) {
      panic("UVC output init failed");
    }
    uvcOutLaunchCore1(&gUvc);
    // From here on poolAlloc() revokes the loan before the framebuffer can
    // grow into it (needs the Core 1 loop running for the park handshake).
    if (ring != nullptr) gPoolLentFrom = MEM_POOL_SIZE - ringBytes;
  } else {
    lcdtap::pico2::HstxOutConfig hstxCfg = {
        PIN_LED, LED_TOGGLE_FRAMES, lcdtap::pico2::HSTX_PICO_SOCK_PINOUT};
    lcdtap::pico2::hstxOutInit(&gHstx, timing, &inst, universalFillScanline,
                               nullptr, hstxCfg);
    lcdtap::pico2::hstxOutLaunchCore1(&gHstx);
  }

  // -------------------------------------------------------------------------
  // 10b. Debug statistics aggregator
  // -------------------------------------------------------------------------
  lcdtap::pico2::StatsSources statsSrc = {&inst, &gCurrentIface,  &gSpi,
                                          &gI2c, statsTxCounters, nullptr};
  lcdtap::pico2::statsInit(statsSrc);

  // -------------------------------------------------------------------------
  // 11. USB CDC serial interface
  // -------------------------------------------------------------------------
  uartIfInit(&inst, &gCurrentIface, &gOutputIf, &gCvbsDac, &gDvi720pRate,
             dvi720p, switchInterface, saveConfigSafe);

  // -------------------------------------------------------------------------
  // 12. Main loop (Core 0)
  //     Core 1 handles fillScanline + video output; Core 0 drains the
  //     SPI/I2C ring buffers continuously without timer preemption.
  //     consumeNewFrame returns true once per frame boundary.
  // -------------------------------------------------------------------------
  while (true) {
    processInputBuf();
    uartIfProcess();

    // DisplayLink update pump: bounded work per iteration so the SPI/I2C
    // ring buffers stay drained. The OSD rectangle is tracked in output
    // coordinates because the overlay never touches the framebuffer.
    if (displayLink) {
      uint16_t screenW, screenH;
      gInst->getOutputScreenSize(&screenW, &screenH);
      const bool osdOpen = gOsd.getState() != lcdtap::OsdState::HIDDEN;
      displaylinkOutSetOsdRect(
          &gDl, osdOpen,
          static_cast<uint16_t>((screenW - lcdtap::OSD_WIDTH) / 2),
          static_cast<uint16_t>((screenH - lcdtap::OSD_HEIGHT) / 2),
          lcdtap::OSD_WIDTH, lcdtap::OSD_HEIGHT);
      displaylinkOutProcess(&gDl);
    }

    // UVC stream supervision: follows the PC opening/closing the camera and
    // hands finished frames to the USB stack.
    if (uvc) uvcOutProcess(&gUvc);

    // A UART client changed the output interface; reboot once the response
    // has been flushed so the host actually sees the acknowledgement.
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
        const lcdtap::OsdMenuItem *ifaceItem = nullptr;
        uint16_t id = lcdtap::OSD_ITEM_ID_SYS_BASE +
                      static_cast<uint16_t>(lcdtap::Configs::BUS_INTERFACE);
        gOsd.getItemById(id, &ifaceItem);
        lcdtap::BusType newIface =
            ifaceItem ? static_cast<lcdtap::BusType>(ifaceItem->config.value)
                      : gCurrentIface;

        const lcdtap::OsdMenuItem *outIfItem = nullptr;
        gOsd.getItemById(OSD_ITEM_ID_OUTPUT_IF, &outIfItem);
        OutputInterface newOutIf =
            outIfItem ? static_cast<OutputInterface>(outIfItem->config.value)
                      : gOutputIf;
        const lcdtap::OsdMenuItem *dacItem = nullptr;
        gOsd.getItemById(OSD_ITEM_ID_CVBS_DAC, &dacItem);
        CompositeDacKind newDac =
            dacItem ? static_cast<CompositeDacKind>(dacItem->config.value)
                    : gCvbsDac;
        const lcdtap::OsdMenuItem *rateItem = nullptr;
        gOsd.getItemById(OSD_ITEM_ID_DVI_720P_RATE, &rateItem);
        const Dvi720pRate newRate =
            rateItem ? dvi720pRateSanitize(
                           static_cast<Dvi720pRate>(rateItem->config.value))
                     : gDvi720pRate;
        // Items retain their value while greyed out, so a switch to a bus
        // that forbids the current selection must not carry it into flash.
        // Order matters: the DAC is clamped against the already-clamped bus.
        newOutIf = outputInterfaceSanitize(newOutIf, newIface);
        newDac = compositeDacSanitize(newDac, newIface);

        const bool busChanged = (newIface != gCurrentIface);
        const bool outIfChanged = (newOutIf != gOutputIf);
        const bool dacChanged = (newDac != gCvbsDac);
        const bool rateChanged = (newRate != gDvi720pRate);

        ConfigFile toSave = {};
        toSave.libConfig = gInst->getConfig();
        toSave.outputInterface = static_cast<uint8_t>(newOutIf);
        toSave.compositeDac = static_cast<uint8_t>(newDac);
        toSave.dvi720pRate = static_cast<uint8_t>(newRate);
        saveConfigSafe(toSave);

        // Reboot when the output interface changes, because clk_sys differs
        // between all three modes. Also reboot when the bus or the DAC
        // changes while composite is running: the DAC is bound to its pins
        // and peripheral at init, and the R-2R ladder covers the I2C pins,
        // so handing GPIO8/9 to the I2C driver while the PIO still drives
        // them would be a pin conflict. A DAC change with DVI-D selected is
        // inert and only needs persisting. A 720p refresh-rate change needs
        // one while 720p DVI-D is running, since 30 Hz and 60 Hz use
        // different clk_sys frequencies. With UVC running, a geometry change
        // that alters the camera frame size needs one too: the size is part
        // of the USB descriptors, which the PC only reads at enumeration.
        if (outIfChanged ||
            (outputInterfaceIsComposite(newOutIf) &&
             (busChanged || dacChanged)) ||
            (newOutIf == OutputInterface::DVI_D && dvi720p && rateChanged) ||
            (newOutIf == OutputInterface::UVC &&
             uvcFrameSizeStale(toSave.libConfig))) {
          watchdog_reboot(0, 0, 50);
          while (true) tight_loop_contents();
        }
        // Re-init unconditionally: even with the bus type unchanged, a
        // controller-family or I2C-address change must reach the slave
        // peripheral (address register, WR# inversion).
        switchInterface(newIface);
        gCvbsDac = newDac;
        gDvi720pRate = newRate;
      }
    }
  }
}
