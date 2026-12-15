# SimpleGo Tor transport (sg_transport.h, API version 1) on Arti (#086, #105).
#
# The Rust side (rust/, built inside the Arti laboratory's p4-tor crate) is a
# static archive. Two ways to link it (docs/integration-phone.md):
#   prebuilt  (default) prebuilt/archive.cmake pins the archive by version and
#             SHA-256; the file is looked up in SIMPLEGO_TOR_PREBUILT_DIR
#             (default: this component's prebuilt/ folder) and refused if its
#             SHA-256 differs. No Rust toolchain needed.
#   source    -D SIMPLEGO_TOR_ARCHIVE=/abs/path/to/archive.a: an archive built
#             here (experiments/phone-package/build-archive.ps1, or the desk
#             lab's build-desk.ps1). An empty value means prebuilt.
#   -D SIMPLEGO_TOR_ARCHIVE=NONE builds the C side only (the image does not link).
# SPDX-License-Identifier: AGPL-3.0
set(srcs "sg_transport_tor.c" "sg_tor_status.c" "sg_tor_hw.c" "sg_tor_threads.c" "sg_tor_arena.c")
# Requirements cannot depend on Kconfig (they are resolved before it is read).
set(priv pthread esp_hw_support esp_timer mbedtls nvs_flash esp_partition heap)
if(CONFIG_SIMPLEGO_TOR_PLATFORM)
    list(APPEND srcs "platform/sg_tor_platform.c")
endif()
idf_component_register(
    SRCS ${srcs}
    INCLUDE_DIRS "include"
    REQUIRES simplego_core
    PRIV_REQUIRES ${priv})
if(CMAKE_BUILD_EARLY_EXPANSION)
    return()
endif()

set(SIMPLEGO_TOR_PREBUILT_DIR "${COMPONENT_DIR}/prebuilt" CACHE PATH "Folder with the pinned Tor archive")
if(SIMPLEGO_TOR_ARCHIVE STREQUAL "NONE")
    message(STATUS "simplego_tor: C side only (SIMPLEGO_TOR_ARCHIVE=NONE)")
    return()
elseif(SIMPLEGO_TOR_ARCHIVE)
    if(NOT IS_ABSOLUTE "${SIMPLEGO_TOR_ARCHIVE}" OR NOT EXISTS "${SIMPLEGO_TOR_ARCHIVE}")
        message(FATAL_ERROR "SIMPLEGO_TOR_ARCHIVE must name the cross-built Tor archive")
    endif()
    set(archive "${SIMPLEGO_TOR_ARCHIVE}")
    message(STATUS "simplego_tor: source-built archive ${archive}")
else()
    include("${COMPONENT_DIR}/prebuilt/archive.cmake")
    set(archive "${SIMPLEGO_TOR_PREBUILT_DIR}/${SIMPLEGO_TOR_PREBUILT_FILE}")
    if(NOT EXISTS "${archive}")
        message(FATAL_ERROR "simplego_tor: the pinned archive ${SIMPLEGO_TOR_PREBUILT_FILE} "
                            "(version ${SIMPLEGO_TOR_PREBUILT_VERSION}) is not in ${SIMPLEGO_TOR_PREBUILT_DIR}; "
                            "see docs/integration-phone.md")
    endif()
    file(SHA256 "${archive}" got)
    if(NOT got STREQUAL SIMPLEGO_TOR_PREBUILT_SHA256)
        message(FATAL_ERROR "simplego_tor: ${archive} has SHA-256 ${got}, "
                            "the pinned version ${SIMPLEGO_TOR_PREBUILT_VERSION} has ${SIMPLEGO_TOR_PREBUILT_SHA256}")
    endif()
    message(STATUS "simplego_tor: pinned archive ${SIMPLEGO_TOR_PREBUILT_VERSION} (SHA-256 checked)")
endif()

add_prebuilt_library(simplego_tor_rust "${archive}"
    PRIV_REQUIRES esp_libc vfs pthread lwip esp_timer esp_hw_support cxx bootloader_support)
target_link_libraries(${COMPONENT_LIB} PUBLIC simplego_tor_rust)
# The archive calls back into this component (read after it by the linker):
# keep those functions.
target_link_libraries(${COMPONENT_LIB} INTERFACE "-u sgtor_hw_sha" "-u sgtor_hw_rsa_verify_raw"
    "-u simplego_tor_clock_set" "-u simplego_tor_fill_random"
    # #113: the arena (sg_tor_arena.c).
    "-u sgtor_arena_threshold" "-u sgtor_arena_bounds" "-u sgtor_arena_begin" "-u sgtor_arena_alloc"
    "-u sgtor_arena_free" "-u sgtor_arena_realloc" "-u sgtor_arena_largest_free")
if(CONFIG_SIMPLEGO_TOR_PLATFORM)
    foreach(sym lab_alloc tor_c_malloc tor_c_calloc tor_c_realloc tor_c_free tor_c_heap tor_c_heap_take
                tor_lower_priority tor_task_priority tor_wdt_events tor_stacks tor_set_libc_time tor_resources
                network_epoch network_request_loss desk_start_readings netcount_totals netcount_targets
                getuid geteuid getgid getegid getgroups getpwuid_r getpwnam_r getgrgid_r getgrnam_r
                state_mount state_get state_set state_commit state_stats gate_set_begin gate_set_end
                tor_dir_size tor_dir_read tor_dir_erase tor_dir_write flash_owner_stats)
        target_link_libraries(${COMPONENT_LIB} INTERFACE "-u ${sym}")
    endforeach()
endif()
