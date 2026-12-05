/**
 * SimpleGo - p4_wifi.c
 * Wi-Fi of the ESP32-P4 JC4880 board: the radio is the ESP32-C6 on SDMMC
 * slot 1 (SDIO, 4-bit, 40 MHz, reset on GPIO 54), driven by esp_hosted.
 * ESP-IDF 6.1 routes the esp_wifi_* calls to it.
 *
 * The network state the core reads (sg_platform network_up) comes from
 * the IP events: up on IP_EVENT_STA_GOT_IP, down on a disconnect or
 * IP_EVENT_STA_LOST_IP. A disconnect is retried at once three times,
 * then every 5 s, for as long as the device runs.
 *
 * No radio runs on the P4 itself, so smp_entropy_rf_starting/_started
 * are not called: the core keeps reading the P4's own entropy source
 * (see smp_entropy.h).
 *
 * The network comes from CONFIG_SIMPLEGO_WIFI_SSID/PASSWORD, set by a
 * local overlay (tools/wifi_local_config.py); nothing is stored on the
 * C6 (WIFI_STORAGE_RAM). Neither name nor password is logged.
 *
 * Copyright (C) 2026 Sascha Dämgen, IT & MORE Systems
 * SPDX-License-Identifier: AGPL-3.0
 */
#include "p4_wifi.h"

#include <string.h>
#include <inttypes.h>
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "esp_log.h"
#include "esp_event.h"
#include "esp_netif.h"
#include "esp_netif_sntp.h"
#include "esp_timer.h"
#include "esp_wifi.h"
#include "esp_hosted.h"
#include "esp_hosted_host_fw_ver.h"

static const char *TAG = "P4_WIFI";

#define RETRY_FAST      3
#define RETRY_PAUSE_US  (5 * 1000 * 1000)

static volatile bool s_up;
static volatile bool s_started;
static unsigned s_fail_streak;
static esp_timer_handle_t s_retry_timer;
static int64_t s_t_connect_us;          /* last connect call */
static int64_t s_t_down_us;             /* last disconnect event */
static unsigned s_got_ip_count;
static bool s_sntp_started;
static esp_hosted_coprocessor_fwver_t s_cp_ver;
static bool s_cp_ver_ok;

bool p4_wifi_is_up(void)
{
    return s_up;
}

static void connect_now(void)
{
    s_t_connect_us = esp_timer_get_time();
    esp_err_t err = esp_wifi_connect();
    if (err != ESP_OK && err != ESP_ERR_WIFI_CONN)
        ESP_LOGW(TAG, "connect: %s", esp_err_to_name(err));
}

static void retry_cb(void *arg)
{
    (void)arg;
    if (s_started && !s_up) connect_now();
}

static void start_sntp(void)
{
    if (s_sntp_started) return;
    s_sntp_started = true;
    esp_sntp_config_t cfg = ESP_NETIF_SNTP_DEFAULT_CONFIG("pool.ntp.org");
    cfg.start = true;
    esp_err_t err = esp_netif_sntp_init(&cfg);
    ESP_LOGI(TAG, "SNTP (pool.ntp.org): %s", esp_err_to_name(err));
}

static void on_event(void *arg, esp_event_base_t base, int32_t id, void *data)
{
    (void)arg;
    if (base == WIFI_EVENT && id == WIFI_EVENT_STA_START) {
        connect_now();
    } else if (base == WIFI_EVENT && id == WIFI_EVENT_STA_CONNECTED) {
        const wifi_event_sta_connected_t *e = data;
        ESP_LOGI(TAG, "associated: channel %d, authmode %d, %lld ms after connect",
                 e->channel, e->authmode, (esp_timer_get_time() - s_t_connect_us) / 1000);
    } else if (base == WIFI_EVENT && id == WIFI_EVENT_STA_DISCONNECTED) {
        const wifi_event_sta_disconnected_t *e = data;
        bool was_up = s_up;
        s_up = false;
        if (was_up) s_t_down_us = esp_timer_get_time();
        ESP_LOGW(TAG, "network down: disconnected, reason %d, rssi %d", e->reason, e->rssi);
        if (!s_started) return;
        if (++s_fail_streak <= RETRY_FAST) {
            connect_now();
        } else {
            esp_timer_stop(s_retry_timer);
            esp_timer_start_once(s_retry_timer, RETRY_PAUSE_US);
        }
    } else if (base == IP_EVENT && id == IP_EVENT_STA_GOT_IP) {
        const ip_event_got_ip_t *e = data;
        s_fail_streak = 0;
        s_got_ip_count++;
        s_up = true;
        int64_t now = esp_timer_get_time();
        ESP_LOGI(TAG, "network up: " IPSTR ", %lld ms after connect, %lld ms after boot",
                 IP2STR(&e->ip_info.ip), (now - s_t_connect_us) / 1000, now / 1000);
        if (s_t_down_us) {
            ESP_LOGI(TAG, "network back %lld ms after it went down", (now - s_t_down_us) / 1000);
            s_t_down_us = 0;
        }
        start_sntp();
    } else if (base == IP_EVENT && id == IP_EVENT_STA_LOST_IP) {
        if (s_up) s_t_down_us = esp_timer_get_time();
        s_up = false;
        ESP_LOGW(TAG, "network down: lost IP");
    }
}

/* esp_hosted brings the SDIO link up in a constructor before app_main;
 * connect (idempotent) and ask the C6 for its version. */
static void read_cp_version(void)
{
    int rc = esp_hosted_connect_to_slave();
    if (rc != 0) ESP_LOGW(TAG, "esp_hosted_connect_to_slave: %d", rc);
    for (int i = 0; i < 50 && !s_cp_ver_ok; i++) {
        s_cp_ver_ok = esp_hosted_get_coprocessor_fwversion(&s_cp_ver) == ESP_OK;
        if (!s_cp_ver_ok) vTaskDelay(pdMS_TO_TICKS(200));
    }
    if (s_cp_ver_ok) {
        ESP_LOGI(TAG, "esp_hosted: host %d.%d.%d, ESP32-C6 %" PRIu32 ".%" PRIu32 ".%" PRIu32,
                 ESP_HOSTED_VERSION_MAJOR_1, ESP_HOSTED_VERSION_MINOR_1, ESP_HOSTED_VERSION_PATCH_1,
                 s_cp_ver.major1, s_cp_ver.minor1, s_cp_ver.patch1);
    } else {
        ESP_LOGE(TAG, "esp_hosted: host %d.%d.%d, ESP32-C6 version not readable",
                 ESP_HOSTED_VERSION_MAJOR_1, ESP_HOSTED_VERSION_MINOR_1, ESP_HOSTED_VERSION_PATCH_1);
    }
}

bool p4_wifi_cp_version(uint32_t *major, uint32_t *minor, uint32_t *patch)
{
    if (!s_cp_ver_ok) return false;
    *major = s_cp_ver.major1;
    *minor = s_cp_ver.minor1;
    *patch = s_cp_ver.patch1;
    return true;
}

esp_err_t p4_wifi_link_init(void)
{
    esp_err_t err = esp_netif_init();
    if (err != ESP_OK) return err;
    err = esp_event_loop_create_default();
    if (err != ESP_OK && err != ESP_ERR_INVALID_STATE) return err;
    /* esp_hosted logs the network name with every set_config and
     * disconnect at info level, and every Wi-Fi event: warnings only */
    esp_log_level_set("eh_wifi", ESP_LOG_WARN);
    read_cp_version();
    return s_cp_ver_ok ? ESP_OK : ESP_FAIL;
}

esp_err_t p4_wifi_start(void)
{
    if (strlen(CONFIG_SIMPLEGO_WIFI_SSID) == 0) {
        ESP_LOGE(TAG, "no Wi-Fi network configured (CONFIG_SIMPLEGO_WIFI_SSID, see tools/wifi_local_config.py)");
        return ESP_ERR_INVALID_STATE;
    }
    const esp_timer_create_args_t ta = { .callback = retry_cb, .name = "wifi_retry" };
    esp_err_t err = esp_timer_create(&ta, &s_retry_timer);
    if (err != ESP_OK) return err;

    esp_netif_create_default_wifi_sta();
    wifi_init_config_t cfg = WIFI_INIT_CONFIG_DEFAULT();
    err = esp_wifi_init(&cfg);
    if (err != ESP_OK) return err;
    esp_event_handler_register(WIFI_EVENT, ESP_EVENT_ANY_ID, on_event, NULL);
    esp_event_handler_register(IP_EVENT, IP_EVENT_STA_GOT_IP, on_event, NULL);
    esp_event_handler_register(IP_EVENT, IP_EVENT_STA_LOST_IP, on_event, NULL);

    err = esp_wifi_set_storage(WIFI_STORAGE_RAM);
    if (err == ESP_OK) err = esp_wifi_set_mode(WIFI_MODE_STA);
    if (err != ESP_OK) return err;

    wifi_config_t wc = {0};
    strncpy((char *)wc.sta.ssid, CONFIG_SIMPLEGO_WIFI_SSID, sizeof(wc.sta.ssid));
    strncpy((char *)wc.sta.password, CONFIG_SIMPLEGO_WIFI_PASSWORD, sizeof(wc.sta.password));
    wc.sta.threshold.authmode = WIFI_AUTH_WPA2_PSK;     /* no open, WEP or WPA networks */
    wc.sta.pmf_cfg.capable = true;
    wc.sta.sae_pwe_h2e = WPA3_SAE_PWE_BOTH;
    wc.sta.scan_method = WIFI_ALL_CHANNEL_SCAN;
    wc.sta.sort_method = WIFI_CONNECT_AP_BY_SIGNAL;
    err = esp_wifi_set_config(WIFI_IF_STA, &wc);
    memset(&wc, 0, sizeof(wc));
    if (err != ESP_OK) return err;

    s_started = true;
    err = esp_wifi_start();
    ESP_LOGI(TAG, "Wi-Fi start: %s", esp_err_to_name(err));
    return err;
}

void p4_wifi_force_disconnect(void)
{
    ESP_LOGW(TAG, "forced disconnect (test)");
    esp_wifi_disconnect();
}
