# SimpleGo protocol core: SimpleX (SMP relays, agent protocol, double
# ratchet, contacts, chat history) without screen or device code.
#
# Public:  include/simplego_core.h  the API a device's UI uses
#          include/sg_platform.h    what a device implements for the core
# Private: everything in private_include/ (only the core and its tests).
#
# SPDX-License-Identifier: AGPL-3.0

idf_component_register(
    SRC_DIRS
        "core"
        "crypto"
        "net"
        "protocol"
        "state"
        "util"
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
        bootloader_support
        lwip
        vfs
        zstd
        json
        sntrup761
)
