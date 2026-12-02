#pragma once

// 312 MHz system clock setup shared by the pico2 examples.
//
// clk_sys is sourced from PLL_USB (VCO 1248 MHz -> 624 MHz -> /2), leaving
// PLL_SYS entirely free for a video clock (HSTX bit clock) or unused:
//   clk_sys = 312 MHz   clk_peri = 156 MHz
//   clk_usb =  48 MHz   clk_adc  =  48 MHz
// Also raises the core voltage to 1.25 V and re-tightens the QMI flash
// timing for the higher clock.

#include <cstdint>

namespace lcdtap::pico2 {

// QMI M0_TIMING value for the overclocked system clocks (312..372 MHz):
// CLKDIV=3, RXDELAY=2, plus the chip-select fields the boot ROM itself
// programs (COOLDOWN=1, PAGEBREAK=2, MIN_DESELECT=7). MIN_DESELECT must not be
// dropped: with it at 0 the flash on the Seeed XIAO RP2350 misreads as soon
// as clk_sys is raised (the chip select is released for too short a time
// between commands), while the Pico 2's flash happens to tolerate it.
static constexpr uint32_t SYS_CLOCK_QMI_TIMING = 0x60007203u;

void sysClockInit312();

// 372 MHz variant for 1280x720p@60Hz DVI (pixel clock = clk_sys / 5).
// clk_sys comes from PLL_SYS here (VCO 1488 MHz / 4), so PLL_SYS is *not*
// free: the HSTX clock has to be taken from the same 372 MHz output.
// clk_peri / clk_usb / clk_adc are the same as in the 312 MHz setup. Raises
// the core voltage to 1.30 V. The QMI divisor of 3 still applies
// (372 / 3 = 124 MHz), so sysClockSetQmiTiming() serves both setups.
static constexpr unsigned SYS_CLOCK_372_HZ = 372000000u;
void sysClockInit372();

// Restore the QMI flash timing for 312 / 372 MHz operation. Must be called
// after anything that resets the QMI divisor (e.g. flash_exit_xip via
// flash_range_erase/program). SRAM-resident; must not access flash while the
// slow/default timing question is unsettled, so callers run it from SRAM.
void sysClockSetQmiTiming();

}  // namespace lcdtap::pico2
