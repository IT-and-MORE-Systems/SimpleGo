/**
 * SimpleGo - p4_display.c
 * Panel of the P4 boards: the internal LDO for the DSI PHY, 2-lane MIPI
 * DSI, an ST7701 with the board's init table (board/p4_panel_init.h) and
 * timing (board/p4_board_cfg.h), LEDC backlight. Frame buffers in PSRAM for
 * the LVGL port (direct mode).
 *
 * The backlight stays off until the first complete frame of the first
 * screen is on the panel (p4_backlight_reveal, from the flush). A software
 * reset keeps the backlight pin high and the panel out of reset while the
 * DSI link goes down under it, and the panel shows a blue field (Phone
 * 15b; most likely the DSI bridge's fill colour, which is blue after a
 * reset, see p4_display_init): before every restart the backlight is
 * switched off and its pin held low through the reset; the bootloader
 * drives it low as well (bootloader_components/p4_boot_hooks), for the
 * resets that skip the shutdown handlers (a panic, a watchdog).
 *
 * Copyright (C) 2026 Sascha Dämgen, IT & MORE Systems
 * SPDX-License-Identifier: AGPL-3.0
 */
#include "p4_display.h"
#include "p4_board.h"
#include "p4_panel_init.h"

#include "driver/ledc.h"
#include "driver/gpio.h"
#include "esp_check.h"
#include "esp_ldo_regulator.h"
#include "esp_lcd_mipi_dsi.h"
#include "esp_lcd_panel_io.h"
#include "esp_lcd_panel_ops.h"
#include "esp_lcd_st7701.h"
#include "esp_log.h"
#include "esp_system.h"
#include "soc/mipi_dsi_bridge_struct.h"

static const char *TAG = "P4_LCD";

static int s_level = 100;               /* the brightness asked for */
static volatile bool s_lit;             /* the first frame is on the panel */

/* The enable pin, where the board has one, is on only while there is
 * something to show: it also keeps the screen dark through a reset. */
static void backlight_enable(bool on)
{
#if P4_PIN_LCD_BL_EN >= 0
    gpio_set_level(P4_PIN_LCD_BL_EN, on);
#else
    (void)on;
#endif
}

static void backlight_apply(int percent)
{
    ledc_set_duty(LEDC_LOW_SPEED_MODE, LEDC_CHANNEL_0, (1023 * percent) / 100);
    ledc_update_duty(LEDC_LOW_SPEED_MODE, LEDC_CHANNEL_0);
    backlight_enable(percent > 0);
}

void p4_backlight_set(int percent)
{
    if (percent < 0) percent = 0;
    if (percent > 100) percent = 100;
    s_level = percent;
    if (s_lit) backlight_apply(percent);
}

void p4_backlight_reveal(void)
{
    if (s_lit) return;
    s_lit = true;
    backlight_apply(s_level);
}

bool p4_backlight_is_lit(void)
{
    return s_lit;
}

/* esp_restart(): dark at once, and the pin held low through the reset
 * until backlight_init of the next start takes it over */
static void backlight_shutdown(void)
{
    s_lit = false;
    backlight_apply(0);
#if P4_PIN_LCD_BL_EN >= 0
    gpio_hold_en(P4_PIN_LCD_BL_EN);     /* low: set by backlight_apply above */
#else
    gpio_set_direction(P4_PIN_LCD_BL, GPIO_MODE_OUTPUT);
    gpio_set_level(P4_PIN_LCD_BL, 0);
    gpio_hold_en(P4_PIN_LCD_BL);
#endif
}

static esp_err_t backlight_init(void)
{
#if P4_PIN_LCD_BL_EN >= 0
    /* off before anything else: the board pulls this pin up */
    gpio_set_level(P4_PIN_LCD_BL_EN, 0);
    gpio_set_direction(P4_PIN_LCD_BL_EN, GPIO_MODE_OUTPUT);
    gpio_hold_dis(P4_PIN_LCD_BL_EN);
#endif
    const ledc_timer_config_t timer = {
        .speed_mode = LEDC_LOW_SPEED_MODE,
        .duty_resolution = LEDC_TIMER_10_BIT,
        .timer_num = LEDC_TIMER_0,
        .freq_hz = 5000,
        .clk_cfg = LEDC_AUTO_CLK,
    };
    ESP_RETURN_ON_ERROR(ledc_timer_config(&timer), TAG, "backlight timer");
    const ledc_channel_config_t ch = {
        .gpio_num = P4_PIN_LCD_BL,
        .speed_mode = LEDC_LOW_SPEED_MODE,
        .channel = LEDC_CHANNEL_0,
        .timer_sel = LEDC_TIMER_0,
        .duty = 0,                       /* dark until the first frame */
        .flags.output_invert = P4_LCD_BL_INVERT,
    };
    esp_err_t err = ledc_channel_config(&ch);
    /* driven dark by the LEDC now: release the hold of the last restart */
    gpio_hold_dis(P4_PIN_LCD_BL);
    if (err == ESP_OK) esp_register_shutdown_handler(backlight_shutdown);
    return err;
}

esp_err_t p4_display_init(esp_lcd_panel_io_handle_t *io, esp_lcd_panel_handle_t *panel)
{
    ESP_RETURN_ON_ERROR(backlight_init(), TAG, "backlight");

    esp_ldo_channel_handle_t phy_ldo = NULL;
    const esp_ldo_channel_config_t ldo_cfg = {
        .chan_id = P4_LDO_DSI_PHY_CHAN,
        .voltage_mv = P4_LDO_DSI_PHY_MV,
    };
    ESP_RETURN_ON_ERROR(esp_ldo_acquire_channel(&ldo_cfg, &phy_ldo), TAG, "DSI PHY LDO");

    esp_lcd_dsi_bus_handle_t bus = NULL;
    const esp_lcd_dsi_bus_config_t bus_cfg = {
        .bus_id = 0,
        .num_data_lanes = P4_DSI_LANES,
        .lane_bit_rate_mbps = P4_DSI_LANE_MBPS,
    };
    ESP_RETURN_ON_ERROR(esp_lcd_new_dsi_bus(&bus_cfg, &bus), TAG, "DSI bus");

    const esp_lcd_dbi_io_config_t dbi_cfg = {
        .virtual_channel = 0,
        .lcd_cmd_bits = 8,
        .lcd_param_bits = 8,
    };
    ESP_RETURN_ON_ERROR(esp_lcd_new_panel_io_dbi(bus, &dbi_cfg, io), TAG, "DBI io");

    esp_lcd_dpi_panel_config_t dpi_cfg = {
        .virtual_channel = 0,
        .dpi_clk_src = MIPI_DSI_DPI_CLK_SRC_DEFAULT,
        .dpi_clock_freq_mhz = P4_DPI_CLK_MHZ,
        .in_color_format = LCD_COLOR_FMT_RGB888,
        .out_color_format = LCD_COLOR_FMT_RGB888,
        .num_fbs = 3,                   /* LVGL draws into one while one is shown and one waits */
        .video_timing = {
            .h_size = P4_LCD_H_RES,
            .v_size = P4_LCD_V_RES,
            .hsync_pulse_width = P4_LCD_HSYNC_PULSE,
            .hsync_back_porch = P4_LCD_HSYNC_BACK,
            .hsync_front_porch = P4_LCD_HSYNC_FRONT,
            .vsync_pulse_width = P4_LCD_VSYNC_PULSE,
            .vsync_back_porch = P4_LCD_VSYNC_BACK,
            .vsync_front_porch = P4_LCD_VSYNC_FRONT,
        },
    };
    st7701_vendor_config_t vendor = {
        .init_cmds = s_init_cmds,
        .init_cmds_size = sizeof(s_init_cmds) / sizeof(s_init_cmds[0]),
        .mipi_config = { .dsi_bus = bus, .dpi_config = &dpi_cfg },
        .flags.use_mipi_interface = 1,
    };
    const esp_lcd_panel_dev_config_t dev_cfg = {
        .reset_gpio_num = P4_PIN_LCD_RST,
        .rgb_ele_order = LCD_RGB_ELEMENT_ORDER_RGB,
        .bits_per_pixel = 24,           /* the driver sends COLMOD 0x77 */
        .vendor_config = &vendor,
    };
    ESP_RETURN_ON_ERROR(esp_lcd_new_panel_st7701(*io, &dev_cfg, panel), TAG, "ST7701");
    ESP_RETURN_ON_ERROR(esp_lcd_panel_reset(*panel), TAG, "panel reset");
    ESP_RETURN_ON_ERROR(esp_lcd_panel_init(*panel), TAG, "panel init");
    /* A frame the DPI DMA starts late (it is started again for every frame
     * from an interrupt) has no pixels for the DSI bridge, which then sends
     * its fill colour: 0x3FFF after a reset, blue (Phone 15c). Black on
     * this dark interface instead. */
    MIPI_DSI_BRIDGE.dpi_rsv_dpi_data.dpi_rsv_data = 0;
    MIPI_DSI_BRIDGE.dpi_config_update.dpi_config_update = 1;

    int refresh_x10 = (int)((int64_t)P4_DPI_CLK_MHZ * 10000000 /
        ((P4_LCD_H_RES + P4_LCD_HSYNC_PULSE + P4_LCD_HSYNC_BACK + P4_LCD_HSYNC_FRONT) *
         (P4_LCD_V_RES + P4_LCD_VSYNC_PULSE + P4_LCD_VSYNC_BACK + P4_LCD_VSYNC_FRONT)));
    ESP_LOGI(TAG, "ST7701 %dx%d, DSI %d lanes at %d Mbps, DPI %d MHz, %d.%d Hz, 3 frame buffers RGB888",
             P4_LCD_H_RES, P4_LCD_V_RES, P4_DSI_LANES, P4_DSI_LANE_MBPS, P4_DPI_CLK_MHZ,
             refresh_x10 / 10, refresh_x10 % 10);
    return ESP_OK;
}
