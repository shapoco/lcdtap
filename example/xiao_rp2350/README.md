# LcdTap XIAO RP2350

A compact LcdTap for the [Seeed Studio XIAO RP2350](https://wiki.seeedstudio.com/xiao_rp2350_arduino/).
It is a cut-down sibling of [LcdTap-Pico2 Universal](../pico2_universal/): the
same LCD controllers and OSD menu, with the inputs and outputs that fit on the
XIAO's eleven edge pins.

## Features

- Input interfaces, selectable via OSD: I2C, 4-Line SPI, 3-Line SPI
- Video outputs, selectable via OSD:
    - **USB camera (UVC)** — the default. The XIAO's own USB port shows up on a PC as a webcam carrying the LCD image, alongside the serial port. No extra parts.
    - **Composite video (NTSC/PAL)** — a 1-pin PWM DAC on GPIO7 (one resistor and one capacitor)
- Runtime configuration via OSD menu: interface, controller type, pixel format, LCD size, inversion, R/B swap, rotation, scale mode
- Settings saved to flash on Apply and restored at next boot
- USB CDC serial interface for remote configuration and framebuffer readout from a PC or smartphone (same protocol as the other examples, see [UART_PROTOCOL.md](../pico2_common/UART_PROTOCOL.md))

Not available on this board: the parallel buses (and therefore the KS0108
controller and the parallel variants of the text displays), DVI-D, DisplayLink
and the R-2R composite DAC. Presets that would select a parallel bus fall back
to 4-Line SPI.

## GPIO Assignments

| XIAO pin | GPIO | Direction | Name | Active-low | Internal Pull-up | Description |
|:--:|:--:|:--:|:--|:--:|:--:|:--|
| D6  | 0  | IN  | RST | v | v | LCD hardware reset |
| D7  | 1  | IN  | CS | v | v | LCD chip select (SPI) |
| D8  | 2  | IN  | SCLK / SDA | | (I2C only) | SPI clock / I2C data |
| D10 | 3  | IN  | MOSI / SCL | | (I2C only) | SPI data / I2C clock |
| D9  | 4  | IN  | DC | | | D/C# signal (4-Line SPI only) |
| D3  | 5  | IN  | KEY_RIGHT | v | v | Low=pressed |
| D4  | 6  | IN  | KEY_ENTER | v | v | Low=pressed |
| D5  | 7  | OUT | CVBS_PWM | | | Composite video (NTSC/PAL only) |
| D0  | 26 | IN  | KEY_DOWN | v | v | Low=pressed |
| D1  | 27 | IN  | KEY_LEFT | v | v | Low=pressed |
| D2  | 28 | IN  | KEY_UP | v | v | Low=pressed |

GPIO0–4 carry the same signals as on LcdTap-Pico2 Universal. The I2C bus
shares its pins with the SPI clock and data inputs, so connect only one of the
two buses.

- Keep the input bus as short as possible and ensure all cables are the same length.
- The SPI clock is supported up to 62.5 MHz.

## Video Output

Select the output with the `Output Interface` OSD item (or `outputInterface`
over USB CDC: `0` = UVC, `1` = NTSC, `2` = PAL). **The device resets** when it
changes, because each mode needs a different system clock.

### USB Camera (UVC)

Open the camera named `LcdTap` in any camera application. Two formats are
offered: MJPEG (up to about 30 fps at 320×240) and uncompressed YUY2 (a few fps,
limited by USB Full-Speed).

The frame size follows the LCD geometry (buffer size, `Custom` trim rectangle
and output rotation; at least 320×240 so the OSD fits). It is fixed when the
PC enumerates the device, so the device resets when a setting changes it.

The camera interface is present in every output mode so that the USB identity
never changes, but it only delivers frames while UVC is selected.

### Composite Video (NTSC/PAL)

One GPIO, one resistor, one capacitor. No buffer.

```
GPIO7 (D5) ---- R ---+--- RCA centre
                     |
                     C
                     |
                    GND
```

Start at **R = 150 Ω** and **C = 100–470 pF**; drop R to 120 Ω if a receiver
refuses to lock. The amplitude is about 70% of the standard, the most a single
3.3 V GPIO can deliver. See the
[Pico2 Universal README](../pico2_universal/README.md#composite-video-output-ntscpal)
for the details of this DAC.

The OSD is drawn on the composite picture as well. With no display attached,
USB CDC keeps working, so `setparams` with `"outputInterface": 0` (or holding
the LEFT key at power-on, which boots with default settings) brings UVC back.

## Build

Requires a Raspberry Pi Pico SDK that provides the `seeed_xiao_rp2350` board
(verified with 2.3.1).

```sh
export PICO_SDK_PATH=/path/to/pico-sdk
./build.sh
```

Hold the BOOT button while plugging in the XIAO and copy
`build/lcdtap_xiao_rp2350.uf2` to the `RP2350` drive.

## Notes

- The firmware overclocks the RP2350 (312 MHz for UVC, 315 MHz for NTSC,
  319.2 MHz for PAL) at a core voltage of 1.25 V.
- GPIO0/1 are LCD bus inputs, so the SDK's UART stdio is disabled; use the USB
  serial port.
