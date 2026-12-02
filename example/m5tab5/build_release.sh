#!/bin/bash
# Build the single image shipped by make_release.sh: bootloader, partition
# table and app merged at their offsets, so it can be written at 0x0 in one go.

set -eux

# IDF_PATH must point to the esp-idf directory of an ESP-IDF v5.5.x checkout
# (v6.0 is not supported).
: "${IDF_PATH:?IDF_PATH is not set (point it to the esp-idf directory)}"

cd "$(dirname "$0")"
source "${IDF_PATH}/export.sh"
idf.py build
# merge-bin runs inside build/, so a relative path would end up in build/build/
idf.py merge-bin -o "${PWD}/build/lcdtap_m5tab5.factory.bin"
