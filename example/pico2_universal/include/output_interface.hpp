#pragma once

// Host-side video output selection.
//
// This is deliberately *not* a lcdtap::Configs: the LcdTap library has no
// concept of how the host gets pixels onto a screen, and adding one would
// mean modifying lib/. The value lives in ConfigFile and is surfaced through
// an OSD custom item and a dedicated UART parameter.

#include <cstdint>

#include "lcdtap/lcdtap.hpp"

enum class OutputInterface : uint8_t {
  DVI_D = 0,
  NTSC = 1,
  PAL = 2,
  DISPLAY_LINK = 3,
  UVC = 4,  // USB Video Class camera on the native USB port
};

static constexpr uint8_t OUTPUT_INTERFACE_COUNT = 5u;

// Number of host-side settings that sit alongside the library's Configs
// list: outputInterface, compositeDac and dvi720pRate.
static constexpr int NUM_HOST_PARAMS = 3;

// Both the OSD menu (onOsdMenuOpen in main.cpp) and the UART parameter list
// (buildParamChunk in uart_intf.cpp) place the host-side settings immediately
// before this library setting, so the two orders stay in step. Change it here
// and both follow.
static constexpr lcdtap::Configs HOST_PARAM_ANCHOR =
    lcdtap::Configs::OUTPUT_ROT;

// Static storage duration is required: ConfigEntry::options holds this
// pointer and formatConfigValue() dereferences it on every OSD render.
static const char *OUTPUT_INTERFACE_NAMES[] = {"DVI-D", "NTSC", "PAL",
                                               "DisplayLink", "UVC"};

inline bool outputInterfaceIsComposite(OutputInterface v) {
  return v == OutputInterface::NTSC || v == OutputInterface::PAL;
}

// Composite and DisplayLink conflict with the parallel buses (PARALLEL and
// PARALLEL_2CS): composite output drives GPIO5-11, which in these modes are
// data and D/C# (D/I) lines driven by the external host controller, and the
// DisplayLink USB host owns GPIO10/11 (= D[7] and D/C#). Selecting them
// there would be an output-vs-output conflict, so it is forbidden rather
// than merely unsupported. DVI-D and UVC use no input-bus GPIOs and are
// legal everywhere. Note that the OSD and UART clients grey the whole
// setting out on the parallel buses (one enable key per item), so UVC has
// to be selected before switching to a parallel bus; it then stays.
inline bool outputInterfaceAllowed(OutputInterface v, lcdtap::BusType bus) {
  if (v == OutputInterface::DVI_D || v == OutputInterface::UVC) return true;
  return bus < lcdtap::BusType::PARALLEL;
}

// Clamp a value that may have come from flash, a UART client, or an OSD item
// that was greyed out while its stale value was still selected.
inline OutputInterface outputInterfaceSanitize(OutputInterface v,
                                               lcdtap::BusType bus) {
  if (static_cast<uint8_t>(v) >= OUTPUT_INTERFACE_COUNT) {
    return OutputInterface::DVI_D;
  }
  return outputInterfaceAllowed(v, bus) ? v : OutputInterface::DVI_D;
}
