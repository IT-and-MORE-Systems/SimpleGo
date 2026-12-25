/**
 * SimpleGo - p4_platform.c
 * The platform interface of the core (sg_platform.h) on the ESP32-P4
 * The P4 boards: the SD card on SDMMC slot 0 and the network state of the
 * Wi-Fi link through the ESP32-C6 (p4_wifi.c).
 *
 * The SD card shares the SDMMC controller with the ESP32-C6 link
 * (esp_hosted, slot 1). Only slot 0 is ever released: ESP-IDF's
 * SDMMC_HOST_DEFAULT() deinitialises a single slot (sdmmc_host_deinit_slot),
 * and sdmmc_host_init() returns the controller esp_hosted already created.
 * Tearing down the controller (sdmmc_host_deinit) crashed esp_hosted in
 * Phone 09. The driver serialises the two slots, so the core needs no bus
 * lock (storage_lock stays at its default).
 *
 * Copyright (C) 2026 Sascha Dämgen, IT & MORE Systems
 * SPDX-License-Identifier: AGPL-3.0
 */
#include "p4_platform.h"
#include "p4_board.h"
#include "p4_wifi.h"
#include "p4_tor.h"
#include "simplego_core.h"
#include "sg_platform.h"

#include <stdio.h>
#include "esp_log.h"
#include "esp_vfs_fat.h"
#include "driver/sdmmc_host.h"
#include "sdmmc_cmd.h"
#include "sd_pwr_ctrl_by_on_chip_ldo.h"

static const char *TAG = "P4_SD";
static const char *TAG_TR = "P4_TRANSPORT";

static sdmmc_card_t *s_card;
static sd_pwr_ctrl_handle_t s_pwr;

static int p4_sd_mount(void)
{
    /* the core mounts again after a lock without a restart (Phone 15b):
     * the card stays mounted, it holds only sealed files */
    if (s_card) return 0;
    if (!s_pwr) {
        const sd_pwr_ctrl_ldo_config_t ldo = { .ldo_chan_id = P4_LDO_SD_CHAN };
        esp_err_t err = sd_pwr_ctrl_new_on_chip_ldo(&ldo, &s_pwr);
        if (err != ESP_OK) {
            ESP_LOGW(TAG, "SD power (LDO %d): %s", P4_LDO_SD_CHAN, esp_err_to_name(err));
            s_pwr = NULL;
            return -1;
        }
    }

    sdmmc_host_t host = SDMMC_HOST_DEFAULT();   /* deinit_p: this slot only */
    host.slot = SDMMC_HOST_SLOT_0;
    host.max_freq_khz = SDMMC_FREQ_HIGHSPEED;
    host.pwr_ctrl_handle = s_pwr;

    sdmmc_slot_config_t slot = SDMMC_SLOT_CONFIG_DEFAULT();
    slot.width = 4;
    slot.clk = P4_PIN_SD_CLK;
    slot.cmd = P4_PIN_SD_CMD;
    slot.d0 = P4_PIN_SD_D0;
    slot.d1 = P4_PIN_SD_D1;
    slot.d2 = P4_PIN_SD_D2;
    slot.d3 = P4_PIN_SD_D3;

    const esp_vfs_fat_sdmmc_mount_config_t mount = {
        .format_if_mount_failed = false,
        .max_files = 5,
        .allocation_unit_size = 16 * 1024,
    };
    esp_err_t err = esp_vfs_fat_sdmmc_mount(SG_PLATFORM_SD_MOUNT_POINT, &host, &slot, &mount, &s_card);
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "SD card not available: %s", esp_err_to_name(err));
        s_card = NULL;
        return -1;
    }
    // log-ok: the card's product name from its CID register
    ESP_LOGI(TAG, "SD card '%s', %llu MB, %d-bit, %d kHz, mounted at %s",
             s_card->cid.name,
             (unsigned long long)s_card->csd.capacity * s_card->csd.sector_size / (1024 * 1024),
             1 << s_card->log_bus_width, s_card->real_freq_khz, SG_PLATFORM_SD_MOUNT_POINT);
    return 0;
}

static void p4_sd_unmount(void)
{
    if (s_card) {
        esp_vfs_fat_sdcard_unmount(SG_PLATFORM_SD_MOUNT_POINT, s_card);
        s_card = NULL;
    }
}

/* Step 4 of a mode change, and once after the core read the stored mode.
 * SNTP is the only direct traffic of the device's own that the mode
 * decides; Phone 19t: TOR_STRICT starts the Tor component (if the image
 * has it), DIRECT stops it. */
static void p4_transport_mode_changed(sg_transport_mode_t mode)
{
    const bool strict = mode == SG_TRANSPORT_TOR_STRICT;
    ESP_LOGI(TAG_TR, "transport mode %s: SNTP %s", strict ? "TOR_STRICT" : "DIRECT",
             strict ? "off" : "allowed");
    p4_wifi_sntp_allow(!strict);
    p4_tor_mode(strict);
}

#if CONFIG_SIMPLEGO_TEST_SERIAL_BY_DEVICE
/* Phone 19i, test builds: during the simulated Tor start the core sees no
 * network, as it opens no relay connection before a real Tor is ready
 * (TOR_STRICT); so the simulator shows what the start really holds */
static bool p4_net_up(void)
{
    return p4_wifi_is_up() && !p4_torsim_holds_relay();
}
#define P4_NET_UP p4_net_up
#else
#define P4_NET_UP p4_wifi_is_up
#endif

static const sg_platform_t s_p4_platform = {
    .sd_mount   = p4_sd_mount,
    .sd_unmount = p4_sd_unmount,
    .network_up = P4_NET_UP,
    .transport_mode_changed = p4_transport_mode_changed,
};

void p4_platform_register(void)
{
    simplego_core_set_platform(&s_p4_platform);
}
