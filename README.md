<p align="center"><img src="./image/logo.png" width="240"></p>

A library and its example design that receives LCD controller commands (via SPI or I2C)
and outputs the framebuffer as a DVI-D signal.

## Overview

👉 **[Introduction Page](https://shapoco.github.io/lcdtap/)** 👈

## Implementations

- [LcdTap-Pico2 Universal](https://shapoco.github.io/lcdtap/impl/pico2-universal/)

    Supports multiple LCD controllers (ST7789, ILI9341, SSD1306, SSD1331, ST7032)
    and interfaces, selectable at runtime via an OSD menu.

- [LcdTap XIAO RP2350](https://shapoco.github.io/lcdtap/impl/xiao-rp2350/)

    Compact version for the Seeed Studio XIAO RP2350: I2C / 4-Line SPI / 3-Line SPI
    input, shown on a PC as a USB camera (UVC) or on a TV through a 1-pin composite
    video (NTSC/PAL) output.

- [LcdTap-Pico2W Remote](https://shapoco.github.io/lcdtap/impl/pico2w-remote/)

    Raspberry Pi Pico 2 W version with no video output: the captured screen is
    read over WiFi through an HTTP JSON API and a built-in web UI
    (`http://lcdtap.local/`). WiFi setup via the
    [Remote Setup page](https://shapoco.github.io/lcdtap/remote/) (WebSerial).

- [LcdTap-Tab5](https://shapoco.github.io/lcdtap/impl/tab5/)

    An LcdTap implementation for M5Stack Tab5. It receives LCD controller commands via SPI or I2C and renders the screen on the built-in 1280x720 display, so the Tab5 acts as a large SPI/I2C LCD.

## License

MIT License — see [LICENSE](LICENSE).
