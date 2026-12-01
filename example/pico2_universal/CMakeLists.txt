cmake_minimum_required(VERSION 3.20)

# Raspberry Pi Pico SDK — set PICO_SDK_PATH before calling this
# e.g. cmake -DPICO_SDK_PATH=/path/to/pico-sdk ..
include($ENV{PICO_SDK_PATH}/external/pico_sdk_import.cmake)

project(lcdtap_pico2_universal VERSION 0.1.0 LANGUAGES C CXX ASM)

set(CMAKE_C_STANDARD 11)
set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

pico_sdk_init()

# Shared pico2 peripheral drivers (SPI/I2C/DVI)
add_subdirectory(../../example/pico2_common pico2_common)

# PIO USB Full-Speed host + DisplayLink protocol (INTERFACE library)
add_subdirectory(../../submodule/Pico_USB_Disp pico_usb_disp)

add_executable(lcdtap_pico2_universal
    src/main.cpp
    src/displaylink_out.cpp
    src/flash_config.cpp
    src/stats.cpp
    src/uart_intf.cpp
    src/usb_descriptors.cpp
    src/uvc_out.cpp
)

# Pico_USB_Disp compiles as part of this target (INTERFACE sources), so its
# footprint knobs are set here: one host port (16KB bulk ring instead of the
# default 3x16KB) and 1920px line work buffers (default 2048).
target_compile_definitions(lcdtap_pico2_universal PRIVATE
    USB_DISP_UDH_MAX_PORTS=1
    USB_DISP_MAX_WIDTH=1920
)

target_include_directories(lcdtap_pico2_universal PRIVATE
    include
)

# Forward config.h overrides only when explicitly passed.
foreach(VAR
        LCDTAP_LCD_SIZE_W LCDTAP_LCD_SIZE_H UVC_JPEG_QUALITY)
    if(DEFINED ${VAR})
        target_compile_definitions(lcdtap_pico2_universal PRIVATE "${VAR}=${${VAR}}")
    endif()
endforeach()

target_link_libraries(lcdtap_pico2_universal
    pico2_common      # pulls in lcdtap, hstx driver, hardware_dma/gpio/i2c/irq/pio
    pico2_json_cdc    # USB CDC transport for the JSON interface
    pico_usb_disp     # DisplayLink output (PIO USB FS host)
    pico_stdlib
    pico_multicore
    hardware_clocks
    hardware_flash
    hardware_sync
    hardware_vreg
    hardware_watchdog
)

# Enable USB CDC stdio; disable UART stdio
pico_enable_stdio_usb(lcdtap_pico2_universal 1)

# stdio_usb keeps owning TinyUSB (init + background task) but the descriptors
# come from src/usb_descriptors.cpp, which appends the UVC function to the
# SDK's CDC + reset composition. include/tusb_config.h shadows the SDK's.
target_compile_definitions(lcdtap_pico2_universal PRIVATE
    PICO_STDIO_USB_USE_DEFAULT_DESCRIPTORS=0
    # usb_descriptors.cpp registers the reset driver itself, next to a guard
    # for the TinyUSB video class driver.
    PICO_USB_RESET_INCLUDE_DEFAULT_APP_DRIVER_CB=0
)
pico_enable_stdio_uart(lcdtap_pico2_universal 0)

# Generate UF2 for drag-and-drop flashing
pico_add_extra_outputs(lcdtap_pico2_universal)
