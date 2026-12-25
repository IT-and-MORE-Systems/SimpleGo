/**
 * SimpleGo - sg_files.h
 * Received files and the vault's areas and folders, per profile
 *
 * Every received file is stored once, encrypted, on the SD card (the
 * store, sg_store.c). Who uses it is counted: the chat message that
 * brought it holds one reference, each vault item showing it holds one
 * more (a copy in the vault is a second reference, not a second file).
 * The file goes when its last reference goes, so a vault copy stays when
 * the message, the chat or the contact is deleted. Going means (Phone 34):
 * its first 4 KB are overwritten with random bytes, without which the rest
 * cannot be decrypted, and it is removed. An SD card may keep old copies
 * of overwritten blocks: the protection is the encryption (sg_store.h).
 *
 * No lock waits for a deletion: once the core stops
 * (simplego_core_request_stop), every deletion ends before its next file.
 * What it did not reach is either still listed or finished at the next
 * unlock, never half there.
 *
 * The vault has four areas (Photos, Notes, Files, Voice messages), each
 * a tree of folders, at most SG_FILES_DEPTH_MAX deep. Folders that
 * attachments are filed into automatically are bound to the contact's
 * slot and marked as contact folders; they show the contact's current
 * name and keep the last one after the contact is deleted. Notes stay in
 * their own files (sg_vault.h); the Notes area holds an item for each.
 *
 * All of it is in one index per profile, sealed with the profile's file
 * key, written as a whole after each change (.tmp, then .bin, the former
 * kept as .old until the new one is in place). The index and the stored
 * files carry keyed names, look like the chat history's files and are
 * padded to 4 KB.
 *
 * A file offered in a chat is kept as "pending" (its XFTP description
 * and preview, both encrypted in the store) until it is downloaded, so a
 * download can start again after a lock or a restart.
 *
 * Any task; calls are serialised. Nothing works without an open profile,
 * an SD card and sg_files_open().
 *
 * Copyright (C) 2026 Sascha Dämgen, IT & MORE Systems
 * SPDX-License-Identifier: AGPL-3.0
 */
#ifndef SG_FILES_H
#define SG_FILES_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include "sg_xftp.h"

#ifdef __cplusplus
extern "C" {
#endif

/* bytes with the NUL, UTF-8. Phone 24d: 64 -> 192: the index carries 255
 * bytes (a length byte), the queue of files to send 16 names of 191 in one
 * sealed record; a longer name loses its middle, never its extension
 * (sg_name.h, the same in the chat's record and the vault) */
#define SG_FILES_NAME_MAX     192
#define SG_FILES_DEPTH_MAX    8       /* folder levels in an area */
#define SG_FILES_NODES_MAX    4096    /* folders and items */
#define SG_FILES_BLOBS_MAX    4096    /* stored files (with descriptions, previews) */
#define SG_FILES_REFS_MAX     2048    /* chat references */

typedef enum {
    SG_FILES_OK = 0,
    SG_FILES_ERR_ARG = -1,
    SG_FILES_ERR_NOMEM = -2,
    SG_FILES_ERR_IO = -3,          /* the card */
    SG_FILES_ERR_CLOSED = -4,      /* no profile, no card or not opened */
    SG_FILES_ERR_NOT_FOUND = -5,
    SG_FILES_ERR_FULL = -6,        /* one of the limits above */
    SG_FILES_ERR_DEPTH = -7,       /* deeper than SG_FILES_DEPTH_MAX, or into itself */
    SG_FILES_ERR_AUTH = -8,        /* a stored file is damaged */
    SG_FILES_ERR_TOO_LARGE = -9,
    SG_FILES_ERR_CANCELLED = -10,  /* the *_into reads: stop() said so; a deletion: the lock */
} sg_files_err_t;

/* The values are stored: those of addenda 4 and 5 come after the first
 * four. Shown 2 x 4: Photos, Videos, Audio, Voice messages, Documents,
 * Files, Notes (and a free slot). */
typedef enum {
    SG_AREA_PHOTOS = 0,
    SG_AREA_NOTES,
    SG_AREA_FILES,
    SG_AREA_VOICE,
    SG_AREA_VIDEOS,             /* Phone 18 addendum 4 */
    SG_AREA_DOCUMENTS,
    SG_AREA_AUDIO,              /* addendum 5: music and recordings sent as files */
    SG_AREA_COUNT
} sg_area_t;

/* The area a kind of attachment goes to while its bytes are not read yet
 * (a stored file's area follows its bytes: sg_ftype.h). */
sg_area_t sg_files_area_of(sg_xftp_kind_t kind);

/* Addendum 4: what a stored file's details show (sg_meta.h); stored */
typedef enum {
    SG_MARK_UNCHECKED = 0,      /* not read yet */
    SG_MARK_CLEAN,              /* nothing identifying found */
    SG_MARK_META,               /* metadata present */
    SG_MARK_LOCATION,           /* a location present */
    SG_MARK_UNREADABLE,         /* a type the phone cannot read yet */
} sg_files_mark_t;

/*----------------------------------------------------------------------------
 * Opening (the device: after an unlock, before a lock)
 *--------------------------------------------------------------------------*/

/** Load the index of the open profile (a new one on the first use, the
 *  notes taken into the Notes area). Files left half-written by a lock or
 *  a power cut are removed. */
int sg_files_open(void);
/** Addendum 4: items stored before their type was read (an older index):
 *  up to max of their stored files read (the first bytes, decrypted in
 *  memory, never logged), typed, and each item moved to the area its bytes
 *  say (into the contact's folder there if it was in one, else the area's
 *  top). Returns how many stored files were unchecked before the call (0:
 *  all done); *moved adds the items moved. Reads the card: not on the UI's
 *  task. */
int sg_files_classify(int max, int *moved);
/*----------------------------------------------------------------------------
 * Metadata (addendum 4, section 3): every stored file's mark, its details,
 * removing them. These read and write the card: not on the UI's task.
 *--------------------------------------------------------------------------*/

struct sg_meta;     /* sg_meta.h: sg_meta_t */

/** The marks of stored files not checked yet (up to max of them): their
 *  details read, the mark kept in the index; with "Remove metadata from
 *  received files" on, a file just received is cleaned too. Returns how
 *  many were unchecked before the call (0: all done). */
int sg_files_mark_pending(int max);

/** The details of an item's stored file (shown on its page). */
int sg_files_meta(uint32_t item, struct sg_meta *out);

typedef enum {
    SG_CLEAN_DONE = 0,          /* a clean copy took the original's place */
    SG_CLEAN_NOTHING,           /* nothing identifying was in it */
    SG_CLEAN_NOT_POSSIBLE,      /* a type not cleaned yet (or not read) */
    SG_CLEAN_FAILED,            /* the original is untouched */
} sg_files_clean_t;

/** Remove the details of an item's stored file: a new encrypted file is
 *  written, read back and checked (no details left, the content's hash
 *  the same), then it takes the original's place for the item, every
 *  other item and every chat with the same stored file, and the original
 *  is deleted. Any failure leaves the original as it was. */
sg_files_clean_t sg_files_clean(uint32_t item);

/** Settings > Storage: remove metadata from received files (default off) */
bool sg_files_auto_clean(void);
int sg_files_set_auto_clean(bool on);

/** Items whose stored file has a mark (sg_files_mark_t), up to cap of
 *  their ids; returns how many there are */
int sg_files_marked(int mark, uint32_t *ids, int cap);

/*----------------------------------------------------------------------------
 * Phone 24e: recovery of lost files
 *
 * Every stored file of the vault is also listed in the profile's ledger
 * (a sealed file of its own, which older firmware leaves alone). When the
 * index loses files (an index found damaged and started anew, here or by
 * an older firmware), the ledger still names them. Recovery takes each
 * file the ledger lists and the index lacks, opens it with its own key
 * (derived from the open profile's keys: a file that does not open is not
 * this profile's or is damaged) and, if it opens to its end, adds it back
 * as an item in a folder "Recovered" of its area. Nothing is deleted. The
 * card's directory is never read: no other file is opened, counted, named
 * or timed. These read the card: not on the UI's task.
 *--------------------------------------------------------------------------*/

typedef struct {
    int total;                  /* files the ledger lists and the index lacks */
    int checked;                /* of them, opened (or found gone) so far */
    int recovered;              /* of them, back in the vault */
} sg_files_recover_t;

/** True when recovery should run by itself: the index was started anew
 *  (here or by an older firmware) since the ledger was last written from
 *  it, or the ledger is not written yet. Reads nothing. */
bool sg_files_recover_due(void);

/** Look for lost files and bring them back. folder: the name of a new
 *  "Recovered" folder (an area's folder with SG_FILES_FOLDER_RECOVERED is
 *  used again whatever its name and wherever it was moved; a new one is
 *  made at the area's top only when there is none). stop (NULL: none) is asked between files
 *  and every 32 KB of a file being opened; true ends the run with
 *  SG_FILES_ERR_CANCELLED (what came back stays; a later run goes on).
 *  progress (NULL: none) after each file. Every file that came back is in
 *  the index at once, so a lock in the middle loses nothing. SG_FILES_OK
 *  when it ran to its end (then sg_files_recover_due() is false). */
typedef void (*sg_files_recover_cb_t)(const sg_files_recover_t *p, void *ctx);
int sg_files_recover(const char *folder, bool (*stop)(void *ctx), sg_files_recover_cb_t progress, void *ctx,
                     sg_files_recover_t *out);

/** Drop the index from RAM (wiped). The lock calls it. */
void sg_files_close(void);
bool sg_files_ready(void);

/** Settings > Storage: copy attachments to the vault (default on). */
bool sg_files_auto_copy(void);
int sg_files_set_auto_copy(bool on);
/** Phone 37: the device shows a vault. While it does not, a received file
 *  stays in its chat only, whatever auto_copy says (true until told
 *  otherwise; not stored) */
void sg_files_set_vault(bool shown);

/*----------------------------------------------------------------------------
 * The vault
 *--------------------------------------------------------------------------*/

#define SG_FILES_FOLDER_CONTACT  0x01   /* filed into automatically */
#define SG_FILES_FOLDER_RECOVERED 0x02  /* Phone 24e: where recovery puts what it brings back */
#define SG_FILES_FOLDER_NAMED    0x04   /* Phone 24f: a system folder the user renamed: its own name shows */

typedef struct {
    uint32_t id;               /* never 0 */
    uint32_t parent;           /* 0: the area's top */
    uint8_t area;              /* sg_area_t */
    bool folder;
    uint8_t flags;             /* folders: SG_FILES_FOLDER_* */
    int8_t contact;            /* contact folders: the contact's slot, -1 when gone */
    sg_xftp_kind_t kind;       /* items */
    uint32_t note;             /* Notes items: the note's id (sg_vault.h) */
    uint64_t size;             /* items: bytes */
    int64_t added;             /* Unix seconds */
    int32_t duration;          /* voice items: seconds, -1 */
    char name[SG_FILES_NAME_MAX];
    uint8_t ftype;             /* items: sg_ftype_t of the stored file (addendum 4) */
    uint8_t mark;              /* items: sg_files_mark_t */
    int32_t ttl;               /* items: a disappearing message's time to live (s), 0 none */
} sg_files_node_t;

/** The children of parent (0: the area's top): contact folders by name,
 *  own folders by name, then items, newest first. Returns how many there
 *  are (out gets at most cap), or < 0. */
int sg_files_list(sg_area_t area, uint32_t parent, sg_files_node_t *out, int cap);
int sg_files_get(uint32_t id, sg_files_node_t *out);
/** Phone 24f: the name "Recovered" folders show (the UI's language; NULL or
 *  "": the name stored with each). Found by SG_FILES_FOLDER_RECOVERED, never
 *  by a name; one the user renamed (SG_FILES_FOLDER_NAMED) shows its own.
 *  sg_files_list, _get, _recent and _folder_path give the shown name; the
 *  index keeps the stored one (what an older firmware shows). Any task. */
void sg_files_set_recovered_name(const char *name);
/** Items in an area (all folders), or in a folder and its subfolders. */
int sg_files_count_area(sg_area_t area);
int sg_files_count_in(uint32_t folder);
/** The preview the message of an item carried (a video's picture), free
 *  with sg_files_free; SG_FILES_ERR_NOT_FOUND if there is none. */
int sg_files_item_preview(uint32_t id, uint8_t **buf, size_t *len);
/** The newest items of all areas, newest first. */
int sg_files_recent(sg_files_node_t *out, int cap);
/** "Folder / Sub" of a node's folder ("" at the top). */
int sg_files_folder_path(uint32_t id, char *out, size_t cap);
/** The levels above a folder plus one (a top folder: 1). */
int sg_files_depth(uint32_t id);

int sg_files_folder_new(sg_area_t area, uint32_t parent, const char *name, uint32_t *id);
int sg_files_rename(uint32_t id, const char *name);
/** Into another folder of the same area (0: the top). A folder not into
 *  itself or below, nor deeper than the limit. */
int sg_files_move(uint32_t id, uint32_t parent);
/** A copy (folders with what is inside): new references, no new files. */
int sg_files_copy(uint32_t id, uint32_t parent, uint32_t *new_id);
/** An item, or a folder with everything inside. SG_FILES_ERR_CANCELLED: a
 *  lock stopped it (Phone 34); what is left is listed and complete. */
int sg_files_delete(uint32_t id);

/** The content of an item's file (free with sg_files_free). */
int sg_files_load(uint32_t id, size_t max, uint8_t **buf, size_t *len);
void sg_files_free(uint8_t *buf, size_t len);
/** Phone 19u: an item's file into the caller's buffer (cap bytes; the P4
 *  reads a picture into its shared block). stop (NULL: none) is asked
 *  before each 32 KB step: true ends it with SG_FILES_ERR_CANCELLED. On an
 *  error what was read is zeroed; longer than cap: SG_FILES_ERR_TOO_LARGE. */
typedef bool (*sg_files_stop_t)(void *ctx);
int sg_files_load_into(uint32_t id, uint8_t *dst, size_t cap, size_t *len, sg_files_stop_t stop, void *ctx);

/** Phone 19u: a stored file read in order, never whole in memory (the
 *  P4 decodes a photo from it in steps). size: the item's (may be NULL).
 *  sg_files_reader_read gives up to cap bytes, *got 0 at the end, which comes
 *  only after the last block verified; an error ends the reader (every
 *  later read fails). sg_files_reader_rewind starts it again. Any task; close
 *  every reader opened. */
typedef struct sg_files_reader sg_files_reader_t;
int sg_files_reader_open(uint32_t id, sg_files_reader_t **r, uint64_t *size);
int sg_files_reader_read(sg_files_reader_t *r, uint8_t *buf, size_t cap, size_t *got);
int sg_files_reader_rewind(sg_files_reader_t *r);
void sg_files_reader_close(sg_files_reader_t *r);

/* Notes (sg_vault.c): an item per note, in parent when it is new. */
int sg_files_note_put(uint32_t note, const char *title, int64_t edited, uint32_t parent);
void sg_files_note_gone(uint32_t note);

/*----------------------------------------------------------------------------
 * Attachments in chats
 *--------------------------------------------------------------------------*/

typedef enum {
    SG_FILES_CHAT_NONE = 0,     /* not known (no card, never kept) */
    SG_FILES_CHAT_PENDING,      /* offered, not downloaded */
    SG_FILES_CHAT_STORED,       /* downloaded and stored */
    SG_FILES_CHAT_REMOVED,      /* deleted from this chat */
} sg_files_chat_state_t;

typedef struct {
    sg_files_chat_state_t state;
    sg_xftp_kind_t kind;
    uint64_t size;              /* as the chat names it (a sent file: the size that went) */
    int32_t duration;
    char name[SG_FILES_NAME_MAX];
    bool has_preview;
    uint32_t item;              /* the vault item it was filed as, 0 */
    uint64_t stored;            /* Phone 24d: STORED: the stored file's own size (a sent file's is
                                 * the vault's original, which a cleaned copy may undercut) */
} sg_files_chat_t;

/** Keep an offered file (its description and preview) so it can be
 *  downloaded later; nothing when it is known already. */
int sg_files_chat_offer(int slot, const char *msg_id, const sg_xftp_rx_info_t *info, const char *descr,
                        size_t descr_len, const uint8_t *preview, size_t preview_len);
int sg_files_chat_get(int slot, const char *msg_id, sg_files_chat_t *out);
/** A pending file's description (NUL-terminated) and preview: free both
 *  with sg_files_free. preview may be NULL. */
int sg_files_chat_pending_data(int slot, const char *msg_id, char **descr, size_t *descr_len, uint8_t **preview,
                               size_t *preview_len);
/** The pending files of a slot (-1: all): message ids into out (each
 *  SG_XFTP_MSGID_MAX + 1), slots into slots (may be NULL). */
int sg_files_chat_pending_list(int slot, char (*out)[SG_XFTP_MSGID_MAX + 1], int *slots, int cap);
/** A stored file's content. */
int sg_files_chat_load(int slot, const char *msg_id, size_t max, uint8_t **buf, size_t *len);
/** The same into the caller's buffer (see sg_files_load_into). */
int sg_files_chat_load_into(int slot, const char *msg_id, uint8_t *dst, size_t cap, size_t *len,
                            sg_files_stop_t stop, void *ctx);
/** A stored file's reader (see sg_files_reader_open). */
int sg_files_chat_reader_open(int slot, const char *msg_id, sg_files_reader_t **r, uint64_t *size);
/** The preview kept with it (pending or stored). */
int sg_files_chat_preview(int slot, const char *msg_id, uint8_t **buf, size_t *len);
/** Phone 18f: a file the device sent from the vault: the chat message's
 *  reference to the item's stored file (shown like a received one; the
 *  vault item stays when the message goes). name: what it was sent as. */
int sg_files_chat_link_sent(int slot, const char *msg_id, uint32_t item, const char *name, uint64_t size);
/** "Delete from this chat": the chat's reference goes, a vault copy stays.
 *  Also while a lock is on its way; a file it did not reach any more goes
 *  at the next unlock. */
int sg_files_chat_remove(int slot, const char *msg_id);
/** Phone 18s: a disappearing message's time is up: its vault items (the
 *  one it was filed as and every item of the same file with the timer
 *  mark) and the chat's reference go; the file goes with its last
 *  reference. SG_FILES_ERR_CANCELLED: a lock stopped it, ask again. */
int sg_files_chat_expire(int slot, const char *msg_id);
/** "Save to another folder": a new vault item for it in folder (of the
 *  file's area). */
int sg_files_chat_save(int slot, const char *msg_id, uint32_t folder, uint32_t *item);
/** Phone 37, the history of slot is cleared: its chat references go. A file
 *  with a vault item stays there, any other one is deleted. */
void sg_files_chat_cleared(int slot);
/** The contact of slot is deleted: its chat references go, its folders
 *  keep last_name and are no longer bound. */
void sg_files_contact_gone(int slot, const char *last_name);

/** A download into the store: the sink commits the file, references it
 *  from the chat and, with auto copy on, files it under the contact's
 *  folder (contact_name for a new folder). Release with
 *  sg_files_download_end after sg_xftp_rx_download returned. */
typedef struct sg_files_dl sg_files_dl_t;
int sg_files_download_begin(int slot, const char *msg_id, const char *contact_name, sg_files_dl_t **dl,
                            sg_xftp_sink_t *sink);
/** Bytes written so far (for the progress ring), any task. */
uint64_t sg_files_download_written(const sg_files_dl_t *dl);
void sg_files_download_end(sg_files_dl_t *dl);

#ifdef __cplusplus
}
#endif

#endif /* SG_FILES_H */
