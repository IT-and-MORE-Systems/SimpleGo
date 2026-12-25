/**
 * SimpleGo - template_platform.c
 * The core's platform functions (sg_platform.h) for <board name>. A member
 * left NULL keeps the core's default: no SD card, no bus lock, network
 * always up. The Phone's version: devices/esp32p4_common/platform/.
 *
 * Copyright (C) 2026 Sascha Dämgen, IT & MORE Systems
 * SPDX-License-Identifier: AGPL-3.0
 */

#include "template_platform.h"
#include "sg_platform.h"

/* Mount the board's SD card at SG_PLATFORM_SD_MOUNT_POINT (FAT). */
static int board_sd_mount(void)
{
    return -1;      /* no card: no chat history */
}

/* True once the board has an IP address. */
static bool board_network_up(void)
{
    return false;
}

static const sg_platform_t s_platform = {
    .sd_mount   = board_sd_mount,
    .network_up = board_network_up,
};

void template_platform_register(void)
{
    simplego_core_set_platform(&s_platform);
}
