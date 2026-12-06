/**
 * SimpleGo - sg_platform.h
 * What the protocol core needs from the device, and what the device tells
 * the core.
 *
 * Each device fills an sg_platform_t in its own code
 * (devices/<board>/platform/) and hands it to simplego_core_set_platform()
 * before simplego_core_init(), see docs/ADDING_NEW_DEVICE.md. The core is
 * its own component and does not link against device code: it only calls
 * what was registered. A NULL member keeps the default noted below.
 *
 * Contract beyond these functions:
 *  - NVS: the device initialises the default NVS partition (nvs_flash_init,
 *    plain or encrypted) before smp_storage_init(). The core keeps its
 *    state in the namespace "simplego".
 *  - SD card: if the device has one, sd_mount() mounts its FAT
 *    file system at SG_PLATFORM_SD_MOUNT_POINT. The chat history lives
 *    below it ("/sdcard/simplego/msgs"); without a card there is no
 *    history.
 *  - Clock: the core takes timestamps from time(). The device sets the
 *    clock (SNTP or a real-time clock); until then times are uptime.
 *  - Network: the core opens every relay connection through a transport
 *    (sg_transport.h): the built-in direct one (TCP through lwIP) or, in
 *    TOR_STRICT, the Tor transport the device registered. The device
 *    brings the network up (Wi-Fi, Wi-Fi on a companion chip, Ethernet,
 *    cellular) and reports it with network_up().
 *  - Tasks: the network task's core and stack memory are set in Kconfig
 *    (SIMPLEGO_CORE_NET_TASK_*); the app logic runs on the task that calls
 *    simplego_core_run(), which needs an internal RAM stack (NVS writes).
 *
 * Copyright (C) 2026 Sascha Dämgen, IT & MORE Systems
 * SPDX-License-Identifier: AGPL-3.0
 */
#ifndef SG_PLATFORM_H
#define SG_PLATFORM_H

#include <stdbool.h>
#include <stdint.h>
#include "sg_transport.h"

#ifdef __cplusplus
extern "C" {
#endif

/** Where the device mounts the SD card */
#define SG_PLATFORM_SD_MOUNT_POINT "/sdcard"

/*============================================================================
 * Implemented by the device
 *==========================================================================*/

typedef struct {
    /** Mount the SD card at SG_PLATFORM_SD_MOUNT_POINT. Returns 0 if
     *  mounted, -1 if there is no card or no slot. Called once by the core
     *  (smp_storage_init_sd), with the storage bus lock held.
     *  Default: -1 (no card, no history). */
    int (*sd_mount)(void);

    /** Unmount the SD card (after a successful sd_mount). */
    void (*sd_unmount)(void);

    /** Take the lock of the bus the SD card shares with other devices (the
     *  T-Deck's display). Recursive: the same task may take it again.
     *  Returns false on timeout. Default: no lock (always true). */
    bool (*storage_lock)(uint32_t timeout_ms);

    /** Release storage_lock. */
    void (*storage_unlock)(void);

    /** True while the network is up (an IP address). Read from the core's
     *  tasks before connecting to a relay. Default: always up. */
    bool (*network_up)(void);

    /** The transport mode changed (sg_transport.h, API version 1): called
     *  at step 4 of a mode change and once after simplego_core_init(), from
     *  simplego_core_load(), with the stored mode. Runs on the task that
     *  changed the mode; must not block for long. The device starts or
     *  stops its Tor component and its own direct network paths (SNTP).
     *  NULL: the device has no Tor (the T-Deck). */
    void (*transport_mode_changed)(sg_transport_mode_t mode);
} sg_platform_t;

/** Register the device's platform functions. The table is used, not
 *  copied: keep it static. Call before simplego_core_init(). */
void simplego_core_set_platform(const sg_platform_t *platform);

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
