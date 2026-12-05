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

# Project name
project(simplex_client)
