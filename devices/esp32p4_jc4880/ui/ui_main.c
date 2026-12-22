/**
 * SimpleGo - ui_main.c
 * The P4 UI: start, the core's events, the worker task for blocking
 * calls, network state, brightness, time formatting and the frame counter.
 *
 * Copyright (C) 2026 Sascha Dämgen, IT & MORE Systems
 * SPDX-License-Identifier: AGPL-3.0
 */
#include "ui_main.h"
#include "screens/ui_screens.h"
#include "p4_board.h"
#include "p4_wifi.h"
#include "sg_profile.h"
#include "simplego_core.h"
#include "widgets/ui_go.h"
#include "widgets/ui_emoji.h"
#include "ui_dock.h"
#include "ui_apps.h"
#include "ui_spaces.h"
#include "widgets/ui_statusbar.h"
#include "p4_tor.h"
#include "p4_files.h"

#include <string.h>
#include <stdio.h>
#include <stdlib.h>
#include <time.h>
#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "nvs.h"
#include "esp_lvgl_port.h"
#include "display/lv_display_private.h"  /* inv_areas: the area a frame redraws */

static const char *TAG = "UI";

#define NVS_NS          "p4ui"
#define NVS_BRIGHT      "bright"
#define NVS_TZ          "tz"            /* the zone's POSIX TZ string */
#define NVS_TZ_ZONE     "tz_zone"       /* its name: the list marks it */
#define BRIGHT_DEFAULT  80
#define WORK_QUEUE_LEN  24
/* Phone 19y: the calculation check of Settings (Argon2id) uses 7,496 bytes
 * here; sized for that plus 25 % */
#define WORK_STACK      9728

static void tz_load(void);
static void link_start(void);
static void link_tick(lv_timer_t *t);

/* ======================================================================
 * start and events
 * ====================================================================*/

void ui_prefs_load(void)
{
    static bool done;
    if (done) return;
    done = true;
    ui_lang_load();
    tz_load();
    ui_autolock_load();
    nvs_handle_t h;
    uint8_t b = BRIGHT_DEFAULT;
    if (nvs_open(NVS_NS, NVS_READONLY, &h) == ESP_OK) {
        nvs_get_u8(h, NVS_BRIGHT, &b);
        nvs_close(h);
    }
    ui_brightness_set(b, false);
}

/* ======================================================================
 * appearance: a record of the open profile (sealed, wiped with it)
 * ====================================================================*/

#define APPEAR_KEY      "ui_appear"
#define APPEAR_VERSION  2               /* 2: Phone 17b, the backgrounds */
#define APPEAR_V1_SIZE  4

typedef struct {
    uint8_t version;
    uint8_t accent;             /* 0 gold .. UI_ACCENT_COUNT-1 */
    uint8_t go_field;           /* 1: GO in the conversation's field */
    uint8_t by_name;            /* 1: the chat list's Contacts by name (A-Z);
                                 * 0 (older records too): by the last message */
    ui_bg_prefs_t bg;           /* version 2 */
    uint8_t vault_view;         /* Phone 18 addendum 3: bit (1 << area) set: the area
                                 * shows the other view than its default (0 in
                                 * older records: the defaults) */
    uint8_t pad[1];
} appear_t;

/* Phone 17b: the starry sky in the dock and the chats (Subtle), shooting
 * stars rare, white and gold */
#define BG_DEFAULT { UI_BG_STARS, UI_BG_STARS, UI_BG_STRENGTH_SUBTLE, 1, UI_BG_METEOR_RARE, UI_BG_METEOR_BOTH }
#define APPEAR_DEFAULT { APPEAR_VERSION, UI_ACCENT_GOLD, 0, 0, BG_DEFAULT, 0, { 0 } }

static appear_t s_appear = APPEAR_DEFAULT;

static bool bg_valid(const ui_bg_prefs_t *b)
{
    return b->dock < UI_BG_KINDS && b->chat < UI_BG_KINDS && b->strength <= UI_BG_STRENGTH_FULL &&
           b->meteors <= 1 && b->often <= UI_BG_METEOR_OFTEN && b->colour <= UI_BG_METEOR_BOTH;
}

static void appear_save(void)
{
    if (smp_storage_save_blob(APPEAR_KEY, &s_appear, sizeof(s_appear)) != ESP_OK) {
        ESP_LOGW(TAG, "appearance not stored");
    }
}

void ui_appear_load(void)
{
    appear_t a;
    size_t n = 0;
    s_appear = (appear_t)APPEAR_DEFAULT;
    if (smp_storage_load_blob(APPEAR_KEY, &a, sizeof(a), &n) == ESP_OK && a.accent < UI_ACCENT_COUNT &&
        ((a.version == 1 && n == APPEAR_V1_SIZE) || (a.version == APPEAR_VERSION && n == sizeof(a)))) {
        /* a record of Phone 17 (version 1) keeps its accent and GO's
         * place, the backgrounds as by default */
        s_appear.accent = a.accent;
        s_appear.go_field = a.go_field ? 1 : 0;
        s_appear.by_name = a.version == APPEAR_VERSION && a.by_name == 1 ? 1 : 0;
        if (a.version == APPEAR_VERSION && bg_valid(&a.bg)) s_appear.bg = a.bg;
        if (a.version == APPEAR_VERSION) s_appear.vault_view = a.vault_view & 0x7F;
    }
    ui_accent_apply_now(s_appear.accent);
    ui_go_accent();
    ui_bg_dock_sync();
    ui_dock_load();                 /* Phone 19: the handles and Settings > GO */
    ui_apps_load();                 /* template release 1: the App records */
    ui_spaces_load();               /* and the Spaces */
}

const ui_bg_prefs_t *ui_bg_prefs(void)
{
    return &s_appear.bg;
}

void ui_bg_prefs_set(const ui_bg_prefs_t *b)
{
    if (!bg_valid(b) || !memcmp(b, &s_appear.bg, sizeof(*b))) return;
    s_appear.bg = *b;
    s_appear.version = APPEAR_VERSION;
    appear_save();
    ui_bg_kick();                       /* the layers take it at their next frame */
}

void ui_appear_set_accent(int accent)
{
    if (accent < 0 || accent >= UI_ACCENT_COUNT || s_appear.accent == accent) return;
    s_appear.accent = (uint8_t)accent;
    appear_save();
}

/* the accent being prepared (-1: none) */
static int s_pick = -1;

static void pick_commit(void)
{
    ui_accent_commit();
    ui_go_accent();
    ui_appear_set_accent(ui_accent());
}

static void pick_ready(void *user)
{
    (void)user;
    s_pick = -1;
    ui_nav_fade(pick_commit);
}

bool ui_appear_pick(int accent)
{
    if (s_pick >= 0 || accent < 0 || accent >= UI_ACCENT_COUNT || accent == ui_accent()) return false;
    s_pick = accent;
    ESP_LOGI(TAG, "accent %d chosen", accent);
    if (!ui_accent_prepare(accent, pick_ready, NULL)) {
        s_pick = -1;
        return false;
    }
    return true;
}

bool ui_appear_busy(void)
{
    return s_pick >= 0;
}

bool ui_go_in_field(void)
{
    return s_appear.go_field != 0;
}

void ui_go_in_field_set(bool on)
{
    if ((s_appear.go_field != 0) == on) return;
    s_appear.go_field = on ? 1 : 0;
    appear_save();
}

bool ui_contacts_by_name(void)
{
    return s_appear.by_name != 0;
}

/* the vault's areas: Photos & videos as thumbnails, the others as the
 * detail list, unless chosen otherwise */
bool ui_vault_grid(int area)
{
    if (area < 0 || area > 6) return false;
    bool def = area == 0 || area == 4;      /* SG_AREA_PHOTOS, SG_AREA_VIDEOS: thumbnails */
    return (s_appear.vault_view & (1u << area)) ? !def : def;
}

void ui_vault_grid_set(int area, bool grid)
{
    if (area < 0 || area > 6 || ui_vault_grid(area) == grid) return;
    s_appear.vault_view ^= (uint8_t)(1u << area);
    appear_save();
}

void ui_contacts_by_name_set(bool on)
{
    if ((s_appear.by_name != 0) == on) return;
    s_appear.by_name = on ? 1 : 0;
    appear_save();
}

void ui_start(void)
{
    static bool built;
    ui_work_start();
    lvgl_port_lock(0);
    ui_prefs_load();
    /* flags and reactions are drawn by the UI, not written into the text */
    sg_history_set_display_marks(false);
    /* a message enters the open chat as it is stored, not once its
     * receipt is sent */
    sg_history_set_live(true);

    lv_obj_t *scr = lv_screen_active();
    if (!built) {
        /* after an unlock (Phone 15b) the screen, the page stack and the
         * dock are there already, the pages gone */
        built = true;
        lv_obj_clean(scr);              /* the boot screen */
        lv_obj_set_style_bg_color(scr, UI_COL(UI_C_BACKGROUND), 0);
        lv_obj_set_style_bg_opa(scr, LV_OPA_COVER, 0);
        lv_obj_set_scrollable(scr, false);
        ui_nav_init(scr);
        ui_go_init(scr, ui_go_gesture);
        ui_apps_init();
        ui_vault_page_init();
        ui_spaces_init();
    }
    ui_appear_load();
    const ui_page_def_t *first = ui_setup_first();
    /* Phone 19d: Tor not ready (TOR_STRICT): the locked start screen
     * first; the chats and the emoji images once Tor is ready
     * (ui_torstart.c). Not during the setup (Tor needs its Wi-Fi). */
    bool tor = !first && ui_torstart_begin();
    if (tor) first = &ui_pg_torstart;
    link_start();
    if (!tor) ui_emoji_profile_open();  /* Recent; the most used images ahead of time */
    ESP_LOGI(TAG, "start: %s, language %s, brightness %d %%", first ? first->name : "chats",  // log-ok: fixed page name, no user data
             ui_lang() == UI_LANG_DE ? "de" : "en", ui_brightness());
    ui_nav_reset(first ? first : &ui_pg_chats, 0, UI_TR_NONE);
    p4_board_reveal();                  /* lit already, unless no boot screen came first */
    /* the first page's rows come in (with the calculator they come with
     * the unlock's push) */
    if (!sg_profile_calc_enabled()) ui_nav_rows_play(ui_nav_top(), NULL);
    ESP_LOGI(TAG, "LVGL heap (PSRAM): %u KB in use", (unsigned)(ui_lv_mem_used() / 1024));
    ui_autolock_start();
    lvgl_port_unlock();
}

void ui_core_event(const sg_event_t *e)
{
    lvgl_port_lock(0);
    if (e->type == SG_EVT_UPDATE_STATUS) link_tick(NULL);     /* the relay's state changed */
    ui_nav_event(e);
    ui_lock_event(e);               /* Phone 19: the standby hint */
    if (e->type == SG_EVT_HISTORY_BATCH) smp_history_batch_count = 0;   /* the batch is read */
    lvgl_port_unlock();
}

void ui_setup_done(void)
{
    if (ui_setup_lock_pending()) {
        /* step 4: how the device opens */
        ui_nav_reset(&ui_pg_lockchoice, 0, UI_TR_PUSH);
        return;
    }
    ESP_LOGI(TAG, "setup done");
    ui_nav_reset(&ui_pg_chats, 0, UI_TR_PUSH);
}

/* ======================================================================
 * worker task
 * ====================================================================*/

typedef struct {
    ui_work_fn_t fn, done;
    void *arg;
} work_t;

static QueueHandle_t s_work;

static void work_task(void *arg)
{
    (void)arg;
    work_t w;
    for (;;) {
        if (xQueueReceive(s_work, &w, portMAX_DELAY) != pdTRUE) continue;
        if (w.fn) w.fn(w.arg);
        if (w.done) {
            lvgl_port_lock(0);
            w.done(w.arg);
            lvgl_port_unlock();
        }
    }
}

void ui_work_start(void)
{
    if (s_work) return;
    s_work = xQueueCreate(WORK_QUEUE_LEN, sizeof(work_t));
    xTaskCreatePinnedToCore(work_task, "ui_work", WORK_STACK, NULL, 3, NULL, 0);
}

static void quiesce_run(void *arg)
{
    ui_stack_wipe();
    xSemaphoreGive((SemaphoreHandle_t)arg);
}

void ui_work_quiesce(void)
{
    if (!s_work) return;
    SemaphoreHandle_t sem = xSemaphoreCreateBinary();
    if (!sem) return;
    work_t w = { quiesce_run, NULL, sem };
    if (xQueueSend(s_work, &w, portMAX_DELAY) == pdTRUE) xSemaphoreTake(sem, portMAX_DELAY);
    vSemaphoreDelete(sem);
}

#if CONFIG_SIMPLEGO_TEST_SERIAL_BY_DEVICE
/* Phone 19y: the wipe paints the fill byte, so a task's high-water mark
 * starts again after it. The lowest mark seen before a wipe is kept here
 * for the console's "stackpk". */
static struct {
    char name[configMAX_TASK_NAME_LEN];
    uint32_t free;
} s_pk[12];
static portMUX_TYPE s_pk_mux = portMUX_INITIALIZER_UNLOCKED;
volatile bool g_ui_stack_peak_pause;

static void stack_peak_note(void)
{
    if (g_ui_stack_peak_pause) return;
    uint32_t f = (uint32_t)uxTaskGetStackHighWaterMark(NULL);
    const char *n = pcTaskGetName(NULL);
    portENTER_CRITICAL(&s_pk_mux);
    for (size_t i = 0; i < sizeof(s_pk) / sizeof(s_pk[0]); i++) {
        if (!s_pk[i].name[0]) {
            strlcpy(s_pk[i].name, n, sizeof(s_pk[i].name));
            s_pk[i].free = f;
            break;
        }
        if (strcmp(s_pk[i].name, n) == 0) {
            if (f < s_pk[i].free) s_pk[i].free = f;
            break;
        }
    }
    portEXIT_CRITICAL(&s_pk_mux);
}

uint32_t ui_stack_peak_before_wipes(const char *name)
{
    uint32_t f = UINT32_MAX;
    portENTER_CRITICAL(&s_pk_mux);
    for (size_t i = 0; i < sizeof(s_pk) / sizeof(s_pk[0]); i++)
        if (s_pk[i].name[0] && strcmp(s_pk[i].name, name) == 0) f = s_pk[i].free;
    portEXIT_CRITICAL(&s_pk_mux);
    return f;
}
#endif

__attribute__((noinline)) void ui_stack_wipe(void)
{
#if CONFIG_SIMPLEGO_TEST_SERIAL_BY_DEVICE
    stack_peak_note();
#endif
    volatile uint8_t here = 0;
    uint8_t *lo = (uint8_t *)xTaskGetStackStart(NULL);
    /* memset's own frame lies below the caller's: kept clear of it */
    uint8_t *hi = (uint8_t *)((uintptr_t)&here - 512);
    /* the lowest bytes hold the overflow canary (also the fill byte) */
    lo += 32;
    if (lo && hi > lo) memset(lo, 0xa5, (size_t)(hi - lo));
    __asm__ __volatile__("" : : "r"(lo) : "memory");
    (void)here;
}

bool ui_work(ui_work_fn_t fn, ui_work_fn_t done, void *arg)
{
    if (!s_work) return false;
    work_t w = { fn, done, arg };
    return xQueueSend(s_work, &w, 0) == pdTRUE;
}

/* ======================================================================
 * network state
 * ====================================================================*/

ui_net_t ui_net_state(void)
{
    if (!p4_wifi_is_up()) return UI_NET_OFFLINE;
    char buf[48];
    if (!smp_relay_status_text(buf, sizeof(buf))) return UI_NET_CONNECTED;
    return smp_relay_transport_not_ready() ? UI_NET_TOR_WAIT : UI_NET_CONNECTING;
}

/* Phone 17b: GO's rim. Connected only with Wi-Fi and the home relay
 * online (the core's state, never a guess). Connecting while an attempt
 * runs or the transport comes up (Tor), and for LINK_OFFLINE_US after the
 * link was lost (or the UI started): the reconnect's first two waits (5
 * and 10 s, smp_retry_next_ms) fall into it. Offline after that while no
 * attempt runs (no Wi-Fi, or the relay does not answer and the next
 * attempt waits), and at once when the transport cannot come up by itself
 * (Tor failed, TOR_STRICT without Tor). */
#define LINK_OFFLINE_US     (15LL * 1000 * 1000)
#define LINK_TICK_MS        500

static int64_t s_link_lost;     /* when the link was lost (0: connected) */

static ui_go_status_t link_status(void)
{
    /* Phone 19: mute disconnects on purpose: GO grey, no attempts */
    if (ui_dock_muted()) return UI_GO_ST_OFFLINE;
    /* Phone 19d: the Tor start screen: connecting, then connected */
    ui_go_status_t tst;
    if (ui_torstart_go_status(&tst)) return tst;
    /* addendum 1: Tor cancelled: offline on purpose, GO grey */
    if (p4_tor_offline()) return UI_GO_ST_OFFLINE;
    bool wifi = p4_wifi_is_up();
    sg_relay_link_t l = smp_relay_link();
    if (wifi && l == SG_RELAY_LINK_ONLINE) {
        s_link_lost = 0;
        return UI_GO_ST_ONLINE;
    }
    int64_t now = esp_timer_get_time();
    if (!s_link_lost) s_link_lost = now;
    if (l == SG_RELAY_LINK_BLOCKED) return UI_GO_ST_OFFLINE;
    if (wifi && l == SG_RELAY_LINK_TRYING) return UI_GO_ST_CONNECTING;
    return now - s_link_lost >= LINK_OFFLINE_US ? UI_GO_ST_OFFLINE : UI_GO_ST_CONNECTING;
}

/* Phone 19 addendum 1: the Wi-Fi's steps in the status bar, as the
 * T-Deck's main.c showed them (the core's steps come as its status lines) */
static void link_step(ui_go_status_t st)
{
    (void)st;
    static int wifi = -1;               /* -1 unknown, 0 connecting, 1 up */
    if (ui_dock_muted() || p4_tor_offline()) {
        wifi = -1;                      /* mute, Tor cancelled: no steps; after it, anew */
        return;
    }
    int now = p4_wifi_is_up() ? 1 : p4_wifi_has_network() ? 0 : -1;
    if (now == wifi) return;
    wifi = now;
    if (now == 0) ui_statusbar_local("Connecting to WiFi...");
    else if (now == 1) ui_statusbar_local("WiFi connected");
}

/* the status first: connected, GO keeps the indicator it had while it
 * fades (Phone 19f: the globe while Tor connects) */
static void go_show(ui_go_status_t st)
{
    ui_go_set_status(st);
    ui_go_set_tor(ui_torstart_on() || smp_relay_transport_not_ready());
}

/* Phone 24e: a recovery that brought files back says how many, once, and
 * only while the profile is shown */
static void rec_notice(void)
{
    static uint32_t s_seen;
    p4_recover_t r;
    p4_files_recover_get(&r);
    if (r.seq == s_seen || r.state == P4_REC_RUNNING) return;
    if (!ui_lock_is_open()) return;         /* kept for when the profile shows */
    s_seen = r.seq;
    if (r.recovered <= 0) return;
    char t[96];
    snprintf(t, sizeof(t), ui_str_n(S_REC_TOAST_1, S_REC_TOAST_N, r.recovered), r.recovered);
    ui_toast(t);
    ESP_LOGI(TAG, "recovery notice: %d file(s)%s", r.recovered, r.automatic ? " (after the unlock)" : "");
}

static void link_tick(lv_timer_t *t)
{
    (void)t;
    ui_go_status_t st = link_status();
    go_show(st);
    link_step(st);
    rec_notice();
}

/* the UI starts (after the boot or an unlock): connecting until the core
 * says otherwise */
static void link_start(void)
{
    static lv_timer_t *t;
    s_link_lost = esp_timer_get_time();
    ui_go_status_t st = link_status();
    go_show(st);
    link_step(st);
    if (!t) t = lv_timer_create(link_tick, LINK_TICK_MS, NULL);
}

/* ======================================================================
 * brightness
 * ====================================================================*/

static int s_bright = BRIGHT_DEFAULT;

int ui_brightness(void)
{
    return s_bright;
}

void ui_brightness_set(int percent, bool store)
{
    if (percent < 10) percent = 10;
    if (percent > 100) percent = 100;
    s_bright = percent;
    p4_backlight_set(percent);
    if (!store) return;
    nvs_handle_t h;
    if (nvs_open(NVS_NS, NVS_READWRITE, &h) == ESP_OK) {
        nvs_set_u8(h, NVS_BRIGHT, (uint8_t)percent);
        nvs_commit(h);
        nvs_close(h);
    }
    ESP_LOGI(TAG, "brightness %d %% stored", percent);
}

/* ======================================================================
 * time
 * ====================================================================*/

/* The zones to choose from: POSIX TZ strings (daylight saving rules as
 * of 2026), the city in both languages */
static const struct {
    const char *zone, *posix, *en, *de;
} s_tz[] = {
    { "UTC",                 "UTC0",                         "UTC",         "UTC" },
    { "Europe/London",       "GMT0BST,M3.5.0/1,M10.5.0",     "London",      "London" },
    { "Europe/Berlin",       "CET-1CEST,M3.5.0,M10.5.0/3",   "Berlin",      "Berlin" },
    { "Europe/Paris",        "CET-1CEST,M3.5.0,M10.5.0/3",   "Paris",       "Paris" },
    { "Europe/Madrid",       "CET-1CEST,M3.5.0,M10.5.0/3",   "Madrid",      "Madrid" },
    { "Europe/Rome",         "CET-1CEST,M3.5.0,M10.5.0/3",   "Rome",        "Rom" },
    { "Europe/Vienna",       "CET-1CEST,M3.5.0,M10.5.0/3",   "Vienna",      "Wien" },
    { "Europe/Zurich",       "CET-1CEST,M3.5.0,M10.5.0/3",   "Zurich",      "Zürich" },
    { "Europe/Warsaw",       "CET-1CEST,M3.5.0,M10.5.0/3",   "Warsaw",      "Warschau" },
    { "Europe/Athens",       "EET-2EEST,M3.5.0/3,M10.5.0/4", "Athens",      "Athen" },
    { "Europe/Istanbul",     "TRT-3",                        "Istanbul",    "Istanbul" },
    { "Europe/Moscow",       "MSK-3",                        "Moscow",      "Moskau" },
    { "America/New_York",    "EST5EDT,M3.2.0,M11.1.0",       "New York",    "New York" },
    { "America/Chicago",     "CST6CDT,M3.2.0,M11.1.0",       "Chicago",     "Chicago" },
    { "America/Los_Angeles", "PST8PDT,M3.2.0,M11.1.0",       "Los Angeles", "Los Angeles" },
    { "Asia/Dubai",          "GST-4",                        "Dubai",       "Dubai" },
    { "Asia/Tokyo",          "JST-9",                        "Tokyo",       "Tokio" },
    { "Australia/Sydney",    "AEST-10AEDT,M10.1.0,M4.1.0/3", "Sydney",      "Sydney" },
};
#define TZ_COUNT    ((int)(sizeof(s_tz) / sizeof(s_tz[0])))
#define TZ_DEFAULT  2                   /* Europe/Berlin */

static int s_tz_cur = TZ_DEFAULT;
static char s_tz_posix[48];             /* the TZ in effect */

static void tz_apply(const char *posix)
{
    setenv("TZ", posix, 1);
    tzset();
}

/* the stored zone, at the start: its TZ string as stored, its name for
 * the list. A new device: Europe/Berlin */
static void tz_load(void)
{
    char zone[40] = "";
    size_t n;
    snprintf(s_tz_posix, sizeof(s_tz_posix), "%s", s_tz[TZ_DEFAULT].posix);
    nvs_handle_t h;
    if (nvs_open(NVS_NS, NVS_READONLY, &h) == ESP_OK) {
        n = sizeof(zone);
        if (nvs_get_str(h, NVS_TZ_ZONE, zone, &n) != ESP_OK) zone[0] = '\0';
        n = sizeof(s_tz_posix);
        if (nvs_get_str(h, NVS_TZ, s_tz_posix, &n) != ESP_OK || !s_tz_posix[0]) {
            snprintf(s_tz_posix, sizeof(s_tz_posix), "%s", s_tz[TZ_DEFAULT].posix);
        }
        nvs_close(h);
    }
    for (int i = 0; i < TZ_COUNT; i++) {
        if (strcmp(zone, s_tz[i].zone) == 0) s_tz_cur = i;
    }
    tz_apply(s_tz_posix);
    ESP_LOGI(TAG, "time zone %s", s_tz[s_tz_cur].zone);     // log-ok: a fixed zone name
}

int ui_tz_count(void)
{
    return TZ_COUNT;
}

const char *ui_tz_city(int i)
{
    if (i < 0 || i >= TZ_COUNT) return "";
    return ui_lang() == UI_LANG_DE ? s_tz[i].de : s_tz[i].en;
}

int ui_tz_current(void)
{
    return s_tz_cur;
}

void ui_tz_set(int i)
{
    if (i < 0 || i >= TZ_COUNT) return;
    s_tz_cur = i;
    snprintf(s_tz_posix, sizeof(s_tz_posix), "%s", s_tz[i].posix);
    tz_apply(s_tz_posix);
    nvs_handle_t h;
    if (nvs_open(NVS_NS, NVS_READWRITE, &h) == ESP_OK) {
        nvs_set_str(h, NVS_TZ, s_tz[i].posix);
        nvs_set_str(h, NVS_TZ_ZONE, s_tz[i].zone);
        nvs_commit(h);
        nvs_close(h);
    }
    ESP_LOGI(TAG, "time zone %s", s_tz[i].zone);            // log-ok: a fixed zone name
}

/* days since 1970-01-01 of a civil date (H. Hinnant's days_from_civil) */
static int64_t days_from_civil(int y, int m, int d)
{
    y -= m <= 2;
    int64_t era = (y >= 0 ? y : y - 399) / 400;
    int64_t yoe = y - era * 400;
    int64_t doy = (153 * (m + (m > 2 ? -3 : 9)) + 2) / 5 + d - 1;
    int64_t doe = yoe * 365 + yoe / 4 - yoe / 100 + doy;
    return era * 146097 + doe - 719468;
}

void ui_tz_offset_text(int i, char *out, size_t cap)
{
    if (i < 0 || i >= TZ_COUNT) i = s_tz_cur;
    time_t now = time(NULL);
    struct tm tm;
    /* the zone's rules for a moment, then the one in effect again (only
     * the UI task reads local time) */
    if (strcmp(s_tz[i].posix, s_tz_posix) != 0) tz_apply(s_tz[i].posix);
    localtime_r(&now, &tm);
    if (strcmp(s_tz[i].posix, s_tz_posix) != 0) tz_apply(s_tz_posix);
    int64_t local = days_from_civil(tm.tm_year + 1900, tm.tm_mon + 1, tm.tm_mday) * 86400 +
                    tm.tm_hour * 3600 + tm.tm_min * 60 + tm.tm_sec;
    int32_t off = (int32_t)(local - (int64_t)now);
    int32_t a = off < 0 ? -off : off;
    if (a % 3600) snprintf(out, cap, "UTC%c%ld:%02ld", off < 0 ? '-' : '+', (long)(a / 3600), (long)(a % 3600 / 60));
    else snprintf(out, cap, "UTC%c%ld", off < 0 ? '-' : '+', (long)(a / 3600));
}

static void local_tm(int64_t ts, struct tm *out)
{
    time_t t = (time_t)ts;
    localtime_r(&t, out);
}

int32_t ui_day_of(int64_t ts)
{
    struct tm tm;
    local_tm(ts, &tm);
    return (int32_t)days_from_civil(tm.tm_year + 1900, tm.tm_mon + 1, tm.tm_mday);
}

static bool clock_set(void)
{
    return time(NULL) > 1704067200;     /* 2024-01-01: SNTP or the relay set it */
}

void ui_time_clock(int64_t ts, char *out, size_t cap)
{
    struct tm tm;
    local_tm(ts, &tm);
    snprintf(out, cap, "%02d:%02d", tm.tm_hour, tm.tm_min);
}

static void date_short(const struct tm *tm, char *out, size_t cap)
{
    if (ui_lang() == UI_LANG_DE) snprintf(out, cap, "%d. %s", tm->tm_mday, ui_month_short(tm->tm_mon));
    else snprintf(out, cap, "%d %s", tm->tm_mday, ui_month_short(tm->tm_mon));
}

void ui_time_list(int64_t ts, char *out, size_t cap)
{
    if (!clock_set()) {
        ui_time_clock(ts, out, cap);
        return;
    }
    int32_t d = ui_day_of((int64_t)time(NULL)) - ui_day_of(ts);
    struct tm tm;
    local_tm(ts, &tm);
    if (d <= 0) ui_time_clock(ts, out, cap);
    else if (d == 1) snprintf(out, cap, "%s", ui_str(S_YESTERDAY));
    else if (d < 7) snprintf(out, cap, "%s", ui_weekday_short(tm.tm_wday));
    else date_short(&tm, out, cap);
}

void ui_time_day(int64_t ts, char *out, size_t cap)
{
    struct tm tm, now;
    local_tm(ts, &tm);
    if (clock_set()) {
        int32_t d = ui_day_of((int64_t)time(NULL)) - ui_day_of(ts);
        if (d == 0) {
            snprintf(out, cap, "%s", ui_str(S_TODAY));
            return;
        }
        if (d == 1) {
            snprintf(out, cap, "%s", ui_str(S_YESTERDAY));
            return;
        }
    }
    char ds[24];
    date_short(&tm, ds, sizeof(ds));
    local_tm((int64_t)time(NULL), &now);
    if (tm.tm_year != now.tm_year) {
        snprintf(out, cap, "%s %d", ds, tm.tm_year + 1900);
    } else if (ui_lang() == UI_LANG_DE) {
        snprintf(out, cap, "%s, %s", ui_weekday_short(tm.tm_wday), ds);
    } else {
        snprintf(out, cap, "%s %s", ui_weekday_short(tm.tm_wday), ds);
    }
}

/* ======================================================================
 * frame counter
 * ====================================================================*/

static volatile uint32_t s_frames;
static uint32_t s_fps_f0;
static int64_t s_fps_t0;
static bool s_fps_on;

/* while the counter runs: how long a frame takes from LVGL's render start
 * until it is handed on (drawing plus waiting for a free buffer), and the
 * vsyncs that passed without a new frame (a gap of more than one refresh) */
#define FPS_VSYNC_US 16529             /* 60.5 Hz: 34 MHz DPI, 576 x 976 */
static int64_t s_fps_draw_t0, s_fps_last, s_fps_flush_t;
static uint64_t s_fps_draw_us, s_fps_render_us, s_fps_px;
static uint32_t s_fps_draw_n, s_fps_draw_max, s_fps_missed, s_fps_render_max;

/* Phone 19h: also the drawing alone (render start until the last area is
 * handed to the flush, which then may wait for a free buffer) and the
 * pixels a frame redraws */
static void fps_render_cb(lv_event_t *e)
{
    if (!s_fps_on) return;
    int64_t now = esp_timer_get_time();
    lv_event_code_t code = lv_event_get_code(e);
    if (code == LV_EVENT_RENDER_START) {
        s_fps_draw_t0 = now;
        s_fps_flush_t = 0;
        lv_display_t *d = lv_event_get_target(e);
        for (uint32_t i = 0; i < d->inv_p; i++) {
            if (!d->inv_area_joined[i]) s_fps_px += lv_area_get_size(&d->inv_areas[i]);
        }
        return;
    }
    if (code == LV_EVENT_FLUSH_START) {
        s_fps_flush_t = now;
        return;
    }
    if (!s_fps_draw_t0) return;
    uint32_t us = (uint32_t)(now - s_fps_draw_t0);
    s_fps_draw_us += us;
    s_fps_draw_n++;
    if (us > s_fps_draw_max) s_fps_draw_max = us;
    if (s_fps_flush_t) {
        uint32_t r = (uint32_t)(s_fps_flush_t - s_fps_draw_t0);
        s_fps_render_us += r;
        if (r > s_fps_render_max) s_fps_render_max = r;
    }
    if (s_fps_last) {
        uint32_t gap = (uint32_t)(now - s_fps_last);
        uint32_t refreshes = (gap + FPS_VSYNC_US / 2) / FPS_VSYNC_US;
        if (refreshes > 1) s_fps_missed += refreshes - 1;
    }
    s_fps_last = now;
    s_fps_draw_t0 = 0;
}

#if CONFIG_SIMPLEGO_TEST_SERIAL_BY_DEVICE
/* Phone 19g: the longest time between two frames, and frames later than
 * 25 ms, since ui_fps_gap_reset() (flash writes stall the code) */
static int64_t s_gap_last;
static uint32_t s_gap_max, s_gap_late;

void ui_fps_gap_reset(void)
{
    s_gap_last = 0;
    s_gap_max = s_gap_late = 0;
}

void ui_fps_gap_get(uint32_t *max_us, uint32_t *late)
{
    *max_us = s_gap_max;
    *late = s_gap_late;
}
#endif

void ui_fps_frame(void)
{
    s_frames++;
#if CONFIG_SIMPLEGO_TEST_SERIAL_BY_DEVICE
    int64_t now = esp_timer_get_time();
    if (s_gap_last) {
        uint32_t gap = (uint32_t)(now - s_gap_last);
        if (gap > s_gap_max) s_gap_max = gap;
        if (gap > 25000) s_gap_late++;
    }
    s_gap_last = now;
#endif
}

uint32_t ui_fps_frames(void)
{
    return s_frames;
}

void ui_fps_start(void)
{
    static bool hooked;
    if (!hooked) {
        lv_display_t *d = lv_display_get_default();
        lv_display_add_event_cb(d, fps_render_cb, LV_EVENT_RENDER_START, NULL);
        lv_display_add_event_cb(d, fps_render_cb, LV_EVENT_FLUSH_START, NULL);
        lv_display_add_event_cb(d, fps_render_cb, LV_EVENT_REFR_READY, NULL);
        hooked = true;
    }
    s_fps_on = true;
    s_fps_f0 = s_frames;
    s_fps_t0 = esp_timer_get_time();
    s_fps_draw_t0 = s_fps_last = s_fps_flush_t = 0;
    s_fps_draw_us = s_fps_render_us = s_fps_px = 0;
    s_fps_draw_n = s_fps_draw_max = s_fps_missed = s_fps_render_max = 0;
}

void ui_fps_stop(void)
{
    if (!s_fps_on) return;
    s_fps_on = false;
    uint32_t ms = (uint32_t)((esp_timer_get_time() - s_fps_t0) / 1000);
    uint32_t n = s_frames - s_fps_f0;
    if (ms >= 200) {
        uint32_t k = s_fps_draw_n ? s_fps_draw_n : 1;
        ESP_LOGI(TAG, "scroll: %lu frames in %lu ms (%lu fps), a frame %lu us (longest %lu us), drawing "
                 "%lu us (longest %lu us), %lu KPx redrawn per frame, %lu vsync(s) without a new frame",
                 (unsigned long)n, (unsigned long)ms, (unsigned long)(n * 1000 / ms),
                 (unsigned long)(s_fps_draw_us / k), (unsigned long)s_fps_draw_max,
                 (unsigned long)(s_fps_render_us / k), (unsigned long)s_fps_render_max,
                 (unsigned long)(s_fps_px / k / 1000), (unsigned long)s_fps_missed);
    }
}

/* ======================================================================
 * contacts
 * ====================================================================*/

void ui_contact_name(int idx, char *out, size_t cap)
{
    const char *n = sg_contact_name(idx);
    if (n && n[0]) snprintf(out, cap, "%s", n);
    else snprintf(out, cap, "Contact %d", idx + 1);
}
