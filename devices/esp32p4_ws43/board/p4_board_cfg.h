/**
 * SimpleGo - p4_board_cfg.h
 * Waveshare ESP32-P4-WIFI6-Touch-LCD-4.3 (ESP32-P4 rev v3.2, ESP32-C6
 * companion, 32 MB flash): what differs between the P4 boards. Pins checked
 * against the vendor's schematic (Rev1.2), panel values as in the vendor's
 * BSP (waveshareteam/Waveshare-ESP32-components,
 * bsp/esp32_p4_wifi6_touch_lcd_4_3, Apache-2.0).
 *
 * GPIO 23 is the touch controller's reset on this board (on the JC4880 it is
 * the backlight): nothing drives it, the panel is polled without a reset.
 *
 * Copyright (C) 2026 Sascha Dämgen, IT & MORE Systems
 * SPDX-License-Identifier: AGPL-3.0
 */
#ifndef P4_BOARD_CFG_H
#define P4_BOARD_CFG_H

/* ST7701 panel on MIPI DSI */
#define P4_PIN_LCD_RST          27
#define P4_PIN_LCD_BL           26      /* PWM into the LED driver's feedback pin */
#define P4_PIN_LCD_BL_EN        33      /* LED driver enable, pulled up on the board */
#define P4_LCD_BL_INVERT        1       /* a higher pin level is darker */
#define P4_DSI_LANES            2
#define P4_DSI_LANE_MBPS        500
#define P4_LDO_DSI_PHY_CHAN     3
#define P4_LDO_DSI_PHY_MV       2500
/* DPI timing: 30 MHz pixel clock, about 60 Hz */
#define P4_DPI_CLK_MHZ          30
#define P4_LCD_HSYNC_PULSE      12
#define P4_LCD_HSYNC_BACK       42
#define P4_LCD_HSYNC_FRONT      42
#define P4_LCD_VSYNC_PULSE      8
#define P4_LCD_VSYNC_BACK       2
#define P4_LCD_VSYNC_FRONT      60

/* SD card clock: default speed */
#define P4_SD_MAX_KHZ           20000

#endif /* P4_BOARD_CFG_H */
