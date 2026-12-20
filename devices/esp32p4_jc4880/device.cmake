# ESP32-P4 JC4880 board (SimpleGo Phone): the app, the board code and the
# LVGL user interface here, the protocol core in components/simplego_core.
# Included by main/CMakeLists.txt.
# SPDX-License-Identifier: AGPL-3.0

set(DEVICE_SRC_DIRS
    "${DEVICE_DIR}/app"
    "${DEVICE_DIR}/apps"
    "${DEVICE_DIR}/board"
    "${DEVICE_DIR}/platform"
    "${DEVICE_DIR}/ui"
    "${DEVICE_DIR}/ui/theme"
    "${DEVICE_DIR}/ui/fonts"
    "${DEVICE_DIR}/ui/images"
    "${DEVICE_DIR}/ui/widgets"
    "${DEVICE_DIR}/ui/screens"
)
set(DEVICE_INCLUDE_DIRS
    "${DEVICE_DIR}/app"
    "${DEVICE_DIR}/apps"
    "${DEVICE_DIR}/board"
    "${DEVICE_DIR}/platform"
    "${DEVICE_DIR}/ui"
    "${DEVICE_DIR}/ui/theme"
    "${DEVICE_DIR}/ui/fonts"
    "${DEVICE_DIR}/ui/images"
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
    esp_mm
    esp_driver_ppa
    esp_driver_dma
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
    lwip
    esp_driver_usb_serial_jtag
    sg_mem
    sg_image
    sg_markdown
    sg_apphost
)
# Phone 19t: the Tor transport, in a build with sdkconfig.defaults.devtor
# (the root CMakeLists.txt adds the component and sets this property)
idf_build_get_property(_sg_tor SIMPLEGO_TOR)
if(_sg_tor)
    list(APPEND DEVICE_REQUIRES simplego_tor)
    # Phone 19w: an allocation of Tor's that finds no room asks the memory
    # broker before it fails (app/p4_tor.c, __wrap_lab_alloc)
    if(NOT CMAKE_BUILD_EARLY_EXPANSION)
        idf_build_set_property(LINK_OPTIONS "-Wl,--wrap=lab_alloc" APPEND)
        idf_build_set_property(LINK_OPTIONS "-Wl,--wrap=lab_realloc" APPEND)
    endif()
endif()
