// USB descriptors for the examples with UVC output: CDC + picotool reset +
// UVC.
//
// Replaces the pico_stdio_usb default descriptors
// (PICO_STDIO_USB_USE_DEFAULT_DESCRIPTORS=0). The CDC and reset interfaces
// keep exactly the numbers, endpoints, VID/PID and strings of the SDK
// defaults, so the serial port, picotool and the WebSerial client see the
// same device as before; the UVC function is appended behind them.
//
// The composition is the same in every output mode. A PC caches what it
// learned about a VID/PID, so a device that changed its interface set with a
// setting would need a second PID; instead the camera is always present and
// simply refuses to stream unless UVC is the selected output (uvc_out.cpp).
// Only the advertised frame size varies, and that is re-read by the PC on
// every enumeration.

#include <cstring>

#include "device/usbd_pvt.h"
#include "pico/unique_id.h"
#include "pico/usb_reset.h"
#include "pico/usb_reset_tusb.h"
#include "tusb.h"

#include "uvc_out.hpp"

// ---- Identity (SDK defaults; see stdio_usb_descriptors.c) ----
static constexpr uint16_t USB_VID = 0x2E8A;  // Raspberry Pi
static constexpr uint16_t USB_PID = 0x0009;  // Raspberry Pi Pico SDK CDC
static constexpr uint16_t USB_MAX_POWER_MA = 250;

// ---- Interfaces ----
enum : uint8_t {
  ITF_CDC = 0,  // + data interface
  ITF_RPI_RESET = 2,
  ITF_VIDEO_CONTROL = 3,
  ITF_VIDEO_STREAMING = 4,
  ITF_COUNT = 5,
};
static_assert(ITF_RPI_RESET == PICO_USB_RESET_MS_OS_20_DESCRIPTOR_ITF,
              "the MS OS 2.0 descriptor refers to the reset interface number");

// ---- Endpoints ----
static constexpr uint8_t EP_CDC_CMD = 0x81;
static constexpr uint8_t EP_CDC_OUT = 0x02;
static constexpr uint8_t EP_CDC_IN = 0x82;
static constexpr uint8_t EP_VIDEO_IN = 0x83;
static constexpr uint16_t CDC_CMD_MAX_SIZE = 8;
static constexpr uint16_t CDC_IN_OUT_MAX_SIZE = 64;

// ---- Strings ----
enum : uint8_t {
  STR_LANG = 0,
  STR_MANUF,
  STR_PRODUCT,
  STR_SERIAL,
  STR_CDC,
  STR_RPI_RESET,
  STR_UVC,
  STR_COUNT,
};

static char sSerialStr[PICO_UNIQUE_BOARD_ID_SIZE_BYTES * 2 + 1];

static const char* const STRINGS[STR_COUNT] = {
    nullptr,         // STR_LANG
    "Raspberry Pi",  // STR_MANUF
    "Pico",          // STR_PRODUCT
    sSerialStr,      // STR_SERIAL
    "Board CDC",     // STR_CDC
    "Reset",         // STR_RPI_RESET
    "LcdTap",        // STR_UVC (shown as the camera name)
};

// ---- UVC topology ----
static constexpr uint8_t UVC_ENTITY_INPUT_TERMINAL = 1;
static constexpr uint8_t UVC_ENTITY_OUTPUT_TERMINAL = 2;
// Time stamp clock; a deprecated but mandatory field.
static constexpr uint32_t UVC_CLOCK_FREQUENCY = 27000000;

// Frame intervals in 100 ns units. The advertised top rate is deliberately
// generous: TinyUSB sizes the isochronous payload from the negotiated
// rate x frame size, so a low figure would throttle the stream below what
// the bus can carry. The real rate is whatever the link and encoder manage.
// The range must be a whole number of steps (step = shortest interval), or
// the Windows UVC driver rejects the descriptor and the camera fails to
// start (Code 10).
static constexpr uint32_t FRAME_INTERVAL_MIN = 10000000u / 30u;
static constexpr uint32_t FRAME_INTERVAL_MAX = FRAME_INTERVAL_MIN * 30u;

// VS input header for two formats with one bmaControls byte each. Written
// out by hand: TUD_VIDEO_DESC_CS_VS_INPUT only emits the control bytes of a
// single format.
static constexpr uint8_t VS_INPUT_HEADER_LEN = TUD_VIDEO_DESC_CS_VS_IN_LEN + 2;

static constexpr uint16_t VS_FORMATS_LEN =
    TUD_VIDEO_DESC_CS_VS_FMT_UNCOMPR_LEN +
    TUD_VIDEO_DESC_CS_VS_FRM_UNCOMPR_CONT_LEN +
    TUD_VIDEO_DESC_CS_VS_COLOR_MATCHING_LEN +
    TUD_VIDEO_DESC_CS_VS_FMT_MJPEG_LEN +
    TUD_VIDEO_DESC_CS_VS_FRM_MJPEG_CONT_LEN +
    TUD_VIDEO_DESC_CS_VS_COLOR_MATCHING_LEN;

static constexpr uint16_t VIDEO_DESC_LEN =
    TUD_VIDEO_DESC_IAD_LEN + TUD_VIDEO_DESC_STD_VC_LEN +
    (TUD_VIDEO_DESC_CS_VC_LEN + 1) + TUD_VIDEO_DESC_CAMERA_TERM_LEN +
    TUD_VIDEO_DESC_OUTPUT_TERM_LEN + TUD_VIDEO_DESC_STD_VS_LEN +
    VS_INPUT_HEADER_LEN + VS_FORMATS_LEN + TUD_VIDEO_DESC_STD_VS_LEN +
    7 /* endpoint */;

static constexpr uint16_t CONFIG_DESC_LEN =
    TUD_CONFIG_DESC_LEN + TUD_CDC_DESC_LEN + TUD_RPI_RESET_DESC_LEN +
    VIDEO_DESC_LEN;

static uint16_t sFrameWidth = UVC_MIN_WIDTH;
static uint16_t sFrameHeight = UVC_MIN_HEIGHT;

// Built on first request; must outlive the control transfer.
static uint8_t sConfigDesc[CONFIG_DESC_LEN];
static bool sConfigDescBuilt = false;

void uvcUsbSetFrameSize(uint16_t width, uint16_t height) {
  sFrameWidth = width;
  sFrameHeight = height;
  sConfigDescBuilt = false;
}

void uvcUsbGetFrameSize(uint16_t* width, uint16_t* height) {
  *width = sFrameWidth;
  *height = sFrameHeight;
}

static void buildConfigDesc() {
  const uint32_t w = sFrameWidth;
  const uint32_t h = sFrameHeight;
  // YUY2 frame size; also used as the (generous) MJPEG frame size bound.
  const uint32_t frameBytes = w * h * 2u;
  const uint32_t minBitRate = frameBytes * 8u;
  const uint32_t maxBitRate = frameBytes * 8u * 30u;

  const uint8_t desc[] = {
      TUD_CONFIG_DESCRIPTOR(1, ITF_COUNT, STR_LANG, CONFIG_DESC_LEN, 0,
                            USB_MAX_POWER_MA),

      TUD_CDC_DESCRIPTOR(ITF_CDC, STR_CDC, EP_CDC_CMD, CDC_CMD_MAX_SIZE,
                         EP_CDC_OUT, EP_CDC_IN, CDC_IN_OUT_MAX_SIZE),

      TUD_RPI_RESET_DESCRIPTOR(ITF_RPI_RESET, STR_RPI_RESET),

      // ---- Video function ----
      TUD_VIDEO_DESC_IAD(ITF_VIDEO_CONTROL, 2, STR_UVC),

      // Video control interface
      TUD_VIDEO_DESC_STD_VC(ITF_VIDEO_CONTROL, 0, STR_UVC),
      TUD_VIDEO_DESC_CS_VC(
          0x0150,
          TUD_VIDEO_DESC_CAMERA_TERM_LEN + TUD_VIDEO_DESC_OUTPUT_TERM_LEN,
          UVC_CLOCK_FREQUENCY, ITF_VIDEO_STREAMING),
      TUD_VIDEO_DESC_CAMERA_TERM(UVC_ENTITY_INPUT_TERMINAL, 0, 0, 0, 0, 0, 0),
      TUD_VIDEO_DESC_OUTPUT_TERM(UVC_ENTITY_OUTPUT_TERMINAL, VIDEO_TT_STREAMING,
                                 0, UVC_ENTITY_INPUT_TERMINAL, 0),

      // Video streaming interface, alternate 0 (no endpoint, idle)
      TUD_VIDEO_DESC_STD_VS(ITF_VIDEO_STREAMING, 0, 0, STR_UVC),
      VS_INPUT_HEADER_LEN,
      TUSB_DESC_CS_INTERFACE,
      VIDEO_CS_ITF_VS_INPUT_HEADER,
      2,  // bNumFormats
      U16_TO_U8S_LE(VS_INPUT_HEADER_LEN + VS_FORMATS_LEN),
      EP_VIDEO_IN,
      0,  // bmInfo
      UVC_ENTITY_OUTPUT_TERMINAL,
      0,  // bStillCaptureMethod
      0,  // bTriggerSupport
      0,  // bTriggerUsage
      1,  // bControlSize
      0,  // bmaControls(1)
      0,  // bmaControls(2)

      // Format 1: uncompressed YUY2
      TUD_VIDEO_DESC_CS_VS_FMT_UNCOMPR(UVC_FORMAT_YUY2, 1, TUD_VIDEO_GUID_YUY2,
                                       16, 1, 0, 0, 0, 0),
      TUD_VIDEO_DESC_CS_VS_FRM_UNCOMPR_CONT(
          1, 0, w, h, minBitRate, maxBitRate, frameBytes, FRAME_INTERVAL_MIN,
          FRAME_INTERVAL_MIN, FRAME_INTERVAL_MAX, FRAME_INTERVAL_MIN),
      TUD_VIDEO_DESC_CS_VS_COLOR_MATCHING(VIDEO_COLOR_PRIMARIES_BT709,
                                          VIDEO_COLOR_XFER_CH_BT709,
                                          VIDEO_COLOR_COEF_SMPTE170M),

      // Format 2: MJPEG
      TUD_VIDEO_DESC_CS_VS_FMT_MJPEG(UVC_FORMAT_MJPEG, 1, 0, 1, 0, 0, 0, 0),
      TUD_VIDEO_DESC_CS_VS_FRM_MJPEG_CONT(
          1, 0, w, h, minBitRate, maxBitRate, frameBytes, FRAME_INTERVAL_MIN,
          FRAME_INTERVAL_MIN, FRAME_INTERVAL_MAX, FRAME_INTERVAL_MIN),
      TUD_VIDEO_DESC_CS_VS_COLOR_MATCHING(VIDEO_COLOR_PRIMARIES_BT709,
                                          VIDEO_COLOR_XFER_CH_BT709,
                                          VIDEO_COLOR_COEF_SMPTE170M),

      // Video streaming interface, alternate 1 (isochronous IN)
      TUD_VIDEO_DESC_STD_VS(ITF_VIDEO_STREAMING, 1, 1, STR_UVC),
      TUD_VIDEO_DESC_EP_ISO(EP_VIDEO_IN, CFG_TUD_VIDEO_STREAMING_EP_BUFSIZE, 1),
  };
  static_assert(sizeof(desc) == CONFIG_DESC_LEN,
                "configuration descriptor length mismatch");
  memcpy(sConfigDesc, desc, sizeof(desc));
  sConfigDescBuilt = true;
}

// ---- Device descriptor ----
// bcdUSB 2.10 makes Windows ask for the BOS / MS OS 2.0 descriptor that the
// SDK's reset driver provides (driverless WinUSB for picotool).
static const tusb_desc_device_t DEVICE_DESC = {
    sizeof(tusb_desc_device_t),  // bLength
    TUSB_DESC_DEVICE,            // bDescriptorType
    0x0210,                      // bcdUSB
    TUSB_CLASS_MISC,             // bDeviceClass (IAD)
    MISC_SUBCLASS_COMMON,        // bDeviceSubClass
    MISC_PROTOCOL_IAD,           // bDeviceProtocol
    CFG_TUD_ENDPOINT0_SIZE,      // bMaxPacketSize0
    USB_VID,                     // idVendor
    USB_PID,                     // idProduct
    0x0100,                      // bcdDevice
    STR_MANUF,                   // iManufacturer
    STR_PRODUCT,                 // iProduct
    STR_SERIAL,                  // iSerialNumber
    1,                           // bNumConfigurations
};

extern "C" {

const uint8_t* tud_descriptor_device_cb(void) {
  return reinterpret_cast<const uint8_t*>(&DEVICE_DESC);
}

const uint8_t* tud_descriptor_configuration_cb(uint8_t /*index*/) {
  if (!sConfigDescBuilt) buildConfigDesc();
  return sConfigDesc;
}

const uint16_t* tud_descriptor_string_cb(uint8_t index, uint16_t /*langid*/) {
  static constexpr int MAX_CHARS = 31;
  static uint16_t sDescStr[1 + MAX_CHARS];

  if (!sSerialStr[0]) {
    pico_get_unique_board_id_string(sSerialStr, sizeof(sSerialStr));
  }

  int len;
  if (index == STR_LANG) {
    sDescStr[1] = 0x0409;  // English (US)
    len = 1;
  } else {
    if (index >= STR_COUNT) return nullptr;
    const char* str = STRINGS[index];
    for (len = 0; len < MAX_CHARS && str[len]; ++len) {
      sDescStr[1 + len] = static_cast<uint8_t>(str[len]);
    }
  }
  // First byte is the length (including the header), second the type.
  sDescStr[0] = static_cast<uint16_t>((TUSB_DESC_STRING << 8) | (2 * len + 2));
  return sDescStr;
}

// ---------------------------------------------------------------------------
// Class drivers
// ---------------------------------------------------------------------------
// The SDK normally registers its picotool reset driver through
// usbd_app_driver_get_cb(); that default is switched off
// (PICO_USB_RESET_INCLUDE_DEFAULT_APP_DRIVER_CB=0) so a guard in front of
// TinyUSB's video class driver can be registered alongside it. Application
// drivers are asked before the built-in ones, so the guard claims the video
// interfaces and forwards everything to the built-in driver's functions.
//
// It filters two kinds of request:
//
// 1. Probe/commit requests while the streaming interface is on alternate 1.
//    TinyUSB 0.19 handles those by parsing the format descriptors starting
//    from the *current* alternate setting, which is only correct for
//    alternate 0; on alternate 1 it walks off the end of the configuration
//    descriptor and never returns, hanging the USB task (and with it Core 0,
//    since stdio_usb runs it from an IRQ). A second application trying to
//    open the camera while it is streaming is enough to trigger that. Even
//    when it returns, any probe request resets the driver's stream state and
//    kills the running stream. Stalling them is harmless: negotiation is
//    only legal on alternate 0.
//
// 2. The stream commit while UVC is not the selected output interface, so
//    the PC gets an immediate error rather than an open camera that never
//    delivers a frame.

static uint8_t sStreamingAlt = 0;

static void uvcGuardInit(void) {}

static bool uvcGuardDeinit(void) { return true; }

static void uvcGuardReset(uint8_t /*rhport*/) { sStreamingAlt = 0; }

static uint16_t uvcGuardOpen(uint8_t rhport, tusb_desc_interface_t const* itf,
                             uint16_t maxLen) {
  return videod_open(rhport, itf, maxLen);
}

static bool uvcGuardControlXferCb(uint8_t rhport, uint8_t stage,
                                  tusb_control_request_t const* request) {
  if (stage == CONTROL_STAGE_SETUP &&
      request->bmRequestType_bit.recipient == TUSB_REQ_RCPT_INTERFACE &&
      TU_U16_LOW(request->wIndex) == ITF_VIDEO_STREAMING) {
    if (request->bmRequestType_bit.type == TUSB_REQ_TYPE_STANDARD) {
      if (request->bRequest == TUSB_REQ_SET_INTERFACE) {
        sStreamingAlt = static_cast<uint8_t>(request->wValue);
      }
    } else if (request->bmRequestType_bit.type == TUSB_REQ_TYPE_CLASS) {
      const uint8_t selector = TU_U16_HIGH(request->wValue);
      const bool negotiation =
          (selector == VIDEO_VS_CTL_PROBE || selector == VIDEO_VS_CTL_COMMIT);
      if (negotiation && sStreamingAlt != 0) return false;
      if (selector == VIDEO_VS_CTL_COMMIT &&
          request->bRequest == VIDEO_REQUEST_SET_CUR && !uvcOutIsEnabled()) {
        return false;
      }
    }
  }
  return videod_control_xfer_cb(rhport, stage, request);
}

static bool uvcGuardXferCb(uint8_t rhport, uint8_t epAddr, xfer_result_t result,
                           uint32_t xferredBytes) {
  return videod_xfer_cb(rhport, epAddr, result, xferredBytes);
}

static const usbd_class_driver_t APP_DRIVERS[] = {
    usb_reset_interface_driver,
    {
        "UVC-GUARD",            // name
        uvcGuardInit,           // init
        uvcGuardDeinit,         // deinit
        uvcGuardReset,          // reset
        uvcGuardOpen,           // open
        uvcGuardControlXferCb,  // control_xfer_cb
        uvcGuardXferCb,         // xfer_cb
        nullptr,                // xfer_isr
        nullptr,                // sof
    },
};

usbd_class_driver_t const* usbd_app_driver_get_cb(uint8_t* driverCount) {
  *driverCount = sizeof(APP_DRIVERS) / sizeof(APP_DRIVERS[0]);
  return APP_DRIVERS;
}

}  // extern "C"
