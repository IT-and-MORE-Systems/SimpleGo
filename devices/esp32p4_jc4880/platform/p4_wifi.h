/**
 * SimpleGo - p4_wifi.h
 * Wi-Fi of the ESP32-P4 JC4880 board through the ESP32-C6 (esp_hosted)
 *
 * Copyright (C) 2026 Sascha Dämgen, IT & MORE Systems
 * SPDX-License-Identifier: AGPL-3.0
 */
#ifndef P4_WIFI_H
#define P4_WIFI_H

#include <stdbool.h>
#include <stdint.h>
#include "esp_err.h"

/** netif, default event loop, the esp_hosted link and the C6 version.
 *  ESP_FAIL if the C6 does not answer. */
esp_err_t p4_wifi_link_init(void);

/** The C6's esp_hosted version, if p4_wifi_link_init read it. */
bool p4_wifi_cp_version(uint32_t *major, uint32_t *minor, uint32_t *patch);

/** Station on the configured network; connects and reconnects by itself. */
esp_err_t p4_wifi_start(void);

/** True while the station has an IP address (the core's network_up). */
bool p4_wifi_is_up(void);

/** Drop the association once (test builds); it reconnects by itself. */
void p4_wifi_force_disconnect(void);

#endif /* P4_WIFI_H */
