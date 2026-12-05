# LilyGo T-Deck Plus (ESP32-S3): the app and UI in main/, drivers and the
# core's platform functions here. Included by main/CMakeLists.txt.
# SPDX-License-Identifier: AGPL-3.0

# Our own lv_conf.h
set(LV_CONF_PATH ${CMAKE_CURRENT_LIST_DIR}/../../main/lv_conf.h)

set(DEVICE_SRC_DIRS
    "."                         # main/main.c
    "ui"
    "ui/screens"
    "ui/widgets"
    "ui/fonts"
    "${DEVICE_DIR}/hal_impl"
    "${DEVICE_DIR}/platform"
)
set(DEVICE_INCLUDE_DIRS
    "ui"
    "ui/screens"
    "ui/widgets"
    "ui/fonts"
    "ui/themes"
    "${DEVICE_DIR}/config"
    "${DEVICE_DIR}/hal_impl"
    "${DEVICE_DIR}/platform"
)
set(DEVICE_REQUIRES
    nvs_flash
    esp_wifi
    esp_netif
    libsodium
    driver
    esp_lcd
    esp_timer
    lvgl
    sdmmc
    fatfs
    vfs
    efuse
    bootloader_support
)
