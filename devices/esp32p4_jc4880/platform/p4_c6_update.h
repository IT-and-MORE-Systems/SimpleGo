/**
 * SimpleGo - p4_c6_update.h
 * Updates the ESP32-C6's esp_hosted firmware from the P4's "c6_fw" partition
 *
 * Copyright (C) 2026 Sascha Dämgen, IT & MORE Systems
 * SPDX-License-Identifier: AGPL-3.0
 */
#ifndef P4_C6_UPDATE_H
#define P4_C6_UPDATE_H

/** After p4_wifi_link_init and nvs_flash_init: if the C6 runs another
 *  esp_hosted version than the host, send it the image from "c6_fw" and
 *  restart the P4. Returns when nothing is to be done or the update
 *  cannot run (the C6 keeps its firmware). */
void p4_c6_update_check(void);

#endif /* P4_C6_UPDATE_H */
