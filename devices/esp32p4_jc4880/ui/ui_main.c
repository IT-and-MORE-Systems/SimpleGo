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

#include <string.h>
#include <stdio.h>
#include <time.h>
#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"
#include "freertos/task.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "nvs.h"
#include "esp_lvgl_port.h"

static const char *TAG = "UI";

#define NVS_NS          "p4ui"
#define NVS_BRIGHT      "bright"
#define BRIGHT_DEFAULT  80
#define WORK_QUEUE_LEN  24
#define WORK_STACK      8192

/* ======================================================================
 * start and events
 * ====================================================================*/

void ui_start(void)
{
    ui_work_start();
    lvgl_port_lock(0);
    ui_lang_load();
    nvs_handle_t h;
    uint8_t b = BRIGHT_DEFAULT;
    if (nvs_open(NVS_NS, NVS_READONLY, &h) == ESP_OK) {
        nvs_get_u8(h, NVS_BRIGHT, &b);
        nvs_close(h);
    }
    ui_brightness_set(b, false);
    /* flags and reactions are drawn by the UI, not written into the text */
    sg_history_set_display_marks(false);
    /* a message enters the open chat as it is stored, not once its
     * receipt is sent */
    sg_history_set_live(true);

    lv_obj_t *scr = lv_screen_active();
    lv_obj_clean(scr);                  /* the boot screen */
    lv_obj_set_style_bg_color(scr, UI_COL(UI_C_BACKGROUND), 0);
    lv_obj_set_style_bg_opa(scr, LV_OPA_COVER, 0);
    lv_obj_set_scrollable(scr, false);
    ui_nav_init(scr);
    ui_go_init(scr, ui_go_gesture);
    const ui_page_def_t *first = ui_setup_first();
    ESP_LOGI(TAG, "start: %s, language %s, brightness %u %%", first ? first->name : "chats",  // log-ok: fixed page name, no user data
             ui_lang() == UI_LANG_DE ? "de" : "en", (unsigned)b);
    ui_nav_reset(first ? first : &ui_pg_chats, 0, UI_TR_NONE);
    ESP_LOGI(TAG, "LVGL heap (PSRAM): %u KB in use", (unsigned)(ui_lv_mem_used() / 1024));
    lvgl_port_unlock();
}

void ui_core_event(const sg_event_t *e)
{
    lvgl_port_lock(0);
    ui_nav_event(e);
    if (e->type == SG_EVT_HISTORY_BATCH) smp_history_batch_count = 0;   /* the batch is read */
    lvgl_port_unlock();
}

void ui_setup_done(void)
{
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
    return smp_relay_status_text(buf, sizeof(buf)) ? UI_NET_CONNECTING : UI_NET_CONNECTED;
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

static void local_tm(int64_t ts, struct tm *out)
{
    time_t t = (time_t)(ts + (int64_t)g_tz_offset_hours * 3600);
    gmtime_r(&t, out);
}

int32_t ui_day_of(int64_t ts)
{
    int64_t l = ts + (int64_t)g_tz_offset_hours * 3600;
    return (int32_t)(l >= 0 ? l / 86400 : (l - 86399) / 86400);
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

void ui_fps_frame(void)
{
    s_frames++;
}

uint32_t ui_fps_frames(void)
{
    return s_frames;
}

void ui_fps_start(void)
{
    s_fps_on = true;
    s_fps_f0 = s_frames;
    s_fps_t0 = esp_timer_get_time();
}

void ui_fps_stop(void)
{
    if (!s_fps_on) return;
    s_fps_on = false;
    uint32_t ms = (uint32_t)((esp_timer_get_time() - s_fps_t0) / 1000);
    uint32_t n = s_frames - s_fps_f0;
    if (ms >= 200) {
        ESP_LOGI(TAG, "scroll: %lu frames in %lu ms (%lu fps)", (unsigned long)n, (unsigned long)ms,
                 (unsigned long)(n * 1000 / ms));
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
