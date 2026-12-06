/**
 * SimpleGo - core_platform.c
 * The platform functions the device registered (sg_platform.h), with the
 * defaults for those it left out.
 *
 * Copyright (C) 2026 Sascha Dämgen, IT & MORE Systems
 * SPDX-License-Identifier: AGPL-3.0
 */

#include "core_platform.h"

#include <stddef.h>

static const sg_platform_t *s_platform = NULL;

void simplego_core_set_platform(const sg_platform_t *platform)
{
    s_platform = platform;
}

int sg_platform_sd_mount(void)
{
    return (s_platform && s_platform->sd_mount) ? s_platform->sd_mount() : -1;
}

void sg_platform_sd_unmount(void)
{
    if (s_platform && s_platform->sd_unmount) s_platform->sd_unmount();
}

bool sg_platform_storage_lock(uint32_t timeout_ms)
{
    return (s_platform && s_platform->storage_lock) ? s_platform->storage_lock(timeout_ms) : true;
}

void sg_platform_storage_unlock(void)
{
    if (s_platform && s_platform->storage_unlock) s_platform->storage_unlock();
}

bool sg_platform_network_up(void)
{
    return (s_platform && s_platform->network_up) ? s_platform->network_up() : true;
}

void sg_platform_transport_mode_changed(sg_transport_mode_t mode)
{
    if (s_platform && s_platform->transport_mode_changed) s_platform->transport_mode_changed(mode);
}
