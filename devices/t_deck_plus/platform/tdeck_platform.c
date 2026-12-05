/**
 * SimpleGo - tdeck_platform.c
 * The platform interface of the core (sg_platform.h) on the LilyGo T-Deck
 * Plus: SD card on the display's SPI bus, the LVGL mutex as the bus lock,
 * Wi-Fi from the built-in radio (wifi_manager).
 *
 * Copyright (C) 2026 Sascha Dämgen, IT & MORE Systems
 * SPDX-License-Identifier: AGPL-3.0
 */

#include "tdeck_platform.h"
#include "simplego_core.h"
#include "sg_platform.h"

#include <stdio.h>
#include "esp_log.h"
#include "esp_vfs_fat.h"
#include "driver/gpio.h"
#include "driver/sdspi_host.h"
#include "driver/spi_common.h"
#include "sdmmc_cmd.h"

#include "tdeck_lvgl.h"
#include "wifi_manager.h"

static const char *TAG = "SMP_STOR";

// T-Deck shares SPI2_HOST with display (SCLK=40, MOSI=41, MISO=38)
// Display CS = GPIO 12, SD card needs its OWN CS pin
#define SD_PIN_CS       GPIO_NUM_39
#define SD_SPI_HOST     SPI2_HOST       // Same bus as display - DO NOT re-initialize!
#define LORA_PIN_CS     GPIO_NUM_9

static sdmmc_card_t *s_card = NULL;

static int tdeck_sd_mount(void)
{
    // Deactivate LoRa CS to free SPI bus for SD card
    gpio_set_direction(LORA_PIN_CS, GPIO_MODE_OUTPUT);
    gpio_set_level(LORA_PIN_CS, 1);  // HIGH = deselected

    esp_vfs_fat_sdmmc_mount_config_t mount_config = {
        .format_if_mount_failed = false,
        .max_files = 5,
        .allocation_unit_size = 16 * 1024
    };

    // Use existing SPI bus from display - DO NOT call spi_bus_initialize()!
    // Display already initialized SPI2_HOST with SCLK=40, MOSI=41, MISO=38
    sdmmc_host_t host = SDSPI_HOST_DEFAULT();
    host.slot = SD_SPI_HOST;

    sdspi_device_config_t slot_config = SDSPI_DEVICE_CONFIG_DEFAULT();
    slot_config.gpio_cs = SD_PIN_CS;
    slot_config.host_id = SD_SPI_HOST;

    esp_err_t ret = esp_vfs_fat_sdspi_mount(SG_PLATFORM_SD_MOUNT_POINT, &host,
                                            &slot_config, &mount_config, &s_card);
    if (ret != ESP_OK) {
        ESP_LOGW(TAG, "SD card not available: %s", esp_err_to_name(ret));
        s_card = NULL;
        return -1;
    }
    sdmmc_card_print_info(stdout, s_card);
    return 0;
}

static void tdeck_sd_unmount(void)
{
    if (s_card) {
        esp_vfs_fat_sdcard_unmount(SG_PLATFORM_SD_MOUNT_POINT, s_card);
        s_card = NULL;
    }
}

/* The SD card and the display share SPI2: the LVGL mutex (recursive) is
 * the bus lock (Session 37b). */
static bool tdeck_storage_lock(uint32_t timeout_ms)
{
    return tdeck_lvgl_lock(timeout_ms);
}

static void tdeck_storage_unlock(void)
{
    tdeck_lvgl_unlock();
}

static bool tdeck_network_up(void)
{
    return wifi_connected;
}

static const sg_platform_t s_tdeck_platform = {
    .sd_mount       = tdeck_sd_mount,
    .sd_unmount     = tdeck_sd_unmount,
    .storage_lock   = tdeck_storage_lock,
    .storage_unlock = tdeck_storage_unlock,
    .network_up     = tdeck_network_up,
};

void tdeck_platform_register(void)
{
    simplego_core_set_platform(&s_tdeck_platform);
}
