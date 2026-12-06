/**
 * SimpleGo - sg_storage.h
 * The SD card, for components next to the core (the Tor component)
 *
 * As agreed in SimpleGo Engineering Communication #002 (B2): one SD mount
 * lifecycle, owned by the core (sd_mount() through sg_platform_t); this
 * header only wraps what exists.
 *
 *  - The card is mounted at sg_storage_root() ("/sdcard") once the core
 *    mounted it (simplego_core_mount_storage); it is not unmounted while
 *    the device runs.
 *  - The messenger keeps its files under "/sdcard/simplego/"; the Tor
 *    component owns "/sdcard/simplego_tor/" alone.
 *  - sg_storage_lock() is the lock the core takes around its own SD file
 *    operations (sg_platform_t.storage_lock: on the T-Deck the display's
 *    recursive mutex, as SD and display share the SPI bus; on the ESP32-P4
 *    board no lock, as the SDMMC driver serialises its two slots). It is
 *    recursive. Hold it per file operation, never across a network
 *    operation. On the P4 the SD card shares its controller with the C6
 *    link, so long writes also cost network latency: write in moderate
 *    chunks.
 *
 * Copyright (C) 2026 Sascha Dämgen, IT & MORE Systems
 * SPDX-License-Identifier: AGPL-3.0
 */
#ifndef SG_STORAGE_H
#define SG_STORAGE_H

#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/** True once the SD card is mounted. */
bool        sg_storage_sd_mounted(void);

/** Mount point of the SD card: "/sdcard". */
const char *sg_storage_root(void);

/** Take the storage lock (recursive, the same lock the core uses). False
 *  if it was not free within timeout_ms. */
bool        sg_storage_lock(uint32_t timeout_ms);

/** Release the storage lock (after a successful sg_storage_lock). */
void        sg_storage_unlock(void);

#ifdef __cplusplus
}
#endif

#endif /* SG_STORAGE_H */
