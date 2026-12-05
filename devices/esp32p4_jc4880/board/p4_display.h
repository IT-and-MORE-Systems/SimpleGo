/**
 * SimpleGo - p4_display.h
 * Panel of the JC4880 board (board code only, see p4_board.h)
 *
 * Copyright (C) 2026 Sascha Dämgen, IT & MORE Systems
 * SPDX-License-Identifier: AGPL-3.0
 */
#ifndef P4_DISPLAY_H
#define P4_DISPLAY_H

#include "esp_err.h"
#include "esp_lcd_types.h"

/** DSI PHY power, DSI bus, ST7701 panel, backlight (off). */
esp_err_t p4_display_init(esp_lcd_panel_io_handle_t *io, esp_lcd_panel_handle_t *panel);

/** Log what the panel read back for COLMOD 0x55, 0x66 and 0x77 at init */
void p4_display_log_formats(void);

#endif /* P4_DISPLAY_H */
