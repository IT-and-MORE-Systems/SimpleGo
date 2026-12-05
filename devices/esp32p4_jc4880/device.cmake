# ESP32-P4 JC4880 board (SimpleGo Phone bring-up): the app and the board
# code here, the protocol core in components/simplego_core. No UI yet.
# Included by main/CMakeLists.txt.
# SPDX-License-Identifier: AGPL-3.0

set(DEVICE_SRC_DIRS
    "${DEVICE_DIR}/app"
    "${DEVICE_DIR}/board"
    "${DEVICE_DIR}/platform"
)
set(DEVICE_INCLUDE_DIRS
    "${DEVICE_DIR}/board"
    "${DEVICE_DIR}/platform"
)
set(DEVICE_REQUIRES
    hal
    esp_timer
    esp_partition
    nvs_flash
    libsodium
    sntrup761
    esp_driver_i2c
    esp_driver_ledc
    esp_driver_gpio
    esp_lcd
    esp_hw_support
    esp_driver_sdmmc
    sdmmc
    fatfs
    vfs
    esp_wifi
    esp_netif
    esp_event
    espressif__esp_hosted
    bootloader_support
    esp_app_format
)
