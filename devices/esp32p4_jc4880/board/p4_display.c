/**
 * SimpleGo - p4_display.c
 * Panel of the JC4880 board: internal LDO channel 3 for the DSI PHY,
 * 2-lane MIPI DSI, ST7701 with the board vendor's init table, LEDC
 * backlight. Two frame buffers in PSRAM for the LVGL port (direct mode).
 *
 * Copyright (C) 2026 Sascha Dämgen, IT & MORE Systems
 * SPDX-License-Identifier: AGPL-3.0
 * (except the init table, see below)
 */
#include "p4_display.h"
#include "p4_board.h"

#include "driver/ledc.h"
#include "esp_check.h"
#include "esp_ldo_regulator.h"
#include "esp_lcd_mipi_dsi.h"
#include "esp_lcd_panel_io.h"
#include "esp_lcd_panel_ops.h"
#include "esp_lcd_st7701.h"
#include "esp_log.h"

static const char *TAG = "P4_LCD";

/* ST7701 init table of this board. Copied from
 * ZyoungInc/JC4880P443C_BSP @ 3a3d431,
 * common_components/espressif__esp_lcd_st7701/esp_lcd_st7701_mipi.c
 * (vendor_specific_init_default). It matches the table inside the
 * factory firmware byte for byte (Phone 09, section 4). The last entry
 * (0x29, display on) is needed: without it the panel stays black.
 *
 * SPDX-FileCopyrightText: 2023-2024 Espressif Systems (Shanghai) CO LTD
 * SPDX-License-Identifier: Apache-2.0 */
static const st7701_lcd_init_cmd_t s_init_cmds[] = {
    {0xFF, (uint8_t []){0x77, 0x01, 0x00, 0x00, 0x13}, 5, 0},
    {0xEF, (uint8_t []){0x08}, 1, 0},
    {0xFF, (uint8_t []){0x77, 0x01, 0x00, 0x00, 0x10}, 5, 0},
    {0xC0, (uint8_t []){0x63, 0x00}, 2, 0},
    {0xC1, (uint8_t []){0x0D, 0x02}, 2, 0},
    {0xC2, (uint8_t []){0x10, 0x08}, 2, 0},
    {0xCC, (uint8_t []){0x10}, 1, 0},
    {0xB0, (uint8_t []){0x80, 0x09, 0x53, 0x0C, 0xD0, 0x07, 0x0C, 0x09, 0x09, 0x28, 0x06, 0xD4, 0x13, 0x69, 0x2B, 0x71}, 16, 0},
    {0xB1, (uint8_t []){0x80, 0x94, 0x5A, 0x10, 0xD3, 0x06, 0x0A, 0x08, 0x08, 0x25, 0x03, 0xD3, 0x12, 0x66, 0x6A, 0x0D}, 16, 0},
    {0xFF, (uint8_t []){0x77, 0x01, 0x00, 0x00, 0x11}, 5, 0},
    {0xB0, (uint8_t []){0x5D}, 1, 0},
    {0xB1, (uint8_t []){0x58}, 1, 0},
    {0xB2, (uint8_t []){0x87}, 1, 0},
    {0xB3, (uint8_t []){0x80}, 1, 0},
    {0xB5, (uint8_t []){0x4E}, 1, 0},
    {0xB7, (uint8_t []){0x85}, 1, 0},
    {0xB8, (uint8_t []){0x21}, 1, 0},
    {0xB9, (uint8_t []){0x10, 0x1F}, 2, 0},
    {0xBB, (uint8_t []){0x03}, 1, 0},
    {0xBC, (uint8_t []){0x00}, 1, 0},
    {0xC1, (uint8_t []){0x78}, 1, 0},
    {0xC2, (uint8_t []){0x78}, 1, 0},
    {0xD0, (uint8_t []){0x88}, 1, 0},
    {0xE0, (uint8_t []){0x00, 0x3A, 0x02}, 3, 0},
    {0xE1, (uint8_t []){0x04, 0xA0, 0x00, 0xA0, 0x05, 0xA0, 0x00, 0xA0, 0x00, 0x40, 0x40}, 11, 0},
    {0xE2, (uint8_t []){0x30, 0x00, 0x40, 0x40, 0x32, 0xA0, 0x00, 0xA0, 0x00, 0xA0, 0x00, 0xA0, 0x00}, 13, 0},
    {0xE3, (uint8_t []){0x00, 0x00, 0x33, 0x33}, 4, 0},
    {0xE4, (uint8_t []){0x44, 0x44}, 2, 0},
    {0xE5, (uint8_t []){0x09, 0x2E, 0xA0, 0xA0, 0x0B, 0x30, 0xA0, 0xA0, 0x05, 0x2A, 0xA0, 0xA0, 0x07, 0x2C, 0xA0, 0xA0}, 16, 0},
    {0xE6, (uint8_t []){0x00, 0x00, 0x33, 0x33}, 4, 0},
    {0xE7, (uint8_t []){0x44, 0x44}, 2, 0},
    {0xE8, (uint8_t []){0x08, 0x2D, 0xA0, 0xA0, 0x0A, 0x2F, 0xA0, 0xA0, 0x04, 0x29, 0xA0, 0xA0, 0x06, 0x2B, 0xA0, 0xA0}, 16, 0},
    {0xEB, (uint8_t []){0x00, 0x00, 0x4E, 0x4E, 0x00, 0x00, 0x00}, 7, 0},
    {0xEC, (uint8_t []){0x08, 0x01}, 2, 0},
    {0xED, (uint8_t []){0xB0, 0x2B, 0x98, 0xA4, 0x56, 0x7F, 0xFF, 0xFF, 0xFF, 0xFF, 0xF7, 0x65, 0x4A, 0x89, 0xB2, 0x0B}, 16, 0},
    {0xEF, (uint8_t []){0x08, 0x08, 0x08, 0x45, 0x3F, 0x54}, 6, 0},
    {0xFF, (uint8_t []){0x77, 0x01, 0x00, 0x00, 0x00}, 5, 0},
    {0x11, (uint8_t []){0x00}, 1, 120},
    {0x29, (uint8_t []){0x00}, 1, 20},
};

/* DPI timing (Phone 09, section 4): 34 MHz pixel clock, about 60 Hz */
#define HSYNC_PULSE  12
#define HSYNC_BACK   42
#define HSYNC_FRONT  42
#define VSYNC_PULSE  2
#define VSYNC_BACK   8
#define VSYNC_FRONT  166

void p4_backlight_set(int percent)
{
    if (percent < 0) percent = 0;
    if (percent > 100) percent = 100;
    ledc_set_duty(LEDC_LOW_SPEED_MODE, LEDC_CHANNEL_0, (1023 * percent) / 100);
    ledc_update_duty(LEDC_LOW_SPEED_MODE, LEDC_CHANNEL_0);
}

static esp_err_t backlight_init(void)
{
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
    };
    return ledc_channel_config(&ch);
}

/* Which pixel formats the panel takes: COLMOD 0x55 (RGB565), 0x66 (RGB666)
 * and 0x77 (RGB888) in turn, each read back with RDDCOLMOD (0x0C), then
 * 0x77 again. The backlight is still off. */
static uint8_t s_colmod[3];

void p4_display_log_formats(void)
{
    ESP_LOGI(TAG, "panel pixel formats: COLMOD 0x55 reads 0x%02x, 0x66 reads 0x%02x, 0x77 reads 0x%02x",
             s_colmod[0], s_colmod[1], s_colmod[2]);
}

static void colmod_probe(esp_lcd_panel_io_handle_t io)
{
    static const uint8_t v[] = { 0x55, 0x66, 0x77 };
    for (int i = 0; i < 3; i++) {
        esp_lcd_panel_io_tx_param(io, 0x3A, &v[i], 1);
        if (esp_lcd_panel_io_rx_param(io, 0x0C, &s_colmod[i], 1) != ESP_OK) s_colmod[i] = 0xFF;
    }
    p4_display_log_formats();
    const uint8_t c = 0x77;
    esp_lcd_panel_io_tx_param(io, 0x3A, &c, 1);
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
            .hsync_pulse_width = HSYNC_PULSE,
            .hsync_back_porch = HSYNC_BACK,
            .hsync_front_porch = HSYNC_FRONT,
            .vsync_pulse_width = VSYNC_PULSE,
            .vsync_back_porch = VSYNC_BACK,
            .vsync_front_porch = VSYNC_FRONT,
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
    colmod_probe(*io);

    int refresh_x10 = (int)((int64_t)P4_DPI_CLK_MHZ * 10000000 /
        ((P4_LCD_H_RES + HSYNC_PULSE + HSYNC_BACK + HSYNC_FRONT) *
         (P4_LCD_V_RES + VSYNC_PULSE + VSYNC_BACK + VSYNC_FRONT)));
    ESP_LOGI(TAG, "ST7701 %dx%d, DSI %d lanes at %d Mbps, DPI %d MHz, %d.%d Hz, 3 frame buffers RGB888",
             P4_LCD_H_RES, P4_LCD_V_RES, P4_DSI_LANES, P4_DSI_LANE_MBPS, P4_DPI_CLK_MHZ,
             refresh_x10 / 10, refresh_x10 % 10);
    return ESP_OK;
}
