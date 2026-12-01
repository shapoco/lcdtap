#pragma once

#include "flash_config.hpp"
#include "lcdtap/lcdtap.hpp"
#include "output_interface.hpp"

using SwitchIfaceFn = void (*)(lcdtap::BusType);
using SaveConfigFn = void (*)(const ConfigFile&);

// Initialize the USB CDC interface (calls stdio_init_all(), which starts
// USB, so the UVC frame size must already be set).
void uartIfInit(lcdtap::LcdTap* lcdtap, lcdtap::BusType* currentIface,
                OutputInterface* currentOutIf, SwitchIfaceFn switchIface,
                SaveConfigFn saveConfig);

// Non-blocking poll: receive characters, advance lexer/parser, and flush
// pending response output. Call from the main loop on Core 0.
void uartIfProcess();

// True once a client has changed a setting that only takes effect after a
// reboot: the output interface (each one needs its own clk_sys) or, with UVC
// running, anything that alters the camera frame size.
bool uartIfRebootPending();

// True when no response is queued, i.e. it is safe to reboot without cutting
// off the acknowledgement the client is waiting for.
bool uartIfRespIdle();
