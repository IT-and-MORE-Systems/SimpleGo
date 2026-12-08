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

# The P4 (Phone 17b): libsodium's Argon2id takes its 9 MB from the shared
# block of sg_mem (components/sg_mem/argon2/sg_argon2_mman.h) through its
# mmap path, built for argon2-core.c alone. The T-Deck keeps malloc.
if(IDF_TARGET STREQUAL "esp32p4")
    idf_component_get_property(sodium_lib espressif__libsodium COMPONENT_LIB)
    idf_component_get_property(sodium_dir espressif__libsodium COMPONENT_DIR)
    idf_component_get_property(sg_mem_lib sg_mem COMPONENT_LIB)
    idf_component_get_property(sg_mem_dir sg_mem COMPONENT_DIR)
    set(argon2_core "${sodium_dir}/libsodium/src/libsodium/crypto_pwhash/argon2/argon2-core.c")
    set_property(SOURCE "${argon2_core}" TARGET_DIRECTORY ${sodium_lib}
                 APPEND PROPERTY COMPILE_DEFINITIONS HAVE_MMAP=1)
    set_property(SOURCE "${argon2_core}" TARGET_DIRECTORY ${sodium_lib}
                 APPEND PROPERTY COMPILE_OPTIONS "-include${sg_mem_dir}/argon2/sg_argon2_mman.h")
    target_link_libraries(${sodium_lib} PRIVATE ${sg_mem_lib})
endif()
