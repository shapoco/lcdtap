#pragma once

// Host-side video output selection.
//
// This is deliberately *not* a lcdtap::Configs: the LcdTap library has no
// concept of how the host gets pixels onto a screen. The value lives in
// ConfigFile and is surfaced through an OSD custom item and a dedicated UART
// parameter.
//
// The numbering is specific to this example (it differs from LcdTap-Pico2
// Universal's): UVC is the default and therefore 0, which is also what an
// erased or zero-filled config field reads as.

#include <cstdint>

#include "lcdtap/lcdtap.hpp"

enum class OutputInterface : uint8_t {
  UVC = 0,  // USB Video Class camera on the native USB port (default)
  NTSC = 1,
  PAL = 2,
};

static constexpr uint8_t OUTPUT_INTERFACE_COUNT = 3u;

// Number of host-side settings that sit alongside the library's Configs
// list: outputInterface.
static constexpr int NUM_HOST_PARAMS = 1;

// Both the OSD menu (onOsdMenuOpen in main.cpp) and the UART parameter list
// (uart_intf.cpp) place the host-side setting immediately before this
// library setting, so the two orders stay in step.
static constexpr lcdtap::Configs HOST_PARAM_ANCHOR =
    lcdtap::Configs::OUTPUT_ROT;

// Static storage duration is required: ConfigEntry::options holds this
// pointer and formatConfigValue() dereferences it on every OSD render.
static const char *OUTPUT_INTERFACE_NAMES[] = {"UVC", "NTSC", "PAL"};

inline bool outputInterfaceIsComposite(OutputInterface v) {
  return v == OutputInterface::NTSC || v == OutputInterface::PAL;
}

// Clamp a value that may have come from flash or a UART client. Every output
// is legal on every input bus here: neither the PWM pin nor the USB port
// shares a GPIO with the LCD bus.
inline OutputInterface outputInterfaceSanitize(OutputInterface v) {
  return static_cast<uint8_t>(v) < OUTPUT_INTERFACE_COUNT
             ? v
             : OutputInterface::UVC;
}
