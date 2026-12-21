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

# Phone 19t: the Tor transport (components/simplego_tor of the Native Tor
# repository, pinned archive) is in the image only of a P4 build with the
# development overlay sdkconfig.defaults.devtor (its 10.25 MB app slot holds
# Phone plus Tor). The T-Deck never gets Tor code.
set(_sg_defaults "${SDKCONFIG_DEFAULTS};$ENV{SDKCONFIG_DEFAULTS}")
if(IDF_TARGET STREQUAL "esp32p4" AND _sg_defaults MATCHES "sdkconfig\\.defaults\\.devtor")
    list(APPEND EXTRA_COMPONENT_DIRS "${CMAKE_CURRENT_LIST_DIR}/devices/esp32p4_jc4880/components/simplego_tor")
    idf_build_set_property(SIMPLEGO_TOR 1)
endif()

# Project name
project(simplex_client)

# Phone 29: a warning after each build when the app fills more than 85 % of
# its partition (both devices). The IDF's own size check only stops a build
# that no longer fits.
idf_build_get_property(sg_python PYTHON)
idf_build_get_property(sg_table_bin PARTITION_TABLE_BIN_PATH)
add_custom_target(sg_app_fill ALL
    COMMAND ${sg_python} "${CMAKE_CURRENT_LIST_DIR}/tools/check_app_fill.py"
            --table "${sg_table_bin}"
            --app "${CMAKE_BINARY_DIR}/${CMAKE_PROJECT_NAME}.bin"
            --limit 85
    DEPENDS gen_project_binary partition_table_bin
    VERBATIM)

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
