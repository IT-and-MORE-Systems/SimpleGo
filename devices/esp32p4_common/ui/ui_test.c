/**
 * SimpleGo - ui_test.c
 * Test builds only (CONFIG_SIMPLEGO_TEST_SERIAL_BY_DEVICE): the serial
 * console drives the UI, so a PC script can walk through every screen.
 *
 *   tap X Y                  a finger down and up at X,Y
 *   swipe X1 Y1 X2 Y2 [ms]   a finger moving from X1,Y1 to X2,Y2
 *   go tap|down|left|right [px]   the GO gestures on the GO button
 *   go drag DX DY            a finger on GO moved by DX,DY and held there
 *   go double [A B C]        a double tap on GO; with A B C: held A ms,
 *                            lifted B ms, held C ms (a finger's timing)
 *   dsi                      the frames the panel got late since the last report
 *   dsi color RGB            the colour sent while the DSI FIFO is empty
 *   starve MS                load PSRAM from both cores for MS ms
 *   down X Y / move X Y [ms] / up   a finger held, moved, lifted
 *   slow K                   every UI motion K times slower (1: normal)
 *   series N MS [fb]         from now on, N screenshots MS apart (in memory);
 *                            fb: the frames as rendered, not drawn again
 *   dump                     send the series' screenshots (as shot)
 *   back                     the back button of the top page
 *   setup                    open the welcome page on top (its plate pushes
 *                            the name page; nothing is erased)
 *   msgst N                  the last msgout message takes the state N
 *                            (1 sending, 2 sent, 3 delivered, 4 failed)
 *   type TEXT                type into the open on-screen keyboard
 *   fill N                   Phone 27: N bytes ("abcdefghij" repeated) into the
 *                            open keyboard's field; fill 0 empties it
 *   typepass                 type the test Wi-Fi password (the overlay's)
 *   wifipick                 choose the test network in the network list
 *   action                   the keyboard's action key (Join, Done, Send)
 *   kbtext TEXT              whether the keyboard's text is TEXT (and where
 *                            it differs; the text itself is not logged)
 *   kbclear                  empty the keyboard's text
 *   kbtune [NAME VALUE]      a gesture threshold (no NAME: all of them)
 *   kbkeys                   where the keyboard's keys are (row, place, centre)
 *   shot                     a screenshot (tools/p4_screenshot.py)
 *   lang en|de               the language
 *   page                     the name of the top page
 *   fps                      the frame rate of the last transition
 *   go hold [ms]             Phone 19e: GO held (the security centre)
 *   secmeasure               Phone 19e: every text of a security page against its box
 *   pagemeasure              Phone 18f: every text of the page on top (and its sheet) against its box
 *   clip                     Phone 18f: whether the clipboard holds a text (its length only)
 *   clip set                 Phone 18f: a test address into the clipboard, as Copy puts one
 *   torsim arm|now [noest|block]   Phone 19d: a simulated Tor start at the next
 *                            unlock (arm) or now; off; reduced 0|1; pause 0|1;
 *                            restart (Tor again after a Cancel); state
 *   mem                      memory (internal, PSRAM, LVGL)
 *   mon start|read           Phone 19g: frames, the longest gap between two
 *                            and the lowest free memory between the two
 *   flashload nvs|erase MS   flash writes for MS ms in the background (NVS
 *                            blobs, or sector erases and writes in the
 *                            unused tor_state partition); stop: at once
 *   xipinfo                  code from PSRAM or flash, the cache arbitration
 *   emoji                    what the emoji images hold in PSRAM
 *   scrollfps X1 Y1 X2 Y2 MS  a swipe whose finger moves every 4 ms: frames,
 *                            frame times, refreshes without a new frame
 *   convparts MASK           the open conversation without the sky (1), the
 *                            pictures (2), the text (4), the bubbles (8)
 *   bcache on|off|report     Phone 19i: the bubbles drawn from their finished
 *                            pictures or by LVGL; what the pictures hold
 *   chatsdefer on|off        Phone 19i: the chat state after (on, default) or
 *                            before Tor's start, from the next unlock
 *   fbkeep / fbdiff          Phone 19i: the shown frame kept, then compared
 *                            with the one shown later (counts, places)
 *   wipe plant               blocks filled with a test pattern and freed
 *   wipe scan                the test pattern counted in all RAM (after a
 *                            lock: 0)
 *   wifi-drop                drop the Wi-Fi association once
 *   wifi-off MS              Wi-Fi off for MS ms (1 to 120 s), then on
 *                            again (GO's offline look, Phone 17b)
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
#include "ui_strings.h"
#include "screens/ui_screens.h"
#include "screens/ui_chat_menu.h"
#include "screens/ui_msg_menu.h"
#include "widgets/ui_keyboard.h"
#include "widgets/ui_emoji.h"
#include "widgets/ui_calc_pad.h"
#include "widgets/ui_pin_pad.h"
#include "widgets/ui_bcache.h"
#include "widgets/ui_rich.h"
#include "widgets/ui_clip.h"
#include "p4_display.h"
#include <dirent.h>
#include <sys/stat.h>
#include "esp_vfs_fat.h"
#include "esp_partition.h"
#include "esp_memory_utils.h"
#include "nvs.h"
#include "soc/cache_struct.h"

#include <stdarg.h>
#include <string.h>
#include <stdio.h>
#include <stdlib.h>
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "ff.h"
#include "esp_log.h"
#include "esp_heap_caps.h"
#include "esp_cache.h"
#include "esp_lvgl_port.h"
#include "esp_timer.h"
#include "esp_async_memcpy.h"
#include "driver/ppa.h"
#include "freertos/semphr.h"
#include "widgets/ui_go.h"
#include "widgets/ui_fx.h"
#include "p4_memwatch.h"
#include "p4_files.h"
#include "p4_scrub.h"
#include "ui_img_cache.h"
#include "p4_board.h"
#include "sodium.h"
#include "sg_mem.h"
#include "ui_big.h"
#include "p4_tor.h"
#include "p4_broker.h"
#include "sg_files.h"             /* Phone 19y: workpk */
#include "sg_meta.h"
#include "sg_outfile.h"
#include "sg_profile.h"
#include "sg_xftp.h"
#include "p4_send.h"

#if CONFIG_SIMPLEGO_TEST_SERIAL_BY_DEVICE
#if CONFIG_ESP_CONSOLE_UART
#include "driver/uart.h"
#include "driver/uart_vfs.h"
#else
#include "driver/usb_serial_jtag.h"
#include "driver/usb_serial_jtag_vfs.h"
#endif

static const char *TAG = "UI_TEST";

#define GO_CX   (UI_W / 2)
#define GO_CY   UI_GO_CY

/* ---- template release 1: a level-2 page with demo cells ---- */
#include "screens/ui_level2.h"
#include "ui_apps.h"
#include "p4_apps.h"
#include "screens/ui_home.h"
static int s_l2demo_n;
static void l2demo_build(ui_l2_t *l)
{
    static const lv_image_dsc_t *const ic[4] = { &ui_img_c18_star, &ui_img_c18_people, &ui_img_c18_folder,
                                                 &ui_img_c18_heart };
    ui_l2_summary(l, 0, s_l2demo_n, NULL, "Cells");
    ui_l2_summary(l, 1, 12, "MB", "Storage");
    ui_l2_summary(l, 2, 3, NULL, "Active");
    for (int i = 0; i < s_l2demo_n; i++) {
        char n[24];
        snprintf(n, sizeof(n), "Demo %d", i + 1);
        ui_l2_cell_t c = { .ring = i % 3 ? &ui_img_ring40_on : &ui_img_ring40_off, .icon = ic[i % 4], .name = n,
                           .tech = "v1.3.0 · SimpleGo", .status = "Active", .status_color = 0x8FD9A8,
                           .active = i % 3 != 0 };
        ui_l2_cell(l, &c);
    }
    ui_l2_action(l, 0, &ui_img_a18_sec_refresh, "Updates", NULL, NULL);
    ui_l2_action(l, 1, &ui_img_a18_bag, "Store", NULL, NULL);
    ui_l2_action(l, 2, &ui_img_a18_settings, "Manage", NULL, NULL);
}
static void l2demo_set(int sec, int n)
{
    s_l2demo_n = n;
    ui_l2_register(sec, l2demo_build);
}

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

/* Phone 19h: a swipe whose finger moves every 4 ms, so every read of the
 * touch (each LVGL refresh) finds it moved: the frames are what drawing
 * allows, not what the 16 ms steps of swipe() let through */
static void swipe_fine(int x1, int y1, int x2, int y2, int ms)
{
    vp_init();
    if (ms < 60) ms = 60;
    int steps = ms / 4;
    finger(x1, y1, true);
    vTaskDelay(pdMS_TO_TICKS(40));
    TickType_t last = xTaskGetTickCount();
    for (int i = 1; i <= steps; i++) {
        finger(x1 + (x2 - x1) * i / steps, y1 + (y2 - y1) * i / steps, true);
        vTaskDelayUntil(&last, pdMS_TO_TICKS(4));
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
    /* Phone 19: the lock calculator covers the screen on the top layer */
    lv_obj_t *src = lv_screen_active();
    lv_obj_t *top = lv_layer_top();
    for (uint32_t i = 0; top && i < lv_obj_get_child_count(top); i++) {
        lv_obj_t *o = lv_obj_get_child(top, i);
        if (!lv_obj_is_hidden(o) && lv_obj_get_width(o) >= UI_W && lv_obj_get_height(o) >= UI_H) src = top;
    }
    lv_draw_buf_t *buf = lv_snapshot_take(src, LV_COLOR_FORMAT_RGB888);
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
    ui_nav_ppa_wait();                  /* Phone 24b: a composed frame whole, not half */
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

/* ---- bench: what a full-screen frame costs at 24 bit (a measurement for
 * the transitions; the panel keeps scanning out meanwhile) ---- */
#define BENCH_N 10

static uint32_t bench_us(int64_t t0)
{
    return (uint32_t)((esp_timer_get_time() - t0) / BENCH_N);
}

static bool bench_cpy_cb(async_memcpy_handle_t h, async_memcpy_event_t *e, void *arg)
{
    (void)h;
    (void)e;
    BaseType_t w = pdFALSE;
    xSemaphoreGiveFromISR((SemaphoreHandle_t)arg, &w);
    return w == pdTRUE;
}

static bool bench_ppa_cb(ppa_client_handle_t c, ppa_event_data_t *e, void *u)
{
    (void)c;
    (void)e;
    BaseType_t w = pdFALSE;
    xSemaphoreGiveFromISR((SemaphoreHandle_t)u, &w);
    return w == pdTRUE;
}

static void bench_ppa(void)
{
    const uint32_t W = UI_W, H = UI_H;
    size_t n24 = (size_t)W * H * 3, n16 = (size_t)W * H * 2, n8 = (size_t)W * H;
    uint8_t *a = heap_caps_aligned_calloc(128, 1, n24 + 128, MALLOC_CAP_SPIRAM);
    uint8_t *b = heap_caps_aligned_calloc(128, 1, n24 + 128, MALLOC_CAP_SPIRAM);
    uint8_t *m = heap_caps_aligned_calloc(128, 1, n8 + 128, MALLOC_CAP_SPIRAM);
    ppa_client_handle_t cb = NULL, cs = NULL, cf = NULL;
    ppa_client_config_t c1 = { .oper_type = PPA_OPERATION_BLEND, .max_pending_trans_num = 1 };
    ppa_client_config_t c2 = { .oper_type = PPA_OPERATION_SRM, .max_pending_trans_num = 1 };
    ppa_client_config_t c3 = { .oper_type = PPA_OPERATION_FILL, .max_pending_trans_num = 1 };
    if (!a || !b || !m || ppa_register_client(&c1, &cb) != ESP_OK || ppa_register_client(&c2, &cs) != ESP_OK ||
        ppa_register_client(&c3, &cf) != ESP_OK) {
        ESP_LOGW(TAG, "bench: no memory or PPA");
        goto out;
    }
    esp_cache_msync(a, n24 + 128, ESP_CACHE_MSYNC_FLAG_DIR_C2M);
    esp_cache_msync(b, n24 + 128, ESP_CACHE_MSYNC_FLAG_DIR_C2M);
    esp_cache_msync(m, n8 + 128, ESP_CACHE_MSYNC_FLAG_DIR_C2M);
    static const ppa_blend_color_mode_t cm[2] = { PPA_BLEND_COLOR_MODE_RGB888, PPA_BLEND_COLOR_MODE_RGB565 };
    static const int px[2] = { 3, 2 };
    for (int k = 0; k < 2; k++) {
        size_t n = k ? n16 : n24;
        /* a page copy as ppa_page does it: background the page, foreground
         * a fixed colour at alpha 0 over an A8 dummy */
        ppa_blend_oper_config_t c = {
            .in_bg = { .buffer = a, .pic_w = W, .pic_h = H, .block_w = W, .block_h = H, .blend_cm = cm[k] },
            .bg_alpha_update_mode = PPA_ALPHA_FIX_VALUE,
            .bg_alpha_fix_val = 255,
            .in_fg = { .buffer = m, .pic_w = W, .pic_h = H, .block_w = W, .block_h = H,
                       .blend_cm = PPA_BLEND_COLOR_MODE_A8 },
            .fg_alpha_update_mode = PPA_ALPHA_FIX_VALUE,
            .fg_alpha_fix_val = 0,
            .out = { .buffer = b, .buffer_size = n + 128, .pic_w = W, .pic_h = H, .blend_cm = cm[k] },
            .mode = PPA_TRANS_MODE_BLOCKING,
        };
        int64_t t = esp_timer_get_time();
        for (int i = 0; i < BENCH_N; i++) ppa_do_blend(cb, &c);
        uint32_t us_blend = bench_us(t);
        /* the CPU's part of it: the driver's cache syncs before the start */
        {
            ppa_client_handle_t q = NULL;
            ppa_client_config_t cq = { .oper_type = PPA_OPERATION_BLEND, .max_pending_trans_num = 1 };
            SemaphoreHandle_t dn = xSemaphoreCreateBinary();
            ppa_event_callbacks_t cbs = { .on_trans_done = bench_ppa_cb };
            if (dn && ppa_register_client(&cq, &q) == ESP_OK && ppa_client_register_event_callbacks(q, &cbs) == ESP_OK) {
                c.mode = PPA_TRANS_MODE_NON_BLOCKING;
                c.user_data = dn;
                int64_t call = 0;
                t = esp_timer_get_time();
                for (int i = 0; i < BENCH_N; i++) {
                    int64_t t0 = esp_timer_get_time();
                    ppa_do_blend(q, &c);
                    call += esp_timer_get_time() - t0;
                    xSemaphoreTake(dn, pdMS_TO_TICKS(100));
                }
                ESP_LOGI(TAG, "bench %d bit: a queued full-screen blend: the call %lu us, done after %lu us",
                         k ? 16 : 24, (unsigned long)(call / BENCH_N), (unsigned long)bench_us(t));
                c.mode = PPA_TRANS_MODE_BLOCKING;
                c.user_data = NULL;
            }
            if (q) ppa_unregister_client(q);
            if (dn) vSemaphoreDelete(dn);
        }
        /* the same, the A8 dummy only 1 px wide (pic_w 1: its rows repeat?) */
        ppa_srm_oper_config_t s = {
            .in = { .buffer = a, .pic_w = W, .pic_h = H, .block_w = W, .block_h = H,
                    .srm_cm = k ? PPA_SRM_COLOR_MODE_RGB565 : PPA_SRM_COLOR_MODE_RGB888 },
            .out = { .buffer = b, .buffer_size = n + 128, .pic_w = W, .pic_h = H,
                     .srm_cm = k ? PPA_SRM_COLOR_MODE_RGB565 : PPA_SRM_COLOR_MODE_RGB888 },
            .rotation_angle = PPA_SRM_ROTATION_ANGLE_0,
            .scale_x = 1.0f,
            .scale_y = 1.0f,
            .mode = PPA_TRANS_MODE_BLOCKING,
        };
        t = esp_timer_get_time();
        for (int i = 0; i < BENCH_N; i++) ppa_do_scale_rotate_mirror(cs, &s);
        uint32_t us_srm = bench_us(t);
        ppa_fill_oper_config_t f = {
            .out = { .buffer = b, .buffer_size = n + 128, .pic_w = W, .pic_h = H,
                     .fill_cm = k ? PPA_FILL_COLOR_MODE_RGB565 : PPA_FILL_COLOR_MODE_RGB888 },
            .fill_block_w = W,
            .fill_block_h = H,
            .mode = PPA_TRANS_MODE_BLOCKING,
        };
        t = esp_timer_get_time();
        for (int i = 0; i < BENCH_N; i++) ppa_do_fill(cf, &f);
        uint32_t us_fill = bench_us(t);
        ESP_LOGI(TAG, "bench %d bit, full screen: PPA blend %lu us, SRM copy %lu us, fill %lu us", k ? 16 : 24,
                 (unsigned long)us_blend, (unsigned long)us_srm, (unsigned long)us_fill);
        (void)px;
    }
    /* an ARGB8888 element over the RGB888 screen, full screen */
    {
        uint8_t *e = heap_caps_aligned_calloc(128, 1, (size_t)W * H * 4 + 128, MALLOC_CAP_SPIRAM);
        if (e) {
            esp_cache_msync(e, (size_t)W * H * 4 + 128, ESP_CACHE_MSYNC_FLAG_DIR_C2M);
            ppa_blend_oper_config_t c = {
                .in_bg = { .buffer = b, .pic_w = W, .pic_h = H, .block_w = W, .block_h = H,
                           .blend_cm = PPA_BLEND_COLOR_MODE_RGB888 },
                .bg_alpha_update_mode = PPA_ALPHA_FIX_VALUE,
                .bg_alpha_fix_val = 255,
                .in_fg = { .buffer = e, .pic_w = W, .pic_h = H, .block_w = W, .block_h = H,
                           .blend_cm = PPA_BLEND_COLOR_MODE_ARGB8888 },
                .fg_alpha_update_mode = PPA_ALPHA_NO_CHANGE,
                .out = { .buffer = b, .buffer_size = n24 + 128, .pic_w = W, .pic_h = H,
                         .blend_cm = PPA_BLEND_COLOR_MODE_RGB888 },
                .mode = PPA_TRANS_MODE_BLOCKING,
            };
            int64_t t = esp_timer_get_time();
            for (int i = 0; i < BENCH_N; i++) ppa_do_blend(cb, &c);
            ESP_LOGI(TAG, "bench 24 bit: ARGB8888 over the screen, full screen: %lu us", (unsigned long)bench_us(t));
            heap_caps_free(e);
        }
    }
    /* copies by the CPU and by the AXI GDMA */
    int64_t t = esp_timer_get_time();
    for (int i = 0; i < BENCH_N; i++) memcpy(b, a, n24);
    uint32_t us_cpu = bench_us(t);
    uint32_t us_dma = 0;
    async_memcpy_config_t mc = ASYNC_MEMCPY_DEFAULT_CONFIG();
    mc.backlog = 32;
    async_memcpy_handle_t h = NULL;
    SemaphoreHandle_t done = xSemaphoreCreateBinary();
    if (done && esp_async_memcpy_install_gdma_axi(&mc, &h) == ESP_OK) {
        t = esp_timer_get_time();
        for (int i = 0; i < BENCH_N; i++) {
            /* one call moves at most a few descriptors' worth: in 64 KB pieces */
            for (size_t o = 0; o < n24; o += 65536) {
                size_t len = n24 - o < 65536 ? n24 - o : 65536;
                if (esp_async_memcpy(h, b + o, a + o, len, o + len >= n24 ? bench_cpy_cb : NULL, done) != ESP_OK) {
                    ESP_LOGW(TAG, "bench: async memcpy refused");
                    break;
                }
            }
            xSemaphoreTake(done, pdMS_TO_TICKS(200));
        }
        us_dma = bench_us(t);
        esp_async_memcpy_uninstall(h);
    }
    if (done) vSemaphoreDelete(done);
    ESP_LOGI(TAG, "bench 24 bit, full screen (%u bytes): CPU memcpy %lu us, AXI GDMA copy %lu us", (unsigned)n24,
             (unsigned long)us_cpu, (unsigned long)us_dma);
out:
    if (cb) ppa_unregister_client(cb);
    if (cs) ppa_unregister_client(cs);
    if (cf) ppa_unregister_client(cf);
    heap_caps_free(a);
    heap_caps_free(b);
    heap_caps_free(m);
}

/* the GO dock drawn on its own (a snapshot), as LVGL draws it per frame
 * while it stays over a transition */
/* ---- the panel's stream under load (Phone 15c) ----
 * starve MS: both cores write 4 MB of PSRAM each, over and over, and the
 * AXI GDMA copies 1 MB blocks, for MS ms: the DSI bridge's FIFO may run
 * empty (an underrun). dsi color RGB: the colour the bridge sends while
 * its FIFO is empty (30 bit, 10 per channel; reset: 0x3FFF, blue). */
#include "soc/mipi_dsi_bridge_struct.h"

static volatile bool s_starve_on;

static void starve_task(void *arg)
{
    uint8_t *b = arg;
    while (s_starve_on) memset(b, 0x5A, 4 * 1024 * 1024);
    vTaskDelete(NULL);
}

static void starve(int ms)
{
    uint8_t *b0 = heap_caps_malloc(4 * 1024 * 1024, MALLOC_CAP_SPIRAM);
    uint8_t *b1 = heap_caps_malloc(4 * 1024 * 1024, MALLOC_CAP_SPIRAM);
    if (!b0 || !b1) {
        ESP_LOGW(TAG, "starve: no memory");
        heap_caps_free(b0);
        heap_caps_free(b1);
        return;
    }
    int64_t t0 = esp_timer_get_time();
    p4_board_stream_log("before the load", t0);
    s_starve_on = true;
    xTaskCreatePinnedToCore(starve_task, "starve0", 3072, b0, 1, NULL, 0);
    xTaskCreatePinnedToCore(starve_task, "starve1", 3072, b1, 1, NULL, 1);
    vTaskDelay(pdMS_TO_TICKS(ms));
    s_starve_on = false;
    vTaskDelay(pdMS_TO_TICKS(100));
    p4_board_stream_log("under the load", t0);
    heap_caps_free(b0);
    heap_caps_free(b1);
}

static void dsi_color(uint32_t v)
{
    MIPI_DSI_BRIDGE.dpi_rsv_dpi_data.dpi_rsv_data = v & 0x3FFFFFFF;
    MIPI_DSI_BRIDGE.dpi_config_update.dpi_config_update = 1;
    ESP_LOGI(TAG, "DSI underrun colour 0x%08lx", (unsigned long)(v & 0x3FFFFFFF));
}

static void bench_dock(void)
{
    lv_obj_t *dock = ui_go_dock();
    if (!dock) return;
    lvgl_port_lock(0);
    bool was = lv_obj_is_hidden(dock);
    lv_obj_set_hidden(dock, false);
    int64_t t = esp_timer_get_time();
    for (int i = 0; i < BENCH_N; i++) {
        lv_draw_buf_t *s = lv_snapshot_take(dock, LV_COLOR_FORMAT_RGB888);
        if (s) lv_draw_buf_destroy(s);
    }
    uint32_t all = bench_us(t);
    lv_obj_t *pill = NULL;
    for (uint32_t i = 0; i < lv_obj_get_child_count(dock); i++) {
        lv_obj_t *ch = lv_obj_get_child(dock, (int32_t)i);
        if (lv_obj_get_child_count(ch) > 0) pill = ch;
    }
    uint32_t no_pill = 0;
    if (pill) {
        lv_obj_set_hidden(pill, true);
        t = esp_timer_get_time();
        for (int i = 0; i < BENCH_N; i++) {
            lv_draw_buf_t *s = lv_snapshot_take(dock, LV_COLOR_FORMAT_RGB888);
            if (s) lv_draw_buf_destroy(s);
        }
        no_pill = bench_us(t);
        lv_obj_set_hidden(pill, false);
    }
    uint32_t scaled = 0;
    if (pill) {
        int32_t sc = lv_obj_get_style_transform_scale_x(pill, 0);
        lv_obj_set_style_transform_scale(pill, 240, 0);
        t = esp_timer_get_time();
        for (int i = 0; i < BENCH_N; i++) {
            lv_draw_buf_t *s = lv_snapshot_take(dock, LV_COLOR_FORMAT_RGB888);
            if (s) lv_draw_buf_destroy(s);
        }
        scaled = bench_us(t);
        lv_obj_set_style_transform_scale(pill, sc, 0);
    }
    lv_obj_set_hidden(dock, was);
    lvgl_port_unlock();
    ESP_LOGI(TAG, "bench: the dock drawn %lu us, without the button %lu us, the button pressed (scaled) %lu us",
             (unsigned long)all, (unsigned long)no_pill, (unsigned long)scaled);
}

static void mem(void)
{
    lv_mem_monitor_t m;
    lvgl_port_lock(0);
    lv_mem_monitor(&m);
    lvgl_port_unlock();
    ESP_LOGI(TAG, "MEM: internal free %u KB (largest %u KB, minimum ever %u KB), PSRAM free %u KB "
             "(largest %u KB, minimum ever %u KB), LVGL used %u KB of %u KB",
             (unsigned)(heap_caps_get_free_size(MALLOC_CAP_INTERNAL) / 1024),
             (unsigned)(heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL) / 1024),
             (unsigned)(heap_caps_get_minimum_free_size(MALLOC_CAP_INTERNAL) / 1024),
             (unsigned)(heap_caps_get_free_size(MALLOC_CAP_SPIRAM) / 1024),
             (unsigned)(heap_caps_get_largest_free_block(MALLOC_CAP_SPIRAM) / 1024),
             (unsigned)(heap_caps_get_minimum_free_size(MALLOC_CAP_SPIRAM) / 1024),
             (unsigned)((m.total_size - m.free_size) / 1024), (unsigned)(m.total_size / 1024));
    /* the shared block (Argon2id, the page images) */
    sg_mem_arena_stats_t a;
    sg_mem_arena_stats(&a);
    ui_big_stats_t g;
    ui_big_stats(&g);
    ESP_LOGI(TAG, "MEM: shared block %u KB, held by %s; Argon2id %lu times (%lu found it held), page "
             "images %lu (%lu found it held), the longest wait %lu ms, asked to clear %lu times; zeroed "
             "%u KB at most per use, the last %u KB in %lu us, the longest %lu us",
             (unsigned)(a.size / 1024), sg_mem_arena_user_name(a.holder), (unsigned long)a.takes[SG_ARENA_ARGON2],
             (unsigned long)a.busy[SG_ARENA_ARGON2], (unsigned long)a.takes[SG_ARENA_UI],
             (unsigned long)a.busy[SG_ARENA_UI], (unsigned long)a.waited_ms_max, (unsigned long)a.reclaims,
             (unsigned)(a.dirty_max / 1024), (unsigned)(a.zero_bytes_last / 1024), (unsigned long)a.zero_us_last,
             (unsigned long)a.zero_us_max);
    ESP_LOGI(TAG, "MEM: page images: %lu in the block, %lu from the heap; %u KB in use (the most %u KB); "
             "%lu KB zeroed after use in %lu ms; handed back %lu times",
             (unsigned long)g.in_block, (unsigned long)g.from_heap, (unsigned)(g.used / 1024),
             (unsigned)(g.peak / 1024), (unsigned long)g.zeroed_kb, (unsigned long)g.zero_ms,
             (unsigned long)g.handed_back);
    /* stack never used so far by the tasks that build and draw pages */
    static const char *const tasks[] = { "taskLVGL", "p4_events", "ui_work", "ui_net", "ui_test", "ui_zero" };
    for (size_t i = 0; i < sizeof(tasks) / sizeof(tasks[0]); i++) {
        TaskHandle_t t = xTaskGetHandle(tasks[i]);
        if (t) ESP_LOGI(TAG, "MEM: %s stack: %u bytes never used", tasks[i], (unsigned)uxTaskGetStackHighWaterMark(t));
    }
}

/* Phone 19c "budget": the memory budget in one go (numbers only). The
 * tasks need CONFIG_FREERTOS_USE_TRACE_FACILITY (the 19c test overlay). */
static void budget_caps(const char *which, uint32_t caps)
{
    multi_heap_info_t i;
    heap_caps_get_info(&i, caps);
    ESP_LOGI(TAG, "BUDGET heap %s: total %u free %u used %u lowest-free %u largest-free %u blocks %u",
             which, (unsigned)(i.total_free_bytes + i.total_allocated_bytes), (unsigned)i.total_free_bytes,
             (unsigned)i.total_allocated_bytes, (unsigned)i.minimum_free_bytes,
             (unsigned)i.largest_free_block, (unsigned)i.allocated_blocks);
}

/* Phone 19x: "awake on|off": no auto-lock while on (a READY held for an hour) */
static void awake_tick(lv_timer_t *t)
{
    (void)t;
    lv_display_trigger_activity(NULL);
}

static void awake(bool on)
{
    static lv_timer_t *t;
    lvgl_port_lock(0);
    if (on && !t) t = lv_timer_create(awake_tick, 5000, NULL);
    if (!on && t) {
        lv_timer_delete(t);
        t = NULL;
    }
    if (t) lv_display_trigger_activity(NULL);
    lvgl_port_unlock();
    ESP_LOGI(TAG, "awake %s", t ? "on" : "off");
}

static void budget_sd(void)
{
    FATFS *fs = NULL;
    DWORD clusters = 0;
    if (f_getfree("0:", &clusters, &fs) == FR_OK && fs) {
#if FF_MAX_SS != FF_MIN_SS
        unsigned ss = fs->ssize;
#else
        unsigned ss = FF_MAX_SS;
#endif
        ESP_LOGI(TAG, "BUDGET sd fs: type %u (2 FAT16, 3 FAT32, 4 exFAT), cluster %u B, %lu clusters free = %llu KB",
                 (unsigned)fs->fs_type, (unsigned)fs->csize * ss, (unsigned long)clusters,
                 (unsigned long long)clusters * fs->csize * ss / 1024);  // log-ok: sizes only
    }
    uint64_t tot = 0, fr = 0;
    if (esp_vfs_fat_info("/sdcard", &tot, &fr) == ESP_OK) {
        ESP_LOGI(TAG, "BUDGET sd: %llu MB total, %llu MB free", (unsigned long long)(tot / (1024 * 1024)),
                 (unsigned long long)(fr / (1024 * 1024)));
    } else {
        ESP_LOGI(TAG, "BUDGET sd: fat info failed");
    }
    /* top level of the data tree: directory names are fixed, sizes summed (no file names logged) */
    static const char *const dirs[] = { "/sdcard", "/sdcard/simplego", "/sdcard/simplego/data", "/sdcard/simplego/msgs" };
    for (size_t d = 0; d < sizeof(dirs) / sizeof(dirs[0]); d++) {
        DIR *dir = opendir(dirs[d]);
        if (!dir) continue;
        struct dirent *e;
        unsigned nf = 0, nd = 0;
        unsigned long long bytes = 0;
        char path[300];
        while ((e = readdir(dir)) != NULL) {
            snprintf(path, sizeof(path), "%s/%s", dirs[d], e->d_name);
            struct stat st;
            if (stat(path, &st) != 0) continue;
            if (S_ISDIR(st.st_mode)) {
                nd++;
                if (d == 0) ESP_LOGI(TAG, "BUDGET sd root dir: %s", e->d_name);   // log-ok: top-level directory names are fixed
            }
            else { nf++; bytes += (unsigned long long)st.st_size; }
        }
        closedir(dir);
        ESP_LOGI(TAG, "BUDGET sd dir %s: %u files (%llu KB), %u dirs", dirs[d], nf, bytes / 1024, nd);
    }
}

static void budget_sd_speed(void)
{
    /* synthetic 4 MB file (not user data): write, read back in 32 KB chunks, delete */
    const char *path = "/sdcard/simplego/budget4mb.bin";
    enum { CH = 32768, N = 128 };
    uint8_t *b = heap_caps_malloc(CH, MALLOC_CAP_SPIRAM);
    if (!b) return;
    memset(b, 0x5a, CH);
    int64_t t0 = esp_timer_get_time();
    FILE *f = fopen(path, "wb");
    if (!f) { free(b); ESP_LOGI(TAG, "BUDGET sd speed: cannot write"); return; }
    for (int i = 0; i < N; i++) fwrite(b, 1, CH, f);
    fclose(f);
    int64_t t1 = esp_timer_get_time();
    f = fopen(path, "rb");
    size_t got = 0;
    if (f) { size_t r; while ((r = fread(b, 1, CH, f)) > 0) got += r; fclose(f); }
    int64_t t2 = esp_timer_get_time();
    f = fopen(path, "rb");
    size_t got2 = 0;
    if (f) { size_t r; while ((r = fread(b, 1, 4096, f)) > 0) got2 += r; fclose(f); }
    int64_t t3 = esp_timer_get_time();
    remove(path);
    free(b);
    ESP_LOGI(TAG, "BUDGET sd speed: write 4 MB %lld ms, read 4 MB (32 KB chunks) %lld ms = %lld KB/s, "
             "read 4 MB (4 KB chunks) %lld ms = %lld KB/s (got %u/%u)",
             (long long)((t1 - t0) / 1000), (long long)((t2 - t1) / 1000),
             (long long)(got / 1024 * 1000000 / (t2 - t1 ? t2 - t1 : 1)), (long long)((t3 - t2) / 1000),
             (long long)(got2 / 1024 * 1000000 / (t3 - t2 ? t3 - t2 : 1)), (unsigned)got, (unsigned)got2);
}

static void budget(const char *arg)
{
    budget_caps("internal", MALLOC_CAP_INTERNAL);
    budget_caps("dma", MALLOC_CAP_DMA);
    budget_caps("internal+dma", MALLOC_CAP_INTERNAL | MALLOC_CAP_DMA);
    budget_caps("psram", MALLOC_CAP_SPIRAM);
    budget_caps("8bit", MALLOC_CAP_8BIT);
    lv_mem_monitor_t m;
    lvgl_port_lock(0);
    lv_mem_monitor(&m);
    lvgl_port_unlock();
    ESP_LOGI(TAG, "BUDGET lvgl heap: total %u used %u free %u biggest-free %u max-used %u",
             (unsigned)m.total_size, (unsigned)(m.total_size - m.free_size), (unsigned)m.free_size,
             (unsigned)m.free_biggest_size, (unsigned)m.max_used);
    sg_mem_arena_stats_t a;
    sg_mem_arena_stats(&a);
    ESP_LOGI(TAG, "BUDGET sg_mem arena: %u KB held by %s", (unsigned)(a.size / 1024),
             sg_mem_arena_user_name(a.holder));
#if CONFIG_SG_MEM_TRACK
    sg_mem_stats_t ms;
    sg_mem_stats(&ms);
    ESP_LOGI(TAG, "BUDGET sg_mem core heap: %u blocks, %u KB live, peak %u KB", (unsigned)ms.blocks,
             (unsigned)(ms.bytes / 1024), (unsigned)(ms.peak_bytes / 1024));
#endif
#if configUSE_TRACE_FACILITY
    UBaseType_t n = uxTaskGetNumberOfTasks() + 4;
    TaskStatus_t *ts = heap_caps_calloc(n, sizeof(*ts), MALLOC_CAP_SPIRAM);
    if (ts) {
        n = uxTaskGetSystemState(ts, n, NULL);
        for (UBaseType_t i = 0; i < n; i++) {
            // log-ok: a FreeRTOS task name
            ESP_LOGI(TAG, "BUDGET task %s: prio %u stack-never-used %u bytes, stack in %s", ts[i].pcTaskName,
                     (unsigned)ts[i].uxCurrentPriority, (unsigned)ts[i].usStackHighWaterMark,
                     esp_ptr_external_ram(ts[i].pxStackBase) ? "PSRAM" : "internal");
        }
        heap_caps_free(ts);
    }
#endif
    esp_partition_iterator_t it = esp_partition_find(ESP_PARTITION_TYPE_ANY, ESP_PARTITION_SUBTYPE_ANY, NULL);
    for (; it; it = esp_partition_next(it)) {
        const esp_partition_t *p = esp_partition_get(it);
        ESP_LOGI(TAG, "BUDGET partition %s: type 0x%02x sub 0x%02x offset 0x%x size %u KB", p->label,
                 (unsigned)p->type, (unsigned)p->subtype, (unsigned)p->address, (unsigned)(p->size / 1024));
    }
    esp_partition_iterator_release(it);
    nvs_stats_t st;
    if (nvs_get_stats(NULL, &st) == ESP_OK) {
        ESP_LOGI(TAG, "BUDGET nvs default: used %u free %u total %u entries", (unsigned)st.used_entries,
                 (unsigned)st.free_entries, (unsigned)st.total_entries);
    }
    budget_sd();
    if (arg && strstr(arg, "speed")) budget_sd_speed();
}

/* a UI command under the LVGL lock */
static bool locked(bool (*fn)(const char *), const char *arg)
{
    lvgl_port_lock(0);
    bool ok = fn(arg);
    lvgl_port_unlock();
    return ok;
}

static bool locked_int(bool (*fn)(int), int arg)
{
    lvgl_port_lock(0);
    bool ok = fn(arg);
    lvgl_port_unlock();
    return ok;
}

/* ======================================================================
 * Phone 26: the App host ("app ...")
 * ====================================================================*/

typedef struct {
    char id[40];
    int n;
} app_cycle_t;

static app_cycle_t s_cyc;
static volatile bool s_cyc_busy;

static int app_hooks_of(const char *id)
{
    int n = 0;
    for (int t = 0; t < SG_HOOK_TYPE_COUNT; t++) n += sg_hooks_of((sg_hook_type_t)t, id) != NULL;
    return n;
}

/* the Vault's top items and folders, every area (as its wipe checks) */
static int app_vault_items(void)
{
    sg_files_node_t *nodes = heap_caps_malloc(sizeof(sg_files_node_t) * 8, MALLOC_CAP_SPIRAM);
    int n = 0;
    for (int a = 0; nodes && a < SG_AREA_COUNT; a++) {
        int k = sg_files_list((sg_area_t)a, 0, nodes, 8);
        if (k > 0) n += k;
    }
    heap_caps_free(nodes);
    return n;
}

static bool app_cyc_ok(bool cond, const char *what, int i, int *bad)
{
    if (!cond) {
        (*bad)++;
        ESP_LOGE(TAG, "CYCLE %d: FAILED %s", i, what);
    }
    return cond;
}

/* Activate, Deactivate, Activate, Remove (and installed again), n times,
 * on a task of its own (the lifecycle runs off the UI task); after each
 * Deactivate (STOP_KEEP_DATA) and each Remove: no hook of the App, no
 * service running, the ledgers at their start values */
static void app_cycle_task(void *arg)
{
    app_cycle_t c = s_cyc;
    const sg_app_desc_t *d = sg_apphost_find(c.id);
    int bad = 0;
    /* the start values with the App installed and off (its own grants not
     * in them) */
    if (!sg_apphost_installed(c.id)) sg_apphost_install(c.id);
    if (d->deactivate_policy == SG_APP_STOP_KEEP_DATA && sg_apphost_active(c.id)) sg_apphost_deactivate(c.id);
    size_t li0, lp0, li, lp;
    int g0, g;
    p4_broker_ledger(&li0, &lp0, &g0);
    size_t fi0 = heap_caps_get_free_size(MALLOC_CAP_INTERNAL);
    int64_t t0 = esp_timer_get_time();
    bool stop = d->deactivate_policy == SG_APP_STOP_KEEP_DATA;
    ESP_LOGI(TAG, "CYCLES %s: %d begin; ledger internal %u B, PSRAM %u B, grants %d; internal free %u B", c.id, c.n,
             (unsigned)li0, (unsigned)lp0, g0, (unsigned)fi0);  // log-ok: an App ID and numbers
    for (int i = 1; i <= c.n && bad == 0; i++) {
        sg_app_err_t e;
        if (!sg_apphost_installed(c.id)) sg_apphost_install(c.id);
        if (!sg_apphost_active(c.id)) {
            e = sg_apphost_activate(c.id, false);
            app_cyc_ok(e == SG_APP_OK, "activate", i, &bad);
        }
        int h_on = app_hooks_of(c.id), r_on = sg_apphost_running(c.id);
        e = sg_apphost_deactivate(c.id);
        app_cyc_ok(e == SG_APP_OK, "deactivate", i, &bad);
        p4_broker_ledger(&li, &lp, &g);
        int h_off = app_hooks_of(c.id);
        if (stop) {
            app_cyc_ok(h_off == 0, "hooks after deactivate", i, &bad);
            app_cyc_ok(sg_apphost_running(c.id) == 0, "services after deactivate", i, &bad);
            app_cyc_ok(li == li0 && lp == lp0 && g == g0, "ledger after deactivate", i, &bad);
        } else {
            app_cyc_ok(sg_hooks_of(SG_HOOK_SECTION_ENTRY, c.id) == NULL && sg_hooks_of(SG_HOOK_QUICK_FN, c.id) == NULL,
                       "visible hooks after deactivate", i, &bad);
        }
        e = sg_apphost_activate(c.id, false);
        app_cyc_ok(e == SG_APP_OK, "activate again", i, &bad);
        /* what Remove must delete */
        int items0 = -1;
        if (strcmp(c.id, P4_APP_VAULT_ID) == 0 && sg_files_ready()) {
            char nm[16];
            snprintf(nm, sizeof(nm), "c26_%d", i);
            uint32_t fid;
            int frc = sg_files_folder_new(SG_AREA_DOCUMENTS, 0, nm, &fid);
            items0 = app_vault_items();
            if (frc != SG_FILES_OK) ESP_LOGW(TAG, "CYCLE %d: lab folder not made (%d)", i, frc);
        }
        if (strcmp(c.id, P4_APP_TOR_ID) == 0) p4_tor_console("data");
        e = sg_apphost_remove(c.id);
        app_cyc_ok(e == SG_APP_OK, "remove", i, &bad);
        p4_broker_ledger(&li, &lp, &g);
        app_cyc_ok(!sg_apphost_installed(c.id), "not installed after remove", i, &bad);
        app_cyc_ok(app_hooks_of(c.id) == 0, "hooks after remove", i, &bad);
        app_cyc_ok(sg_apphost_running(c.id) == 0, "services after remove", i, &bad);
        app_cyc_ok(li == li0 && lp == lp0 && g == g0, "ledger after remove", i, &bad);
        int items1 = items0 >= 0 ? app_vault_items() : -1;
        if (items0 >= 0) app_cyc_ok(items1 == 0, "vault empty after remove", i, &bad);
        if (strcmp(c.id, P4_APP_TOR_ID) == 0) p4_tor_console("data");
        ESP_LOGI(TAG, "CYCLE %d %s: on %d hook(s) %d service(s); off %d hook(s); removed: ledger internal %u B, PSRAM "
                 "%u B, grants %d; vault items %d -> %d; internal free %u B",
                 i, c.id, h_on, r_on, h_off, (unsigned)li, (unsigned)lp, g, items0, items1,
                 (unsigned)heap_caps_get_free_size(MALLOC_CAP_INTERNAL));  // log-ok: an App ID and numbers
    }
    /* back as it was: installed, and on for the Vault */
    sg_apphost_install(c.id);
    if (!stop) sg_apphost_activate(c.id, false);
    p4_broker_ledger(&li, &lp, &g);
    ESP_LOGI(TAG, "CYCLES %s: %s, %d failed in %lld ms; ledger internal %u -> %u B, PSRAM %u -> %u B, grants %d -> %d; "
             "internal free %u -> %u B (lowest %u B)",
             c.id, bad ? "FAIL" : "PASS", bad, (long long)((esp_timer_get_time() - t0) / 1000), (unsigned)li0,
             (unsigned)li, (unsigned)lp0, (unsigned)lp, g0, g, (unsigned)fi0,
             (unsigned)heap_caps_get_free_size(MALLOC_CAP_INTERNAL),
             (unsigned)heap_caps_get_minimum_free_size(MALLOC_CAP_INTERNAL));  // log-ok: an App ID and numbers
    p4_apps_test_report();
    s_cyc_busy = false;
    vTaskDelete(NULL);
}

static void do_app(const char *arg)
{
    char a[16] = "", b[40] = "", c3[48] = "";
    int n = sscanf(arg, "%15s %39s %47s", a, b, c3);
    if (n < 1 || strcmp(a, "report") == 0) {
        p4_apps_test_report();
    } else if ((strcmp(a, "act") == 0 || strcmp(a, "deact") == 0 || strcmp(a, "remove") == 0 ||
                strcmp(a, "install") == 0) && n >= 2) {
        if (!ui_apps_test_op(a, b, n >= 3 && strcmp(c3, "confirmed") == 0)) ESP_LOGW(TAG, "app %s: unknown App or busy", a);
    } else if (strcmp(a, "ui") == 0 && n >= 3) {
        lvgl_port_lock(0);
        bool ok = ui_apps_test_ui(b, c3);
        lvgl_port_unlock();
        if (!ok) ESP_LOGW(TAG, "app ui: toggle|remove ID");
    } else if (strcmp(a, "cycle") == 0 && n >= 2) {
        if (s_cyc_busy || !sg_apphost_find(b) || strcmp(b, P4_APP_INCOGNITO_ID) == 0) {
            ESP_LOGW(TAG, "app cycle: busy, unknown App, or Incognito (it needs its calculation)");
            return;
        }
        snprintf(s_cyc.id, sizeof(s_cyc.id), "%s", b);
        s_cyc.n = n >= 3 ? atoi(c3) : 20;
        s_cyc_busy = true;
        if (xTaskCreatePinnedToCore(app_cycle_task, "appcyc", 8192, NULL, 4, NULL, 1) != pdPASS) s_cyc_busy = false;
    } else if (strcmp(a, "wipefail") == 0 && n >= 2) {
        p4_apps_test_wipe_fail(b, n >= 3 ? atoi(c3) : 1);
    } else if (strcmp(a, "torstoplimit") == 0 && n >= 2) {
        app_tor_test_stop_limit((uint32_t)atoi(b));
    } else if (strcmp(a, "wipeslow") == 0 && n >= 2) {
        p4_apps_test_wipe_delay(b, n >= 3 ? atoi(c3) : 0);
    } else if (strcmp(a, "failstart") == 0 && n >= 2) {
        p4_apps_test_fail_start(atoi(b) != 0);
    } else if (strcmp(a, "lab") == 0 && n >= 2) {
        lvgl_port_lock(0);
        p4_apps_test_lab_show(strcmp(b, "show") == 0);
        ui_home_apps_changed();
        lvgl_port_unlock();
    } else if (strcmp(a, "lockstate") == 0 && n >= 2) {
        /* the lock state alone (no lock): standby 0 */
        p4_apps_lock_state((sg_lock_state_t)atoi(b));
    } else if (strcmp(a, "ledger") == 0) {
        p4_broker_ledger_report();
    } else if (strcmp(a, "hog") == 0 && n >= 2) {
        /* internal RAM held (KB) so a grant does not fit; 0 frees it */
        static void *hog;
        heap_caps_free(hog);
        hog = atoi(b) > 0 ? heap_caps_malloc((size_t)atoi(b) * 1024, MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT) : NULL;
        ESP_LOGW(TAG, "app hog: %d KB internal held (%s); free internal %u B", hog ? atoi(b) : 0, hog ? "ok" : "none",
                 (unsigned)heap_caps_get_free_size(MALLOC_CAP_INTERNAL));
    } else if (strcmp(a, "dockset") == 0 && n >= 3) {
        /* a Dock key (dock.right.1 ...) set to a token */
        bool ok = false;
        for (int k = 0; k < SG_DOCK_KEY_COUNT; k++) {
            if (strcmp(b, sg_dock_key_name((sg_dock_key_t)k)) == 0) ok = sg_dock_set((sg_dock_key_t)k, c3);
        }
        ESP_LOGI(TAG, "app dockset %s: %s", b, ok ? "stored" : "refused");  // log-ok: a Dock key
    } else {
        ESP_LOGW(TAG, "app report|install|act|deact|remove ID [confirmed]|ui toggle|remove ID|cycle ID [N]|wipefail ID [N]|"
                 "torstoplimit MS|wipeslow ID MS|failstart 0|1|lab show|hide|lockstate N|ledger|hog KB|dockset KEY TOKEN");
    }
}

static bool do_type(const char *s)
{
    return ui_kb_type_test(s);
}

/* Phone 27: "fill N": N bytes typed into the visible keyboard's field in
 * one go: "abcdefghij" repeated (the lab knows its SHA-256), cut to N;
 * "fill 0" empties the field */
static bool do_fill(const char *arg)
{
    long n = strtol(arg, NULL, 10);
    if (n == 0) return ui_kb_clear_test();          /* "fill 0": the field empty */
    if (n < 0 || n > 20000) return false;
    char *t = heap_caps_malloc((size_t)n + 1, MALLOC_CAP_SPIRAM);
    if (!t) return false;
    for (long i = 0; i < n; i++) t[i] = (char)('a' + i % 10);
    t[n] = '\0';
    bool ok = ui_kb_type_test(t);
    heap_caps_free(t);
    return ok;
}

/* "bigblocks": every used PSRAM block of 256 KB or more (size, place):
 * what holds the PSRAM between two moments. Collected first, logged
 * after the walk (the walk holds the heap's lock). */
typedef struct {
    uint32_t kb[48], at_kb[48];
    int n;
} big_t;

static bool big_cb(walker_heap_into_t h, walker_block_info_t b, void *user)
{
    big_t *g = user;
    if (b.used && b.size >= 256 * 1024 && g->n < 48) {
        g->kb[g->n] = (uint32_t)(b.size / 1024);
        g->at_kb[g->n] = (uint32_t)(((intptr_t)b.ptr - h.start) / 1024);
        g->n++;
    }
    return true;
}

static void big_blocks(void)
{
    static big_t g;
    g.n = 0;
    heap_caps_walk(MALLOC_CAP_SPIRAM, big_cb, &g);
    uint32_t sum = 0;
    for (int i = 0; i < g.n; i++) {
        ESP_LOGI(TAG, "bigblock %u KB at +%u KB", (unsigned)g.kb[i], (unsigned)g.at_kb[i]);
        sum += g.kb[i];
    }
    ESP_LOGI(TAG, "bigblocks: %d, %u KB in all", g.n, (unsigned)sum);
}

/* Phone 19u "holders": the PSRAM holders the Phone knows by name, then the
 * large blocks (numbers only; the LVGL lock for the UI's caches) */
static void holders(void)
{
    multi_heap_info_t h;
    heap_caps_get_info(&h, MALLOC_CAP_SPIRAM);
    ESP_LOGI(TAG, "HOLD psram: free %u KB, largest %u KB, lowest free %u KB, used %u KB in %u blocks",
             (unsigned)(h.total_free_bytes / 1024), (unsigned)(h.largest_free_block / 1024),
             (unsigned)(h.minimum_free_bytes / 1024), (unsigned)(h.total_allocated_bytes / 1024),
             (unsigned)h.allocated_blocks);
    sg_mem_arena_stats_t a;
    sg_mem_arena_stats(&a);
    ESP_LOGI(TAG, "HOLD shared block: %u KB, held by %s", (unsigned)(a.size / 1024),
             sg_mem_arena_user_name(a.holder));
    size_t rl = 0;
    p4_tor_region(NULL, &rl);
    ESP_LOGI(TAG, "HOLD Tor region: %u KB", (unsigned)(rl / 1024));
    size_t sh = 0;
    int su = 0, sp = 0;
    uint32_t st = 0;
    p4_files_slots_stats(&sh, &su, &sp, &st);
    ESP_LOGI(TAG, "HOLD bubble picture places: %u KB held, %d in use, at most %d, taken %u times",
             (unsigned)(sh / 1024), su, sp, (unsigned)st);
    sg_mem_stats_t cs;
    sg_mem_stats(&cs);
    ESP_LOGI(TAG, "HOLD core heap: %u KB live in %u blocks, peak %u KB", (unsigned)(cs.bytes / 1024),
             (unsigned)cs.blocks, (unsigned)(cs.peak_bytes / 1024));
    ui_big_stats_t b;
    ui_big_stats(&b);
    ESP_LOGI(TAG, "HOLD page images: %u KB in the block now, at most %u KB; %u to the heap since the start",
             (unsigned)(b.used / 1024), (unsigned)(b.peak / 1024), (unsigned)b.from_heap);
    lvgl_port_lock(0);
    unsigned n, kb, made;
    ui_images_stats(&n, &kb, &made);
    ESP_LOGI(TAG, "HOLD UI images: %u unpacked, %u KB", n, kb);
    ESP_LOGI(TAG, "HOLD bubble cache: %u KB", (unsigned)(ui_bcache_bytes() / 1024));
    lv_mem_monitor_t lm;
    lv_mem_monitor(&lm);
    ESP_LOGI(TAG, "HOLD LVGL heap: %u KB used, at most %u KB", (unsigned)((lm.total_size - lm.free_size) / 1024),
             (unsigned)(lm.max_used / 1024));
    ui_emoji_report();
    lvgl_port_unlock();
    big_blocks();
}

/* Phone 19w "frag": the free PSRAM by block size (counts and KB per class)
 * and the used blocks; collected in the walk, logged after it */
typedef struct {
    uint32_t n[6], kb[6];
    uint32_t used_n, used_kb;
} frag_t;

static bool frag_cb(walker_heap_into_t h, walker_block_info_t b, void *user)
{
    (void)h;
    frag_t *f = user;
    if (b.used) {
        f->used_n++;
        f->used_kb += (uint32_t)(b.size / 1024);
        return true;
    }
    static const size_t LIM[5] = { 4096, 65536, 262144, 1048576, 4194304 };
    int k = 0;
    while (k < 5 && b.size >= LIM[k]) k++;
    f->n[k]++;
    f->kb[k] += (uint32_t)(b.size / 1024);
    return true;
}

/* Phone 19w "fragmap": the used PSRAM per MiB of the heap's address range
 * (KB and blocks), where long-lived blocks split the free space */
#define FMAP_N 48
typedef struct {
    intptr_t start;
    uint32_t kb[FMAP_N], n[FMAP_N];
    bool set;
} fmap_t;

static bool fmap_cb(walker_heap_into_t h, walker_block_info_t b, void *user)
{
    fmap_t *m = user;
    if (!m->set) {
        m->start = h.start;
        m->set = true;
    }
    if (!b.used) return true;
    intptr_t off = (intptr_t)b.ptr - m->start;
    if (off < 0) return true;
    int i = (int)(off >> 20);
    if (i >= FMAP_N) return true;
    m->kb[i] += (uint32_t)((b.size + 1023) / 1024);
    m->n[i]++;
    return true;
}

static void fragmap(void)
{
    static fmap_t m;
    memset(&m, 0, sizeof(m));
    heap_caps_walk(MALLOC_CAP_SPIRAM, fmap_cb, &m);
    char line[200];
    int at = 0;
    for (int i = 0; i < FMAP_N; i++) {
        if (!m.n[i]) continue;
        at += snprintf(line + at, sizeof(line) - at, "%d:%u/%u ", i, (unsigned)m.kb[i], (unsigned)m.n[i]);
        if (at > 150) {
            ESP_LOGI(TAG, "FMAP MiB:KB/blocks %s", line);
            at = 0;
        }
    }
    if (at) ESP_LOGI(TAG, "FMAP MiB:KB/blocks %s", line);
}

static void frag(void)
{
    static frag_t f;
    memset(&f, 0, sizeof(f));
    heap_caps_walk(MALLOC_CAP_SPIRAM, frag_cb, &f);
    ESP_LOGI(TAG, "FRAG psram free by block: <4K %u (%u KB), <64K %u (%u KB), <256K %u (%u KB), <1M %u (%u KB), "
             "<4M %u (%u KB), >=4M %u (%u KB); used %u blocks, %u KB; largest %u KB",
             (unsigned)f.n[0], (unsigned)f.kb[0], (unsigned)f.n[1], (unsigned)f.kb[1], (unsigned)f.n[2],
             (unsigned)f.kb[2], (unsigned)f.n[3], (unsigned)f.kb[3], (unsigned)f.n[4], (unsigned)f.kb[4],
             (unsigned)f.n[5], (unsigned)f.kb[5], (unsigned)f.used_n, (unsigned)f.used_kb,
             (unsigned)(heap_caps_get_largest_free_block(MALLOC_CAP_SPIRAM) / 1024));
}

/* a message on one line: "\n" is a line break (Phone 19j: the message
 * format's blocks) */
static const char *msg_lines(const char *s)
{
    static char m[256];
    size_t o = 0;
    for (; *s && o + 1 < sizeof(m); s++) {
        bool br = s[0] == '\\' && s[1] == 'n';
        m[o++] = br ? '\n' : *s;
        if (br) s++;
    }
    m[o] = '\0';
    return m;
}

/* "msgin [@SECONDS] text": the message stamped that many seconds ago */
static bool msg_ago(const char *s, bool out)
{
    int ago = 0, n = 0;
    if (s[0] == '@' && sscanf(s + 1, "%d %n", &ago, &n) >= 1 && n > 0) s += 1 + n;
    return ui_conv_test_in_ago(msg_lines(s), out, ago);
}

static bool do_msg_in(const char *s)
{
    return msg_ago(s, false);
}

static bool do_msg_out(const char *s)
{
    return msg_ago(s, true);
}

/* text as a received message shows it (emoji as images) into the field:
 * the emoji's display without sending anything */
static bool do_etype(const char *s)
{
    char d[512];
    ui_emoji_display(s, d, sizeof(d));
    return ui_kb_type_test(d);
}

/* Phone 17c: the typed text against what a test meant to type; only
 * whether it matches and where it differs is logged */
static int s_kb_diff;
static uint32_t s_kb_len;

static bool do_kbtext(const char *s)
{
    s_kb_diff = ui_kb_text_test(s, &s_kb_len);
    return s_kb_diff != -2;
}

static bool do_kbclear(const char *s)
{
    (void)s;
    return ui_kb_clear_test();
}

static bool do_kbtune(const char *s)
{
    char name[24] = "";
    int v = 0;
    if (!s || sscanf(s, "%23s %d", name, &v) < 1) return ui_kb_tune_test(NULL, 0);
    return ui_kb_tune_test(name, v);
}

static bool do_kbkeys(const char *s)
{
    (void)s;
    return ui_kb_keys_test();
}

static bool do_action(const char *s)
{
    (void)s;
    return ui_kb_action_test();
}

static bool do_convparts(const char *s)
{
    return ui_conv_test_parts(atoi(s));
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
    ESP_LOGI(TAG, "page %s (transition %d, busy %d, calm %d)", p ? p->def->name : "-", ui_nav_tr_now(),  // log-ok: fixed page name, no user data
             ui_nav_busy(), ui_nav_calm());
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

/* "fx N [in]": play reaction effect N (ui_fx_t) over the page on top, as
 * for a reaction on an own message (or on a received one) */
static bool do_fx(const char *s)
{
    int n = atoi(s);
    ui_page_t *p = ui_nav_top();
    if (!p || n < 0 || n >= UI_FX_COUNT) return false;
    ui_fx_play(p->root, (ui_fx_t)n, strstr(s, "in") == NULL);
    return true;
}

/* Phone 37: "pin 1234=": digits on the PIN pad shown (D delete, C clear, =
 * OK); never logged */
static bool do_pin(const char *s)
{
    return ui_pin_pad_test(s);
}

static bool do_calc(const char *s)
{
    return ui_calc_pad_test(s);
}

/* Phone 17: "open NAME": push a page without names or chat text (the
 * pictures of the report) */
static uint32_t s_fps_f0;
static int64_t s_fps_t0;

static bool do_open(const char *s)
{
    static const struct {
        const char *name;
        const ui_page_def_t *def;
        intptr_t arg;
    } pages[] = {
        { "settings", &ui_pg_settings, 0 },
        { "appearance", &ui_pg_set_appear, 0 },
        { "backgrounds", &ui_pg_set_bg, 0 },
        { "typing", &ui_pg_set_typing, 0 },
        { "colour", &ui_pg_colour, 0 },
        { "display", &ui_pg_set_display, 0 },
        { "about", &ui_pg_set_about, 0 },
        { "storage", &ui_pg_set_storage, 0 },   /* Phone 18 */
        { "relays", &ui_pg_set_relays, 0 },
        { "lock", &ui_pg_set_lock, 0 },
        { "go", &ui_pg_set_go, 0 },             /* Phone 19 */
        { "vault0", &ui_pg_vault_area, 0 },     /* Phone 24: the vault's areas (first frame, fps) */
        { "vault1", &ui_pg_vault_area, 1 },
        { "vault2", &ui_pg_vault_area, 2 },
    };
    for (size_t i = 0; i < sizeof(pages) / sizeof(pages[0]); i++) {
        if (strcmp(s, pages[i].name) == 0) {
            ui_nav_push(pages[i].def, pages[i].arg, UI_TR_PUSH);
            return true;
        }
    }
    /* Phone 18: the chat list's tabs (the vault is one of them) */
    static const char *const tabs[] = { "contacts", "unread", "vault" };
    for (int i = 0; i < 3; i++) {
        if (strcmp(s, tabs[i]) == 0) {
            ui_chats_open_tab(i);
            return true;
        }
    }
    /* Phone 18: "open chat N" opens the conversation of contact slot N
     * (tests open their own test contacts without the list on screen) */
    int idx;
    if (sscanf(s, "chat %d", &idx) == 1 && idx >= 0 && sg_contact_state(idx) != SG_CONTACT_NONE) {
        ui_nav_push(&ui_pg_conv, idx, UI_TR_PUSH);
        return true;
    }
    /* Phone 23: "open menu N": the chat list's long press on contact slot N */
    if (sscanf(s, "menu %d", &idx) == 1 && idx >= 0 && sg_contact_state(idx) != SG_CONTACT_NONE) {
        ui_chat_menu_open(ui_nav_top(), idx);
        return true;
    }
    /* Phone 23c: "open code N": the security code page, "open contact N": the contact's page */
    if (sscanf(s, "code %d", &idx) == 1 && idx >= 0 && sg_contact_state(idx) != SG_CONTACT_NONE) {
        ui_nav_push(&ui_pg_seccode, idx, UI_TR_PUSH);
        return true;
    }
    if (sscanf(s, "contact %d", &idx) == 1 && idx >= 0 && sg_contact_state(idx) != SG_CONTACT_NONE) {
        ui_nav_push(&ui_pg_contact, idx, UI_TR_PUSH);
        return true;
    }
    /* "open msg K": the long press on the open chat's K-th message from the bottom */
    if (sscanf(s, "msg %d", &idx) == 1) return ui_msg_menu_test(idx);
    /* Phone 23b: "open fwd N": on "Forward to", the row of contact slot N */
    if (sscanf(s, "fwd %d", &idx) == 1) return ui_forward_test(idx);
    return false;
}

/* Phone 23c "seccode N FP": the security code of contact slot N against a
 * fingerprint made outside (FNV-1a, 32 bit, of the digits, 8 hex digits).
 * Only the verdict and the digit count are logged: the code itself never
 * leaves the device in a log. */
static void do_seccode(const char *s)
{
    int slot = -1;
    unsigned long want = 0;
    char *end = NULL;
    slot = (int)strtol(s, &end, 10);
    if (!end || end == s) {
        ESP_LOGI(TAG, "seccode: seccode N FP");
        return;
    }
    want = strtoul(end, NULL, 16);
    sg_security_code_t code;
    int r = 0;
    if (!smp_request_security_code(slot)) {
        ESP_LOGI(TAG, "seccode %d: not asked for", slot);
        return;
    }
    for (int i = 0; i < 40 && (r = sg_security_code_get(slot, &code)) == 0; i++) vTaskDelay(pdMS_TO_TICKS(100));
    if (r != 1) {
        ESP_LOGI(TAG, "seccode %d: not available", slot);
        sg_security_code_drop();
        return;
    }
    uint32_t h = 2166136261u;
    for (const char *p = code.digits; *p; p++) h = (h ^ (uint8_t)*p) * 16777619u;
    size_t groups = 1;
    for (const char *p = code.text; *p; p++) if (*p == ' ') groups++;
    ESP_LOGI(TAG, "seccode %d: %u digits in %u groups, %s, verified %s", slot, (unsigned)strlen(code.digits),
             (unsigned)groups, (unsigned long)h == want ? "match yes" : "match no", code.verified ? "yes" : "no");
    memset(&code, 0, sizeof(code));
    sg_security_code_drop();
}

/* Phone 17: the accent as a tap on a swatch chooses it (with the fade) */
static bool do_accent(const char *s)
{
    return ui_appear_pick(atoi(s));
}

/* Phone 17b: bg DOCK CHAT STRENGTH METEORS OFTEN COLOUR (the numbers of
 * ui_bg.h), as Settings > Backgrounds stores them; bgm MS: a measurement */
static bool do_bg(const char *s)
{
    int v[6];
    if (sscanf(s, "%d %d %d %d %d %d", &v[0], &v[1], &v[2], &v[3], &v[4], &v[5]) != 6) return false;
    ui_bg_prefs_t b = { (uint8_t)v[0], (uint8_t)v[1], (uint8_t)v[2], (uint8_t)v[3], (uint8_t)v[4], (uint8_t)v[5] };
    ui_bg_prefs_set(&b);
    const ui_bg_prefs_t *n = ui_bg_prefs();
    return !memcmp(n, &b, sizeof(b));
}

static void page_measure(void);

static bool do_bgm(const char *s)
{
    ui_bg_measure((uint32_t)atoi(s));
    return true;
}

/* Phone 18 addendum 3, the calm background: "bgtime hold|run" (the
 * backgrounds' time), "bgahead on|off|report" (a chat's picture ahead of
 * the screen shown whole, or not; its counts), "strips on|off" (Phone 19h:
 * a layer drawn in strips by its own unit, or as one picture by LVGL), "framecheck on|off" (each
 * slide frame against the picture before), "layer on|off" (the rows over
 * the background, or the old picture moving), "layout dock|field" (the
 * conversation's two layouts: GO in the dock or in the field) */
static bool do_calm(const char *s)
{
    if (strcmp(s, "bgtime hold") == 0) ui_bg_freeze(true);
    else if (strcmp(s, "bgtime run") == 0) ui_bg_freeze(false);
    else if (strncmp(s, "bgtime set ", 11) == 0) ui_bg_time((uint32_t)strtoul(s + 11, NULL, 10));   /* Phone 19w */
    else if (strcmp(s, "bgcheck on") == 0) ui_bg_check(1);
    else if (strcmp(s, "bgcheck off") == 0) ui_bg_check(0);
    else if (strcmp(s, "bgcheck report") == 0) ui_bg_check(2);
    else if (strcmp(s, "bgcost") == 0) ui_bg_cost();
    else if (strcmp(s, "strips on") == 0) ui_bg_strips(true);
    else if (strcmp(s, "strips off") == 0) ui_bg_strips(false);
    else if (strcmp(s, "bcache on") == 0) ui_bcache_enable(true);     /* Phone 19i */
    else if (strcmp(s, "bcache off") == 0) ui_bcache_enable(false);
    else if (strcmp(s, "bcache report") == 0) ui_bcache_report();
    else if (strncmp(s, "bcache cap ", 11) == 0 || strncmp(s, "bcache tall ", 12) == 0 ||
             strncmp(s, "bcache cover ", 13) == 0 || strncmp(s, "bcache ppa ", 11) == 0)
        ui_bcache_test(s + 7);
    else if (strcmp(s, "bgahead on") == 0) ui_bg_ahead_fix(true);
    else if (strcmp(s, "bgahead off") == 0) ui_bg_ahead_fix(false);
    else if (strcmp(s, "bgahead report") == 0) ui_bg_ahead_report(true);
    else if (strcmp(s, "framecheck on") == 0) ui_nav_check_frames(true);
    else if (strcmp(s, "framecheck off") == 0) ui_nav_check_frames(false);
    else if (strcmp(s, "layer on") == 0) ui_nav_layer_use(true);
    else if (strcmp(s, "layer off") == 0) ui_nav_layer_use(false);
    else if (strcmp(s, "stilldock on") == 0) ui_nav_still_use(true);         /* Phone 22a */
    else if (strcmp(s, "stilldock off") == 0) ui_nav_still_use(false);
    else if (strcmp(s, "stillcheck on") == 0) ui_nav_still_check(true);
    else if (strcmp(s, "stillcheck off") == 0) ui_nav_still_check(false);
    else if (strncmp(s, "rmrow ", 6) == 0) {      /* Phone 18s: "rmrow top|mid|bot text|pic" */
        const char *w = s + 6;
        int where = strncmp(w, "top", 3) == 0 ? 0 : strncmp(w, "mid", 3) == 0 ? 1 : 2;
        return ui_conv_test_remove(where, strstr(w, "pic") != NULL);
    }
    else if (strcmp(s, "vaultmeasure") == 0) ui_vault_measure();          /* addendum 5 */
    else if (strcmp(s, "secmeasure") == 0) ui_security_measure();         /* Phone 19e */
    else if (strcmp(s, "pagemeasure") == 0) page_measure();               /* Phone 18f */
    else if (strcmp(s, "clip set") == 0) {                                 /* Phone 18f: a test text, as Copy does */
        ESP_LOGI(TAG, "clip: set %s", ui_clip_set("https://example.org/clip-test") ? "" : "failed");
    }
    else if (strcmp(s, "clip") == 0) {                                     /* Phone 18f: its length only */
        const char *t = ui_clip_get();
        ESP_LOGI(TAG, "clip: %s%u bytes", t ? "" : "empty, ", (unsigned)(t ? strlen(t) : 0));
    }
    else if (strcmp(s, "layout dock") == 0) ui_go_in_field_set(false);     /* GO in the dock */
    else if (strcmp(s, "layout field") == 0) ui_go_in_field_set(true);     /* GO in the field */
    else return false;
    return true;
}

/* Phone 17b: Wi-Fi off for a while (GO goes offline after 15 s), then on */
static void wifi_off_task(void *arg)
{
    uint32_t ms = (uint32_t)(uintptr_t)arg;
    p4_wifi_stop();
    ESP_LOGW(TAG, "wifi off for %lu ms (test)", (unsigned long)ms);
    vTaskDelay(pdMS_TO_TICKS(ms));
    p4_wifi_start();
    ESP_LOGW(TAG, "wifi on again (test)");
    vTaskDelete(NULL);
}

static bool do_wifi_off(const char *s)
{
    int ms = atoi(s);
    if (ms < 1000 || ms > 120000) return false;
    return xTaskCreate(wifi_off_task, "wifi_off", 4096, (void *)(uintptr_t)ms, 5, NULL) == pdPASS;
}

static bool do_lock(const char *s)
{
    (void)s;
    ui_lock_now();
    return true;
}

/* Phone 19: "standby" and "deactivate" lock that way, whatever
 * Settings > GO says (as the right handle does) */
/* Phone 19d: the Tor start screen now (a simulated start runs) */
static bool do_torstart(const char *s)
{
    (void)s;
    if (!ui_torstart_begin()) return false;
    ui_nav_reset(&ui_pg_torstart, 0, UI_TR_NONE);
    return true;
}

/* Phone 18f: "pagemeasure": every text of the page on top (and of a sheet
 * over it) against its box, as secmeasure does. Texts are logged only on
 * pages without names (Settings > Files); elsewhere numbers only. */
static void pm_obj(lv_obj_t *o, bool quiet, int *labels, int *bad, int32_t *widest, int32_t *box)
{
    if (lv_obj_is_hidden(o)) return;
    if (lv_obj_check_type(o, &lv_label_class) && lv_label_get_text(o)[0]) {
        lv_area_t a, pa;
        lv_obj_get_coords(o, &a);
        lv_obj_get_coords(lv_obj_get_parent(o), &pa);
        lv_point_t sz = { 0 };
        lv_label_long_mode_t lm = lv_label_get_long_mode(o);
        bool wrap = lm == LV_LABEL_LONG_MODE_WRAP;
        int32_t w = lv_obj_get_content_width(o);
        lv_text_get_size(&sz, lv_label_get_text(o), lv_obj_get_style_text_font(o, 0),
                         lv_obj_get_style_text_letter_space(o, 0), 0, wrap ? w : LV_COORD_MAX, LV_TEXT_FLAG_NONE);
        lv_obj_t *par = lv_obj_get_parent(o);
        bool scrolls = lv_obj_get_scroll_bottom(par) > 0 || lv_obj_get_scroll_top(par) > 0;
        /* a name cut with dots is meant (a long file name); every other text must fit */
        bool dots = lm == LV_LABEL_LONG_MODE_DOTS;
        bool cut = (!dots && sz.x > w + 1) || a.x1 < pa.x1 - 1 || a.x2 > pa.x2 + 1 ||
                   (!scrolls && (a.y1 < pa.y1 - 1 || a.y2 > pa.y2 + 1));
        (*labels)++;
        if (cut) (*bad)++;
        /* the text that fills its box the most (its width as drawn) */
        if (w > 0 && (int64_t)sz.x * (*box > 0 ? *box : 1) > (int64_t)*widest * w) {
            *widest = sz.x;
            *box = w;
        }
        // log-ok: fixed texts of Settings > Files only (quiet elsewhere), no names
        ESP_LOGI(TAG, "pagemeasure: %s \"%s\" text %ld box %ld%s at %ld..%ld,%ld..%ld", cut ? "CUT" : "ok",
                 quiet ? "" : lv_label_get_text(o), (long)sz.x, (long)w, dots ? " (dots)" : wrap ? " (wraps)" : "",
                 (long)a.x1, (long)a.x2, (long)a.y1, (long)a.y2);
    }
    uint32_t n = lv_obj_get_child_count(o);
    for (uint32_t i = 0; i < n; i++) pm_obj(lv_obj_get_child(o, (int32_t)i), quiet, labels, bad, widest, box);
}

static void page_measure(void)
{
    ui_page_t *p = ui_nav_top();
    if (!p) return;
    bool quiet = strcmp(p->def->name, "files") != 0;
    int labels = 0, bad = 0;
    int32_t widest = 0, box = 0;
    lv_obj_update_layout(p->root);
    pm_obj(p->root, quiet, &labels, &bad, &widest, &box);
    // log-ok: the page's fixed name and numbers
    ESP_LOGI(TAG, "pagemeasure: %s (%s), %d labels, %d cut; the fullest text %ld px in a box of %ld",
             p->def->name, ui_lang() == UI_LANG_DE ? "de" : "en", labels, bad, (long)widest, (long)box);
}

static p4_torsim_kind_t torsim_kind(const char *s)
{
    if (s && strstr(s, "noest")) return P4_TORSIM_NOEST;
    if (s && strstr(s, "block")) return P4_TORSIM_BLOCK;
    return P4_TORSIM_WARM;
}

static void do_torsim(const char *s)
{
    while (*s == ' ') s++;
    if (strncmp(s, "arm", 3) == 0) {
        p4_torsim_arm(true, torsim_kind(s + 3));
    } else if (strcmp(s, "off") == 0) {
        p4_torsim_arm(false, P4_TORSIM_WARM);
    } else if (strncmp(s, "now", 3) == 0) {
        p4_torsim_now(torsim_kind(s + 3));
        if (!locked(do_torstart, NULL)) ESP_LOGI(TAG, "torsim: no start screen");
    } else if (strncmp(s, "pause", 5) == 0) {
        p4_torsim_pause(atoi(s + 5) != 0);
    } else if (strcmp(s, "restart") == 0) {
        lvgl_port_lock(0);
        ui_torstart_restart();
        lvgl_port_unlock();
    } else if (strncmp(s, "reduced", 7) == 0) {
        ui_torstart_reduced(atoi(s + 7) != 0);
    } else {
        p4_torsim_print();
    }
}

static bool do_standby(const char *s)
{
    (void)s;
    ui_lock_standby();
    return true;
}

static bool do_deactivate(const char *s)
{
    (void)s;
    ui_lock_deactivate();
    return true;
}

/* Phone 24e: the formatted text drawn per fragment ("old") or in groups
 * ("new"); everything drawn again */
static bool do_rich(const char *s)
{
    ui_rich_test(s);
    lv_obj_invalidate(lv_screen_active());
    return true;
}

static bool do_rdscroll(int y)
{
    return ui_reader_test_scroll(y);
}

static bool do_lang(const char *s)
{
    ui_lang_set(strcmp(s, "de") == 0 ? UI_LANG_DE : UI_LANG_EN);
    lv_async_call(lang_async, NULL);
    return true;
}

/* Phone 18: "find TEXT" logs where the first visible label whose text
 * begins with TEXT is (its centre, for "tap"): a page that shows a server
 * or a name is never photographed for a button's place. Only the UI's own
 * words are looked for; the label's text is not logged. */
static lv_obj_t *find_label(lv_obj_t *o, const char *text, bool last)
{
    if (lv_obj_is_hidden(o)) return NULL;
    lv_obj_t *r = NULL;
    /* a label's text, or a control's name (ui_a11y_name) */
    const char *t = lv_obj_check_type(o, &lv_label_class) ? lv_label_get_text(o) : ui_a11y_name_of(o);
    if (t && strncmp(t, text, strlen(text)) == 0) r = o;
    if (r && !last) return r;
    uint32_t n = lv_obj_get_child_count(o);
    for (uint32_t i = 0; i < n; i++) {
        lv_obj_t *c = find_label(lv_obj_get_child(o, (int32_t)i), text, last);
        if (c) r = c;
        if (r && !last) return r;
    }
    return r;
}

/* "findall TEXT": every visible label beginning with TEXT whose centre is
 * on the screen (at most 8), coordinates only */
static void find_all_in(lv_obj_t *o, const char *text, char *line, size_t cap, int *n)
{
    if (lv_obj_is_hidden(o) || *n >= 8) return;
    const char *t = lv_obj_check_type(o, &lv_label_class) ? lv_label_get_text(o) : ui_a11y_name_of(o);
    if (t) {
        lv_area_t a;
        lv_obj_get_coords(o, &a);
        int x = (a.x1 + a.x2) / 2, y = (a.y1 + a.y2) / 2;
        if (t && strncmp(t, text, strlen(text)) == 0 && y >= 0 && y < 800 && x >= 0 && x < 480 &&
            lv_obj_is_visible(o)) {
            size_t l = strlen(line);
            snprintf(line + l, cap - l, " %d,%d", x, y);
            (*n)++;
        }
    }
    for (uint32_t i = 0; i < lv_obj_get_child_count(o); i++)
        find_all_in(lv_obj_get_child(o, (int32_t)i), text, line, cap, n);
}

static void find_all(const char *text)
{
    char line[160] = "";
    int n = 0;
    lvgl_port_lock(0);
    if (text[0]) find_all_in(lv_screen_active(), text, line, sizeof(line), &n);
    lvgl_port_unlock();
    ESP_LOGI(TAG, "findall: %d:%s", n, line);
}

/* last: the last such label in the tree (the newest message's time) */
static void find_text(const char *text, bool last)
{
    lvgl_port_lock(0);
    lv_obj_t *l = text[0] ? find_label(lv_screen_active(), text, last) : NULL;
    lv_area_t a = { 0 };
    if (l) lv_obj_get_coords(l, &a);
    lvgl_port_unlock();
    if (l) ESP_LOGI(TAG, "find: at %d %d", (int)((a.x1 + a.x2) / 2), (int)((a.y1 + a.y2) / 2));
    else ESP_LOGI(TAG, "find: not on the screen");
}

/* "hit X Y": what a press at X,Y would reach: the object and its parents,
 * their kind and whether they take presses (no text) */
static void hit_test(int x, int y)
{
    lvgl_port_lock(0);
    lv_point_t pt = { x, y };
    lv_obj_t *o = lv_indev_search_obj(lv_screen_active(), &pt);
    lv_obj_t *top = lv_layer_top() ? lv_indev_search_obj(lv_layer_top(), &pt) : NULL;
    char line[256];
    int n = snprintf(line, sizeof(line), "hit: %s", top ? "top layer, " : "");
    for (int depth = 0; o && depth < 8 && n < (int)sizeof(line) - 40; depth++, o = lv_obj_get_parent(o)) {
        const lv_obj_class_t *k = lv_obj_get_class(o);
        lv_area_t a;
        lv_obj_get_coords(o, &a);
        n += snprintf(line + n, sizeof(line) - (size_t)n, "%s%s%s(%dx%d)", depth ? " < " : "",
                      k == &lv_label_class ? "label" : k == &lv_image_class ? "image" : k == &lv_arc_class ? "arc" : "obj",
                      lv_obj_is_clickable(o) ? "*" : "", (int)lv_area_get_width(&a),
                      (int)lv_area_get_height(&a));
    }
    lvgl_port_unlock();
    ESP_LOGI(TAG, "%s", line);
}

/* "pinch CX CY D0 D1 MS": two fingers on a horizontal line through CX,CY,
 * D0 px apart, moved to D1 px apart in MS ms, then lifted (they reach the
 * viewer as the panel's points, p4_board_touch_inject) */
static void pinch(int cx, int cy, int d0, int d1, int ms)
{
    int steps = ms / 16;
    if (steps < 1) steps = 1;
    for (int i = 0; i <= steps; i++) {
        int d = d0 + (d1 - d0) * i / steps;
        int16_t x[2] = { (int16_t)(cx - d / 2), (int16_t)(cx + d / 2) }, y[2] = { (int16_t)cy, (int16_t)cy };
        p4_board_touch_inject(2, x, y);
        vTaskDelay(pdMS_TO_TICKS(16));
    }
    p4_board_touch_inject(0, NULL, NULL);
    vTaskDelay(pdMS_TO_TICKS(60));
    p4_board_touch_inject(-1, NULL, NULL);
}

/* ======================================================================
 * Phone 19g: measuring code from flash against code from PSRAM
 * ====================================================================*/

static uint32_t s_mon_f0;
static int64_t s_mon_t0;

#if CONFIG_FREERTOS_GENERATE_RUN_TIME_STATS && CONFIG_FREERTOS_USE_TRACE_FACILITY
/* Phone 19v (comm-034): idle time per core, and the tasks, between
 * "mon start" and "mon read" (FreeRTOS run-time stats; the counter is
 * microseconds). Phone 32: every task above 0.5 % with its priority and its
 * core ("any": not pinned, its share per core is not known). Names and
 * figures only. */
#define CPU_MAX 144
static TaskStatus_t *s_cpu0, *s_cpu1;            /* PSRAM: the figures of the internal RAM stay */
static UBaseType_t s_cpu0_n;

static void cpu_start(void)
{
    if (!s_cpu0) s_cpu0 = heap_caps_calloc(CPU_MAX, sizeof(*s_cpu0), MALLOC_CAP_SPIRAM);
    if (!s_cpu1) s_cpu1 = heap_caps_calloc(CPU_MAX, sizeof(*s_cpu1), MALLOC_CAP_SPIRAM);
    s_cpu0_n = s_cpu0 && s_cpu1 ? uxTaskGetSystemState(s_cpu0, CPU_MAX, NULL) : 0;
}

static void cpu_read(int64_t wall_us)
{
    static int8_t cores[CPU_MAX];
    TaskStatus_t *now = s_cpu1;
    UBaseType_t n = s_cpu0_n ? uxTaskGetSystemState(now, CPU_MAX, NULL) : 0;
    double idle[2] = { 0, 0 }, small = 0, all = 0;
    if (!n) {
        ESP_LOGW(TAG, "CPU: no figures (no memory, or more than %d tasks)", CPU_MAX);
        return;
    }
    for (UBaseType_t i = 0; i < n; i++) {
        BaseType_t c = xTaskGetCoreID(now[i].xHandle);
        cores[i] = c == 0 || c == 1 ? (int8_t)c : -1;
    }
    for (UBaseType_t i = 0; i < n; i++) {
        uint32_t base = 0;
        for (UBaseType_t j = 0; j < s_cpu0_n; j++)
            if (s_cpu0[j].xHandle == now[i].xHandle) base = s_cpu0[j].ulRunTimeCounter;
        double pct = (double)(now[i].ulRunTimeCounter - base) * 100.0 / (double)wall_us;
        if (strncmp(now[i].pcTaskName, "IDLE", 4) == 0) {
            int c = now[i].pcTaskName[4] == '1' ? 1 : 0;
            idle[c] += pct;
            continue;
        }
        all += pct;
        if (pct <= 0.5) {
            small += pct;
            continue;
        }
        // log-ok: a FreeRTOS task name
        ESP_LOGI(TAG, "CPU: task %s %.1f %%, priority %u, core %s", now[i].pcTaskName, pct,
                 (unsigned)now[i].uxCurrentPriority, cores[i] < 0 ? "any" : cores[i] ? "1" : "0");
        vTaskDelay(pdMS_TO_TICKS(20));      /* a burst of lines loses some on the USB console */
    }
    ESP_LOGI(TAG, "CPU: idle core0 %.1f %%, core1 %.1f %% (busy %.1f / %.1f %%) in %lld ms", idle[0], idle[1],
             100.0 - idle[0], 100.0 - idle[1], (long long)(wall_us / 1000));
    ESP_LOGI(TAG, "CPU: the other tasks together %.1f %%; not listed (ended meanwhile, interrupts) %.1f %%", small,
             200.0 - idle[0] - idle[1] - all);
}
#else
static void cpu_start(void) {}
static void cpu_read(int64_t wall_us) { (void)wall_us; ESP_LOGI(TAG, "CPU: run-time stats not in this build"); }
#endif

static void mon_start(void)
{
    cpu_start();
    heap_caps_monitor_local_minimum_free_size_stop();
    heap_caps_monitor_local_minimum_free_size_start();
    ui_fps_gap_reset();
    s_mon_f0 = ui_fps_frames();
    s_mon_t0 = esp_timer_get_time();
}

static void mon_read(void)
{
    uint32_t gap, late, f = ui_fps_frames() - s_mon_f0;
    int64_t ms = (esp_timer_get_time() - s_mon_t0) / 1000;
    ui_fps_gap_get(&gap, &late);
    cpu_read(ms * 1000);
    ESP_LOGI(TAG, "MON: %lu frames in %lld ms, longest gap %lu us, %lu later than 25 ms; PSRAM free %u lowest %u; "
             "internal free %u lowest %u", (unsigned long)f, (long long)ms, (unsigned long)gap, (unsigned long)late,
             (unsigned)heap_caps_get_free_size(MALLOC_CAP_SPIRAM),
             (unsigned)heap_caps_get_minimum_free_size(MALLOC_CAP_SPIRAM),
             (unsigned)heap_caps_get_free_size(MALLOC_CAP_INTERNAL),
             (unsigned)heap_caps_get_minimum_free_size(MALLOC_CAP_INTERNAL));
    heap_caps_monitor_local_minimum_free_size_stop();
}

#define FLASHLOAD_BLOB      600         /* about a ratchet record */
#define FLASHLOAD_SECTOR    4096
static volatile bool s_fl_run, s_fl_stop;
static bool s_fl_erase;
static uint32_t s_fl_ms;

static void flashload_task(void *arg)
{
    (void)arg;
    uint8_t *buf = heap_caps_malloc(FLASHLOAD_SECTOR, MALLOC_CAP_INTERNAL);
    const esp_partition_t *part =
        esp_partition_find_first(ESP_PARTITION_TYPE_ANY, ESP_PARTITION_SUBTYPE_ANY, "tor_state");
    nvs_handle_t h = 0;
    bool ok = buf && (s_fl_erase ? part != NULL : nvs_open("xiptest", NVS_READWRITE, &h) == ESP_OK);
    uint32_t n = 0, fail = 0, sector = 0;
    int64_t max = 0, sum = 0, end = esp_timer_get_time() + s_fl_ms * 1000LL;
    while (ok && !s_fl_stop && esp_timer_get_time() < end) {
        memset(buf, (int)(n & 0xFF), FLASHLOAD_SECTOR);
        int64_t t = esp_timer_get_time();
        esp_err_t err;
        if (s_fl_erase) {
            size_t off = (sector++ % (part->size / FLASHLOAD_SECTOR)) * FLASHLOAD_SECTOR;
            err = esp_partition_erase_range(part, off, FLASHLOAD_SECTOR);
            if (err == ESP_OK) err = esp_partition_write(part, off, buf, FLASHLOAD_SECTOR);
        } else {
            err = nvs_set_blob(h, "blob", buf, FLASHLOAD_BLOB);
            if (err == ESP_OK) err = nvs_commit(h);
        }
        int64_t us = esp_timer_get_time() - t;
        if (err != ESP_OK) fail++;
        if (us > max) max = us;
        sum += us;
        n++;
        vTaskDelay(pdMS_TO_TICKS(s_fl_erase ? 250 : 40));
    }
    if (h) {
        nvs_erase_all(h);
        nvs_commit(h);
        nvs_close(h);
    }
    ESP_LOGI(TAG, "flashload %s: %lu writes (%lu failed), longest %lld us, average %lld us%s",
             s_fl_erase ? "erase" : "nvs", (unsigned long)n, (unsigned long)fail, (long long)max,
             (long long)(n ? sum / n : 0), ok ? "" : ": could not start");
    free(buf);
    s_fl_run = false;
    vTaskDelete(NULL);
}

static bool do_flashload(const char *s)
{
    if (strcmp(s, "stop") == 0) {
        s_fl_stop = true;
        return true;
    }
    int ms = 0;
    bool erase = sscanf(s, "erase %d", &ms) == 1;
    if (!erase && sscanf(s, "nvs %d", &ms) != 1) return false;
    if (s_fl_run || ms < 100 || ms > 120000) return false;
    s_fl_erase = erase;
    s_fl_ms = (uint32_t)ms;
    s_fl_stop = false;
    s_fl_run = true;
    if (xTaskCreatePinnedToCore(flashload_task, "flashload", 4096, NULL, 2, NULL, 0) != pdPASS) s_fl_run = false;
    return s_fl_run;
}

/* Phone 19h: "blitbench": ways to put a 480 x 546 RGB888 picture (the
 * chat's sky under the messages) into a frame-sized buffer, timed */
#define BB_W 480
#define BB_H 546
#define BB_SRC_H 620
typedef struct {
    const uint8_t *src;
    uint8_t *dst;
    int y0, y1;
    SemaphoreHandle_t done;
} bb_job_t;

static void bb_rows(const uint8_t *src, uint8_t *dst, int y0, int y1)
{
    for (int y = y0; y < y1; y++) memcpy(dst + (size_t)y * BB_W * 3, src + (size_t)y * BB_W * 3, BB_W * 3);
}

static void bb_task(void *arg)
{
    bb_job_t *j = arg;
    bb_rows(j->src, j->dst, j->y0, j->y1);
    xSemaphoreGive(j->done);
    vTaskDelete(NULL);
}

static void blitbench(void)
{
    size_t sn = (size_t)BB_W * BB_SRC_H * 3, dn = (size_t)BB_W * 800 * 3;
    uint8_t *src = heap_caps_aligned_alloc(128, sn, MALLOC_CAP_SPIRAM);
    uint8_t *dst = heap_caps_aligned_alloc(128, dn, MALLOC_CAP_SPIRAM);
    ppa_client_handle_t blend = NULL, srm = NULL;
    if (!src || !dst) goto out;
    for (size_t i = 0; i < sn; i++) src[i] = (uint8_t)(i * 7);
    esp_cache_msync(src, sn, ESP_CACHE_MSYNC_FLAG_DIR_C2M);
    size_t area = (size_t)BB_W * BB_H * 3;
    int64_t t;
    /* 1: memcpy by rows, one core */
    int64_t best1 = INT64_MAX, best2 = INT64_MAX, best3 = INT64_MAX, best4 = INT64_MAX, best5 = INT64_MAX;
    for (int r = 0; r < 4; r++) {
        t = esp_timer_get_time();
        bb_rows(src, dst + (size_t)76 * BB_W * 3, 0, BB_H);
        t = esp_timer_get_time() - t;
        if (t < best1) best1 = t;
    }
    /* 2: the same, half on each core */
    SemaphoreHandle_t done = xSemaphoreCreateBinary();
    for (int r = 0; r < 4 && done; r++) {
        bb_job_t j = { src, dst + (size_t)76 * BB_W * 3, BB_H / 2, BB_H, done };
        t = esp_timer_get_time();
        int me = xPortGetCoreID();
        if (xTaskCreatePinnedToCore(bb_task, "bb", 3072, &j, 5, NULL, !me) != pdPASS) break;
        bb_rows(src, dst + (size_t)76 * BB_W * 3, 0, BB_H / 2);
        xSemaphoreTake(done, portMAX_DELAY);
        t = esp_timer_get_time() - t;
        if (t < best2) best2 = t;
    }
    if (done) vSemaphoreDelete(done);
    /* 3: PPA blend as LVGL draws an opaque image (with the cache steps) */
    ppa_client_config_t cfg = { .oper_type = PPA_OPERATION_BLEND, .max_pending_trans_num = 1,
                                .data_burst_length = PPA_DATA_BURST_LENGTH_128 };
    ppa_register_client(&cfg, &blend);
    cfg.oper_type = PPA_OPERATION_SRM;
    ppa_register_client(&cfg, &srm);
    for (int r = 0; r < 4 && blend; r++) {
        ppa_blend_oper_config_t b = {
            .in_bg = { .buffer = src, .pic_w = BB_W, .pic_h = BB_SRC_H, .block_w = BB_W, .block_h = BB_H,
                       .blend_cm = PPA_BLEND_COLOR_MODE_RGB888 },
            .bg_alpha_update_mode = PPA_ALPHA_FIX_VALUE, .bg_alpha_fix_val = 0xFF,
            .in_fg = { .buffer = dst, .pic_w = BB_W, .pic_h = 800, .block_w = BB_W, .block_h = BB_H,
                       .block_offset_y = 76, .blend_cm = PPA_BLEND_COLOR_MODE_A8 },
            .fg_alpha_update_mode = PPA_ALPHA_FIX_VALUE, .fg_alpha_fix_val = 0,
            .out = { .buffer = dst, .buffer_size = dn, .pic_w = BB_W, .pic_h = 800, .block_offset_y = 76,
                     .blend_cm = PPA_BLEND_COLOR_MODE_RGB888 },
            .mode = PPA_TRANS_MODE_BLOCKING,
        };
        t = esp_timer_get_time();
        esp_cache_msync(dst + (size_t)76 * BB_W * 3, area, ESP_CACHE_MSYNC_FLAG_DIR_C2M | ESP_CACHE_MSYNC_FLAG_UNALIGNED);
        ppa_do_blend(blend, &b);
        esp_cache_msync(dst + (size_t)76 * BB_W * 3, area, ESP_CACHE_MSYNC_FLAG_DIR_M2C | ESP_CACHE_MSYNC_FLAG_UNALIGNED);
        t = esp_timer_get_time() - t;
        if (t < best3) best3 = t;
        /* the blend alone */
        t = esp_timer_get_time();
        ppa_do_blend(blend, &b);
        t = esp_timer_get_time() - t;
        if (t < best4) best4 = t;
    }
    /* 5: PPA SRM at scale 1 (a plain copy) */
    for (int r = 0; r < 4 && srm; r++) {
        ppa_srm_oper_config_t c = {
            .in = { .buffer = src, .pic_w = BB_W, .pic_h = BB_SRC_H, .block_w = BB_W, .block_h = BB_H,
                    .srm_cm = PPA_SRM_COLOR_MODE_RGB888 },
            .out = { .buffer = dst, .buffer_size = dn, .pic_w = BB_W, .pic_h = 800, .block_offset_y = 76,
                     .srm_cm = PPA_SRM_COLOR_MODE_RGB888 },
            .rotation_angle = PPA_SRM_ROTATION_ANGLE_0, .scale_x = 1, .scale_y = 1,
            .mode = PPA_TRANS_MODE_BLOCKING,
        };
        t = esp_timer_get_time();
        ppa_do_scale_rotate_mirror(srm, &c);
        t = esp_timer_get_time() - t;
        if (t < best5) best5 = t;
    }
    ESP_LOGI(TAG, "blitbench %dx%d RGB888: memcpy %lld us, memcpy on both cores %lld us, PPA blend with the "
             "cache steps %lld us, PPA blend alone %lld us, PPA SRM %lld us", BB_W, BB_H, best1, best2, best3,
             best4, best5);
out:
    if (blend) ppa_unregister_client(blend);
    if (srm) ppa_unregister_client(srm);
    heap_caps_free(src);
    heap_caps_free(dst);
}

static void xipinfo(void)
{
#if CONFIG_SPIRAM_XIP_FROM_PSRAM
    const char *from = "PSRAM (XIP on)";
#else
    const char *from = "flash (XIP off)";
#endif
    ESP_LOGI(TAG, "xipinfo: code from %s; cache arbitration L1 data %lu, L1 instruction %lu, L2 %lu", from,
             (unsigned long)CACHE.l1_dcache_ctrl.l1_dcache_undef_op,
             (unsigned long)CACHE.l1_icache_ctrl.l1_icache_undef_op,
             (unsigned long)CACHE.l2_cache_ctrl.l2_cache_undef_op);
}

/* Phone 19y "stackpk": per task the fewest stack bytes it had left in this
 * boot, the marks before its wipes included. "workpk N": the heaviest jobs
 * of the worker task one by one, each with its own high-water mark, on the
 * newest received file of the open chat N (saved to the vault, read,
 * cleaned, the item deleted again) and one relay probe. Numbers only. */
static void stackpk(void)
{
#if configUSE_TRACE_FACILITY
    UBaseType_t n = uxTaskGetNumberOfTasks() + 4;
    TaskStatus_t *ts = heap_caps_calloc(n, sizeof(*ts), MALLOC_CAP_SPIRAM);
    if (!ts) return;
    n = uxTaskGetSystemState(ts, n, NULL);
    for (UBaseType_t i = 0; i < n; i++) {
        uint32_t f = (uint32_t)ts[i].usStackHighWaterMark, w = ui_stack_peak_before_wipes(ts[i].pcTaskName);
        // log-ok: a FreeRTOS task name
        ESP_LOGI(TAG, "STACKPK %s free %lu %s", ts[i].pcTaskName, (unsigned long)(w < f ? w : f),
                 esp_ptr_external_ram(ts[i].pxStackBase) ? "PSRAM" : "internal");
        vTaskDelay(pdMS_TO_TICKS(40));      /* a burst of lines loses some on the USB console */
    }
    heap_caps_free(ts);
    /* the unlock task ends before anyone can ask: its mark before its wipes */
    uint32_t u = ui_stack_peak_before_wipes("ui_unlock");
    if (u != UINT32_MAX) ESP_LOGI(TAG, "STACKPK ui_unlock free %lu (before its wipes)", (unsigned long)u);
    ESP_LOGI(TAG, "STACKPK end");
#endif
}

/* the newest received, loaded file of contact slot saved to the vault: its
 * item, 0 if there is none */
static uint32_t pk_save(int slot, int *rc)
{
    for (int h = SG_XFTP_RX_MAX - 1; h >= 0; h--) {
        sg_xftp_rx_info_t info;
        if (sg_xftp_rx_info(h, &info) != 0 || info.contact != slot || info.state != SG_XFTP_RX_DONE) continue;
        uint32_t item = 0;
        ui_stack_wipe();
        *rc = sg_files_chat_save(slot, info.msg_id, 0, &item);
        if (*rc == SG_FILES_OK && item) return item;
    }
    for (int k = 0; k < smp_history_batch_count; k++) {
        uint32_t item = 0;
        ui_stack_wipe();
        *rc = sg_files_chat_save(slot, smp_history_batch[k].msg_id, 0, &item);
        if (*rc == SG_FILES_OK && item) return item;
    }
    return 0;
}

static void workpk_run(void *arg)
{
    int slot = (int)(intptr_t)arg;
    enum { JOBS = 7 };
    static const char *const names[JOBS] = { "save", "meta", "load", "clean", "delete", "probe", "argon2" };
    uint32_t left[JOBS];
    int rc[JOBS];
    for (int j = 0; j < JOBS; j++) { left[j] = 0; rc[j] = -999; }
    ui_stack_wipe();
    g_ui_stack_peak_pause = true;
    uint32_t item = 0;
    item = pk_save(slot, &rc[0]);
    left[0] = (uint32_t)uxTaskGetStackHighWaterMark(NULL);
    if (item) {
        static struct sg_meta m;
        ui_stack_wipe();
        rc[1] = sg_files_meta(item, &m);
        left[1] = (uint32_t)uxTaskGetStackHighWaterMark(NULL);
        uint8_t *buf = NULL;
        size_t len = 0;
        ui_stack_wipe();
        rc[2] = sg_files_load(item, 4u * 1024u * 1024u, &buf, &len);
        left[2] = (uint32_t)uxTaskGetStackHighWaterMark(NULL);
        if (rc[2] == SG_FILES_OK) sg_files_free(buf, len);
        ui_stack_wipe();
        rc[3] = (int)sg_files_clean(item);
        left[3] = (uint32_t)uxTaskGetStackHighWaterMark(NULL);
        ui_stack_wipe();
        rc[4] = sg_files_delete(item);
        left[4] = (uint32_t)uxTaskGetStackHighWaterMark(NULL);
    }
    int home = smp_servers_get_active_index();
    smp_server_t *s = smp_servers_get(home);
    if (s) {
        ui_stack_wipe();
        rc[5] = (int)simplego_core_probe_relay(s->host, s->port ? s->port : 5223, s->key_hash, 15000);
        left[5] = (uint32_t)uxTaskGetStackHighWaterMark(NULL);
    }
    /* a calculation that opens nothing, compared as Settings compares a new one (read only) */
    ui_stack_wipe();
    rc[6] = sg_profile_calc_classify("987654321+123456789");
    left[6] = (uint32_t)uxTaskGetStackHighWaterMark(NULL);
    for (int j = 0; j < JOBS; j++)
        ESP_LOGI(TAG, "WORKPK %s: rc %d, free %lu", names[j], rc[j], (unsigned long)left[j]);
    ui_stack_wipe();
    g_ui_stack_peak_pause = false;
}

/* Phone 19y "sendpk N": the newest received file of the open chat N saved
 * to the vault and sent back to N, as the send sheet does; "sendpk del"
 * deletes that vault item again. */
static uint32_t s_sendpk_item;

static void sendpk_run(void *arg)
{
    int slot = (int)(intptr_t)arg;
    if (slot < 0) {
        int rc = s_sendpk_item ? sg_files_delete(s_sendpk_item) : -999;
        s_sendpk_item = 0;
        ESP_LOGI(TAG, "SENDPK delete: rc %d", rc);
        return;
    }
    if (s_sendpk_item) { ESP_LOGW(TAG, "SENDPK: the last item is still there"); return; }
    int src = 0;
    s_sendpk_item = pk_save(slot, &src);
    if (!s_sendpk_item) { ESP_LOGW(TAG, "SENDPK: no received file in this chat"); return; }
    static p4_prep_t prep;
    int n = 0;
    if (!p4_send_prepare(slot, &s_sendpk_item, 1)) { ESP_LOGW(TAG, "SENDPK: busy"); return; }
    bool done = false;
    for (int t = 0; t < 300 && !(done = p4_send_prepared(&prep, &n)); t++) vTaskDelay(pdMS_TO_TICKS(100));
    if (!done || n != 1 || prep.rc != SG_FILES_OK) { ESP_LOGW(TAG, "SENDPK: not prepared"); return; }
    static char id[SG_OUTFILE_ID_MAX];
    int rc = sg_outfile_submit(slot, s_sendpk_item, &prep.info, true, 0x50000001u, id);
    p4_send_wake();
    ESP_LOGI(TAG, "SENDPK submit: rc %d", rc);
}

/* Phone 24b "owns CALC": is CALC a calculation of the OPEN profile? Logs only
 * yes/no/error (the calculation is never echoed). The tests unlock with key B
 * and must see B: yes and A: no, so the profile is confirmed from the console,
 * not from what the screen shows. */
static char s_owns_calc[SG_CALC_MAX + 1];

static void owns_run(void *arg)
{
    (void)arg;
    int rc = sg_profile_check(s_owns_calc);
    sodium_memzero(s_owns_calc, sizeof(s_owns_calc));
    ESP_LOGI(TAG, "OWNS: %s", rc == 1 ? "yes" : rc == 0 ? "no" : "error");
}

bool ui_test_line(const char *line)
{
    int a, b, c, d, e;
    bool ok = true;
    if (strncmp(line, "owns ", 5) == 0) {
        snprintf(s_owns_calc, sizeof(s_owns_calc), "%s", line + 5);
        if (!ui_work(owns_run, NULL, NULL)) ESP_LOGI(TAG, "OWNS: busy");
    } else if (strcmp(line, "stackpk") == 0) {
        stackpk();
    } else if (strcmp(line, "sendpk del") == 0 || sscanf(line, "sendpk %d", &a) == 1) {
        if (strcmp(line, "sendpk del") == 0) a = -1;
        ESP_LOGI(TAG, "sendpk%s", ui_work(sendpk_run, NULL, (void *)(intptr_t)a) ? "" : ": busy");
    } else if (sscanf(line, "workpk %d", &a) == 1) {
        ESP_LOGI(TAG, "workpk%s", ui_work(workpk_run, NULL, (void *)(intptr_t)a) ? "" : ": busy");
    } else if (sscanf(line, "dtap %d %d", &a, &b) == 2) {
        /* Phone 19: two taps 150 ms apart (GO's double tap) */
        ESP_LOGI(TAG, "double tap at %d %d", a, b);
        tap(a, b);
        tap(a, b);
    } else if (sscanf(line, "tap %d %d", &a, &b) == 2) {
        ESP_LOGI(TAG, "tap at %d %d", a, b);    /* its time, for the time to what it opens */
        tap(a, b);
    } else if (strncmp(line, "find ", 5) == 0) {
        find_text(line + 5, false);
    } else if (sscanf(line, "hit %d %d", &a, &b) == 2) {
        hit_test(a, b);
    } else if ((e = 0, sscanf(line, "pinch %d %d %d %d %d", &a, &b, &c, &d, &e)) == 5) {
        pinch(a, b, c, d, e);
    } else if (strncmp(line, "raw ", 4) == 0) {
        /* "raw N ID X Y ...": the touch panel reports these N fingers until
         * the next raw line; "raw off": the panel again */
        if (strcmp(line + 4, "off") == 0) {
            p4_board_touch_raw(-1, NULL, NULL, NULL);
            ESP_LOGI(TAG, "raw touch off");
        } else {
            uint8_t id[2] = { 0 };
            int16_t x[2] = { 0 }, y[2] = { 0 };
            int n = 0, used = 0, v[3];
            const char *s = line + 4;
            if (sscanf(s, "%d%n", &n, &used) == 1 && n >= 0 && n <= 2) {
                s += used;
                for (int i = 0; i < n; i++) {
                    if (sscanf(s, "%d %d %d%n", &v[0], &v[1], &v[2], &used) != 3) { n = -1; break; }
                    s += used;
                    id[i] = (uint8_t)v[0];
                    x[i] = (int16_t)v[1];
                    y[i] = (int16_t)v[2];
                }
            } else {
                n = -1;
            }
            if (n >= 0) {
                p4_board_touch_raw(n, id, x, y);
                ESP_LOGI(TAG, "raw touch: %d finger(s)", n);
            } else {
                ok = false;
            }
        }
    } else if (strncmp(line, "findall ", 8) == 0) {
        find_all(line + 8);
    } else if (strncmp(line, "findlast ", 9) == 0) {
        find_text(line + 9, true);
    } else if ((e = 0, sscanf(line, "swipe %d %d %d %d %d", &a, &b, &c, &d, &e)) >= 4) {
        swipe(a, b, c, d, e ? e : 250);
    } else if (strcmp(line, "go tap") == 0) {
        tap(GO_CX, GO_CY);
    } else if (strncmp(line, "go hold", 7) == 0) {
        /* Phone 19e: "go hold [ms]": GO held where it is (the chat list) */
        if (sscanf(line, "go hold %d", &a) != 1) a = 2300;
        swipe(GO_CX, GO_CY, GO_CX, GO_CY, a);
    } else if (strcmp(line, "go double") == 0) {
        tap(GO_CX, GO_CY);
        tap(GO_CX, GO_CY);
    } else if (sscanf(line, "go double %d %d %d", &a, &b, &c) == 3) {
        /* a finger's double tap: held a ms, lifted b ms, held c ms */
        vp_init();
        finger(GO_CX, GO_CY, true);
        vTaskDelay(pdMS_TO_TICKS(a));
        finger(GO_CX, GO_CY, false);
        vTaskDelay(pdMS_TO_TICKS(b));
        finger(GO_CX, GO_CY, true);
        vTaskDelay(pdMS_TO_TICKS(c));
        finger(GO_CX, GO_CY, false);
        vTaskDelay(pdMS_TO_TICKS(60));
    } else if (sscanf(line, "starve %d", &a) == 1) {
        starve(a);
    } else if (sscanf(line, "dsi color %x", (unsigned *)&a) == 1) {
        dsi_color((uint32_t)a);
    } else if (strcmp(line, "dsi") == 0) {
        p4_board_stream_log("since the last report", esp_timer_get_time());
    } else if (strcmp(line, "chatsdefer on") == 0 || strcmp(line, "chatsdefer off") == 0) {
        /* Phone 19i: from the next unlock on */
        extern bool g_p4_chats_defer_off;
        g_p4_chats_defer_off = line[12] == 'f';
        ESP_LOGI(TAG, "chatsdefer: the chat state %s Tor's start from the next unlock",
                 g_p4_chats_defer_off ? "before" : "after");
    } else if (strcmp(line, "fbkeep") == 0 || strcmp(line, "fbdiff") == 0) {
        /* Phone 19i: the shown frame kept in PSRAM, then compared with the
         * one shown later: counts and places only, no pixel leaves */
        static uint8_t *kept;
        const size_t n = (size_t)UI_W * UI_H * 3;
        lvgl_port_lock(0);
        uint32_t h[3];
        int shown = p4_board_fb_hash(h);
        const uint8_t *fb = p4_board_fb(shown);
        if (line[2] == 'k') {
            if (!kept) kept = heap_caps_malloc(n, MALLOC_CAP_SPIRAM);
            if (kept && fb) memcpy(kept, fb, n);
            ESP_LOGI(TAG, "fbkeep: %s", kept && fb ? "kept" : "no memory");
        } else if (kept && fb) {
            uint32_t cnt = 0, maxd = 0;
            int x1 = UI_W, y1 = UI_H, x2 = -1, y2 = -1, shownd = 0;
            for (size_t i = 0; i < n; i += 3) {
                if (kept[i] == fb[i] && kept[i + 1] == fb[i + 1] && kept[i + 2] == fb[i + 2]) continue;
                int x = (int)((i / 3) % UI_W), y = (int)((i / 3) / UI_W);
                for (int k = 0; k < 3; k++) {
                    uint32_t d = (uint32_t)abs((int)kept[i + k] - (int)fb[i + k]);
                    if (d > maxd) maxd = d;
                }
                if (shownd < 12) {
                    ESP_LOGI(TAG, "fbdiff: at %d %d", x, y);
                    shownd++;
                }
                cnt++;
                if (x < x1) x1 = x;
                if (x > x2) x2 = x;
                if (y < y1) y1 = y;
                if (y > y2) y2 = y;
            }
            ESP_LOGI(TAG, "fbdiff: %lu pixels differ, within %d %d to %d %d, largest step %lu", (unsigned long)cnt,
                     x1, y1, x2, y2, (unsigned long)maxd);
            sodium_memzero(kept, n);
            heap_caps_free(kept);
            kept = NULL;
        }
        lvgl_port_unlock();
    } else if (strcmp(line, "fbhash") == 0) {
        uint32_t h[3];
        lvgl_port_lock(0);
        int shown = p4_board_fb_hash(h);
        lvgl_port_unlock();
        ESP_LOGI(TAG, "frame buffers: %08lx %08lx %08lx, buffer %d on the panel", (unsigned long)h[0],
                 (unsigned long)h[1], (unsigned long)h[2], shown);
    } else if (sscanf(line, "appinstall %d", &a) == 1) {
        /* template release 1: an App installed again (0 Vault, 1 Tor, 2 Incognito) */
        ui_app_test_install((ui_app_t)a);
    } else if (sscanf(line, "apprequired %d %d", &a, &b) == 2) {
        ui_app_test_required((ui_app_t)a, b != 0);
    } else if (strcmp(line, "app") == 0 || strncmp(line, "app ", 4) == 0) {
        /* Phone 26: the App host */
        do_app(line + 3);
    } else if (sscanf(line, "l2demo %d", &a) == 1) {
        /* template release 1: section a's level-2 page with b demo cells (tests) */
        if (sscanf(line, "l2demo %d %d", &a, &b) != 2) b = 10;
        l2demo_set(a, b);
    } else if (sscanf(line, "golog %d", &a) == 1) {
        /* Phone 22a: the areas of the next a frames while GO is open */
        ui_go_open_log(a);
    } else if (sscanf(line, "goopen %d %d", &a, &b) == 2) {
        /* template release 1: GO drawn open, held (tests) */
        ui_go_open_set(a, (float)b, false, 256);
        ui_go_open_report();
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
    } else if (strncmp(line, "fill ", 5) == 0) {
        ok = locked(do_fill, line + 5);
        ESP_LOGI(TAG, "fill: %ld bytes%s", strtol(line + 5, NULL, 10), ok ? "" : ", no keyboard");
    } else if (strncmp(line, "msgin ", 6) == 0) {
        ok = locked(do_msg_in, line + 6);
        ESP_LOGI(TAG, "msgin%s", ok ? "" : ": no conversation");
    } else if (strncmp(line, "msgst ", 6) == 0) {
        ok = locked_int(ui_conv_test_status, atoi(line + 6));
        ESP_LOGI(TAG, "msgst%s", ok ? "" : ": no test message");
    } else if (strncmp(line, "msgout ", 7) == 0) {
        ok = locked(do_msg_out, line + 7);
        ESP_LOGI(TAG, "msgout%s", ok ? "" : ": no conversation");
    } else if (strncmp(line, "etype ", 6) == 0) {
        ok = locked(do_etype, line + 6);
        ESP_LOGI(TAG, "etype: %u bytes%s", (unsigned)strlen(line + 6), ok ? "" : ", no keyboard");
    } else if (strcmp(line, "typepass") == 0) {
        ok = locked(do_type, p4_wifi_test_default_password());
        ESP_LOGI(TAG, "typepass%s", ok ? "" : ": no keyboard");
    } else if (strcmp(line, "wifipick") == 0) {
        ok = locked(do_pick, p4_wifi_test_default_ssid());
        ESP_LOGI(TAG, "wifipick: %s", ok ? "chosen" : "not in the list");
    } else if (strncmp(line, "kbtext ", 7) == 0) {
        ok = locked(do_kbtext, line + 7);
        if (!ok) ESP_LOGI(TAG, "kbtext: no keyboard");
        else if (s_kb_diff < 0) ESP_LOGI(TAG, "kbtext: same (%lu characters)", (unsigned long)s_kb_len);
        else ESP_LOGI(TAG, "kbtext: differs at character %d of %lu", s_kb_diff, (unsigned long)s_kb_len);
    } else if (strcmp(line, "kbclear") == 0) {
        ok = locked(do_kbclear, NULL);
        ESP_LOGI(TAG, "kbclear%s", ok ? "" : ": no keyboard");
    } else if (strncmp(line, "kbtune", 6) == 0) {
        ok = locked(do_kbtune, line[6] == ' ' ? line + 7 : NULL);
        if (!ok) ESP_LOGI(TAG, "kbtune: no such threshold");
    } else if (strcmp(line, "kbkeys") == 0) {
        ok = locked(do_kbkeys, NULL);
        if (!ok) ESP_LOGI(TAG, "kbkeys: no keyboard");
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
    } else if ((e = 0, sscanf(line, "swipefps %d %d %d %d %d", &a, &b, &c, &d, &e)) == 5) {
        /* Phone 18: the frames drawn while the finger moves (a scroll) */
        uint32_t f0 = ui_fps_frames();
        int64_t t0 = esp_timer_get_time();
        swipe(a, b, c, d, e);
        uint32_t f = ui_fps_frames() - f0;
        int64_t ms = (esp_timer_get_time() - t0) / 1000;
        int64_t mv = ms - 80;           /* the press and the lift (40 ms each) draw nothing */
        ESP_LOGI(TAG, "while the finger moved: %lu frames in %lld ms of motion (%lld fps)", (unsigned long)f,
                 (long long)mv, mv > 0 ? (long long)f * 1000 / mv : 0);
    } else if ((e = 0, sscanf(line, "scrollfps %d %d %d %d %d", &a, &b, &c, &d, &e)) == 5) {
        /* Phone 19h: the same with the finger moving every 4 ms; the frame
         * times and the refreshes without a new frame from ui_fps */
        ui_fps_start();
        ui_bcache_timing(true);         /* Phone 24f: the copy units' and the strips' work */
        ui_bg_timing(true);
        uint32_t f0 = ui_fps_frames();
        int64_t t0 = esp_timer_get_time();
        swipe_fine(a, b, c, d, e);
        uint32_t f = ui_fps_frames() - f0;
        int64_t ms = (esp_timer_get_time() - t0) / 1000;
        int64_t mv = ms - 140;          /* the press, the hold and the lift draw nothing */
        ui_fps_stop();
        ui_bcache_timing(false);
        ui_bg_timing(false);
        ESP_LOGI(TAG, "scrollfps: %lu frames in %lld ms of motion (%lld fps)", (unsigned long)f, (long long)mv,
                 mv > 0 ? (long long)f * 1000 / mv : 0);
    } else if (sscanf(line, "convparts %d", &a) == 1) {
        if (!locked(do_convparts, line + 10)) ESP_LOGW(TAG, "convparts: no conversation open");
    } else if (strcmp(line, "fpsmark") == 0) {
        /* Phone 18: frames over a stretch (a scroll): mark, act, read */
        s_fps_f0 = ui_fps_frames();
        s_fps_t0 = esp_timer_get_time();
    } else if (strcmp(line, "fpsread") == 0) {
        uint32_t f = ui_fps_frames() - s_fps_f0;
        int64_t ms = (esp_timer_get_time() - s_fps_t0) / 1000;
        ESP_LOGI(TAG, "since the mark: %lu frames in %lld ms (%lld fps)", (unsigned long)f, (long long)ms,
                 ms ? (long long)f * 1000 / ms : 0);
    } else if (strcmp(line, "fps") == 0) {
        uint32_t f, ms;
        ui_nav_last_fps(&f, &ms);
        ESP_LOGI(TAG, "last transition: %lu frames in %lu ms (%lu fps)", (unsigned long)f, (unsigned long)ms,
                 (unsigned long)(ms ? f * 1000 / ms : 0));
    } else if (strcmp(line, "panel") == 0) {
        panel_toggle();
    } else if (strcmp(line, "bench") == 0) {
        bench_ppa();
        bench_dock();
    } else if (strncmp(line, "calc ", 5) == 0) {
        /* keys on the calculator on screen: never logged (a code) */
        ok = locked(do_calc, line + 5);
    } else if (strncmp(line, "pin ", 4) == 0) {
        ok = locked(do_pin, line + 4);
        ESP_LOGI(TAG, "calc%s", ok ? "" : ": no keypad");
    } else if (strcmp(line, "lock") == 0) {
        locked(do_lock, "");
    } else if (strncmp(line, "torsim", 6) == 0) {
        /* Phone 19d: torsim arm [noest|block] | off | now [noest|block] | reduced 0|1 | state */
        do_torsim(line + 6);
    } else if (strcmp(line, "tor") == 0 || strncmp(line, "tor ", 4) == 0) {
        /* Phone 19t: tor [cold|dirclear] */
        p4_tor_console(line + 3);
    } else if (strcmp(line, "reboot") == 0) {
        /* Phone 26: a restart that waits for Tor's stop */
        lvgl_port_lock(0);
        ui_restart();
        lvgl_port_unlock();
    } else if (strcmp(line, "standby") == 0) {
        locked(do_standby, "");
    } else if (strcmp(line, "deactivate") == 0) {
        locked(do_deactivate, "");
    } else if (strncmp(line, "seccode ", 8) == 0) {
        do_seccode(line + 8);
    } else if (strncmp(line, "open ", 5) == 0) {
        ok = locked(do_open, line + 5);
        ESP_LOGI(TAG, "open%s", ok ? "" : ": no such page");
    } else if (strncmp(line, "accent ", 7) == 0) {
        ok = locked(do_accent, line + 7);
        ESP_LOGI(TAG, "accent%s", ok ? "" : ": in use, busy or no such accent");
    } else if (strncmp(line, "bgtime ", 7) == 0 || strncmp(line, "bgahead ", 8) == 0 ||
               strncmp(line, "framecheck ", 11) == 0 || strncmp(line, "layer ", 6) == 0 ||
               strncmp(line, "stilldock ", 10) == 0 || strncmp(line, "stillcheck ", 11) == 0 ||
               strncmp(line, "layout ", 7) == 0 || strcmp(line, "vaultmeasure") == 0 ||
               strcmp(line, "secmeasure") == 0 || strcmp(line, "pagemeasure") == 0 || strcmp(line, "clip") == 0 ||
               strcmp(line, "clip set") == 0 ||
               strncmp(line, "rmrow ", 6) == 0 || strncmp(line, "strips ", 7) == 0 ||
               strncmp(line, "bcache ", 7) == 0 || strncmp(line, "bgcheck ", 8) == 0 || strcmp(line, "bgcost") == 0) {
        ok = locked(do_calm, line);
        if (!ok) ESP_LOGI(TAG, "calm: not valid");
    } else if (strncmp(line, "bg ", 3) == 0) {
        ok = locked(do_bg, line + 3);
        ESP_LOGI(TAG, "bg%s", ok ? "" : ": not valid");
    } else if (strncmp(line, "bgm ", 4) == 0) {
        locked(do_bgm, line + 4);
    } else if (strncmp(line, "fx ", 3) == 0) {
        ok = locked(do_fx, line + 3);
        ESP_LOGI(TAG, "fx%s", ok ? "" : ": no page or no such effect");
    } else if (strncmp(line, "budget", 6) == 0) {
        budget(line + 6);
    } else if (strcmp(line, "img") == 0 || strcmp(line, "img trim") == 0) {
        /* Phone 19f: the unpacked UI images (trim: first free what is not shown) */
        if (line[3]) ui_images_trim_from_task(1000);
        unsigned n, kb, made;
        ui_images_stats(&n, &kb, &made);
        ESP_LOGI(TAG, "img: %u unpacked, %u KB; %u unpacked since the start", n, kb, made);
    } else if (strcmp(line, "mem") == 0) {
        mem();
        p4_mem_report();
    } else if (strcmp(line, "arena") == 0) {
        p4_tor_arena_log();
    } else if (strcmp(line, "awake on") == 0 || strcmp(line, "awake off") == 0) {
        awake(line[7] == 'n');
    } else if (strcmp(line, "mon start") == 0) {
        mon_start();
    } else if (strcmp(line, "mon read") == 0) {
        mon_read();
    } else if (strncmp(line, "flashload ", 10) == 0) {
        ok = do_flashload(line + 10);
        if (!ok) ESP_LOGW(TAG, "flashload: nvs|erase MS (100 to 120000), stop; one at a time");
    } else if (strcmp(line, "blitbench") == 0) {
        blitbench();
    } else if (strcmp(line, "xipinfo") == 0) {
        xipinfo();
    } else if (strcmp(line, "emoji") == 0) {
        lvgl_port_lock(0);
        ui_emoji_report();
        lvgl_port_unlock();
    } else if (strncmp(line, "rich ", 5) == 0) {
        /* Phone 24e: "rich old|new|stat": the formatted text's drawing */
        locked(do_rich, line + 5);
    } else if (sscanf(line, "convscroll %d", &a) == 1) {
        ok = locked_int(ui_conv_test_scroll, a);
        ESP_LOGI(TAG, "convscroll %d%s", a, ok ? "" : ": no conversation on top");
    } else if (sscanf(line, "rdscroll %d", &a) == 1) {
        ok = locked_int(do_rdscroll, a);
        ESP_LOGI(TAG, "rdscroll %d%s", a, ok ? "" : ": no reader");
    } else if (p4_scrub_test_line(line)) {
        /* Phone 19h: wipe plant, wipe scan */
    } else if (p4_files_test_line(line)) {
        /* Phone 18: files sha, keep, scan, nocard, card */
    } else if (sscanf(line, "files benchp %d", &a) == 1) {
        p4_files_bench(a, true);
    } else if (sscanf(line, "files bench %d", &a) == 1) {
        p4_files_bench(a, false);
    } else if (strcmp(line, "bigblocks") == 0) {
        big_blocks();
    } else if (strcmp(line, "frag") == 0) {
        frag();
    } else if (strcmp(line, "fragmap") == 0) {
        fragmap();
    } else if (strcmp(line, "broker off") == 0 || strcmp(line, "broker on") == 0) {
        p4_broker_enable(line[8] == 'n');
    } else if (strcmp(line, "broker") == 0) {
        p4_broker_report();
    } else if (strcmp(line, "broker free") == 0) {
        p4_broker_release_all("test console");
        frag();
    } else if (strncmp(line, "broker need ", 12) == 0) {
        /* "broker need FREE_KB BLOCK_KB" */
        unsigned fk = 0, bk = 0;
        if (sscanf(line + 12, "%u %u", &fk, &bk) == 2)
            p4_broker_need((size_t)fk * 1024, (size_t)bk * 1024, "test console", 1000);
    } else if (strcmp(line, "holders") == 0) {
        holders();
    } else if (sscanf(line, "htrace psram %d", &a) == 1) {
        p4_mem_trace(a, true);
    } else if (sscanf(line, "htrace %d", &a) == 1) {
        p4_mem_trace(a, false);
    } else if (strcmp(line, "wifi-drop") == 0) {
        p4_wifi_force_disconnect();
    } else if (strncmp(line, "wifi-off ", 9) == 0) {
        ok = do_wifi_off(line + 9);
        if (!ok) ESP_LOGW(TAG, "wifi-off: 1000 to 120000 ms");
    } else {
        return false;
    }
    return true;
}

/* The console the board has: a UART (through a USB bridge) or the chip's
 * USB Serial/JTAG port */
static void console_start(void)
{
#if CONFIG_ESP_CONSOLE_UART
    if (!uart_is_driver_installed(CONFIG_ESP_CONSOLE_UART_NUM)) {
        uart_driver_install(CONFIG_ESP_CONSOLE_UART_NUM, 4096, 0, 0, NULL, 0);
        uart_vfs_dev_use_driver(CONFIG_ESP_CONSOLE_UART_NUM);
    }
#else
    if (!usb_serial_jtag_is_driver_installed()) {
        usb_serial_jtag_driver_config_t cfg = USB_SERIAL_JTAG_DRIVER_CONFIG_DEFAULT();
        usb_serial_jtag_driver_install(&cfg);
        usb_serial_jtag_vfs_use_driver();
    }
#endif
}

static int console_read(uint8_t *ch)
{
#if CONFIG_ESP_CONSOLE_UART
    return uart_read_bytes(CONFIG_ESP_CONSOLE_UART_NUM, ch, 1, portMAX_DELAY);
#else
    return usb_serial_jtag_read_bytes(ch, 1, portMAX_DELAY);
#endif
}

static void test_task(void *arg)
{
    (void)arg;
    static char line[300];
    size_t n = 0;
    for (;;) {
        uint8_t ch;
        if (console_read(&ch) != 1) continue;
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
    console_start();
    /* above the LVGL task (it sleeps between steps): below it, a busy frame
     * loop held the virtual finger back for up to 90 ms and a drag looked
     * uneven (addendum 3); a real finger is read in the LVGL task */
    xTaskCreatePinnedToCore(test_task, "ui_test", 12288, NULL, 5, NULL, 1);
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
