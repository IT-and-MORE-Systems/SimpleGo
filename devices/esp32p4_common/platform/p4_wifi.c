/**
 * SimpleGo - p4_wifi.c
 * Wi-Fi of the ESP32-P4 boards: the radio is the ESP32-C6 on SDMMC
 * slot 1 (SDIO, 4-bit, 40 MHz, reset on GPIO 54), driven by esp_hosted.
 * ESP-IDF 6.1 routes the esp_wifi_* calls to it.
 *
 * The network state the core reads (sg_platform network_up) comes from
 * the IP events: up on IP_EVENT_STA_GOT_IP, down on a disconnect or
 * IP_EVENT_STA_LOST_IP. A disconnect of the stored network is retried at
 * once three times, then every 5 s, for as long as the device runs.
 *
 * Joining a new network (p4_wifi_join) runs as a small state machine on
 * the default event task, like every Wi-Fi event: the request, the retry
 * and the join timeout are posted to it as P4_WIFI_EVENT, so no lock is
 * needed. The new network is stored in NVS only once it gave an address.
 *
 * No radio runs on the P4 itself, so smp_entropy_rf_starting/_started
 * are not called: the core keeps reading the P4's own entropy source
 * (see smp_entropy.h).
 *
 * SNTP runs only while allowed (p4_wifi_sntp_allow, from the core's
 * transport mode: never in TOR_STRICT, where nothing may leave the device
 * outside Tor). It starts once allowed and the network is up, and is
 * stopped when the permission is withdrawn.
 *
 * Nothing is stored on the C6 (WIFI_STORAGE_RAM). Neither name nor
 * password is logged.
 *
 * Copyright (C) 2026 Sascha Dämgen, IT & MORE Systems
 * SPDX-License-Identifier: AGPL-3.0
 */
#include "p4_wifi.h"
#include "p4_tor.h"

#include <string.h>
#include <stdlib.h>
#include <inttypes.h>
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "freertos/semphr.h"
#include "esp_log.h"
#include "esp_event.h"
#include "esp_netif.h"
#include "esp_netif_sntp.h"
#include "esp_timer.h"
#include "esp_wifi.h"
#include "esp_hosted.h"
#include "esp_hosted_host_fw_ver.h"
#include "nvs.h"
#include "sodium.h"
#include "sg_time.h"

static const char *TAG = "P4_WIFI";

#define NVS_NS          "p4wifi"
#define NVS_SSID        "ssid"
#define NVS_PASS        "pass"

#define RETRY_FAST      3
#define RETRY_PAUSE_US  (5 * 1000 * 1000)
#define JOIN_TRIES      2                   /* connect attempts of one join */
#define JOIN_TIMEOUT_US (25 * 1000 * 1000)
#define SCAN_MAX_RAW    40

ESP_EVENT_DEFINE_BASE(P4_WIFI_EVENT);
enum { EV_JOIN, EV_RETRY, EV_JOIN_TIMEOUT, EV_STOP, EV_RESUME };

static volatile bool s_up;
static volatile bool s_started;
static bool s_inited;                   /* esp_wifi_init done (once per boot) */
static SemaphoreHandle_t s_stopped;     /* EV_STOP handled */
static volatile bool s_scanning;
static bool s_have;                     /* a network is set on the C6 */
static unsigned s_fail_streak;
static esp_timer_handle_t s_retry_timer;
static esp_timer_handle_t s_join_timer;
static int64_t s_t_connect_us;          /* last connect call */
static int64_t s_t_down_us;             /* last disconnect event */
static bool s_sntp_started;
static bool s_sntp_allowed;             /* off until the core's mode is known */
static SemaphoreHandle_t s_sntp_mu;     /* start (event task) vs. allow (any task) */
static StaticSemaphore_t s_sntp_mu_buf;
static esp_hosted_coprocessor_fwver_t s_cp_ver;
static bool s_cp_ver_ok;
static SemaphoreHandle_t s_scan_done;
static char s_name[33];                 /* stored network, for the UI */

/* The join in progress (event task only, after the request) */
static volatile bool s_join_busy;
static bool s_join_active;
static int s_join_tries;
static p4_wifi_join_result_t s_join_last;
static char s_join_ssid[33];
static char s_join_pass[65];
static p4_wifi_join_cb_t s_join_cb;
static void *s_join_ctx;

bool p4_wifi_is_up(void)
{
    return s_up;
}

/* ---- NVS ---- */

static bool nvs_read_network(char *ssid, size_t ssid_cap, char *pass, size_t pass_cap)
{
    nvs_handle_t h;
    if (nvs_open(NVS_NS, NVS_READONLY, &h) != ESP_OK) return false;
    size_t n1 = ssid_cap, n2 = pass_cap;
    bool ok = nvs_get_str(h, NVS_SSID, ssid, &n1) == ESP_OK && ssid[0];
    if (ok && nvs_get_str(h, NVS_PASS, pass, &n2) != ESP_OK) pass[0] = '\0';
    nvs_close(h);
    return ok;
}

static esp_err_t nvs_write_network(const char *ssid, const char *pass)
{
    nvs_handle_t h;
    esp_err_t err = nvs_open(NVS_NS, NVS_READWRITE, &h);
    if (err != ESP_OK) return err;
    err = nvs_set_str(h, NVS_SSID, ssid);
    if (err == ESP_OK) err = nvs_set_str(h, NVS_PASS, pass);
    if (err == ESP_OK) err = nvs_commit(h);
    nvs_close(h);
    return err;
}

/* The stored network's name before p4_wifi_start has read it (the UI
 * starts first). The password is read along and wiped at once. */
static void name_load(void)
{
    if (s_name[0]) return;
    char ssid[33] = {0}, pass[65] = {0};
    if (nvs_read_network(ssid, sizeof(ssid), pass, sizeof(pass))) snprintf(s_name, sizeof(s_name), "%s", ssid);
    sodium_memzero(pass, sizeof(pass));
}

bool p4_wifi_has_network(void)
{
    name_load();
    return s_name[0] != '\0';
}

void p4_wifi_network_name(char *out, size_t cap)
{
    if (!out || !cap) return;
    name_load();
    strncpy(out, s_name, cap - 1);
    out[cap - 1] = '\0';
}

const char *p4_wifi_test_default_ssid(void)
{
    return CONFIG_SIMPLEGO_WIFI_SSID;
}

const char *p4_wifi_test_default_password(void)
{
    return CONFIG_SIMPLEGO_WIFI_PASSWORD;
}

/* ---- connecting ---- */

/* Set a network on the C6. An empty password means an open network: the
 * threshold then allows open; otherwise WPA2 or better, as before. */
static esp_err_t apply_network(const char *ssid, const char *pass)
{
    wifi_config_t wc = {0};
    /* both fields may be full without a terminating zero */
    memcpy(wc.sta.ssid, ssid, strnlen(ssid, sizeof(wc.sta.ssid)));
    memcpy(wc.sta.password, pass, strnlen(pass, sizeof(wc.sta.password)));
    wc.sta.threshold.authmode = pass[0] ? WIFI_AUTH_WPA2_PSK : WIFI_AUTH_OPEN;
    wc.sta.pmf_cfg.capable = true;
    wc.sta.sae_pwe_h2e = WPA3_SAE_PWE_BOTH;
    wc.sta.scan_method = WIFI_ALL_CHANNEL_SCAN;
    wc.sta.sort_method = WIFI_CONNECT_AP_BY_SIGNAL;
    esp_err_t err = esp_wifi_set_config(WIFI_IF_STA, &wc);
    sodium_memzero(&wc, sizeof(wc));
    return err;
}

static void connect_now(void)
{
    if (s_scanning) return;               /* the scan's end connects again */
    s_t_connect_us = esp_timer_get_time();
    esp_err_t err = esp_wifi_connect();
    if (err != ESP_OK && err != ESP_ERR_WIFI_CONN)
        ESP_LOGW(TAG, "connect: %s", esp_err_to_name(err));
}

static void post(int32_t id)
{
    esp_event_post(P4_WIFI_EVENT, id, NULL, 0, 0);
}

static void retry_cb(void *arg)
{
    (void)arg;
    post(EV_RETRY);
}

static void join_timer_cb(void *arg)
{
    (void)arg;
    post(EV_JOIN_TIMEOUT);
}

/* SNTP set the clock: tell the core where it came from (sg_time.h) */
static void sntp_synced(struct timeval *tv)
{
    sg_time_set(tv->tv_sec, SG_TIME_SRC_NETWORK);
}

/* Caller holds s_sntp_mu */
static void start_sntp_locked(void)
{
    if (s_sntp_started || !s_sntp_allowed) return;
    s_sntp_started = true;
    esp_sntp_config_t cfg = ESP_NETIF_SNTP_DEFAULT_CONFIG("pool.ntp.org");
    cfg.start = true;
    cfg.sync_cb = sntp_synced;
    esp_err_t err = esp_netif_sntp_init(&cfg);
    ESP_LOGI(TAG, "SNTP (pool.ntp.org): %s", esp_err_to_name(err));
}

static void start_sntp(void)
{
    if (!s_sntp_mu) return;
    xSemaphoreTake(s_sntp_mu, portMAX_DELAY);
    start_sntp_locked();
    xSemaphoreGive(s_sntp_mu);
}

void p4_wifi_sntp_allow(bool allow)
{
    if (!s_sntp_mu) {
        s_sntp_allowed = allow;                 /* no link: nothing runs */
        return;
    }
    xSemaphoreTake(s_sntp_mu, portMAX_DELAY);
    s_sntp_allowed = allow;
    if (allow) {
        if (s_up) start_sntp_locked();
    } else if (s_sntp_started) {
        esp_netif_sntp_deinit();
        s_sntp_started = false;
        ESP_LOGI(TAG, "SNTP stopped");
    }
    xSemaphoreGive(s_sntp_mu);
}

/* ---- joining ---- */

static void join_wipe(void)
{
    sodium_memzero(s_join_ssid, sizeof(s_join_ssid));
    sodium_memzero(s_join_pass, sizeof(s_join_pass));
}

/* End of a join: call back, and on failure go back to the stored network */
static void join_finish(p4_wifi_join_result_t r)
{
    esp_timer_stop(s_join_timer);
    s_join_active = false;
    if (r == P4_WIFI_JOIN_OK) {
        esp_err_t err = nvs_write_network(s_join_ssid, s_join_pass);
        if (err != ESP_OK) ESP_LOGE(TAG, "storing the network: %s", esp_err_to_name(err));
        snprintf(s_name, sizeof(s_name), "%s", s_join_ssid);
        s_have = true;
        ESP_LOGI(TAG, "join: ok, network stored");
    } else {
        static const char *const why[] = { "ok", "wrong password", "not found", "failed" };
        ESP_LOGW(TAG, "join: %s", why[r]);
        esp_wifi_disconnect();
        char ssid[33] = {0}, pass[65] = {0};
        s_have = nvs_read_network(ssid, sizeof(ssid), pass, sizeof(pass)) &&
                 apply_network(ssid, pass) == ESP_OK;
        sodium_memzero(pass, sizeof(pass));
        s_fail_streak = 0;
        if (s_have) connect_now();
    }
    join_wipe();
    p4_wifi_join_cb_t cb = s_join_cb;
    void *ctx = s_join_ctx;
    s_join_cb = NULL;
    s_join_busy = false;
    if (cb) cb(r, ctx);
}

static p4_wifi_join_result_t reason_to_result(uint8_t reason)
{
    switch (reason) {
    case WIFI_REASON_AUTH_FAIL:
    case WIFI_REASON_4WAY_HANDSHAKE_TIMEOUT:
    case WIFI_REASON_HANDSHAKE_TIMEOUT:
    case WIFI_REASON_MIC_FAILURE:
        return P4_WIFI_JOIN_WRONG_PASSWORD;
    case WIFI_REASON_NO_AP_FOUND:
    case WIFI_REASON_NO_AP_FOUND_W_COMPATIBLE_SECURITY:
    case WIFI_REASON_NO_AP_FOUND_IN_AUTHMODE_THRESHOLD:
    case WIFI_REASON_NO_AP_FOUND_IN_RSSI_THRESHOLD:
        return P4_WIFI_JOIN_NOT_FOUND;
    default:
        return P4_WIFI_JOIN_FAILED;
    }
}

static void join_begin(void)
{
    esp_timer_stop(s_retry_timer);
    s_join_active = true;
    s_join_tries = 1;
    s_join_last = P4_WIFI_JOIN_FAILED;
    s_up = false;
    esp_wifi_disconnect();
    if (apply_network(s_join_ssid, s_join_pass) != ESP_OK) {
        join_finish(P4_WIFI_JOIN_FAILED);
        return;
    }
    esp_timer_start_once(s_join_timer, JOIN_TIMEOUT_US);
    connect_now();
}

esp_err_t p4_wifi_join(const char *ssid, const char *password, p4_wifi_join_cb_t done, void *ctx)
{
    if (!s_started || !ssid || !ssid[0] || strlen(ssid) > 32) return ESP_ERR_INVALID_ARG;
    if (!password) password = "";
    if (strlen(password) > 63) return ESP_ERR_INVALID_ARG;
    static portMUX_TYPE mux = portMUX_INITIALIZER_UNLOCKED;
    taskENTER_CRITICAL(&mux);
    bool busy = s_join_busy;
    s_join_busy = true;
    taskEXIT_CRITICAL(&mux);
    if (busy) return ESP_ERR_INVALID_STATE;
    strncpy(s_join_ssid, ssid, sizeof(s_join_ssid) - 1);
    strncpy(s_join_pass, password, sizeof(s_join_pass) - 1);
    s_join_cb = done;
    s_join_ctx = ctx;
    esp_err_t err = esp_event_post(P4_WIFI_EVENT, EV_JOIN, NULL, 0, pdMS_TO_TICKS(1000));
    if (err != ESP_OK) {
        join_wipe();
        s_join_busy = false;
    }
    return err;
}

/* ---- events ---- */

static void on_event(void *arg, esp_event_base_t base, int32_t id, void *data)
{
    (void)arg;
    if (base == P4_WIFI_EVENT) {
        if (id == EV_JOIN) {
            join_begin();
        } else if (id == EV_RETRY) {
            if (s_started && !s_up && s_have && !s_join_active) connect_now();
        } else if (id == EV_JOIN_TIMEOUT) {
            if (s_join_active) join_finish(s_join_last);
        } else if (id == EV_STOP) {
            /* the lock: no traffic until the next unlock. A join of a
             * page that is gone ends without its callback. */
            s_started = false;
            esp_timer_stop(s_retry_timer);
            esp_timer_stop(s_join_timer);
            if (s_join_active || s_join_busy) {
                s_join_active = false;
                s_join_cb = NULL;
                join_wipe();
                s_join_busy = false;
            }
            esp_wifi_disconnect();
            s_up = false;
            if (s_sntp_mu) {
                xSemaphoreTake(s_sntp_mu, portMAX_DELAY);
                if (s_sntp_started) {
                    esp_netif_sntp_deinit();
                    s_sntp_started = false;
                }
                xSemaphoreGive(s_sntp_mu);
            }
            ESP_LOGI(TAG, "stopped (locked)");
            xSemaphoreGive(s_stopped);
        } else if (id == EV_RESUME) {
            s_started = true;
            s_fail_streak = 0;
            ESP_LOGI(TAG, "resumed, stored network: %s", s_have ? "yes" : "none");
            if (s_have) connect_now();
        }
    } else if (base == WIFI_EVENT && id == WIFI_EVENT_STA_START) {
        if (s_have) connect_now();
    } else if (base == WIFI_EVENT && id == WIFI_EVENT_STA_CONNECTED) {
        const wifi_event_sta_connected_t *e = data;
        ESP_LOGI(TAG, "associated: channel %d, authmode %d, %lld ms after connect",
                 e->channel, e->authmode, (esp_timer_get_time() - s_t_connect_us) / 1000);
        p4_tor_link(true);
    } else if (base == WIFI_EVENT && id == WIFI_EVENT_STA_DISCONNECTED) {
        const wifi_event_sta_disconnected_t *e = data;
        bool was_up = s_up;
        s_up = false;
        if (was_up) s_t_down_us = esp_timer_get_time();
        ESP_LOGW(TAG, "network down: disconnected, reason %d, rssi %d", e->reason, e->rssi);
        p4_tor_link(false);
        if (!s_started) return;
        if (s_join_active) {
            /* the old network's leave, from join_begin */
            if (e->reason == WIFI_REASON_ASSOC_LEAVE) return;
            s_join_last = reason_to_result(e->reason);
            if (++s_join_tries <= JOIN_TRIES) connect_now();
            else join_finish(s_join_last);
            return;
        }
        if (!s_have) return;
        if (++s_fail_streak <= RETRY_FAST) {
            connect_now();
        } else {
            esp_timer_stop(s_retry_timer);
            esp_timer_start_once(s_retry_timer, RETRY_PAUSE_US);
        }
    } else if (base == WIFI_EVENT && id == WIFI_EVENT_SCAN_DONE) {
        if (s_scan_done) xSemaphoreGive(s_scan_done);
    } else if (base == IP_EVENT && id == IP_EVENT_STA_GOT_IP) {
        const ip_event_got_ip_t *e = data;
        s_fail_streak = 0;
        s_up = true;
        int64_t now = esp_timer_get_time();
        ESP_LOGI(TAG, "network up: " IPSTR ", %lld ms after connect, %lld ms after boot",
                 IP2STR(&e->ip_info.ip), (now - s_t_connect_us) / 1000, now / 1000);
        if (s_t_down_us) {
            ESP_LOGI(TAG, "network back %lld ms after it went down", (now - s_t_down_us) / 1000);
            s_t_down_us = 0;
        }
        if (s_join_active) join_finish(P4_WIFI_JOIN_OK);
        p4_tor_ip(true);
        start_sntp();
    } else if (base == IP_EVENT && id == IP_EVENT_STA_LOST_IP) {
        if (s_up) s_t_down_us = esp_timer_get_time();
        s_up = false;
        ESP_LOGW(TAG, "network down: lost IP");
        p4_tor_ip(false);
    }
}

/* ---- scanning ---- */

static bool joinable(wifi_auth_mode_t m)
{
    switch (m) {
    case WIFI_AUTH_OPEN:
    case WIFI_AUTH_WPA2_PSK:
    case WIFI_AUTH_WPA_WPA2_PSK:
    case WIFI_AUTH_WPA3_PSK:
    case WIFI_AUTH_WPA2_WPA3_PSK:
        return true;
    default:
        return false;       /* WEP, WPA only, enterprise, OWE */
    }
}

static int ap_cmp(const void *a, const void *b)
{
    return ((const p4_wifi_ap_t *)b)->rssi - ((const p4_wifi_ap_t *)a)->rssi;
}

esp_err_t p4_wifi_scan(p4_wifi_ap_t *out, int max, int *count)
{
    if (!out || !count || max <= 0) return ESP_ERR_INVALID_ARG;
    *count = 0;
    if (!s_started) return ESP_ERR_INVALID_STATE;
    if (s_join_busy) return ESP_ERR_INVALID_STATE;
    s_scanning = true;
    xSemaphoreTake(s_scan_done, 0);
    wifi_scan_config_t sc = { .show_hidden = false, .scan_type = WIFI_SCAN_TYPE_ACTIVE };
    esp_err_t err = esp_wifi_scan_start(&sc, false);
    if (err == ESP_ERR_WIFI_STATE && !s_up) {
        /* a connect attempt is running: stop it for the scan */
        esp_wifi_disconnect();
        vTaskDelay(pdMS_TO_TICKS(200));
        err = esp_wifi_scan_start(&sc, false);
    }
    if (err == ESP_OK && xSemaphoreTake(s_scan_done, pdMS_TO_TICKS(10000)) != pdTRUE) {
        esp_wifi_scan_stop();
        err = ESP_ERR_TIMEOUT;
    }
    wifi_ap_record_t *raw = NULL;
    uint16_t n = 0;
    if (err == ESP_OK) {
        esp_wifi_scan_get_ap_num(&n);
        if (n > SCAN_MAX_RAW) n = SCAN_MAX_RAW;
        raw = calloc(n ? n : 1, sizeof(*raw));
        if (!raw) err = ESP_ERR_NO_MEM;
        else err = esp_wifi_scan_get_ap_records(&n, raw);
    }
    if (err != ESP_OK) esp_wifi_clear_ap_list();
    s_scanning = false;
    if (s_have && !s_up && !s_join_active) post(EV_RETRY);
    if (err != ESP_OK) {
        free(raw);
        ESP_LOGW(TAG, "scan: %s", esp_err_to_name(err));
        return err;
    }
    int k = 0;
    for (int i = 0; i < n; i++) {
        const char *name = (const char *)raw[i].ssid;
        if (!name[0] || !joinable(raw[i].authmode)) continue;
        int j;
        for (j = 0; j < k; j++) {
            if (strcmp(out[j].ssid, name) == 0) break;
        }
        if (j < k) {
            if (raw[i].rssi > out[j].rssi) out[j].rssi = raw[i].rssi;
            continue;
        }
        if (k == max) continue;
        strncpy(out[k].ssid, name, sizeof(out[k].ssid) - 1);
        out[k].ssid[sizeof(out[k].ssid) - 1] = '\0';
        out[k].rssi = raw[i].rssi;
        out[k].open = raw[i].authmode == WIFI_AUTH_OPEN;
        k++;
    }
    free(raw);
    qsort(out, k, sizeof(*out), ap_cmp);
    *count = k;
    ESP_LOGI(TAG, "scan: %d network(s), %d listed", n, k);
    return ESP_OK;
}

bool p4_wifi_rssi(int8_t *rssi)
{
    if (!s_up || !rssi) return false;
    wifi_ap_record_t ap;
    if (esp_wifi_sta_get_ap_info(&ap) != ESP_OK) return false;
    *rssi = ap.rssi;
    return true;
}

/* ---- start ---- */

/* how long the C6 is asked for its version before it counts as one that
 * reports none */
#define CP_VERSION_WAIT_MS  8000

/* esp_hosted brings the SDIO link up in a constructor before app_main;
 * connect (idempotent) and ask the C6 for its version. True if the link is
 * up: a C6 with firmware older than 2.6 (the Waveshare 4.3 ships one) does
 * not answer the version request at all, each try then costs the request's
 * timeout of 5 s. */
static bool read_cp_version(void)
{
    int rc = esp_hosted_connect_to_slave();
    if (rc != 0) ESP_LOGW(TAG, "esp_hosted_connect_to_slave: %d", rc);
    int64_t end = esp_timer_get_time() + CP_VERSION_WAIT_MS * 1000LL;
    while (rc == 0 && !s_cp_ver_ok && esp_timer_get_time() < end) {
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
    return rc == 0;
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
    if (!s_sntp_mu) s_sntp_mu = xSemaphoreCreateMutexStatic(&s_sntp_mu_buf);
    esp_err_t err = esp_netif_init();
    if (err != ESP_OK) return err;
    err = esp_event_loop_create_default();
    if (err != ESP_OK && err != ESP_ERR_INVALID_STATE) return err;
    /* esp_hosted logs the network name with every set_config and
     * disconnect at info level, and every Wi-Fi event: warnings only */
    esp_log_level_set("eh_wifi", ESP_LOG_WARN);
    return read_cp_version() ? ESP_OK : ESP_FAIL;
}

esp_err_t p4_wifi_start(void)
{
    if (s_inited) {
        /* after an unlock: the station is set up, it connects again */
        return esp_event_post(P4_WIFI_EVENT, EV_RESUME, NULL, 0, pdMS_TO_TICKS(1000));
    }
    const esp_timer_create_args_t ta = { .callback = retry_cb, .name = "wifi_retry" };
    esp_err_t err = esp_timer_create(&ta, &s_retry_timer);
    if (err != ESP_OK) return err;
    const esp_timer_create_args_t tj = { .callback = join_timer_cb, .name = "wifi_join" };
    err = esp_timer_create(&tj, &s_join_timer);
    if (err != ESP_OK) return err;
    s_scan_done = xSemaphoreCreateBinary();
    s_stopped = xSemaphoreCreateBinary();
    if (!s_scan_done || !s_stopped) return ESP_ERR_NO_MEM;

    esp_netif_create_default_wifi_sta();
    wifi_init_config_t cfg = WIFI_INIT_CONFIG_DEFAULT();
    err = esp_wifi_init(&cfg);
    if (err != ESP_OK) return err;
    esp_event_handler_register(WIFI_EVENT, ESP_EVENT_ANY_ID, on_event, NULL);
    esp_event_handler_register(IP_EVENT, IP_EVENT_STA_GOT_IP, on_event, NULL);
    esp_event_handler_register(IP_EVENT, IP_EVENT_STA_LOST_IP, on_event, NULL);
    esp_event_handler_register(P4_WIFI_EVENT, ESP_EVENT_ANY_ID, on_event, NULL);

    err = esp_wifi_set_storage(WIFI_STORAGE_RAM);
    if (err == ESP_OK) err = esp_wifi_set_mode(WIFI_MODE_STA);
    if (err != ESP_OK) return err;

    char ssid[33] = {0}, pass[65] = {0};
    if (nvs_read_network(ssid, sizeof(ssid), pass, sizeof(pass))) {
        err = apply_network(ssid, pass);
        if (err != ESP_OK) return err;
        snprintf(s_name, sizeof(s_name), "%s", ssid);
        s_have = true;
    }
    sodium_memzero(pass, sizeof(pass));
    ESP_LOGI(TAG, "stored network: %s", s_have ? "yes" : "none (chosen on the screen)");

    s_started = true;
    err = esp_wifi_start();
    ESP_LOGI(TAG, "Wi-Fi start: %s", esp_err_to_name(err));
    if (err == ESP_OK) s_inited = true;
    return err;
}

void p4_wifi_stop(void)
{
    if (!s_inited) return;
    xSemaphoreTake(s_stopped, 0);
    if (esp_event_post(P4_WIFI_EVENT, EV_STOP, NULL, 0, pdMS_TO_TICKS(1000)) != ESP_OK ||
        xSemaphoreTake(s_stopped, pdMS_TO_TICKS(3000)) != pdTRUE) {
        ESP_LOGE(TAG, "stop: not confirmed");
    }
}

void p4_wifi_force_disconnect(void)
{
    ESP_LOGW(TAG, "forced disconnect (test)");
    esp_wifi_disconnect();
}
