/**
 * SimpleGo - sg_send.h
 * Phone 18s: what a file loses when it is sent. With "Remove metadata"
 * in effect for a contact, the outgoing copy goes without its details
 * (location, camera, time, author, software) and under a neutral name
 * (IMG_20261211_001200.jpg, the time of sending in UTC); the vault's
 * original stays as it is.
 *
 * The rule:
 *   - Settings > Files > When you send: one value per profile, default on;
 *   - per contact: as in Settings (default), On or Off, kept in the
 *     contact's sealed record;
 *   - sg_send_strip_for() is the one place that decides; every way a file
 *     can leave the device asks it.
 *
 * The outgoing copy is made as a stream: the stored file's encrypted
 * blocks are read and decrypted in memory, the details are dropped on the
 * way, and what is left goes to the caller's sink (the encryption for the
 * relay). Nothing decrypted is written to storage.
 *
 * Copyright (C) 2026 Sascha Dämgen, IT & MORE Systems
 * SPDX-License-Identifier: AGPL-3.0
 */
#ifndef SG_SEND_H
#define SG_SEND_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include "sg_ftype.h"
#include "sg_files.h"
#include "sg_meta.h"

#ifdef __cplusplus
extern "C" {
#endif

/* A contact's choice (stored: values never change) */
#define SG_STRIP_INHERIT   0    /* as in Settings */
#define SG_STRIP_ON        1
#define SG_STRIP_OFF       2

/** The rule: ON true, OFF false, INHERIT (or anything else) the global
 *  value. */
bool sg_send_strip_effective(bool global, uint8_t override);

/** Settings > Files > When you send (the open profile's; true when no
 *  profile or card is there, the default). */
bool sg_send_strip_global(void);
int sg_send_set_strip_global(bool on);

/** A contact's choice (SG_STRIP_*), -1 for a slot without a contact. */
int sg_send_contact_override(int slot);
/** Set and store it in the contact's record; 0, or -1. */
int sg_send_set_contact_override(int slot, uint8_t override);

/** Whether files sent to the contact in slot are cleaned now: the rule of
 *  its choice and the global value. Every send path uses it. */
bool sg_send_strip_for(int slot);

/* What sending does to a file */
typedef enum {
    SG_SEND_ORIGINAL = 0,   /* not cleaned: the original under its name */
    SG_SEND_CLEAN,          /* cleaned, neutral name */
    SG_SEND_RENAME,         /* a type that carries no details (plain text): neutral name only */
    SG_SEND_WARN,           /* cannot be cleaned (PDF, HEIC, unknown): ask first; sent as it is
                             * under the neutral name if the user agrees */
} sg_send_plan_t;

/* What was found and goes (sg_send_categories), in the order the UI names
 * them */
#define SG_SEND_CAT_LOCATION  0x01
#define SG_SEND_CAT_CAMERA    0x02
#define SG_SEND_CAT_TIME      0x04
#define SG_SEND_CAT_AUTHOR    0x08
#define SG_SEND_CAT_SOFTWARE  0x10
#define SG_SEND_CAT_OTHER     0x80   /* other details (comments, titles, XMP, a thumbnail) */

/** The categories of a file's details (the orientation is kept, not
 *  counted). */
uint8_t sg_send_categories(const sg_meta_t *m);

/** The plan for a file of type t with details m (as sg_meta_read gave
 *  them) when strip is in effect or not. */
sg_send_plan_t sg_send_plan_of(bool strip, sg_ftype_t t, const sg_meta_t *m);

/** The neutral name's prefix by the file's vault area: IMG (Photos), VID
 *  (Videos), AUD (Audio, Voice messages), DOC (Documents, Files, Notes). */
const char *sg_send_prefix(sg_ftype_t t, sg_xftp_kind_t kind);

/** The extension from the detected type, lower case ("jpg", "mp4"); for a
 *  type with several (MP4 and MOV, the OpenDocument kinds, Ogg and Opus)
 *  the original's when it is one of them. Unknown types: the original's
 *  extension lower-cased if it is 1 to 5 letters or digits, else "". */
void sg_send_ext(sg_ftype_t t, const char *orig, char out[8]);

/** "PREFIX_yyyyMMdd_HHmmss[_n].ext" for the time utc (Unix seconds, UTC)
 *  and clash n (0: none). Returns the length, or -1 if cap is too small. */
int sg_send_name(char *out, size_t cap, sg_ftype_t t, sg_xftp_kind_t kind, const char *orig, int64_t utc,
                 int clash);

/** The clash number for a name made at utc: 0 for the first in that
 *  second, then 1, 2, ... (as SimpleX numbers files of the same name).
 *  Kept in RAM only. */
int sg_send_clash(int64_t utc);
void sg_send_clash_reset(void);

/* A file ready to be sent (sg_files_send_prepare) */
typedef struct {
    sg_send_plan_t plan;
    uint8_t ftype;              /* sg_ftype_t */
    uint8_t categories;         /* SG_SEND_CAT_*: what goes (SG_SEND_CLEAN) or stays (SG_SEND_WARN) */
    bool readable;              /* sg_meta could read the type */
    uint8_t mark;               /* Phone 24d: the stored original's mark (sg_files_mark_t), read
                                 * whether strip is in effect or not */
    uint64_t size;              /* of the stored original */
    char name[SG_FILES_NAME_MAX];   /* the name it is sent under */
    uint64_t blob;              /* internal: the stored file */
} sg_send_info_t;

/** Prepare a vault item for sending: its details read (decrypted in
 *  memory only), the plan and the name. strip: sg_send_strip_for() of the
 *  contact; utc: the time of sending. Reads the card: not on the UI task. */
int sg_files_send_prepare(uint32_t item, bool strip, int64_t utc, sg_send_info_t *out);

/** The same for a file received in a chat (forwarding it). */
int sg_files_chat_send_prepare(int slot, const char *msg_id, bool strip, int64_t utc, sg_send_info_t *out);

/** The outgoing bytes of a prepared file into out: cleaned for
 *  SG_SEND_CLEAN, else the original's bytes. Streams from the encrypted
 *  store; nothing is written to storage. *sent (may be NULL): the bytes
 *  written. SG_FILES_OK, or an error (the sink's refusal included). */
int sg_files_send_stream(const sg_send_info_t *info, const sg_meta_out_t *out, uint64_t *sent);

#ifdef __cplusplus
}
#endif

#endif /* SG_SEND_H */
