# LcdTap-Pico2 Universal

A universal LCD-to-DVI converter example for Raspberry Pi Pico 2. With an OSD (On-Screen Display) menu for runtime configuration.

## Features

- Supports four input interfaces selectable via OSD: I2C, 4-Line SPI, 3-Line SPI, 8-bit Parallel
- Runtime configuration via OSD menu: interface, controller type, pixel format, LCD size, inversion, R/B swap, rotation, scale mode
- Settings (including selected interface) saved to flash on Apply and restored at next boot
- DVI output: 640×480@60Hz or 1280×720 selectable via GPIO21 at boot; the 720p refresh rate (60Hz by default, or 30Hz) is set by the `720p Refresh Rate` OSD item. 60Hz overclocks the RP2350 to 372 MHz at 1.30 V; if the picture is lost, hold the RIGHT key at boot to force 30Hz
- Composite video output (NTSC/PAL) on otherwise-unused GPIOs, selectable from the OSD: a 1-pin PWM DAC or a 7-bit R-2R ladder
- DisplayLink output: drives a USB graphics adapter (DisplayLink DL-1x0/1x5) at 1280×720 or 1920×1080@60Hz via a PIO USB Full-Speed host on GPIO10/11 (best-effort update rate)
- USB camera output (UVC): the Pico's own USB port shows up on a PC as a webcam carrying the LCD image, alongside the serial port
- USB CDC serial interface for remote configuration and framebuffer readout from a PC or smartphone

> [!WARNING]
> Parallel Mode has not been tested yet. Please let me know if it works!

## Schematics

- Keep the input bus as short as possible and ensure all cables are the same length.
- See also: [Recommended Header Pinout](https://shapoco.github.io/lcdtap/#header_pinout)

![](./image/schematics.png)

## GPIO Assignments

### Common (all modes)

| GPIO  | Direction | Name | Active-low | Internal Pull-up | Description |
|:--:|:--:|:--|:--:|:--:|:--|
| 0     | IN        | RST | v | v | LCD Hardware reset (SPI mode) |
| 5–11  | OUT       | CVBS_D[0..6] | | | Composite R-2R ladder (SPI modes only, when selected) |
| 10    | OUT       | CVBS_PWM | | | Composite PWM output (SPI/I2C, when selected) |
| 10/11 | I/O       | USB_DP / USB_DM | | | DisplayLink USB host D+/D- (SPI/I2C, when selected) |
| 12–19 | OUT       | (DVI signals) | | | RP2350 HSTX |
| 20    | IN        | CFG_OUT_RESO_SEL | v | v | High=640×480@60Hz,<br>Low=1280×720@60Hz/30Hz |
| 21    | IN        | KEY_DOWN | v | v | Low=pressed |
| 22    | IN        | KEY_LEFT | v | v | Low=pressed |
| 26    | IN        | KEY_UP | v | v | Low=pressed |
| 27    | IN        | KEY_RIGHT | v | v | Low=pressed |
| 28    | IN        | KEY_ENTER | v | v | Low=pressed |

### I2C Mode

| GPIO  | Direction | Name | Active-low | Internal Pull-up | Description |
|:--:|:--:|:--|:--:|:--:|:--|
| 8     | IN        | SDA | | v | I2C data |
| 9     | IN        | SCL | | v | I2C clock |

### 4-Line/3-Line SPI Mode

| GPIO  | Direction | Name | Active-low | Internal Pull-up | Description |
|:--:|:--:|:--|:--:|:--:|:--|
| 1     | IN        | CS | v | v | LCD Chip select |
| 2     | IN        | SCLK | | | SPI clock from master |
| 3     | IN        | MOSI | | | SPI data from master |
| 4     | IN        | DC | | | D/C# signal from master (4-line mode only) |

### Parallel Mode

| GPIO  | Direction | Name | Active-low | Internal Pull-up | Description |
|:--:|:--:|:--|:--:|:--:|:--|
| 1 | IN | CS | v | v | LCD Chip select|
| 2 | IN | WR | | | Write strobe |
| 3–10 | IN | D[0..7] | | | parallel data |
| 11 | IN | DC | | | D/C# signal |

For text displays, connect the R/W signal to CS and the E signal to WR.

For KS0108-compatible displays (such as SG12864), connect CS1 to RST,
CS2 to CS, and AND the inverted R/W signal with the E signal to connect to WR.
If R/W is fixed to Low, you can connect the E signal directly to the WR terminal.

![](../../docs/cases/ks0108//we-gen.png)

## Composite Video Output (NTSC/PAL)

The HDMI connector occupies GPIO12–19, so composite video uses the GPIOs that
the input bus leaves free. Two independent OSD items control it (or
`outputInterface` / `compositeDac` over USB CDC):

- **`Output`** — `DVI-D`, `NTSC` or `PAL`
- **`Composite DAC`** — `PWM` or `R-2R`

There are therefore two quality tiers, and you only build the one you want:

| DAC | GPIO | Parts | Picture | Buses |
|:--|:--|:--|:--|:--|
| **PWM** | 10 | 1 resistor + 1 capacitor | ~12 luma steps, ~70% amplitude | SPI, I2C |
| **R-2R** | 5–11 | 14 resistors, no buffer | 7-bit luma, full amplitude | SPI only |

The R-2R ladder spans GPIO5–11, which covers the I2C pins (GPIO8/9), so it is
selectable only on SPI; the OSD greys it out otherwise. Composite output is
unavailable on the parallel bus entirely — GPIO3–10 are data lines there, which
covers the PWM pin too.

**The device resets** when `Output` changes (each mode needs a different system
clock), and when the bus or the DAC changes while a composite mode is running.

PAL colour is not implemented yet; PAL currently outputs monochrome on both
DACs.

> [!NOTE]
> Both DACs share GPIO10, so the two circuits are alternative populations, not
> simultaneous ones. Build whichever tier you want.

### PWM DAC — simple tier

One GPIO, one resistor, one capacitor. No buffer.

```
GPIO10 --- R ---+--- RCA centre
                |
                C
                |
               GND
```

The PWM period equals the sample period, so the duty resolution *is* the
sample period in system clocks: 22 steps on NTSC, 17 on PAL. White sits at
duty 17/22 rather than 100%, because chroma overshoots white by up to
+133 IRE and has to fit above it.

That, plus the 12 mA per-pin limit, is why the amplitude falls short of the
1 V standard — a single 3.3 V GPIO simply cannot reach it:

| R | White level | Sync amplitude | Peak current |
|:--|:--|:--|:--|
| 120 Ω | 0.78 V (78%) | 0.23 V (80%) | 13.5 mA |
| **150 Ω** | **0.70 V (70%)** | **0.21 V (72%)** | **12.0 mA** |
| 180 Ω | 0.63 V (63%) | 0.18 V (64%) | 10.8 mA |

Start at **R = 150 Ω** and drop to 120 Ω if a receiver refuses to lock.
Most TVs slice sync on the AC-coupled signal and tolerate this; capture
devices are less forgiving. C = 100–470 pF (corner ≈ 5–6 MHz).

The PWM carrier sits at 14.3 MHz with chroma at 3.58 MHz — only two octaves
apart — so a single-pole RC leaves visible carrier ripple. That is the
accepted cost of this tier.

### R-2R ladder — quality tier

The ladder drives the 75 Ω line **directly, with no buffer**. To deliver the
~1 V composite range into 75 Ω, its output impedance has to be low, so the
resistors are ~10× smaller than a textbook ladder: **R = 100 Ω series, 2R =
200 Ω rungs, 200 Ω termination.**

The firmware drives GPIO5 as the **LSB** and GPIO11 as the **MSB** (the PIO
maps sample bit 0 to the lowest GPIO). In an R-2R ladder the bit nearest the
output node has the greatest weight, so the **output is tapped at the GPIO11
(MSB) end** and the termination sits at the GPIO5 (LSB) end. Sync tip is 0 V at
the ladder, so it connects straight to the RCA centre — no coupling capacitor.

```
GPIO11 -- 200R --+---------------- RCA centre       (MSB, weight 64)
        (MSB)    |            |
               100R        (470pF)   optional reconstruction
                |            |        cap to GND (~6 MHz)
GPIO10 -- 200R --+          GND
                 :   (GPIO9, 8, 7, 6 identical)
               100R
                |
GPIO5  -- 200R --+                                  (LSB, weight 1)
        (LSB)    |
               200R    (2R termination)
                |
               GND
```

Wiring it the other way round — output at GPIO5, termination at GPIO11 —
reverses the bit weights and scrambles the picture, so double-check the
orientation.

2R = 200 Ω keeps the exact 2:1 R-2R ratio against the 100 Ω series resistor,
and in practice gives the most stable picture. The termination is another
200 Ω, so every rung and the termination share the same value.

Peak GPIO current is ~13 mA — just over the nominal 12 mA, which is fine here.
The drive strength stays at 12 mA (set in firmware).

> [!NOTE]
> These are a bench starting point. With a scope on a **50 % grey** field,
> confirm the mid-scale step is clean and monotonic.
>
> With nominal values the levels come out a few percent high (full scale
> ~1.4 V, white ~1.1 V, blanking ~0.3 V; sync tip 0 V). Trim this by scaling
> all three resistor families up together, or just leave it — the receiver
> works on relative levels. **Do not** retune it with `lvlWhite` / `lvlBlank`
> in `composite_timing.cpp`: those are shared with the PWM DAC. Use 1 %
> resistors, and keep 2R = 200 and the termination = 200 as a matched set.

## DisplayLink Output (USB)

Select `DisplayLink` as the `Output` (or `outputInterface = 3` over USB CDC) to
drive a USB graphics display adapter instead of the HDMI connector. The
adapter is driven by a PIO-based USB **Full-Speed** host
([Pico_USB_Disp](https://github.com/htlabnet/Pico_USB_Disp)) on GPIO10 (D+)
and GPIO11 (D−), so only the **DisplayLink DL-1x0 / DL-1x5** generation
works — newer chips (DL-3xxx and later) require High-Speed and encrypted
protocols. 1920×1080 needs a DL-165 or DL-195; smaller chips automatically
fall back to 1280×720.

- **Resolution** follows the CFG_OUT_RESO_SEL pin: open = 1280×720@60Hz,
  low = 1920×1080@60Hz (the DVI 480p/720p slots map to 720p/1080p).
- The adapter scans out a stable 60 Hz signal from its own framebuffer; the
  Pico streams **best-effort partial updates** over the ~1 MB/s bulk link.
  Only lines whose pixel values actually changed are re-sent, so mostly
  static screens update quickly; a full-screen change takes on the order of
  0.3–1 s (tearing can occur — there is no vsync over USB).
- Unavailable on the parallel bus (GPIO10/11 are D[7] and D/C# there), and
  mutually exclusive with the composite DACs, which share GPIO10.

Hardware: wire a USB-A receptacle with **5 V bus power (500 mA class)** to
the adapter, D+/D− to GPIO10/11. The 3.3 V GPIO levels match USB FS
signalling directly; series damping resistors up to ~47 Ω are tolerable at
Full-Speed (22–27 Ω preferred).

## USB Camera Output (UVC)

Select `UVC` as the `Output Interface` (or `outputInterface = 4` over USB CDC)
to view the LCD image on a PC as a standard webcam, over the same USB cable
that carries the serial port. No driver is needed.

- The USB device is always a composite of **serial port + camera** (plus the
  picotool reset interface), whatever output is selected, so the PC never
  sees its identity change. The camera only delivers a picture while `UVC`
  is the selected output; otherwise opening it fails immediately. UVC
  replaces the other video outputs while selected (no DVI-D / composite /
  DisplayLink output).
- **Frame size** follows the LCD framebuffer: the buffer size (or the
  `Custom` trim rectangle) after rotation, but never smaller than 320×240 so
  the OSD menu still fits. A smaller picture is placed inside that frame
  according to `Output Scaling`. The frame size is fixed when the device
  enumerates, so changing it reboots the device on Apply.
- Two formats are offered; choose one in the PC application:
  - **MJPEG** — about 30 fps at 320×240 with typical content, 15 fps at
    320×480. Quality is `UVC_JPEG_QUALITY` (85) and is lowered automatically
    when a frame would not fit the stream buffer.
  - **YUY2** (uncompressed) — exact pixels but limited by USB Full-Speed
    (about 1 MB/s): 6.6 fps at 320×240, 3.3 fps at 320×480.
- The OSD is shown in the camera picture, and the keys work as usual.
- Works on every input bus. On the parallel buses the `Output Interface`
  item is greyed out, so select `UVC` first and switch the bus afterwards.
- Only one application can use the camera at a time.

The stream buffer is the part of the framebuffer memory pool that the
current LCD size leaves unused (up to 128 KB), falling back to 32 KB with the
largest framebuffers; a larger buffer lets the next frame be compressed while
the previous one is still being sent, and allows higher JPEG quality.

Tested with Windows 11 (DirectShow). Other hosts are untested.

## Uploading Firmware

1. Download zip file from [releases](https://github.com/shapoco/lcdtap/releases).
2. Extract `lcdtap_pico2_universal.uf2` from the zip file.
3. Connect the Pico 2 to your computer while holding the BOOTSEL button to enter bootloader mode.
4. Copy the UF2 file to the mounted drive.

## OSD Menu

Press the Enter key to open the configuration menu.

| Key | Action |
|-----|--------|
| Up / Down | Navigate menu items |
| Left / Right | Adjust selected value |
| Enter on Apply | Apply changes and save to flash |
| Enter on Cancel | Discard changes and close |
| Enter on Command Dump | Open the command dump viewer |

### Command Dump Viewer

Selecting **Command Dump** opens a hex viewer that shows the raw LCD command/data stream captured since power-on (or since the last trigger).

| Key | Action |
|-----|--------|
| Enter | Clear buffer and start a new capture |
| Right | Stop capture (mark complete) |
| Left | Return to the configuration menu |
| Up / Down | Scroll |

Each row displays 16 entries. Colors indicate the type of each entry:

| Color | Meaning |
|-------|---------|
| Black on cyan | Command byte |
| White on black / dark-gray (alternating) | Data byte |
| Black on yellow (`HR`) | Hardware reset event |
| `..` in dark gray | Empty (not yet captured) |

## USB Serial Interface

LcdTap-Pico2 Universal accepts JSON commands over the USB CDC serial interface.
This allows remote configuration and framebuffer readout from a PC.

Available here: https://shapoco.github.io/lcdtap/monitor

## Building Firmware from Source

```bash
export PICO_SDK_PATH=/path/to/pico-sdk
./build.sh
```

The UF2 file is generated at `build/lcdtap_pico2_universal.uf2`.

### CMake Options

| Option | Default | Description |
|--------|---------|-------------|
| `LCDTAP_LCD_SIZE_W` | 240 | Initial LCD framebuffer width (px) |
| `LCDTAP_LCD_SIZE_H` | 320 | Initial LCD framebuffer height (px) |
| `UVC_JPEG_QUALITY` | 85 | MJPEG quality of the USB camera output (1-100) |

Example:

```bash
cmake .. -DCMAKE_BUILD_TYPE=Release -DPICO_BOARD=pico2 \
         -DLCDTAP_LCD_SIZE_W=320 -DLCDTAP_LCD_SIZE_H=240
```

## External Deserializer for High-Speed SPI

The SPI interface of LcdTap-Pico2 Universal can support clock frequencies up to approximately 50MHz. For frequencies exceeding this, you can add an external deserializer outside the Pico2 to support higher speeds. In this case, select Parallel as the Interface in the OSD menu.

![](./image/des_schematics.png)

## Troubleshooting

### Failed to boot normally

Try powering on or resetting while pressing the Left key. This will boot while ignoring the settings saved in flash.
