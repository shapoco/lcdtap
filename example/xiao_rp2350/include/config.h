#pragma once

#include <cstddef>
#include <cstdint>

#include "pico/types.h"

// =============================================================================
// Seeed Studio XIAO RP2350 pin assignment
//
//   XIAO pin  GPIO  Function
//   D0        26    KEY_DOWN
//   D1        27    KEY_LEFT
//   D2        28    KEY_UP
//   D3         5    KEY_RIGHT
//   D4         6    KEY_ENTER
//   D5         7    Composite video out (PWM)
//   D6         0    RST
//   D7         1    SPI CS
//   D8         2    SPI SCLK / I2C SDA
//   D9         4    SPI DC
//   D10        3    SPI MOSI / I2C SCL
// =============================================================================

// Hardware reset, active low (input, pull-up)
static constexpr uint PIN_RST = 0u;

// =============================================================================
// SPI slave pins (spi_4line_mode0.pio / spi_3line_mode0.pio, PIO1 SM0)
//
// Same GPIO numbers as LcdTap-Pico2 Universal: the PIO programs reference CS
// and SCLK by absolute GPIO number, and DC must sit right above MOSI.
// =============================================================================

// Chip select, active low (must equal SPI_CS_PIN in spi_4line_mode0.pio = 1)
static constexpr uint PIN_SPI_CS = 1u;

// SPI clock (must equal SPI_SCLK_PIN in spi_4line_mode0.pio = 2)
static constexpr uint PIN_SPI_SCLK = 2u;

// SPI data (PIO IN_BASE)
static constexpr uint PIN_SPI_MOSI = 3u;

// D/C# signal (PIO IN_BASE+1; 4-line SPI only)
static constexpr uint PIN_SPI_DC = 4u;

// =============================================================================
// I2C slave pins (I2C1). Shared with the SPI clock and data inputs; only one
// of the two buses is active at a time.
// =============================================================================
#define I2C_INST i2c1
static constexpr uint PIN_I2C_SDA = 2u;
static constexpr uint PIN_I2C_SCL = 3u;
static constexpr uint I2C_SLAVE_ADDR = 0x3Cu;

// =============================================================================
// Key inputs (active-low, internal pull-up)
// =============================================================================
static constexpr uint PIN_KEY_RIGHT = 5u;
static constexpr uint PIN_KEY_ENTER = 6u;
static constexpr uint PIN_KEY_DOWN = 26u;
static constexpr uint PIN_KEY_LEFT = 27u;
static constexpr uint PIN_KEY_UP = 28u;

// =============================================================================
// Composite video output (PWM slice 3 channel B, through an RC filter).
// The pin itself is named by COMPOSITE_DAC_PWM_GPIO7 in pico2_common.
// =============================================================================
static constexpr uint PIN_CVBS_PWM = 7u;

// =============================================================================
// Onboard user LED
// =============================================================================
static constexpr uint PIN_LED = 25u;

// =============================================================================
// PIO / DMA resource assignment
// =============================================================================
#define SPI_PIO pio1
static constexpr uint SPI_SM = 0u;

// =============================================================================
// SPI ring buffer
// Must be a power-of-two number of bytes and aligned to its own size.
// Each element is one uint32_t word: bit[8]=DC, bits[7:0]=data byte.
//
// 8192 words is the largest ring the DMA can wrap by itself (CTRL.RING_SIZE
// is a 4-bit field). It is what bounds how long Core 0 may be held up, e.g.
// by the USB IRQ while a UVC stream runs: one lap takes about 1.0 ms at the
// maximum SPI rate (62.5 MHz = 7.8 MB/s).
// =============================================================================
static constexpr uint32_t SPI_RING_BUF_LOG2 = 15u;
static_assert(SPI_RING_BUF_LOG2 <= 15u,
              "DMA CTRL.RING_SIZE cannot wrap more than 32 KiB");
static constexpr uint32_t SPI_RING_BUF_BYTES = 1u << SPI_RING_BUF_LOG2;
static constexpr uint32_t SPI_RING_BUF_WORDS =
    SPI_RING_BUF_BYTES / sizeof(uint32_t);

// =============================================================================
// I2C ring buffer
// Filled by IRQ handler; drained by main loop.
// Same word format: bit[8]=DC, bits[7:0]=data byte.
// =============================================================================
static constexpr uint32_t I2C_RING_BUF_WORDS = 256u;  // 1 KB

// =============================================================================
// LED blink interval (output frames)
// =============================================================================
static constexpr uint32_t LED_TOGGLE_FRAMES = 30u;

// =============================================================================
// Memory pool for the LcdTap framebuffer (sole user of the pool).
// Sized to fit the largest practical framebuffer: 320x480 RGB565 = 307 200 B.
// =============================================================================
static constexpr size_t MEM_POOL_SIZE = 310u * 1024u;

// =============================================================================
// Framebuffer size defaults (overridable via cmake -DLCDTAP_LCD_SIZE_W= etc.)
// Adjustable at runtime via the OSD menu.
// =============================================================================
#ifndef LCDTAP_LCD_SIZE_W
#define LCDTAP_LCD_SIZE_W 240
#endif
#ifndef LCDTAP_LCD_SIZE_H
#define LCDTAP_LCD_SIZE_H 320
#endif

// =============================================================================
// Composite output: chroma conversion path
//   0 = RGB332 LUT
//   1 = per-pixel YUV, naive reference (divisions; too slow for real time)
//   2 = per-pixel YUV, optimized Q16 (full RGB565 resolution; the default)
// PAL cannot meet the Core 1 slot deadline in mode 2 on the PWM DAC, so the
// driver forces PAL to LUT regardless of this setting (see
// compositeOutInit()). Override via cmake: -DCVBS_CHROMA_MODE=0.
// =============================================================================
#ifndef CVBS_CHROMA_MODE
#define CVBS_CHROMA_MODE 2
#endif

// =============================================================================
// UVC output
// =============================================================================
// MJPEG quality (1..100). Higher keeps text and pixel art sharper but makes
// frames larger and slower to encode; it is lowered automatically when a
// frame does not fit the stream ring. Override via cmake:
// -DUVC_JPEG_QUALITY=75.
#ifndef UVC_JPEG_QUALITY
#define UVC_JPEG_QUALITY 85
#endif

// Upper bound for the stream ring borrowed from the unused tail of the
// framebuffer pool (power of two).
static constexpr uint32_t UVC_LENT_RING_MAX_BYTES = 128u * 1024u;
