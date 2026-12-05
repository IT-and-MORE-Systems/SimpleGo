/**
 * SimpleGo - sg_platform.h
 * What the protocol core needs from the device, and what the device tells
 * the core.
 *
 * Each device implements the sg_platform_* functions in its own code
 * (devices/<board>/platform/), see docs/ADDING_NEW_DEVICE.md.
 *
 * Contract beyond these functions:
 *  - NVS: the device initialises the default NVS partition (nvs_flash_init,
 *    plain or encrypted) before smp_storage_init(). The core keeps its
 *    state in the namespace "simplego".
 *  - SD card: if the device has one, sg_platform_sd_mount() mounts its FAT
 *    file system at SG_PLATFORM_SD_MOUNT_POINT. The chat history lives
 *    below it ("/sdcard/simplego/msgs"); without a card there is no
 *    history.
 *  - Clock: the core takes timestamps from time(). The device sets the
 *    clock (SNTP or a real-time clock); until then times are uptime.
 *  - Network: the core opens TCP sockets through lwIP. The device brings
 *    the network up (Wi-Fi, Wi-Fi on a companion chip, Ethernet, cellular)
 *    and reports it with sg_platform_network_up().
 *  - Tasks: the network task's core and stack memory are set in Kconfig
 *    (SIMPLEGO_CORE_NET_TASK_*); the app logic runs on the task that calls
 *    smp_app_run(), which needs an internal RAM stack (NVS writes).
 *
 * Copyright (C) 2026 Sascha Dämgen, IT & MORE Systems
 * SPDX-License-Identifier: AGPL-3.0
 */
#ifndef SG_PLATFORM_H
#define SG_PLATFORM_H

#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/** Where the device mounts the SD card */
#define SG_PLATFORM_SD_MOUNT_POINT "/sdcard"

/*============================================================================
 * Implemented by the device
 *==========================================================================*/

/** Mount the SD card at SG_PLATFORM_SD_MOUNT_POINT. Returns 0 if mounted,
 *  -1 if there is no card or no slot. Called once by the core
 *  (smp_storage_init_sd), with the storage bus lock held. */
int sg_platform_sd_mount(void);

/** Unmount the SD card (after a successful sg_platform_sd_mount). */
void sg_platform_sd_unmount(void);

/** Take the lock of the bus the SD card shares with other devices (the
 *  T-Deck's display). Recursive: the same task may take it again. Returns
 *  false on timeout. A device without a shared bus returns true. */
bool sg_platform_storage_lock(uint32_t timeout_ms);

/** Release sg_platform_storage_lock. */
void sg_platform_storage_unlock(void);

/** True while the network is up (an IP address). Read from the core's
 *  tasks before connecting to a relay. */
bool sg_platform_network_up(void);

/*============================================================================
 * Called by the device (implemented by the core)
 *==========================================================================*/

/** The radio of this chip is about to start (before esp_wifi_start).
 *  Until then the core's entropy source uses the SAR ADC; see
 *  smp_entropy.h. A device whose radio is on another chip (ESP32-P4)
 *  does not call these. */
void smp_entropy_rf_starting(void);

/** The radio start finished; ok is false if it failed. */
void smp_entropy_rf_started(bool ok);

#ifdef __cplusplus
}
#endif

#endif /* SG_PLATFORM_H */
