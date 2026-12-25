/**
 * SimpleGo - p4_board_cfg.h
 * Guition JC4880P443C_I_W (ESP32-P4 rev v3.2, ESP32-C6 companion): what
 * differs between the P4 boards. Pins and timing as measured in the
 * bring-up (Phone 09, sections 4 to 9): factory boot log, the board vendor's
 * BSP headers (ZyoungInc/JC4880P443C_BSP, Apache-2.0) and the test firmware.
 *
 * Copyright (C) 2026 Sascha Dämgen, IT & MORE Systems
 * SPDX-License-Identifier: AGPL-3.0
 */
#ifndef P4_BOARD_CFG_H
#define P4_BOARD_CFG_H

/* ST7701 panel on MIPI DSI */
#define P4_PIN_LCD_RST          5
#define P4_PIN_LCD_BL           23      /* backlight PWM */
#define P4_PIN_LCD_BL_EN        (-1)    /* no separate enable pin */
#define P4_LCD_BL_INVERT        0       /* a higher duty is brighter */
#define P4_DSI_LANES            2
#define P4_DSI_LANE_MBPS        750
#define P4_LDO_DSI_PHY_CHAN     3
#define P4_LDO_DSI_PHY_MV       2500
/* DPI timing (Phone 09, section 4): 34 MHz pixel clock, about 60 Hz */
#define P4_DPI_CLK_MHZ          34
#define P4_LCD_HSYNC_PULSE      12
#define P4_LCD_HSYNC_BACK       42
#define P4_LCD_HSYNC_FRONT      42
#define P4_LCD_VSYNC_PULSE      2
#define P4_LCD_VSYNC_BACK       8
#define P4_LCD_VSYNC_FRONT      166

/* SD card clock: SDMMC high speed */
#define P4_SD_MAX_KHZ           40000

#endif /* P4_BOARD_CFG_H */
