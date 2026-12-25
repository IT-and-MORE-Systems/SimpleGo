/**
 * SimpleGo - p4_files.h
 * Received pictures, files and voice messages on the P4 (Phone 18)
 *
 * The core keeps every offered file (sg_xftp.h) and the store keeps it
 * encrypted on the card (sg_files.h). This part decides what loads, loads
 * one file at a time on a task of its own with a queue behind it, and
 * decodes pictures for the screen on a second task, in the shared block
 * of sg_mem (never from the heap, only the result).
 *
 * What loads by itself (Sascha, 2026-12-09): pictures and voice messages
 * always, other files up to P4_FILES_AUTO_MAX; above that on a tap. A
 * file on a server the profile does not know asks first (the warning,
 * UnknownServerFull); in Tor mode nothing asks. Without a card a picture
 * up to P4_FILES_RAM_MAX is loaded into RAM and shown until the lock;
 * other files say that a card is needed.
 *
 * The UI reads the state with p4_files_get() and watches p4_files_gen(),
 * which changes with every state, progress step and decoded picture.
 * Nothing here logs a name, a message id or a host.
 *
 * Copyright (C) 2026 Sascha Dämgen, IT & MORE Systems
 * SPDX-License-Identifier: AGPL-3.0
 */
#ifndef P4_FILES_H
#define P4_FILES_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include "sdkconfig.h"
#include "lvgl.h"
#include "simplego_core.h"
#include "sg_xftp.h"

#define P4_FILES_AUTO_MAX   (25ull * 1000 * 1000)   /* other files: automatic up to 25 MB */
#define P4_FILES_RAM_MAX    (2u * 1024 * 1024)      /* a picture without a card */

typedef enum {
    P4_FILE_NONE = 0,       /* nothing to load (an older record, a file without description) */
    P4_FILE_WAITING,        /* its description is still arriving */
    P4_FILE_ASK,            /* an unknown server: the warning first */
    P4_FILE_DECLINED,       /* "Not now" (or asked before a restart): the Load plate */
    P4_FILE_TAP,            /* over the automatic limit: loads on a tap */
    P4_FILE_QUEUED,
    P4_FILE_LOADING,
    P4_FILE_STORED,         /* in the store */
    P4_FILE_RAM,            /* no card: a picture in RAM until the lock */
    P4_FILE_NO_CARD,        /* no card: not loaded */
    P4_FILE_FAILED,         /* see error; a tap tries again */
    P4_FILE_GONE,           /* cancelled by the sender, or no longer on the server */
    P4_FILE_REMOVED,        /* deleted from this chat */
} p4_file_state_t;

typedef struct {
    p4_file_state_t state;
    sg_xftp_kind_t kind;
    uint64_t size;
    uint64_t done;          /* LOADING: bytes so far */
    int32_t duration;       /* voice: seconds, -1 */
    int error;              /* FAILED, GONE: SG_XFTP_ERR_* */
    uint32_t item;          /* the vault item it was filed as, 0 */
    bool has_preview;
    char name[SG_XFTP_NAME_MAX];
} p4_file_t;

typedef enum {
    P4_LOAD_TAP = 0,        /* a tap: loads, or tells that the server needs the warning */
    P4_LOAD_ALWAYS,         /* "Always load from this server" */
    P4_LOAD_ONCE,           /* "Load this time only" */
} p4_load_t;

/* After the core loaded (unlock): the tasks, the files kept as pending
 * put back and loaded as the rules say. */
void p4_files_start(void);

/** Phone 19u: the bubble pictures' places (2.8 MB, one block) are taken
 *  by the first bubble picture and given back, zeroed, once no conversation
 *  is open and no picture is in them. A conversation opens and closes
 *  (the LVGL task); drop: none is open any more (the Tor start screen). */
void p4_files_slots_open(void);
void p4_files_slots_close(void);
void p4_files_slots_drop(void);
/** tests: the places' block held now (bytes, 0: none), places in use, the
 *  most in use, times the block was taken since the start */
void p4_files_slots_stats(size_t *held, int *used, int *peak, uint32_t *takes);
/* The lock, first: no download, no decode runs any more, the tasks are
 * gone (a download's written part wiped by its sink). False: something
 * did not stop (the lock then restarts the device). */
bool p4_files_stop(void);
/* The lock, once the pages are gone: every decoded picture and RAM file
 * zeroed and freed, the table wiped. */
void p4_files_wipe(void);

/* SG_EVT_FILE (the events task): a description is complete or a file
 * was cancelled. */
void p4_files_on_event(const sg_event_t *e);
/** Phone 18s: a disappearing message's time is up (SG_EVT_MSG_EXPIRED):
 *  its download stops, the device forgets the file (the core removed it
 *  from the store and the vault). */
void p4_files_on_expired(int slot, const char *msg_id);

/* The state of the file of a chat message (any task). False: unknown. */
bool p4_files_get(int slot, const char *msg_id, p4_file_t *out);
uint32_t p4_files_gen(void);

/* A choice of the user (the LVGL task). P4_LOAD_TAP returns 1 when the
 * server needs the warning first (nothing is loaded), else 0 or < 0. */
int p4_files_load(int slot, const char *msg_id, p4_load_t how);
/* The cancel cross of a loading file: it stops, the Load plate comes
 * back (nothing is kept). */
void p4_files_cancel(int slot, const char *msg_id);
/* "Not now": nothing loads, no connection. */
void p4_files_decline(int slot, const char *msg_id);
/* The host the warning names (shown, never logged). */
bool p4_files_unknown_host(int slot, const char *msg_id, char *out, size_t cap);
/* How many of the file's servers need the warning (0: none) */
int p4_files_unknown_count(int slot, const char *msg_id);
/* A file of this chat whose warning was not shown yet: its message id
 * (SG_XFTP_MSGID_MAX + 1); it counts as shown from now on. */
bool p4_files_take_ask(int slot, char *msg_id);

/* "Delete from this chat" (the vault copy stays). */
int p4_files_remove(int slot, const char *msg_id);

/* ---- Phone 24e: recovery of lost files (sg_files_recover) ----
 * Runs on the download task at a low pace: by itself after an unlock when
 * the core says it is due (the index was started anew), or when asked in
 * Settings > Files. A stop or the lock ends it; what came back stays, a
 * later run goes on. Counts only, never a name. */

typedef enum {
    P4_REC_IDLE = 0,
    P4_REC_RUNNING,
    P4_REC_DONE,            /* ran to its end */
    P4_REC_STOPPED,         /* "Tap to stop" */
    P4_REC_FAILED,          /* the card, no room: a later run goes on */
} p4_rec_state_t;

typedef struct {
    p4_rec_state_t state;
    int total;              /* lost files of this profile to check (-1: not known yet) */
    int checked;
    int recovered;
    bool automatic;         /* started by itself after the unlock */
    uint32_t seq;           /* one more with each run that ended */
} p4_recover_t;

/* "Look for lost files" (the LVGL task): false while a run is going */
bool p4_files_recover_start(void);
void p4_files_recover_stop(void);
void p4_files_recover_get(p4_recover_t *out);

/* ---- pictures for the screen ---- */

typedef enum {
    P4_PIC_BUBBLE = 0,      /* the file, 300 x 200, cover */
    P4_PIC_PREVIEW,         /* the preview of the message, 300 x 200, cover */
    P4_PIC_VIEWER,          /* the file, 480 x 800, fit */
    P4_PIC_CHIP,            /* the preview, 44 x 44, cover (the unknown server's warning) */
    P4_PIC_THUMB,           /* a vault item, 136 x 136, cover (the grid) */
    P4_PIC_ROW,             /* a vault item, 48 x 48, cover (a row; 44 shown in VaultHome's) */
    P4_PIC_VIEWER_HD,       /* the file, sharper for a zoom: fitted into twice the viewer's size
                             * (1.5 times if PSRAM is short; never past its own size), kept
                             * only if 4 MB of PSRAM stay free (addendum 3) */
    P4_PIC_VIEWPREV,        /* the preview of the message as the viewer shows it until the
                             * picture is there: fitted into 480 x 800, whole, like the
                             * picture (addendum 3) */
    P4_PIC_PICK,            /* Phone 18f: a vault item, 144 x 144, cover (the picker's grid) */
    P4_PIC_SEND,            /* Phone 18f: a vault item fitted into 48 x 48, whole (the preview
                             * a sent picture's message carries) */
    P4_PIC_KINDS
} p4_pic_t;

#define P4_PIC_BUBBLE_W     300
#define P4_PIC_BUBBLE_H     200
#define P4_PIC_VIEWER_W     480
#define P4_PIC_VIEWER_H     800

typedef enum {
    P4_PIC_WAIT = 0,        /* being decoded */
    P4_PIC_READY,
    P4_PIC_TOO_LARGE,       /* over the memory of a decode: not shown here */
    P4_PIC_BAD,             /* not a picture the Phone can show */
} p4_pic_state_t;

/* A picture for an lv_image (the LVGL task): a handle (> 0) that holds
 * it, or 0. Its state and, once READY, the image to show. Release the
 * handle when the image object goes; the pixels go with the last one. */
int p4_files_pic_get(int slot, const char *msg_id, p4_pic_t which);
/* The same for a vault item (THUMB, ROW or VIEWER), from its stored file. */
int p4_files_pic_item(uint32_t item, p4_pic_t which);
#if CONFIG_SIMPLEGO_TEST_SERIAL_BY_DEVICE
/* test builds: the last file loaded, again runs times into a counting
 * sink from the same server; pending: the newest file over 25 MB, its
 * first 4 MB (throughput measurements) */
void p4_files_bench(int runs, bool pending);
/* "files sha", "files keep", "files scan", "files nocard", "files card":
 * true if line was one of them */
bool p4_files_test_line(const char *line);
#endif
p4_pic_state_t p4_files_pic_state(int handle, const lv_image_dsc_t **img);
/* A ready picture's source size, as shown (after its orientation): how
 * far the viewer may zoom (to the picture's own resolution) */
bool p4_files_pic_source(int handle, uint16_t *w, uint16_t *h);
void p4_files_pic_release(int handle);

#endif /* P4_FILES_H */
