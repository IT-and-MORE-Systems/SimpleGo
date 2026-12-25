/**
 * SimpleGo - ui_spaces.h
 * Template release 1: Spaces on the Phone (Sascha's meaning, 2026-12-15).
 *
 * A Space gathers one topic: its chats and files (the Phone has no groups
 * and no channels). It holds links only: a chat or a Vault file can be in
 * several Spaces, and the main copy of a file stays in the Vault. A
 * Space's files are the files received in its chats (their contacts'
 * Vault folders) plus the Vault files linked into it. "Everything" is the
 * normal state and shows everything; a GO tap returns to it.
 *
 * The record (name, one of the nine accents, an icon, the chats, the
 * linked files) belongs to the open profile: stored sealed like the Vault
 * index, wiped with the profile (Erase all, the emergency profile). Links
 * go when their chat or file is deleted.
 *
 * Copyright (C) 2026 Sascha Dämgen, IT & MORE Systems
 * SPDX-License-Identifier: AGPL-3.0
 */
#ifndef UI_SPACES_H
#define UI_SPACES_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include "lvgl.h"

#define UI_SPACES_MAX       12
#define UI_SPACE_NAME_MAX   32
#define UI_SPACE_FILES_MAX  48
#define UI_SPACE_ICONS      8

/** The open profile's Spaces (after the profile opened) */
void ui_spaces_load(void);
/** The registration of the Spaces page (once) */
void ui_spaces_init(void);

/** Spaces in their order (i: 0 .. count - 1, by order) */
int ui_spaces_count(void);
const char *ui_space_name(int i);
int ui_space_accent(int i);
const lv_image_dsc_t *ui_space_icon(int i, bool dark);
int ui_space_chats(int i);                  /* how many chats */
int ui_space_files(int i, uint32_t *ids, int cap);  /* its files (folders' and links), up to cap */
bool ui_space_has_chat(int i, int slot);
int ui_space_unread(int i);

/** The main view: -1 Everything, else a Space */
int ui_spaces_current(void);
void ui_spaces_set_current(int i);

/** Links */
void ui_space_add_chat(int i, int slot);
void ui_space_add_file(int i, uint32_t item);
bool ui_spaces_file_linked(uint32_t item);
/** The names of the Spaces item is linked into ("A, B"); how many */
int ui_spaces_file_names(uint32_t item, char *out, size_t cap);
/** item deleted: its links go */
void ui_spaces_drop_file(uint32_t item);
/** the Vault App removed: every file link goes */
void ui_spaces_drop_file_links(void);
/** Links to chats that are gone, and files that are gone, dropped */
void ui_spaces_validate(void);

/** The sheets of a long press: a chat (slot) or a Vault file (item) into
 *  a Space, or a new one */
void ui_spaces_add_chat_sheet(int slot);
void ui_spaces_add_file_sheet(uint32_t item);

#endif /* UI_SPACES_H */
