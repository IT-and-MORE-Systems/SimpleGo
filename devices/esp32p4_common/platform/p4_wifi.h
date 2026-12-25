/**
 * SimpleGo - p4_wifi.h
 * Wi-Fi of the ESP32-P4 boards through the ESP32-C6 (esp_hosted)
 *
 * The network to use is stored in NVS (namespace "p4wifi", plain NVS like
 * the rest of the board until the Vault step). The first start chooses it
 * on the screen (p4_wifi_scan, p4_wifi_join). The git-ignored Kconfig
 * overlay (tools/wifi_local_config.py) is never joined by itself: test
 * builds let the test hook type its password into the password field,
 * so the password does not cross the serial line.
 *
 * Copyright (C) 2026 Sascha Dämgen, IT & MORE Systems
 * SPDX-License-Identifier: AGPL-3.0
 */
#ifndef P4_WIFI_H
#define P4_WIFI_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include "esp_err.h"

/** netif, default event loop, the esp_hosted link and the C6 version.
 *  ESP_FAIL if the link does not come up; a C6 that reports no version
 *  (older than 2.6) is not a failure. */
esp_err_t p4_wifi_link_init(void);

/** The C6's esp_hosted version, if p4_wifi_link_init read it. */
bool p4_wifi_cp_version(uint32_t *major, uint32_t *minor, uint32_t *patch);

/** Station mode; connects (and reconnects by itself) to the stored network
 *  if there is one. Scanning and joining work from then on. */
esp_err_t p4_wifi_start(void);

/** The lock (Phone 15b): disconnect, no reconnects, SNTP off, a join in
 *  progress dropped; until p4_wifi_start connects again. Blocks until the
 *  Wi-Fi event task did it (at most about 3 s). */
void p4_wifi_stop(void);

/** True while the station has an IP address (the core's network_up). */
bool p4_wifi_is_up(void);

/** Allow SNTP (DIRECT) or stop and forbid it (TOR_STRICT). Off until the
 *  first call; it starts once allowed and the network is up. Any task. */
void p4_wifi_sntp_allow(bool allow);

/** True if a network is stored. */
bool p4_wifi_has_network(void);

/** Name of the stored network ("" if none). */
void p4_wifi_network_name(char *out, size_t cap);

/** One network of a scan */
typedef struct {
    char ssid[33];
    int8_t rssi;
    bool open;          /* no password */
} p4_wifi_ap_t;

/** Scan (blocks about 2 to 4 s; not on the UI task). Networks with a name,
 *  each name once with its strongest signal, sorted by signal. Networks
 *  the device does not join (WEP, WPA without WPA2) are left out. */
esp_err_t p4_wifi_scan(p4_wifi_ap_t *out, int max, int *count);

typedef enum {
    P4_WIFI_JOIN_OK = 0,            /* associated and got an address */
    P4_WIFI_JOIN_WRONG_PASSWORD,    /* the network refused the password */
    P4_WIFI_JOIN_NOT_FOUND,         /* the network was not found */
    P4_WIFI_JOIN_FAILED,            /* any other failure or no address */
} p4_wifi_join_result_t;

typedef void (*p4_wifi_join_cb_t)(p4_wifi_join_result_t result, void *ctx);

/** Join a network (password "" for an open one). On success it is stored
 *  in NVS and used at every start; on failure the stored network (if any)
 *  is used again. done is called once, on the Wi-Fi event task. The
 *  password is copied and wiped; it is never logged. ESP_ERR_INVALID_STATE
 *  if a join is already running. */
esp_err_t p4_wifi_join(const char *ssid, const char *password, p4_wifi_join_cb_t done, void *ctx);

/** Signal of the current network, while it is up (asks the C6). */
bool p4_wifi_rssi(int8_t *rssi);

/** Drop the association once (test builds); it reconnects by itself. */
void p4_wifi_force_disconnect(void);

/** Test builds: the default network of the Kconfig overlay ("" if none).
 *  Lets a test type the password without it crossing the serial line. */
const char *p4_wifi_test_default_ssid(void);
const char *p4_wifi_test_default_password(void);

#endif /* P4_WIFI_H */
