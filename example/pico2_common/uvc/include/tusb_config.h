#pragma once

// TinyUSB configuration for the examples with UVC output (pico2_uvc).
//
// This header shadows the one shipped with pico_stdio_usb (the pico2_uvc
// include directory is searched before the SDK's system include paths), so
// it has to repeat what that header provides and then adds the UVC class.
// stdio_usb keeps owning TinyUSB init and the background tud_task(); only the
// descriptors are replaced (PICO_STDIO_USB_USE_DEFAULT_DESCRIPTORS=0, see
// usb_descriptors.cpp).

#include "pico/stdio_usb.h"

#define CFG_TUSB_RHPORT0_MODE (OPT_MODE_DEVICE)

// ---- CDC (same sizes as the pico_stdio_usb defaults at Full-Speed) ----
#define CFG_TUD_CDC (1)
#define CFG_TUD_CDC_RX_BUFSIZE (64)
#define CFG_TUD_CDC_TX_BUFSIZE (64)
#define CFG_TUD_CDC_EP_BUFSIZE (64)

// The picotool reset interface is vendor-specific but uses the SDK's own
// driver, not the TinyUSB vendor class.
#define CFG_TUD_VENDOR (0)

// ---- UVC (one control + one streaming interface, isochronous IN) ----
#define CFG_TUD_VIDEO (1)
#define CFG_TUD_VIDEO_STREAMING (1)
#define CFG_TUD_VIDEO_STREAMING_BULK (0)
// One Full-Speed isochronous packet per frame (payload header included).
#define CFG_TUD_VIDEO_STREAMING_EP_BUFSIZE (1023)
