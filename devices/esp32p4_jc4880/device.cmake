# ESP32-P4 JC4880 board (SimpleGo Phone bring-up): builds the protocol
# core for the ESP32-P4 and runs its self-tests at boot. No UI, no network,
# no SD card yet. Included by main/CMakeLists.txt.
# SPDX-License-Identifier: AGPL-3.0

set(DEVICE_SRC_DIRS
    "${DEVICE_DIR}/app"
)
set(DEVICE_INCLUDE_DIRS)
set(DEVICE_REQUIRES
    hal
    esp_timer
    esp_partition
    nvs_flash
    libsodium
    sntrup761
)
