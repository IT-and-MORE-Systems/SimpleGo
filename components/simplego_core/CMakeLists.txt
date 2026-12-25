# SimpleGo protocol core: SimpleX (SMP relays, agent protocol, double
# ratchet, contacts, chat history) without screen or device code.
#
# Public:  include/simplego_core.h  the API a device's UI uses
#          include/sg_xftp.h        files from contacts (XFTP)
#          include/sg_platform.h    what a device implements for the core
#          include/sg_transport.h, sg_entropy.h, sg_time.h, sg_storage.h
#                                   the interfaces for the Tor component
# Private: everything in private_include/ (only the core and its tests).
#
# SPDX-License-Identifier: AGPL-3.0

# cJSON: built into ESP-IDF 5 (json); ESP-IDF 6 moved it to the component
# registry (espressif/cjson, see idf_component.yml).
set(core_json "")
if(IDF_VERSION_MAJOR LESS 6)
    set(core_json json)
endif()

idf_component_register(
    SRC_DIRS
        "core"
        "crypto"
        "net"
        "protocol"
        "state"
        "util"
        "xftp"
    INCLUDE_DIRS
        "include"
    PRIV_INCLUDE_DIRS
        "private_include"
    PRIV_REQUIRES
        nvs_flash
        libsodium
        wolfssl
        esp_timer
        esp_ringbuf
        esp_driver_usb_serial_jtag
        esp_driver_uart
        bootloader_support
        esp_app_format
        lwip
        vfs
        zstd
        ${core_json}
        sntrup761
        sg_mem
)

# Test builds: count every outgoing connection, DNS query and UDP datagram
# (core/sg_netcount.c) by wrapping lwIP's entry points at link time; Phone
# 19t: the same wraps feed the leak counters of a Tor build.
if(CONFIG_SIMPLEGO_TEST_NET_COUNT OR CONFIG_SIMPLEGO_NET_LEAK_COUNT)
    foreach(fn tcp_connect udp_sendto lwip_getaddrinfo dns_gethostbyname_addrtype)
        target_link_libraries(${COMPONENT_LIB} INTERFACE "-Wl,--wrap=${fn}")
    endforeach()
endif()
# Phone 27c, test builds: TCP bytes both ways, keep-alive probes, a cut port
if(CONFIG_SIMPLEGO_TEST_NET_COUNT)
    foreach(fn ip4_input ip4_output_if tcp_keepalive)
        target_link_libraries(${COMPONENT_LIB} INTERFACE "-Wl,--wrap=${fn}")
    endforeach()
endif()

# The P4 locks a profile without a restart: every heap block of this
# component goes through the tracked allocator (components/sg_mem).
if(CONFIG_SG_MEM_TRACK)
    idf_component_get_property(sg_mem_dir sg_mem COMPONENT_DIR)
    target_compile_options(${COMPONENT_LIB} PRIVATE "SHELL:-include ${sg_mem_dir}/include/sg_mem_redirect.h")
    # no small data: the static state stays in the range sg_mem resets
    # (components/sg_mem/linker.lf)
    if(CONFIG_IDF_TARGET_ARCH_RISCV)
        target_compile_options(${COMPONENT_LIB} PRIVATE -msmall-data-limit=0)
    endif()
endif()
