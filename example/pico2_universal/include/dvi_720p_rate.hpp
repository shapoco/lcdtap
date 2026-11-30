#pragma once

// Refresh rate of the 1280x720 DVI-D mode.
//
// Host-side setting like OutputInterface: it lives in ConfigFile and is
// surfaced through an OSD custom item and a UART parameter. It only takes
// effect when DVI-D is the output interface and the resolution pin selects
// 720p; it is stored regardless so it applies the next time that is the case.

#include <cstdint>

enum class Dvi720pRate : uint8_t {
  // CEA-861 timing at clk_sys = clk_hstx = 372 MHz. The default, and
  // deliberately 0: the flash byte was a zero-filled reserved field before
  // this setting existed, so configs saved by older builds pick it up too.
  HZ_60 = 0,
  // Non-standard reduced timing at clk_sys = 312 MHz.
  HZ_30 = 1,
};

static constexpr uint8_t DVI_720P_RATE_COUNT = 2u;

// Static storage duration is required: ConfigEntry::options holds this
// pointer and formatConfigValue() dereferences it on every OSD render.
static const char *DVI_720P_RATE_NAMES[] = {"60Hz", "30Hz"};

// Clamp a value that may have come from flash or a UART client.
inline Dvi720pRate dvi720pRateSanitize(Dvi720pRate v) {
  return static_cast<uint8_t>(v) < DVI_720P_RATE_COUNT ? v : Dvi720pRate::HZ_60;
}
