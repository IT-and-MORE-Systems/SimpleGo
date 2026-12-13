/**
 * SimpleGo - p4_board.h
 * Guition JC4880P443C_I_W (ESP32-P4 rev v3.2, ESP32-C6 companion): pins,
 * panel timing and the board start-up.
 *
 * Pins and timing as measured in the bring-up (Phone 09, sections 4 to 9):
 * factory boot log, the board vendor's BSP headers (ZyoungInc/
 * JC4880P443C_BSP, Apache-2.0) and the test firmware.
 *
 * Copyright (C) 2026 Sascha Dämgen, IT & MORE Systems
 * SPDX-License-Identifier: AGPL-3.0
 */
#ifndef P4_BOARD_H
#define P4_BOARD_H

#include <stdbool.h>
#include <stdint.h>
#include "esp_err.h"
#include "driver/i2c_master.h"

/* Shared I2C master bus: GT911 touch, ES8311 codec, camera SCCB later */
#define P4_PIN_I2C_SDA          7
#define P4_PIN_I2C_SCL          8
#define P4_I2C_ADDR_GT911       0x5D
#define P4_I2C_ADDR_GT911_ALT   0x14
#define P4_I2C_ADDR_ES8311      0x18

/* ST7701 panel on MIPI DSI, 480 x 800 portrait, RGB888 */
#define P4_LCD_H_RES            480
#define P4_LCD_V_RES            800
#define P4_PIN_LCD_RST          5
#define P4_PIN_LCD_BL           23
#define P4_DSI_LANES            2
#define P4_DSI_LANE_MBPS        750
#define P4_DPI_CLK_MHZ          34
#define P4_LDO_DSI_PHY_CHAN     3
#define P4_LDO_DSI_PHY_MV       2500

/* SD card on SDMMC slot 0 (IOMUX pins), powered by internal LDO channel 4.
 * Slot 1 of the same controller is the ESP32-C6 link (esp_hosted). */
#define P4_LDO_SD_CHAN          4
#define P4_PIN_SD_CLK           43
#define P4_PIN_SD_CMD           44
#define P4_PIN_SD_D0            39
#define P4_PIN_SD_D1            40
#define P4_PIN_SD_D2            41
#define P4_PIN_SD_D3            42

/** The shared I2C bus (created by p4_board_init). */
i2c_master_bus_handle_t p4_board_i2c(void);

/** I2C bus, display, backlight, LVGL with the boot screen (boot_screen
 *  false: nothing, the calculator lock is the first screen), touch, codec
 *  detection. Each part logs and is skipped on failure; returns ESP_OK if
 *  the display is up. The backlight stays off until the first screen is
 *  revealed (p4_board_reveal). */
esp_err_t p4_board_init(bool boot_screen);

/** Backlight 0 to 100 %. Until the first frame is shown (p4_board_reveal)
 *  the level is kept and the backlight stays off. */
void p4_backlight_set(int percent);

/** The next complete frame LVGL hands to the panel is the first screen:
 *  the backlight comes on (at the level set) once that frame is on the
 *  panel. Under the LVGL lock, after the screen is built. */
void p4_board_reveal(void);

/** Phone 18 addendum 3: the points the touch panel reports now, at most
 *  cap of them (two for the picture viewer's pinch); LVGL itself gets the
 *  first point only, as before. Returns how many (0: no finger). A test
 *  lays its own points over the panel's with p4_board_touch_inject (n < 0:
 *  the panel's again). Any task. */
int p4_board_touch_points(int16_t *x, int16_t *y, int cap);
void p4_board_touch_inject(int n, const int16_t *x, const int16_t *y);

/** Phone 19: while on, the first finger keeps LVGL's pointer whatever other
 *  fingers do (the picture viewer's pinch); off, a finger set down while
 *  the pointer's finger rests takes the pointer over. */
void p4_board_touch_keep(bool on);
/** Test builds: panel frames in place of the chip's, n fingers with their
 *  track ids, held until the next call (n < 0: the chip again). */
void p4_board_touch_raw(int n, const uint8_t *id, const int16_t *x, const int16_t *y);

/** The newest complete frame (RGB888, 480 x 800): the one on the panel,
 *  or the one waiting for the next frame start. LVGL task. */
const uint8_t *p4_board_fb_shown(void);

/** Tests: a hash (FNV-1a) of each of the three frame buffers; returns the
 *  one on the panel. Equal hashes: the buffers show the same picture. */
int p4_board_fb_hash(uint32_t out[3]);
/** Phone 19i, tests: frame buffer i (0..2), RGB888, the panel's size */
const uint8_t *p4_board_fb(int i);

/** Tests: logs the frames the panel got late since the last call (the
 *  DSI bridge showed its fill colour meanwhile), their times in ms after
 *  t0 (esp_timer); other builds: nothing. */
void p4_board_stream_log(const char *label, int64_t t0);

/** Tests: the next frame that goes on the panel is noted; its time after
 *  t0 (esp_timer) shows in the next p4_board_stream_log. Other builds:
 *  nothing. */
void p4_board_frame_mark(int64_t t0);

/** Called by the board once the revealed frame is on the panel */
void p4_backlight_reveal(void);

/** The backlight is on (the first frame was shown) */
bool p4_backlight_is_lit(void);

/** ES8311 audio codec: true if it answers with its chip ID */
bool p4_codec_detect(i2c_master_bus_handle_t bus);

#endif /* P4_BOARD_H */
