/**
 * SimpleGo - sg_vault.h
 * The vault: notes of the open profile, only on this device
 *
 * Each note is one file on the SD card, sealed under the open profile's
 * file key (docs/security/profiles-and-keys.md, section 7), in the shared
 * data directory under a keyed name. The list of note ids is a record of
 * the profile. Without an SD card the vault is not available.
 *
 * The functions read and write the SD card and NVS: call them from a task
 * with an internal RAM stack (the UI's worker task), not from the LVGL
 * task.
 *
 * Copyright (C) 2026 Sascha Dämgen, IT & MORE Systems
 * SPDX-License-Identifier: AGPL-3.0
 */
#ifndef SG_VAULT_H
#define SG_VAULT_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define SG_VAULT_MAX_NOTES   256
#define SG_NOTE_TITLE_MAX    64     /* bytes, UTF-8, with the terminator */
#define SG_NOTE_TEXT_MAX     4096   /* bytes, UTF-8, with the terminator */
#define SG_NOTE_PREVIEW_MAX  96

typedef struct {
    uint32_t id;
    int64_t edited;                 /* unix time of the last save */
    char title[SG_NOTE_TITLE_MAX];
    char preview[SG_NOTE_PREVIEW_MAX];  /* the first line of the text */
} sg_note_info_t;

/** A profile is open and the SD card is mounted */
bool sg_vault_available(void);

/** The notes, most recently edited first; returns the count (at most cap),
 *  -1 without the vault. */
int sg_vault_list(sg_note_info_t *out, int cap);

/** Read a note. 0 or -1. */
int sg_vault_read(uint32_t id, char *title, size_t title_cap, char *text, size_t text_cap,
                  int64_t *edited);

/** Save a note: *id 0 makes a new one (its id is returned in *id). The
 *  edit time is now. 0 or -1. */
int sg_vault_write(uint32_t *id, const char *title, const char *text);

/** Delete a note: its file is overwritten with random bytes and removed.
 *  0 or -1. */
int sg_vault_delete(uint32_t id);

#ifdef __cplusplus
}
#endif

#endif /* SG_VAULT_H */
