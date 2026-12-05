/**
 * SimpleGo - ui_test.c
 * Test builds only (CONFIG_SIMPLEGO_TEST_SERIAL_BY_DEVICE): the serial
 * console drives the UI, so a PC script can walk through every screen.
 *
 *   tap X Y                  a finger down and up at X,Y
 *   swipe X1 Y1 X2 Y2 [ms]   a finger moving from X1,Y1 to X2,Y2
 *   go tap|down|left|right [px]   the GO gestures on the GO button
 *   go drag DX DY            a finger on GO moved by DX,DY and held there
 *   down X Y / move X Y [ms] / up   a finger held, moved, lifted
 *   slow K                   every UI motion K times slower (1: normal)
 *   series N MS [fb]         from now on, N screenshots MS apart (in memory);
 *                            fb: the frames as rendered, not drawn again
 *   dump                     send the series' screenshots (as shot)
 *   back                     the back button of the top page
 *   setup                    open the welcome page on top (its plate pushes
 *                            the name page; nothing is erased)
 *   type TEXT                type into the open on-screen keyboard
 *   typepass                 type the test Wi-Fi password (the overlay's)
 *   wifipick                 choose the test network in the network list
 *   action                   the keyboard's action key (Join, Done, Send)
 *   shot                     a screenshot (tools/p4_screenshot.py)
 *   lang en|de               the language
 *   page                     the name of the top page
 *   fps                      the frame rate of the last transition
 *   mem                      memory (internal, PSRAM, LVGL)
 *   wifi-drop                drop the Wi-Fi association once
 *   panel                    the panel test screen on or off: grey and
 *                            gold ramps as 16, 18 and 24 bit would show
 *                            them, and fine ramps
 * Any other line goes to the core's test hook (link, join, invite, msg).
 *
 * Nothing typed is logged, nor the network's name or password: lines
 * show their length only.
 *
 * Copyright (C) 2026 Sascha Dämgen, IT & MORE Systems
 * SPDX-License-Identifier: AGPL-3.0
 */
#include "ui_main.h"
#include "ui_spring.h"
#include "screens/ui_screens.h"
#include "widgets/ui_keyboard.h"
#include "p4_display.h"

#include <stdarg.h>
#include <string.h>
#include <stdio.h>
#include <stdlib.h>
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "esp_log.h"
#include "esp_heap_caps.h"
#include "esp_cache.h"
#include "esp_lvgl_port.h"
#include "sodium.h"

#if CONFIG_SIMPLEGO_TEST_SERIAL_BY_DEVICE
#include "driver/usb_serial_jtag.h"
#include "driver/usb_serial_jtag_vfs.h"

static const char *TAG = "UI_TEST";

#define GO_CX   (UI_W / 2)
#define GO_CY   (UI_H - 18 - 36)

/* ---- a virtual finger ---- */

static volatile struct {
    int16_t x, y;
    bool down;
} s_vp;
static lv_indev_t *s_indev;

static void vp_read(lv_indev_t *indev, lv_indev_data_t *data)
{
    (void)indev;
    data->point.x = s_vp.x;
    data->point.y = s_vp.y;
    data->state = s_vp.down ? LV_INDEV_STATE_PRESSED : LV_INDEV_STATE_RELEASED;
}

static void vp_init(void)
{
    if (s_indev) return;
    lvgl_port_lock(0);
    s_indev = lv_indev_create();
    lv_indev_set_type(s_indev, LV_INDEV_TYPE_POINTER);
    lv_indev_set_read_cb(s_indev, vp_read);
    lvgl_port_unlock();
}

static void finger(int x, int y, bool down)
{
    s_vp.x = (int16_t)LV_CLAMP(0, x, UI_W - 1);
    s_vp.y = (int16_t)LV_CLAMP(0, y, UI_H - 1);
    s_vp.down = down;
}

static void tap(int x, int y)
{
    vp_init();
    finger(x, y, true);
    vTaskDelay(pdMS_TO_TICKS(90));
    finger(x, y, false);
    vTaskDelay(pdMS_TO_TICKS(60));
}

/* the held finger moved from where it is to x2,y2 */
static void move(int x2, int y2, int ms)
{
    vp_init();
    int x1 = s_vp.x, y1 = s_vp.y;
    int steps = ms / 16;
    if (steps < 1) steps = 1;
    for (int i = 1; i <= steps; i++) {
        finger(x1 + (x2 - x1) * i / steps, y1 + (y2 - y1) * i / steps, true);
        vTaskDelay(pdMS_TO_TICKS(16));
    }
}

static void swipe(int x1, int y1, int x2, int y2, int ms)
{
    vp_init();
    if (ms < 60) ms = 60;
    int steps = ms / 16;
    finger(x1, y1, true);
    vTaskDelay(pdMS_TO_TICKS(40));
    for (int i = 1; i <= steps; i++) {
        finger(x1 + (x2 - x1) * i / steps, y1 + (y2 - y1) * i / steps, true);
        vTaskDelay(pdMS_TO_TICKS(16));
    }
    vTaskDelay(pdMS_TO_TICKS(40));
    finger(x2, y2, false);
    vTaskDelay(pdMS_TO_TICKS(60));
}

/* ---- screenshot: RGB888 run-length coded, base64 lines ----
 *   SHOT-BEGIN <w> <h> <bytes> 24
 *   SHOT <base64>                    (runs: u16 count LE, then the pixel's
 *                                     blue, green, red)
 *   SHOT-END <sum>                   (sum of the coded bytes, mod 2^32)
 */
static void shot_line(const uint8_t *b, size_t n)
{
    char out[sodium_base64_ENCODED_LEN(96, sodium_base64_VARIANT_ORIGINAL)];
    sodium_bin2base64(out, sizeof(out), b, n, sodium_base64_VARIANT_ORIGINAL);
    printf("SHOT %s\n", out);
}

static int log_drop(const char *fmt, va_list ap)
{
    (void)fmt;
    (void)ap;
    return 0;
}

/* send a screenshot and free it */
static void shot_send(lv_draw_buf_t *buf)
{
    int w = buf->header.w, h = buf->header.h;
    size_t cap = (size_t)buf->header.w * buf->header.h * 5 + 16, n = 0;   /* worst case: every pixel a run */
    uint8_t *rle = heap_caps_malloc(cap, MALLOC_CAP_SPIRAM);
    if (!rle) {
        lv_draw_buf_destroy(buf);
        return;
    }
    uint32_t run_px = 0;
    uint32_t run = 0;
    bool ok = true;
    for (int y = 0; y < h && ok; y++) {
        const uint8_t *row = buf->data + (size_t)y * buf->header.stride;
        for (int x = 0; x < w; x++) {
            const uint8_t *p = row + x * 3;
            uint32_t px = p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16;
            if (run && (px != run_px || run == 0xFFFF)) {
                if (n + 5 > cap) {
                    ok = false;
                    break;
                }
                rle[n++] = run & 0xFF;
                rle[n++] = run >> 8;
                rle[n++] = run_px & 0xFF;
                rle[n++] = (run_px >> 8) & 0xFF;
                rle[n++] = run_px >> 16;
                run = 0;
            }
            run_px = px;
            run++;
        }
    }
    if (ok && run && n + 5 <= cap) {
        rle[n++] = run & 0xFF;
        rle[n++] = run >> 8;
        rle[n++] = run_px & 0xFF;
        rle[n++] = (run_px >> 8) & 0xFF;
        rle[n++] = run_px >> 16;
    } else if (run) {
        ok = false;
    }
    lv_draw_buf_destroy(buf);
    if (!ok) {
        ESP_LOGW(TAG, "screenshot: too many colours for the buffer");
        heap_caps_free(rle);
        return;
    }
    uint32_t sum = 0;
    for (size_t i = 0; i < n; i++) sum += rle[i];
    /* other tasks' log lines would break into the SHOT lines: they are
     * dropped meanwhile. Not with esp_log_level_set("*"): that also clears
     * every tag's own level, eh_wifi's (p4_wifi.c) among them */
    vprintf_like_t prev = esp_log_set_vprintf(log_drop);
    vTaskDelay(pdMS_TO_TICKS(20));
    fflush(stdout);
    printf("SHOT-BEGIN %d %d %u 24\n", w, h, (unsigned)n);
    for (size_t i = 0; i < n; i += 96) {
        shot_line(rle + i, n - i < 96 ? n - i : 96);
        if ((i / 96) % 64 == 63) vTaskDelay(1);     /* the idle task's watchdog */
    }
    printf("SHOT-END %lu\n", (unsigned long)sum);
    fflush(stdout);
    esp_log_set_vprintf(prev);
    heap_caps_free(rle);
}

static void shot(void)
{
    lvgl_port_lock(0);
    lv_draw_buf_t *buf = lv_snapshot_take(lv_screen_active(), LV_COLOR_FORMAT_RGB888);
    lvgl_port_unlock();
    if (!buf) {
        ESP_LOGW(TAG, "screenshot: no memory");
        return;
    }
    shot_send(buf);
}

/* ---- a series of screenshots, taken by an LVGL timer while a gesture
 * runs, kept in PSRAM and sent afterwards ---- */
#define SERIES_MAX  16

static lv_draw_buf_t *s_ser[SERIES_MAX];
static int s_ser_n, s_ser_want;
static lv_timer_t *s_ser_timer;

static bool s_ser_fb;               /* the frames as rendered, not re-drawn */
static bool s_ser_grab;             /* the next rendered frame is taken */

/* series fb: the frame buffer LVGL has just rendered, as the panel gets
 * it (a snapshot draws the screen again: a transition composes it anew) */
static void series_render_ready(lv_event_t *e)
{
    if (!s_ser_grab || s_ser_n >= s_ser_want) return;
    s_ser_grab = false;
    lv_display_t *d = lv_event_get_target(e);
    lv_draw_buf_t *fb = lv_display_get_buf_active(d);
    if (!fb) return;
    lv_draw_buf_t *b = lv_draw_buf_create(fb->header.w, fb->header.h, LV_COLOR_FORMAT_RGB888, LV_STRIDE_AUTO);
    if (!b) {
        s_ser_want = s_ser_n;
        return;
    }
    for (uint32_t y = 0; y < fb->header.h; y++) {
        memcpy(b->data + y * b->header.stride, fb->data + y * fb->header.stride, (size_t)fb->header.w * 3);
    }
    s_ser[s_ser_n++] = b;
}

static void series_tick(lv_timer_t *t)
{
    if (s_ser_n >= s_ser_want) {
        lv_timer_delete(t);
        s_ser_timer = NULL;
        return;
    }
    if (s_ser_fb) {
        s_ser_grab = true;
        return;
    }
    s_ser[s_ser_n] = lv_snapshot_take(lv_screen_active(), LV_COLOR_FORMAT_RGB888);
    if (s_ser[s_ser_n]) s_ser_n++;
    else s_ser_want = s_ser_n;
}

static void series_free(void)
{
    if (s_ser_timer) lv_timer_delete(s_ser_timer);
    s_ser_timer = NULL;
    for (int i = 0; i < s_ser_n; i++) lv_draw_buf_destroy(s_ser[i]);
    s_ser_n = s_ser_want = 0;
}

static void series(int n, int ms, bool fb)
{
    lvgl_port_lock(0);
    series_free();
    static bool hooked;
    if (!hooked) {
        lv_display_add_event_cb(lv_display_get_default(), series_render_ready, LV_EVENT_RENDER_READY, NULL);
        hooked = true;
    }
    s_ser_fb = fb;
    s_ser_grab = false;
    s_ser_want = LV_CLAMP(1, n, SERIES_MAX);
    s_ser_timer = lv_timer_create(series_tick, (uint32_t)LV_MAX(ms, 10), NULL);
    lvgl_port_unlock();
    ESP_LOGI(TAG, "series: %d screenshots %d ms apart", s_ser_want, ms);
}

static void dump(void)
{
    lvgl_port_lock(0);
    if (s_ser_timer) lv_timer_delete(s_ser_timer);
    s_ser_timer = NULL;
    int n = s_ser_n;
    lv_draw_buf_t *b[SERIES_MAX];
    memcpy(b, s_ser, sizeof(b));
    s_ser_n = s_ser_want = 0;
    lvgl_port_unlock();
    ESP_LOGI(TAG, "dump: %d screenshots", n);
    for (int i = 0; i < n; i++) shot_send(b[i]);
}

/* ---- the panel test screen: what 16 (RGB565), 18 (RGB666) and 24 bit
 * (RGB888) would show, side by side on the 24-bit panel. Each block of
 * three bands is one ramp, its channels cut to 5/6/5, 6/6/6 and 8/8/8 bits;
 * at the bottom the fine ramps 0..255 and 0..48 at 24 bit. ---- */
static lv_obj_t *s_panel;
static lv_draw_buf_t *s_panel_buf;

static uint8_t cut(uint32_t v, int bits)
{
    /* v to bits and back, as the panel expands a narrower input */
    uint32_t q = v >> (8 - bits);
    return (uint8_t)((q << (8 - bits)) | (q >> (2 * bits - 8)));
}

static void panel_band(int y0, int h, uint32_t rgb_end, uint32_t v_max, const int bits[3])
{
    for (int y = y0; y < y0 + h; y++) {
        uint8_t *row = s_panel_buf->data + (size_t)y * s_panel_buf->header.stride;
        for (int x = 0; x < UI_W; x++) {
            uint32_t t = (uint32_t)x * v_max / (UI_W - 1);       /* 0..v_max of 255 */
            uint32_t r = ((rgb_end >> 16) & 0xFF) * t / 255, g = ((rgb_end >> 8) & 0xFF) * t / 255,
                     b = (rgb_end & 0xFF) * t / 255;
            row[x * 3 + 0] = cut(b, bits[2]);
            row[x * 3 + 1] = cut(g, bits[1]);
            row[x * 3 + 2] = cut(r, bits[0]);
        }
    }
}

static void panel_label(const char *text, int y)
{
    lv_obj_t *l = lv_label_create(s_panel);
    lv_label_set_text(l, text);
    lv_obj_set_style_text_color(l, lv_color_white(), 0);
    lv_obj_set_pos(l, 8, y);
}

static void panel_toggle(void)
{
    lvgl_port_lock(0);
    if (s_panel) {
        lv_obj_delete(s_panel);
        s_panel = NULL;
        lv_draw_buf_destroy(s_panel_buf);
        s_panel_buf = NULL;
        lvgl_port_unlock();
        ESP_LOGI(TAG, "panel test screen off");
        return;
    }
    s_panel_buf = lv_draw_buf_create(UI_W, UI_H, LV_COLOR_FORMAT_RGB888, LV_STRIDE_AUTO);
    if (!s_panel_buf) {
        lvgl_port_unlock();
        return;
    }
    memset(s_panel_buf->data, 0, s_panel_buf->data_size);
    static const int b16[3] = { 5, 6, 5 }, b18[3] = { 6, 6, 6 }, b24[3] = { 8, 8, 8 };
    static const int *const bits[3] = { b16, b18, b24 };
    static const char *const name[3] = { "16", "18", "24" };
    /* grey 0..255, dark grey 0..64, gold 0..#D4AF37, dark gold 0..1/4 */
    static const uint32_t end[4] = { 0xFFFFFF, 0xFFFFFF, 0xD4AF37, 0xD4AF37 };
    static const uint32_t vmax[4] = { 255, 64, 255, 64 };
    int y = 24;
    s_panel = lv_obj_create(lv_layer_top());
    lv_obj_remove_style_all(s_panel);
    lv_obj_set_size(s_panel, UI_W, UI_H);
    lv_obj_t *img = lv_image_create(s_panel);
    lv_image_set_src(img, s_panel_buf);
    for (int k = 0; k < 4; k++) {
        for (int i = 0; i < 3; i++) {
            panel_band(y, 40, end[k], vmax[k], bits[i]);
            panel_label(name[i], y + 12);
            y += 44;
        }
        y += 14;
    }
    /* the fine ramps at 24 bit, one pixel per step, twice as tall */
    panel_band(y, 60, 0xFFFFFF, 255, b24);
    y += 64;
    panel_band(y, 60, 0xFFFFFF, 48, b24);
    /* the PPA may draw it: its lines written out */
    esp_cache_msync(s_panel_buf->data, s_panel_buf->data_size, ESP_CACHE_MSYNC_FLAG_DIR_C2M | ESP_CACHE_MSYNC_FLAG_UNALIGNED);
    lvgl_port_unlock();
    ESP_LOGI(TAG, "panel test screen on");
}

static void mem(void)
{
    lv_mem_monitor_t m;
    lvgl_port_lock(0);
    lv_mem_monitor(&m);
    lvgl_port_unlock();
    ESP_LOGI(TAG, "MEM: internal free %u KB (largest %u KB, minimum ever %u KB), PSRAM free %u KB, "
             "LVGL used %u KB of %u KB",
             (unsigned)(heap_caps_get_free_size(MALLOC_CAP_INTERNAL) / 1024),
             (unsigned)(heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL) / 1024),
             (unsigned)(heap_caps_get_minimum_free_size(MALLOC_CAP_INTERNAL) / 1024),
             (unsigned)(heap_caps_get_free_size(MALLOC_CAP_SPIRAM) / 1024),
             (unsigned)((m.total_size - m.free_size) / 1024), (unsigned)(m.total_size / 1024));
    /* stack never used so far by the tasks that build and draw pages */
    static const char *const tasks[] = { "taskLVGL", "p4_events", "ui_work", "ui_test" };
    for (size_t i = 0; i < sizeof(tasks) / sizeof(tasks[0]); i++) {
        TaskHandle_t t = xTaskGetHandle(tasks[i]);
        if (t) ESP_LOGI(TAG, "MEM: %s stack: %u bytes never used", tasks[i], (unsigned)uxTaskGetStackHighWaterMark(t));
    }
}

/* a UI command under the LVGL lock */
static bool locked(bool (*fn)(const char *), const char *arg)
{
    lvgl_port_lock(0);
    bool ok = fn(arg);
    lvgl_port_unlock();
    return ok;
}

static bool do_type(const char *s)
{
    return ui_kb_type_test(s);
}

static bool do_action(const char *s)
{
    (void)s;
    return ui_kb_action_test();
}

static bool do_back(const char *s)
{
    (void)s;
    ui_nav_back();
    return true;
}

static bool do_pick(const char *s)
{
    return ui_wifi_pick_test(s);
}

static bool do_page(const char *s)
{
    (void)s;
    ui_page_t *p = ui_nav_top();
    ESP_LOGI(TAG, "page %s", p ? p->def->name : "-");  // log-ok: fixed page name, no user data
    return true;
}

static void lang_async(void *arg)
{
    (void)arg;
    ui_nav_rebuild_all();
}

static bool do_setup(const char *s)
{
    (void)s;
    ui_nav_push(&ui_pg_welcome, 0, UI_TR_NONE);
    return true;
}

static bool do_lang(const char *s)
{
    ui_lang_set(strcmp(s, "de") == 0 ? UI_LANG_DE : UI_LANG_EN);
    lv_async_call(lang_async, NULL);
    return true;
}

bool ui_test_line(const char *line)
{
    int a, b, c, d, e;
    bool ok = true;
    if (sscanf(line, "tap %d %d", &a, &b) == 2) {
        tap(a, b);
    } else if ((e = 0, sscanf(line, "swipe %d %d %d %d %d", &a, &b, &c, &d, &e)) >= 4) {
        swipe(a, b, c, d, e ? e : 250);
    } else if (strcmp(line, "go tap") == 0) {
        tap(GO_CX, GO_CY);
    } else if (strncmp(line, "go down", 7) == 0) {
        if (sscanf(line, "go down %d", &a) != 1) a = 50;
        swipe(GO_CX, GO_CY - 6, GO_CX, GO_CY - 6 + a, 200);
    } else if (strncmp(line, "go left", 7) == 0) {
        if (sscanf(line, "go left %d", &a) != 1) a = 120;
        swipe(GO_CX, GO_CY, GO_CX - a, GO_CY, 220);
    } else if (strncmp(line, "go right", 8) == 0) {
        if (sscanf(line, "go right %d", &a) != 1) a = 120;
        swipe(GO_CX, GO_CY, GO_CX + a, GO_CY, 220);
    } else if (sscanf(line, "go drag %d %d", &a, &b) == 2) {
        vp_init();
        finger(GO_CX, GO_CY, true);
        vTaskDelay(pdMS_TO_TICKS(60));
        move(GO_CX + a, GO_CY + b, 240);
    } else if (sscanf(line, "down %d %d", &a, &b) == 2) {
        vp_init();
        finger(a, b, true);
        vTaskDelay(pdMS_TO_TICKS(40));
    } else if (sscanf(line, "move %d %d", &a, &b) == 2) {
        if (sscanf(line, "move %d %d %d", &a, &b, &e) != 3) e = 200;
        move(a, b, e);
    } else if (strcmp(line, "up") == 0) {
        finger(s_vp.x, s_vp.y, false);
        vTaskDelay(pdMS_TO_TICKS(60));
    } else if (sscanf(line, "slow %d", &a) == 1) {
        lvgl_port_lock(0);
        ui_slow_set(a);
        lvgl_port_unlock();
        ESP_LOGI(TAG, "slow motion x%d", ui_slow());
    } else if (sscanf(line, "series %d %d", &a, &b) == 2) {
        series(a, b, strstr(line, " fb") != NULL);
    } else if (strcmp(line, "dump") == 0) {
        dump();
    } else if (strncmp(line, "type ", 5) == 0) {
        ok = locked(do_type, line + 5);
        ESP_LOGI(TAG, "type: %u bytes%s", (unsigned)strlen(line + 5), ok ? "" : ", no keyboard");
    } else if (strcmp(line, "typepass") == 0) {
        ok = locked(do_type, p4_wifi_test_default_password());
        ESP_LOGI(TAG, "typepass%s", ok ? "" : ": no keyboard");
    } else if (strcmp(line, "wifipick") == 0) {
        ok = locked(do_pick, p4_wifi_test_default_ssid());
        ESP_LOGI(TAG, "wifipick: %s", ok ? "chosen" : "not in the list");
    } else if (strcmp(line, "action") == 0) {
        ok = locked(do_action, NULL);
        ESP_LOGI(TAG, "action%s", ok ? "" : ": no keyboard or key off");
    } else if (strcmp(line, "back") == 0) {
        locked(do_back, NULL);
    } else if (strcmp(line, "setup") == 0) {
        locked(do_setup, NULL);
    } else if (strcmp(line, "shot") == 0) {
        shot();
    } else if (strncmp(line, "lang ", 5) == 0) {
        locked(do_lang, line + 5);
    } else if (strcmp(line, "page") == 0) {
        locked(do_page, NULL);
    } else if (strcmp(line, "fps") == 0) {
        uint32_t f, ms;
        ui_nav_last_fps(&f, &ms);
        ESP_LOGI(TAG, "last transition: %lu frames in %lu ms (%lu fps)", (unsigned long)f, (unsigned long)ms,
                 (unsigned long)(ms ? f * 1000 / ms : 0));
    } else if (strcmp(line, "panel") == 0) {
        p4_display_log_formats();
        panel_toggle();
    } else if (strcmp(line, "mem") == 0) {
        mem();
    } else if (strcmp(line, "wifi-drop") == 0) {
        p4_wifi_force_disconnect();
    } else {
        return false;
    }
    return true;
}

static void test_task(void *arg)
{
    (void)arg;
    static char line[300];
    size_t n = 0;
    for (;;) {
        uint8_t ch;
        if (usb_serial_jtag_read_bytes(&ch, 1, portMAX_DELAY) != 1) continue;
        if (ch != '\r' && ch != '\n') {
            if (n < sizeof(line) - 1) line[n++] = (char)ch;
            continue;
        }
        line[n] = '\0';
        if (n > 0 && !ui_test_line(line) && !simplego_core_test_line(line)) {
            ESP_LOGW(TAG, "unknown line (%u characters)", (unsigned)n);
        }
        sodium_memzero(line, sizeof(line));
        n = 0;
    }
}

void ui_test_start(void)
{
    if (!usb_serial_jtag_is_driver_installed()) {
        usb_serial_jtag_driver_config_t cfg = USB_SERIAL_JTAG_DRIVER_CONFIG_DEFAULT();
        usb_serial_jtag_driver_install(&cfg);
        usb_serial_jtag_vfs_use_driver();
    }
    xTaskCreatePinnedToCore(test_task, "ui_test", 12288, NULL, 2, NULL, 0);
    ESP_LOGW(TAG, "TEST BUILD: the serial console drives the UI");
}

#else

bool ui_test_line(const char *line)
{
    (void)line;
    return false;
}

void ui_test_start(void)
{
}

#endif
