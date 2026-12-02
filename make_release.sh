#!/bin/bash

set -eu

SCRIPT_DIR="$(cd "$(dirname "$0")" && pwd)"
RELEASE_NAME="lcdtap_v$(date +%Y%m%d%H%M)"
RELEASE_DIR="${SCRIPT_DIR}/release/${RELEASE_NAME}"
APP_NAMES=("pico2_universal" "pico2w_remote" "xiao_rp2350")
TAB5_DIR="${SCRIPT_DIR}/example/m5tab5"
TAB5_ASSETS_DIR="${SCRIPT_DIR}/assets/release/tab5"

# Build all example programs
for dir_name in "${APP_NAMES[@]}"; do
    example_dir="${SCRIPT_DIR}/example/${dir_name}"
    echo "=== Building ${example_dir} ==="
    (cd "${example_dir}" && bash build.sh)
done

# Build the Tab5 (ESP-IDF) image. build_release.sh sources the ESP-IDF
# environment itself, so it does not leak into this script.
echo "=== Building ${TAB5_DIR} ==="
bash "${TAB5_DIR}/build_release.sh"

# Create release directory
mkdir -p "${RELEASE_DIR}"

# Copy top-level README
cp "${SCRIPT_DIR}/README.md" "${RELEASE_DIR}/"
cp "${SCRIPT_DIR}/LICENSE" "${RELEASE_DIR}/"
cp -r "${SCRIPT_DIR}/image" "${RELEASE_DIR}/"

# Copy per-example artifacts
for dir_name in "${APP_NAMES[@]}"; do
    example_dir="${SCRIPT_DIR}/example/${dir_name}"
    dest="${RELEASE_DIR}/${dir_name}"
    mkdir -p "${dest}"

    cp "${example_dir}/README.md" "${dest}/"
    [ -d "${example_dir}/image" ] && cp -r "${example_dir}/image" "${dest}/"
    cp "${example_dir}"/build/*.uf2 "${dest}/"
done

# Copy Tab5 artifacts: the merged image and the script that flashes it
dest="${RELEASE_DIR}/m5tab5"
mkdir -p "${dest}"
cp "${TAB5_DIR}/README.md" "${dest}/"
[ -d "${TAB5_DIR}/image" ] && cp -r "${TAB5_DIR}/image" "${dest}/"
cp "${TAB5_DIR}/build/lcdtap_m5tab5.factory.bin" "${dest}/"
cp "${TAB5_ASSETS_DIR}/upload.sh" "${dest}/"

# Create zip archive
(cd "${SCRIPT_DIR}/release" && zip -r "${RELEASE_NAME}.zip" "${RELEASE_NAME}")

echo "=== Release created: release/${RELEASE_NAME}.zip ==="
