/**
 * SimpleGo - ui_preview.h
 * Phone 19j: SimpleX's formatting as plain text, for the places that show
 * one line or no formats: the chat list's preview, the picture viewer's
 * caption.
 *
 * Copyright (C) 2026 Sascha Dämgen, IT & MORE Systems
 * SPDX-License-Identifier: AGPL-3.0
 */
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/* stands for a secret in a chat summary's preview; the UI puts its word */
#define UI_PREVIEW_SECRET   "\x1a"

/* text without its markup on one line into out (cap bytes with NUL),
 * secrets as secret. False: text has no formatting, out untouched. */
bool ui_md_plain(const char *text, size_t len, const char *secret, char *out, size_t cap);

/* a file's caption as cut off at cap bytes: a secret cut open goes too
 * (it would show as it was written) */
void ui_md_caption_cut(char *caption, size_t cap);

/* preview with every UI_PREVIEW_SECRET as word, into out */
void ui_preview_words(const char *preview, const char *word, char *out, size_t cap);

/* the core's preview filter (sg_history_set_preview_filter): runs on the
 * boot and App tasks, no LVGL */
bool ui_preview_filter(uint8_t flags, const char *text, size_t len, char *out, size_t cap);
