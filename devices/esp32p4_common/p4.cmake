# The part every ESP32-P4 board of this project shares: the app, the apps,
# the platform layer, the board support and the LVGL user interface here, the
# protocol core in components/simplego_core. A board's device.cmake includes
# this file; its pins and panel values are in its own folder.
# SPDX-License-Identifier: AGPL-3.0

set(P4_COMMON "${CMAKE_CURRENT_LIST_DIR}")

set(DEVICE_SRC_DIRS
    "${P4_COMMON}/app"
    "${P4_COMMON}/apps"
    "${P4_COMMON}/board"
    "${P4_COMMON}/platform"
    "${P4_COMMON}/ui"
    "${P4_COMMON}/ui/theme"
    "${P4_COMMON}/ui/fonts"
    "${P4_COMMON}/ui/images"
    "${P4_COMMON}/ui/widgets"
    "${P4_COMMON}/ui/screens"
)
# Phone 37: the pictures on an App's page (ui/ui_app_preview.c,
# tools/gen_app_previews.py), only of the Apps that are in the image
set(DEVICE_EMBED_FILES)
macro(p4_app_pictures)
    foreach(_n ${ARGN})
        foreach(_l en de en_s de_s)
            list(APPEND DEVICE_EMBED_FILES "${P4_COMMON}/ui/previews/pv_${_n}_${_l}.jpg")
        endforeach()
    endforeach()
endmacro()
p4_app_pictures(vault_1 vault_2 vault_3 incognito_1 incognito_2)
set(DEVICE_INCLUDE_DIRS
    "${P4_COMMON}/app"
    "${P4_COMMON}/apps"
    "${P4_COMMON}/board"
    "${P4_COMMON}/platform"
    "${P4_COMMON}/ui"
    "${P4_COMMON}/ui/theme"
    "${P4_COMMON}/ui/fonts"
    "${P4_COMMON}/ui/images"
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
    esp_driver_uart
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
    p4_app_pictures(tor_1 tor_2)
    # Phone 19w: an allocation of Tor's that finds no room asks the memory
    # broker before it fails (app/p4_tor.c, __wrap_lab_alloc)
    if(NOT CMAKE_BUILD_EARLY_EXPANSION)
        idf_build_set_property(LINK_OPTIONS "-Wl,--wrap=lab_alloc" APPEND)
        idf_build_set_property(LINK_OPTIONS "-Wl,--wrap=lab_realloc" APPEND)
    endif()
endif()
