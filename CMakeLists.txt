# SimpleGo - Native SimpleX SMP Client for ESP32
# Part of the Sentinel Secure Messenger Suite
#
# SPDX-License-Identifier: AGPL-3.0-or-later
cmake_minimum_required(VERSION 3.16)

# The device is chosen by its defaults file, devices/<board>/sdkconfig.defaults:
# it sets the Kconfig choice SIMPLEGO_DEVICE, the target (CONFIG_IDF_TARGET)
# and the partition table. Without SDKCONFIG_DEFAULTS the build is for the
# LilyGo T-Deck Plus. See docs/ADDING_NEW_DEVICE.md.
if(NOT SDKCONFIG_DEFAULTS AND NOT DEFINED ENV{SDKCONFIG_DEFAULTS})
    set(SDKCONFIG_DEFAULTS "${CMAKE_CURRENT_LIST_DIR}/devices/t_deck_plus/sdkconfig.defaults")
endif()

# Include ESP-IDF CMake functions
include($ENV{IDF_PATH}/tools/cmake/project.cmake)

# Component versions are locked per target: dependencies.lock for the
# T-Deck Plus (ESP32-S3, ESP-IDF 5.5), the board's own lock otherwise.
if(IDF_TARGET STREQUAL "esp32p4")
    idf_build_set_property(DEPENDENCIES_LOCK "${CMAKE_CURRENT_LIST_DIR}/devices/esp32p4_jc4880/dependencies.lock")
endif()

# Project name
project(simplex_client)
