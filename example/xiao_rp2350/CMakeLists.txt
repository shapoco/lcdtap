cmake_minimum_required(VERSION 3.20)

# Raspberry Pi Pico SDK — set PICO_SDK_PATH before calling this
# e.g. cmake -DPICO_SDK_PATH=/path/to/pico-sdk ..
include($ENV{PICO_SDK_PATH}/external/pico_sdk_import.cmake)

project(lcdtap_xiao_rp2350 VERSION 0.1.0 LANGUAGES C CXX ASM)

set(CMAKE_C_STANDARD 11)
set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

# Seeed Studio XIAO RP2350 (RP2350A, 2 MB flash).
if(NOT PICO_BOARD)
    set(PICO_BOARD seeed_xiao_rp2350)
endif()

pico_sdk_init()

# Shared pico2 peripheral drivers (SPI/I2C input, composite and UVC output)
add_subdirectory(../../example/pico2_common pico2_common)

# The XIAO has no pins for the parallel buses: stop the library's Bus
# Interface setting at 3-Line SPI (BusType: 0 = I2C, 1 = 4-Line SPI,
# 2 = 3-Line SPI). PUBLIC because the limit lives in a library header.
target_compile_definitions(lcdtap PUBLIC LCDTAP_MAX_BUS_TYPE=2)

add_executable(lcdtap_xiao_rp2350
    src/main.cpp
    src/flash_config.cpp
    src/uart_intf.cpp
)

target_include_directories(lcdtap_xiao_rp2350 PRIVATE
    include
)

# Forward config.h overrides only when explicitly passed.
foreach(VAR
        LCDTAP_LCD_SIZE_W LCDTAP_LCD_SIZE_H CVBS_CHROMA_MODE UVC_JPEG_QUALITY)
    if(DEFINED ${VAR})
        target_compile_definitions(lcdtap_xiao_rp2350 PRIVATE "${VAR}=${${VAR}}")
    endif()
endforeach()

target_link_libraries(lcdtap_xiao_rp2350
    pico2_common      # pulls in lcdtap, hardware_dma/gpio/i2c/irq/pio/pwm
    pico2_json_cdc    # USB CDC transport for the JSON interface
    pico2_uvc         # UVC output + CDC/reset/UVC USB descriptors
    pico_stdlib
    pico_multicore
    hardware_clocks
    hardware_flash
    hardware_sync
    hardware_watchdog
)

# Enable USB CDC stdio; disable UART stdio (GPIO0/1 are LCD bus inputs)
pico_enable_stdio_usb(lcdtap_xiao_rp2350 1)
pico_enable_stdio_uart(lcdtap_xiao_rp2350 0)

# Generate UF2 for drag-and-drop flashing
pico_add_extra_outputs(lcdtap_xiao_rp2350)
