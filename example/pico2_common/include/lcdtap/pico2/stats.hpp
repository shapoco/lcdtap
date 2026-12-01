#pragma once

// Debug statistics aggregator shared by the pico2 examples.
//
// Collects counters from the LcdTap library, the input drivers (SPI/I2C) and
// the active video backend into a StatEntry array shared by the OSD
// statistics view and the UART "getstats" command. Manual reset is
// implemented by baseline subtraction so no IRQ- or Core-1-owned counter is
// ever written from here (see statsReset()).

#include <cstdint>

#include "lcdtap/lcdtap.hpp"
#include "lcdtap/pico2/i2c_slave.hpp"
#include "lcdtap/pico2/spi_slave.hpp"

namespace lcdtap::pico2 {

// Reads the free-running counters of the active video backend: line/payload
// underruns and frames put out. Which backends exist differs per example, so
// the example supplies this.
using StatsTxCountersFn = void (*)(uint32_t* underruns, uint32_t* frames,
                                   void* ctx);

struct StatsSources {
  lcdtap::LcdTap* lcdtap;
  const lcdtap::BusType* currentIface;  // live; changes on interface switch
  SpiSlaveState* spi;                   // also names the input PIO/SM
  I2cSlaveState* i2c;
  StatsTxCountersFn txCounters;
  void* txCtx;
};

void statsInit(const StatsSources& src);

// Call from the Core 0 main loop on the per-frame tick. Updates the RX rate
// once per second and polls the PIO RXSTALL sticky flag.
void statsTick(uint64_t nowMs);

// Fill out[] with up to maxCount entries; returns the number written.
int statsCollect(lcdtap::StatEntry* out, int maxCount);

// Snapshot all counters as the new baseline ("reset" as seen by displays).
void statsReset();

}  // namespace lcdtap::pico2
