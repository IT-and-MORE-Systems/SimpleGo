/**
 * SimpleGo - p4_boot_hooks.c
 * Second-stage bootloader hook of the ESP32-P4 boards: the pin that keeps
 * the backlight off (CONFIG_SG_BOOT_SCREEN_OFF_GPIO) is driven low before
 * anything else runs.
 *
 * A software reset (a panic, a watchdog, esp_restart) leaves the backlight
 * pin high and the panel out of reset while the MIPI DSI link goes down
 * under it; the ST7701 then shows a blue field until the application
 * switches the backlight off, about 1.4 s after the reset (Phone 15b). The
 * application also holds the pin low through esp_restart (p4_display.c);
 * this covers the resets that skip its shutdown handlers. The application
 * takes the pin over in p4_display.c and switches the backlight on with
 * the first frame.
 *
 * Copyright (C) 2026 Sascha Dämgen, IT & MORE Systems
 * SPDX-License-Identifier: AGPL-3.0
 */
#include "sdkconfig.h"

void bootloader_hooks_include(void)
{
}

#if CONFIG_IDF_TARGET_ESP32P4

#include "soc/soc.h"
#include "soc/gpio_reg.h"
#include "soc/gpio_sig_map.h"
#include "esp_rom_gpio.h"

#define PIN CONFIG_SG_BOOT_SCREEN_OFF_GPIO
/* GPIO 32 and up are in the second register pair */
#if PIN < 32
#define OUT_CLEAR_REG   GPIO_OUT_W1TC_REG
#define ENABLE_SET_REG  GPIO_ENABLE_W1TS_REG
#define PIN_BIT         (1u << PIN)
#else
#define OUT_CLEAR_REG   GPIO_OUT1_W1TC_REG
#define ENABLE_SET_REG  GPIO_ENABLE1_W1TS_REG
#define PIN_BIT         (1u << (PIN - 32))
#endif

void bootloader_before_init(void)
{
    REG_WRITE(OUT_CLEAR_REG, PIN_BIT);
    esp_rom_gpio_pad_select_gpio(PIN);
    esp_rom_gpio_connect_out_signal(PIN, SIG_GPIO_OUT_IDX, false, false);
    REG_WRITE(ENABLE_SET_REG, PIN_BIT);
}

#endif
