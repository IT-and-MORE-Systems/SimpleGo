/**
 * SimpleGo - p4_board.c
 * Start-up of the JC4880 board: the shared I2C bus, the panel with LVGL 9
 * (esp_lvgl_port: two DSI frame buffers in PSRAM, direct mode, tear
 * avoidance), the boot screen, GT911 touch as an LVGL input device whose
 * presses are logged (no UI yet), and ES8311 detection.
 *
 * Copyright (C) 2026 Sascha Dämgen, IT & MORE Systems
 * SPDX-License-Identifier: AGPL-3.0
 */
#include "p4_board.h"

#include <stdio.h>
#include "p4_display.h"
#include "p4_boot_screen.h"

#include "esp_check.h"
#include "esp_log.h"
#include "esp_timer.h"
#include <string.h>
#include <stdlib.h>
#include "esp_lcd_touch_gt911.h"
#include "esp_lvgl_port.h"
#include "esp_lcd_mipi_dsi.h"
#include "esp_attr.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "lvgl.h"
#include "display/lv_display_private.h"         /* buf_1, buf_2, buf_3, buf_act */

static const char *TAG = "P4_BOARD";

static i2c_master_bus_handle_t s_i2c;
static lv_display_t *s_disp;
static esp_lcd_touch_handle_t s_touch;
static unsigned s_touch_presses;

/* Phone 18 addendum 3: up to two points for the viewer's pinch */
#define TOUCH_PTS 2
static portMUX_TYPE s_tp_mux = portMUX_INITIALIZER_UNLOCKED;
static int s_tp_n, s_tp_inject = -1;
static int16_t s_tp_x[TOUCH_PTS], s_tp_y[TOUCH_PTS], s_ti_x[TOUCH_PTS], s_ti_y[TOUCH_PTS];

int p4_board_touch_points(int16_t *x, int16_t *y, int cap)
{
    portENTER_CRITICAL(&s_tp_mux);
    bool inj = s_tp_inject >= 0;
    int n = inj ? s_tp_inject : s_tp_n;
    if (n > cap) n = cap;
    for (int i = 0; i < n; i++) {
        x[i] = inj ? s_ti_x[i] : s_tp_x[i];
        y[i] = inj ? s_ti_y[i] : s_tp_y[i];
    }
    portEXIT_CRITICAL(&s_tp_mux);
    return n;
}

void p4_board_touch_inject(int n, const int16_t *x, const int16_t *y)
{
    if (n > TOUCH_PTS) n = TOUCH_PTS;
    portENTER_CRITICAL(&s_tp_mux);
    s_tp_inject = n;
    for (int i = 0; i < n; i++) {
        s_ti_x[i] = x[i];
        s_ti_y[i] = y[i];
    }
    portEXIT_CRITICAL(&s_tp_mux);
}

/* in place of the LVGL port's touch read. Phone 19: LVGL gets one pointer
 * and the panel reports up to five fingers, so the read decides which
 * finger is the pointer:
 * - the first finger, by its GT911 track id, as long as it lies and moves
 *   (a scroll, a drag): a finger added then never moves the pointer (the
 *   old read gave the chip's first slot, which jumped to the other finger);
 * - a finger that lies still (250 ms without moving 8 px) holds nothing:
 *   a finger set down then becomes the pointer, a fresh press. Before, a
 *   resting finger kept the pointer and every other finger did nothing;
 * - when the pointer's finger lifts while others lie, that is its
 *   release (its tap); the fingers still lying hold nothing, a finger set
 *   down after it becomes the pointer;
 * - while the picture viewer lives (p4_board_touch_keep) the first finger
 *   keeps the pointer whatever the others do: two fingers are its pinch.
 * A hand-over is one released read after an LVGL reset (no click on what
 * lay under the old finger). A failed read keeps the state it had (an I2C
 * hiccup is no release). The first two points, the pointer's first, stay
 * for p4_board_touch_points. */
#define TOUCH_REST_MS   250
#define TOUCH_REST_PX   8

static struct {
    int id;                     /* the pointer's track id, -1 none */
    bool gone;                  /* keep mode: it lifted while others lay */
    bool handed;                /* this read is the hand-over's release */
    lv_indev_state_t state;
    lv_point_t pt;
    lv_point_t anchor;          /* where it last moved, and when */
    int64_t anchor_t;
    uint32_t ids;               /* the track ids of the last read */
    /* the session's measurement (test builds log it at the release) */
    uint32_t reads, multi, errs, slot_swaps, hand_overs;
    uint8_t maxn, last_slot0;
    uint8_t err_run;            /* failed reads in a row */
    int64_t t0;
} s_ptr = { .id = -1, .state = LV_INDEV_STATE_RELEASED };
static volatile bool s_touch_keep;
/* a test's panel frames in place of the chip's (n < 0: the chip again) */
static int s_raw_n = -1;
static esp_lcd_touch_point_data_t s_raw[TOUCH_PTS];

void p4_board_touch_keep(bool on)
{
    s_touch_keep = on;
}

void p4_board_touch_raw(int n, const uint8_t *id, const int16_t *x, const int16_t *y)
{
    if (n > TOUCH_PTS) n = TOUCH_PTS;
    portENTER_CRITICAL(&s_tp_mux);
    for (int i = 0; i < n; i++) {
        s_raw[i] = (esp_lcd_touch_point_data_t){ .x = x[i], .y = y[i], .track_id = id[i], .strength = 1 };
    }
    s_raw_n = n;
    portEXIT_CRITICAL(&s_tp_mux);
}

static void touch_read(lv_indev_t *indev, lv_indev_data_t *data)
{
    esp_lcd_touch_point_data_t pt[CONFIG_ESP_LCD_TOUCH_MAX_POINTS] = { 0 };
    uint8_t n = 0;
    portENTER_CRITICAL(&s_tp_mux);
    int raw = s_raw_n;
    if (raw >= 0) {
        n = (uint8_t)raw;
        memcpy(pt, s_raw, sizeof(s_raw[0]) * n);
    }
    portEXIT_CRITICAL(&s_tp_mux);
    if (raw < 0 && (esp_lcd_touch_read_data(s_touch) != ESP_OK ||
        esp_lcd_touch_get_data(s_touch, pt, &n, CONFIG_ESP_LCD_TOUCH_MAX_POINTS) != ESP_OK)) {
        s_ptr.errs++;
        /* a hiccup keeps the state; a chip that keeps failing lets go */
        if (++s_ptr.err_run > 8) s_ptr.state = LV_INDEV_STATE_RELEASED;
        data->point = s_ptr.pt;
        data->state = s_ptr.state;
        return;
    }
    s_ptr.err_run = 0;
    int64_t now = esp_timer_get_time();
    if (n > 0 && s_ptr.reads == 0) {
        s_ptr.t0 = now;
        s_ptr.last_slot0 = pt[0].track_id;
    }
    uint32_t ids = 0;
    for (int i = 0; i < n; i++) ids |= 1u << (pt[i].track_id & 31);
    if (n > 0) {
        s_ptr.reads++;
        if (n > 1) s_ptr.multi++;
        if (n > s_ptr.maxn) s_ptr.maxn = n;
        if (pt[0].track_id != s_ptr.last_slot0) s_ptr.slot_swaps++;     /* the old read would have jumped */
        s_ptr.last_slot0 = pt[0].track_id;
    }
    int k = -1;
    bool hand = false;
    if (n == 0) {
        if (s_ptr.reads) {
#if CONFIG_SIMPLEGO_TEST_SERIAL_BY_DEVICE
            ESP_LOGI(TAG, "touch session: %lu reads in %lld ms, up to %u finger(s), %lu read(s) with more "
                     "than one, %lu slot change(s), %lu hand-over(s), %lu failed read(s)",
                     (unsigned long)s_ptr.reads, (long long)((now - s_ptr.t0) / 1000),
                     (unsigned)s_ptr.maxn, (unsigned long)s_ptr.multi, (unsigned long)s_ptr.slot_swaps,
                     (unsigned long)s_ptr.hand_overs, (unsigned long)s_ptr.errs);
#endif
        }
        s_ptr.id = -1;
        s_ptr.gone = false;
        s_ptr.reads = s_ptr.multi = s_ptr.errs = s_ptr.slot_swaps = s_ptr.hand_overs = 0;
        s_ptr.maxn = 0;
    } else if (!s_ptr.gone) {
        if (s_ptr.id < 0) {
            s_ptr.id = pt[0].track_id;
            s_ptr.anchor = (lv_point_t){ pt[0].x, pt[0].y };
            s_ptr.anchor_t = now;
        }
        for (int i = 0; i < n; i++) {
            if (pt[i].track_id == s_ptr.id) k = i;
        }
        if (k >= 0 && (abs((int)pt[k].x - s_ptr.anchor.x) > TOUCH_REST_PX ||
                       abs((int)pt[k].y - s_ptr.anchor.y) > TOUCH_REST_PX)) {
            s_ptr.anchor = (lv_point_t){ pt[k].x, pt[k].y };
            s_ptr.anchor_t = now;
        }
        int nk = -1;                                    /* a finger to take over */
        if (!s_touch_keep) {
            bool resting = k >= 0 && now - s_ptr.anchor_t >= (int64_t)TOUCH_REST_MS * 1000;
            for (int i = 0; i < n; i++) {
                if (i == k) continue;
                bool fresh = !(s_ptr.ids & (1u << (pt[i].track_id & 31)));
                if (fresh && (k < 0 || resting)) nk = i;
            }
        }
        if (nk >= 0) {
            s_ptr.id = pt[nk].track_id;
            s_ptr.anchor = (lv_point_t){ pt[nk].x, pt[nk].y };
            s_ptr.anchor_t = now;
            s_ptr.hand_overs++;
            k = nk;
            hand = true;
        } else if (k < 0 && s_touch_keep) {
            s_ptr.gone = true;                          /* keep mode: up until all lift */
        }
    }
    s_ptr.ids = ids;
    portENTER_CRITICAL(&s_tp_mux);
    int m = 0;
    if (k >= 0) {
        s_tp_x[m] = (int16_t)pt[k].x;
        s_tp_y[m++] = (int16_t)pt[k].y;
    }
    for (int i = 0; i < n && m < TOUCH_PTS; i++) {
        if (i == k) continue;
        s_tp_x[m] = (int16_t)pt[i].x;
        s_tp_y[m++] = (int16_t)pt[i].y;
    }
    s_tp_n = m;
    portEXIT_CRITICAL(&s_tp_mux);
    if (hand && s_ptr.state == LV_INDEV_STATE_PRESSED) {
        /* the old press ends without a click; the next read is the new one */
        lv_indev_reset(indev, NULL);
        s_ptr.pt.x = pt[k].x;
        s_ptr.pt.y = pt[k].y;
        s_ptr.state = LV_INDEV_STATE_RELEASED;
    } else if (k >= 0) {
        s_ptr.pt.x = pt[k].x;
        s_ptr.pt.y = pt[k].y;
        s_ptr.state = LV_INDEV_STATE_PRESSED;
    } else {
        s_ptr.state = LV_INDEV_STATE_RELEASED;
    }
    data->point = s_ptr.pt;
    data->state = s_ptr.state;
}

i2c_master_bus_handle_t p4_board_i2c(void)
{
    return s_i2c;
}

static esp_err_t i2c_init(void)
{
    const i2c_master_bus_config_t cfg = {
        .i2c_port = I2C_NUM_0,
        .sda_io_num = P4_PIN_I2C_SDA,
        .scl_io_num = P4_PIN_I2C_SCL,
        .clk_source = I2C_CLK_SRC_DEFAULT,
        .glitch_ignore_cnt = 7,
        .flags.enable_internal_pullup = true,
    };
    return i2c_new_master_bus(&cfg, &s_i2c);
}

/* ---- three frame buffers ----
 * The panel's three DPI frame buffers are LVGL's draw buffers, used in
 * turn: one is on the panel, one may wait for the next vsync, LVGL draws
 * into the third. A frame that takes longer than one refresh then costs
 * no repeated frame as long as the frames around it are quicker: with two
 * buffers LVGL had to wait for the vsync after every frame.
 *
 * The flush hands the frame to the DPI driver, which shows it from the
 * next frame start on (the driver's on_frame_buf_complete). It returns as
 * soon as the buffer LVGL draws into next is neither shown nor waiting:
 * the frame before must be on the panel before this one is handed over,
 * so no frame is ever skipped. */
static esp_lcd_panel_handle_t s_panel;
static uint8_t *s_fb[3];
static lv_draw_buf_t s_buf3;
static volatile int s_scan;             /* the buffer on the panel */
static volatile int s_pend = -1;        /* the buffer that waits for the next frame start */
static SemaphoreHandle_t s_latch;       /* given when the waiting buffer went on the panel */
static volatile bool s_reveal;          /* the next frame is the first screen */

#if CONFIG_SIMPLEGO_TEST_SERIAL_BY_DEVICE
/* Tests: the DPI DMA sends one frame and is started again for the next
 * from its interrupt. Started late, the DSI bridge has no pixels for the
 * panel and sends its fill colour until it is: every frame that came
 * later than GAP_US after the one before (a frame takes 16.54 ms), with
 * its time. */
#define GAP_US  16900
#define GAP_MAX 32
static volatile uint32_t s_gap_n;
static int64_t s_gap_t[GAP_MAX];
static uint32_t s_gap_us[GAP_MAX];
static int64_t s_frame_last;
static volatile bool s_mark;            /* note the next frame handed over */
static volatile int s_mark_fb = -1;     /* and the time it goes on the panel */
static volatile int64_t s_mark_t0, s_mark_t;

void p4_board_frame_mark(int64_t t0)
{
    s_mark_t = 0;
    s_mark_fb = -1;
    s_mark_t0 = t0;
    s_mark = true;
}

static IRAM_ATTR void gap_note(void)
{
    int64_t now = esp_timer_get_time();
    if (s_frame_last && now - s_frame_last > GAP_US) {
        uint32_t n = s_gap_n;
        if (n < GAP_MAX) {
            s_gap_t[n] = s_frame_last;
            s_gap_us[n] = (uint32_t)(now - s_frame_last);
        }
        s_gap_n = n + 1;
    }
    s_frame_last = now;
}

void p4_board_stream_log(const char *label, int64_t t0)
{
    uint32_t n = s_gap_n;
    s_gap_n = 0;
    char line[240];
    int k = snprintf(line, sizeof(line), "DSI frames started late %s: %lu", label, (unsigned long)n);
    for (uint32_t i = 0; i < n && i < GAP_MAX && k < (int)sizeof(line) - 80; i++) {
        k += snprintf(line + k, sizeof(line) - k, "%s%+lld (%lu us)", i ? ", " : " at ms ",
                      (long long)((s_gap_t[i] - t0) / 1000), (unsigned long)s_gap_us[i]);
    }
    if (s_mark_t) {
        snprintf(line + k, sizeof(line) - k, "; the marked frame on the panel %lld us after the trigger",
                 (long long)(s_mark_t - s_mark_t0));
        s_mark_t = 0;
    }
    ESP_LOGI(TAG, "%s", line);
}
#else
static inline void gap_note(void)
{
}

void p4_board_frame_mark(int64_t t0)
{
    (void)t0;
}

void p4_board_stream_log(const char *label, int64_t t0)
{
    (void)label;
    (void)t0;
}
#endif

static IRAM_ATTR bool fb_latched(esp_lcd_panel_handle_t panel, esp_lcd_dpi_panel_event_data_t *e, void *ctx)
{
    (void)panel;
    (void)e;
    (void)ctx;
    gap_note();
    BaseType_t woken = pdFALSE;
    if (s_pend >= 0) {
#if CONFIG_SIMPLEGO_TEST_SERIAL_BY_DEVICE
        if (s_mark_fb >= 0 && s_pend == s_mark_fb) {
            s_mark_fb = -1;
            s_mark_t = esp_timer_get_time();
        }
#endif
        s_scan = s_pend;
        s_pend = -1;
        xSemaphoreGiveFromISR(s_latch, &woken);
    }
    return woken == pdTRUE;
}

static int fb_index(const uint8_t *p)
{
    for (int i = 0; i < 3; i++) {
        if (p == s_fb[i]) return i;
    }
    return -1;
}

static void flush_cb(lv_display_t *d, const lv_area_t *area, uint8_t *px)
{
    (void)area;
    /* direct mode flushes each area drawn: the frame goes with the last */
    if (!lv_display_flush_is_last(d)) {
        lv_display_flush_ready(d);
        return;
    }
    /* the frame before on the panel first (a stale give only loops once) */
    while (s_pend >= 0) xSemaphoreTake(s_latch, portMAX_DELAY);
    esp_lcd_panel_draw_bitmap(s_panel, 0, 0, P4_LCD_H_RES, P4_LCD_V_RES, px);
    /* if the frame start came between the two lines, the panel shows px
     * already and the next one sets s_scan: only waits a frame longer */
    s_pend = fb_index(px);
#if CONFIG_SIMPLEGO_TEST_SERIAL_BY_DEVICE
    if (s_mark) {
        s_mark = false;
        s_mark_fb = s_pend;
    }
#endif
    if (s_reveal) {
        /* the first screen: light once its frame is on the panel */
        while (s_pend >= 0) xSemaphoreTake(s_latch, portMAX_DELAY);
        s_reveal = false;
        p4_backlight_reveal();
        ESP_LOGI(TAG, "first frame on the panel, backlight on, %lld ms after the app start",
                 (long long)(esp_timer_get_time() / 1000));
    }
    /* the buffer LVGL takes next (lv_refr.c: 1, 2, 3, 1, ...) */
    lv_draw_buf_t *nx = d->buf_act == d->buf_1 ? d->buf_2
                        : d->buf_act == d->buf_2 ? (d->buf_3 ? d->buf_3 : d->buf_1) : d->buf_1;
    int n = fb_index(nx->data);
    while (n == s_scan || n == s_pend) xSemaphoreTake(s_latch, portMAX_DELAY);
    lv_display_flush_ready(d);
}

const uint8_t *p4_board_fb_shown(void)
{
    /* a frame handed over and waiting for the next frame start is newer */
    int i = s_pend >= 0 ? s_pend : s_scan;
    return s_fb[i];
}

const uint8_t *p4_board_fb(int i)
{
    return i >= 0 && i < 3 ? s_fb[i] : NULL;
}

int p4_board_fb_hash(uint32_t out[3])
{
    const size_t words = (size_t)P4_LCD_H_RES * P4_LCD_V_RES * 3 / 4;
    for (int i = 0; i < 3; i++) {
        uint32_t h = 2166136261u;
        const uint32_t *w = (const uint32_t *)s_fb[i];
        for (size_t k = 0; w && k < words; k++) h = (h ^ w[k]) * 16777619u;
        out[i] = h;
    }
    return s_scan;
}

/* after lvgl_port_add_disp_dsi (LVGL locked): the third buffer and the
 * flush above instead of the port's */
static esp_err_t triple_init(lv_display_t *d, esp_lcd_panel_handle_t panel)
{
    s_panel = panel;
    s_latch = xSemaphoreCreateBinary();
    ESP_RETURN_ON_FALSE(s_latch, ESP_ERR_NO_MEM, TAG, "latch semaphore");
    ESP_RETURN_ON_ERROR(esp_lcd_dpi_panel_get_frame_buffer(panel, 3, (void **)&s_fb[0], (void **)&s_fb[1],
                                                           (void **)&s_fb[2]), TAG, "frame buffers");
    ESP_RETURN_ON_FALSE(d->buf_1 && d->buf_2 && d->buf_1->data == s_fb[0] && d->buf_2->data == s_fb[1],
                        ESP_ERR_INVALID_STATE, TAG, "LVGL's buffers are not the panel's");
    uint32_t stride = d->buf_1->header.stride;
    ESP_RETURN_ON_ERROR(lv_draw_buf_init(&s_buf3, P4_LCD_H_RES, P4_LCD_V_RES, LV_COLOR_FORMAT_RGB888, stride,
                                         s_fb[2], stride * P4_LCD_V_RES) == LV_RESULT_OK ? ESP_OK : ESP_FAIL,
                        TAG, "third buffer");
    s_buf3.handlers = d->buf_1->handlers;
    /* LVGL has not drawn yet (it is locked since before the display was
     * added): the panel shows buffer 0 */
    s_scan = 0;
    const esp_lcd_dpi_panel_event_callbacks_t cbs = { .on_frame_buf_complete = fb_latched };
    ESP_RETURN_ON_ERROR(esp_lcd_dpi_panel_register_event_callbacks(panel, &cbs, NULL), TAG, "DPI callbacks");
    lv_display_set_3rd_draw_buffer(d, &s_buf3);
    lv_display_set_flush_cb(d, flush_cb);
    ESP_LOGI(TAG, "three frame buffers");
    return ESP_OK;
}

static esp_err_t lvgl_init(void)
{
    esp_lcd_panel_io_handle_t io = NULL;
    esp_lcd_panel_handle_t panel = NULL;
    ESP_RETURN_ON_ERROR(p4_display_init(&io, &panel), TAG, "display");

    lvgl_port_cfg_t port = ESP_LVGL_PORT_INIT_CONFIG();
    port.task_priority = 4;
    /* 12 KB: a page transition snapshots the whole page in this task;
     * a chat list of 12 rows left 1.6 KB of 8 KB unused */
    port.task_stack = 12 * 1024;
    port.task_affinity = 1;          /* the core's network task is on CPU 0 */
    port.timer_period_ms = 1;        /* LVGL's tick: frames start on time */
    ESP_RETURN_ON_ERROR(lvgl_port_init(&port), TAG, "LVGL port");

    /* The two DPI frame buffers of the panel are LVGL's draw buffers
     * (direct mode), so LVGL draws only what changed. */
    const lvgl_port_display_cfg_t disp_cfg = {
        .io_handle = io,
        .panel_handle = panel,
        .buffer_size = P4_LCD_H_RES * P4_LCD_V_RES,
        .double_buffer = true,
        .hres = P4_LCD_H_RES,
        .vres = P4_LCD_V_RES,
        .color_format = LV_COLOR_FORMAT_RGB888,
        .flags = { .direct_mode = true },
    };
    const lvgl_port_display_dsi_cfg_t dsi_cfg = { .flags = { .avoid_tearing = true } };
    lvgl_port_lock(0);
    s_disp = lvgl_port_add_disp_dsi(&disp_cfg, &dsi_cfg);
    esp_err_t err = s_disp ? triple_init(s_disp, panel) : ESP_FAIL;
    lvgl_port_unlock();
    ESP_RETURN_ON_FALSE(s_disp, ESP_FAIL, TAG, "LVGL display");
    return err;
}

/* Touch events, no UI yet: count presses; positions only in bring-up
 * builds (with a UI they could spell out a PIN). */
static void touch_event_cb(lv_event_t *e)
{
    lv_indev_t *indev = lv_event_get_target(e);
    lv_point_t p = {0};
    lv_indev_get_point(indev, &p);
    if (lv_event_get_code(e) == LV_EVENT_PRESSED) {
        s_touch_presses++;
#if CONFIG_SIMPLEGO_P4_BRINGUP
        ESP_LOGI(TAG, "touch %u down at %d,%d", s_touch_presses, (int)p.x, (int)p.y);
#else
        ESP_LOGI(TAG, "touch %u down", s_touch_presses);
#endif
    } else {
#if CONFIG_SIMPLEGO_P4_BRINGUP
        ESP_LOGI(TAG, "touch %u up at %d,%d", s_touch_presses, (int)p.x, (int)p.y);
#else
        ESP_LOGI(TAG, "touch %u up", s_touch_presses);
#endif
    }
}

/* GT911 at 0x5D (0x14 as fallback). Its reset and interrupt pins are not
 * known for sure (Phone 09, section 5): polled by LVGL, no sleep yet. The
 * chip reports 1085 x 600 in its config block, yet its points match the
 * 480 x 800 panel 1:1. */
static esp_err_t touch_init(void)
{
    esp_lcd_panel_io_handle_t tp_io = NULL;
    esp_lcd_panel_io_i2c_config_t io_cfg = ESP_LCD_TOUCH_IO_I2C_GT911_CONFIG();
    io_cfg.scl_speed_hz = 400000;
    if (i2c_master_probe(s_i2c, P4_I2C_ADDR_GT911, 50) != ESP_OK)
        io_cfg.dev_addr = P4_I2C_ADDR_GT911_ALT;
    ESP_RETURN_ON_ERROR(esp_lcd_new_panel_io_i2c(s_i2c, &io_cfg, &tp_io), TAG, "touch io");
    const esp_lcd_touch_config_t tp_cfg = {
        .x_max = P4_LCD_H_RES,
        .y_max = P4_LCD_V_RES,
        .rst_gpio_num = GPIO_NUM_NC,
        .int_gpio_num = GPIO_NUM_NC,
    };
    ESP_RETURN_ON_ERROR(esp_lcd_touch_new_i2c_gt911(tp_io, &tp_cfg, &s_touch), TAG, "GT911");

    const lvgl_port_touch_cfg_t lv_cfg = { .disp = s_disp, .handle = s_touch };
    lv_indev_t *indev = lvgl_port_add_touch(&lv_cfg);
    ESP_RETURN_ON_FALSE(indev, ESP_FAIL, TAG, "touch input device");
    lvgl_port_lock(0);
    lv_indev_set_read_cb(indev, touch_read);
    lv_indev_add_event_cb(indev, touch_event_cb, LV_EVENT_PRESSED, NULL);
    lv_indev_add_event_cb(indev, touch_event_cb, LV_EVENT_RELEASED, NULL);
    lvgl_port_unlock();
    /* how many points the chip's configuration lets it report (0x804C) */
    uint8_t maxpts = 0;
    if (esp_lcd_panel_io_rx_param(tp_io, 0x804C, &maxpts, 1) != ESP_OK) maxpts = 0;
    ESP_LOGI(TAG, "GT911 touch at 0x%02X, polled, up to %u point(s)", (unsigned)io_cfg.dev_addr,
             (unsigned)(maxpts & 0x0F));
    return ESP_OK;
}

/* ES8311: chip ID registers 0xFD, 0xFE = 0x83, 0x11. Detection only. */
bool p4_codec_detect(i2c_master_bus_handle_t bus)
{
    i2c_master_dev_handle_t dev;
    const i2c_device_config_t cfg = {
        .dev_addr_length = I2C_ADDR_BIT_LEN_7,
        .device_address = P4_I2C_ADDR_ES8311,
        .scl_speed_hz = 100000,
    };
    if (i2c_master_bus_add_device(bus, &cfg, &dev) != ESP_OK) return false;
    uint8_t reg = 0xFD, id1 = 0, id2 = 0;
    esp_err_t err = i2c_master_transmit_receive(dev, &reg, 1, &id1, 1, 100);
    reg = 0xFE;
    if (err == ESP_OK) err = i2c_master_transmit_receive(dev, &reg, 1, &id2, 1, 100);
    i2c_master_bus_rm_device(dev);
    bool ok = err == ESP_OK && id1 == 0x83 && id2 == 0x11;
    if (ok) {
        ESP_LOGI(TAG, "ES8311 audio codec at 0x%02X (chip ID 0x8311), not started", P4_I2C_ADDR_ES8311);
    } else {
        ESP_LOGW(TAG, "ES8311 audio codec: %s, ID 0x%02X%02X",
                 esp_err_to_name(err), id1, id2);
    }
    return ok;
}

void p4_board_reveal(void)
{
    if (p4_backlight_is_lit()) return;
    s_reveal = true;
    /* the whole screen is drawn into the next frame */
    lv_obj_invalidate(lv_screen_active());
}

esp_err_t p4_board_init(bool boot_screen)
{
    esp_err_t err = i2c_init();
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "I2C bus: %s", esp_err_to_name(err));
        s_i2c = NULL;
    }

    esp_err_t disp_err = lvgl_init();
    if (disp_err == ESP_OK) {
        if (boot_screen) {
            p4_boot_screen_show();
            lvgl_port_lock(0);
            p4_board_reveal();
            lvgl_port_unlock();
        }
    } else {
        ESP_LOGE(TAG, "display: %s", esp_err_to_name(disp_err));
    }

    if (s_i2c) {
        if (disp_err == ESP_OK) {
            err = touch_init();
            if (err != ESP_OK) ESP_LOGW(TAG, "touch: %s", esp_err_to_name(err));
        }
        p4_codec_detect(s_i2c);
    }
    return disp_err;
}
