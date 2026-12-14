/**
 * SimpleGo - sg_outfile.h
 * Phone 18f: files the device sends
 *
 * A file the user sends goes through these steps, as the SimpleX apps
 * send one over XFTP:
 *   1. sg_outfile_submit (the UI): the file is queued for the contact and
 *      gets its chat message id; the App Task stores it (the outbox of
 *      files, the profile's sealed records) and writes the chat line
 *      (an outgoing file, "pending");
 *   2. the device's upload task calls sg_outfile_work: the file is read
 *      from the encrypted vault, cleaned as sg_send.h says (the rule, the
 *      contact's choice, the neutral name; decided once, when it was
 *      queued), encrypted and uploaded over XFTP (xftp_client.h): no
 *      plaintext is written anywhere;
 *   3. the App Task sends the x.msg.new with the file invitation and
 *      then the recipient's description in x.msg.file.descr parts; the
 *      chat line becomes "sent" (receipts as for texts) and the chat
 *      keeps a reference to the vault's file for the bubble.
 * Without a relay connection a queued file waits, also over a restart or
 * a lock (then its upload starts again from the beginning). A failed one
 * stays in the chat as failed until the user tries it again; a cancel
 * during the upload removes it (nothing reached the contact).
 *
 * Nothing here logs a name, a message id or a host.
 *
 * Copyright (C) 2026 Sascha Dämgen, IT & MORE Systems
 * SPDX-License-Identifier: AGPL-3.0
 */
#ifndef SG_OUTFILE_H
#define SG_OUTFILE_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include "sg_send.h"

#ifdef __cplusplus
extern "C" {
#endif

#define SG_OUTFILE_MAX       16                 /* queued at once (all contacts) */
#define SG_OUTFILE_SIZE_MAX  (1ull << 30)       /* the apps' maxFileSize: 1 GB */
#define SG_OUTFILE_ID_MAX    17                 /* chat message id + NUL */

typedef enum {
    SG_OUT_NONE = 0,
    SG_OUT_WAITING,         /* queued: no connection yet, or its turn has not come */
    SG_OUT_UPLOADING,       /* read, cleaned, encrypted and uploaded (done of total) */
    SG_OUT_SENDING,         /* uploaded: the chat messages go to the contact */
    SG_OUT_FAILED,          /* see error; sg_outfile_retry tries again */
} sg_outfile_state_t;

typedef struct {
    sg_outfile_state_t state;
    uint64_t done, total;   /* UPLOADING: encrypted bytes uploaded of the encrypted size;
                             * before the upload starts total is 0 */
    uint64_t size;          /* the file's size (the original until it was sent) */
    int error;              /* FAILED: SG_XFTP_ERR_* (or SG_FILES_ERR_*) */
    uint32_t item;          /* the vault item */
    bool onion_only;        /* its file server is reachable over Tor only */
    char name[SG_FILES_NAME_MAX];   /* the name it is sent under */
} sg_outfile_info_t;

/** Queue the vault item for the contact in slot, as prepared by
 *  sg_files_send_prepare (its plan and neutral name are kept). warn_ok:
 *  the user chose "Send anyway" for a file that keeps its metadata.
 *  ui_seq: the UI's number for the delivery ticks (0: none). msg_id_out
 *  gets the chat message id. 0, or -1 (full, no contact, too large, a
 *  WARN file without warn_ok). Any task. */
int sg_outfile_submit(int slot, uint32_t item, const sg_send_info_t *info, bool warn_ok, uint32_t ui_seq,
                      char msg_id_out[SG_OUTFILE_ID_MAX]);

/** The state of a file being sent; false when none (sent, or never). */
bool sg_outfile_get(int slot, const char *msg_id, sg_outfile_info_t *out);
/** Changes with every state and progress step. */
uint32_t sg_outfile_gen(void);
/** How many wait or go for slot (-1: all). */
int sg_outfile_count(int slot);

/** The user's cancel: an upload stops (its chunks are deleted on the
 *  server), the chat line goes. Too late once the chat message went. */
void sg_outfile_cancel(int slot, const char *msg_id);
/** A failed one is queued again. */
void sg_outfile_retry(int slot, const char *msg_id);

/* ---- the device's upload task ---- */

/** A small picture for the message's preview (the apps show it until the
 *  file is there): the device decodes; JPEG or PNG bytes into *out
 *  (malloc'ed, freed by the core), or false. strip: clean it too. */
typedef bool (*sg_outfile_preview_fn)(uint32_t item, sg_xftp_kind_t kind, bool strip, uint8_t **out,
                                      size_t *len, bool *png);
void sg_outfile_set_preview(sg_outfile_preview_fn fn);

/** True when a queued file can be uploaded now (a relay connection). */
bool sg_outfile_ready(void);
/** Upload the next queued file (blocking; the device's task, never the
 *  UI's or the App Task's). False when there was none. */
bool sg_outfile_work(void);

/* ---- the core (App Task) ---- */

/** The profile's queued files from its records (at the unlock). */
void sg_outfile_load(void);
/** Each App Task turn: store what changed, write chat lines, send the
 *  messages of uploaded files (offline: they wait). */
void sg_outfile_app_work(bool offline);
/** The core stops (a lock): what changed is stored, the RAM wiped. */
void sg_outfile_stop(void);
/** A contact was deleted: its queued files go. */
void sg_outfile_contact_gone(int slot);

#ifdef __cplusplus
}
#endif

#endif /* SG_OUTFILE_H */
