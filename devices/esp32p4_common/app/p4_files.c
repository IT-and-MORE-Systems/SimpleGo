/**
 * SimpleGo - p4_files.c
 * Received pictures, files and voice messages on the P4 (see p4_files.h)
 *
 * Two tasks, both with their stacks in PSRAM:
 *   p4_dl   one download at a time: the oldest queued file, into the
 *           store (sg_files_download_begin) or, without a card, a picture
 *           into RAM. It also puts the files kept as pending back into
 *           the core's table after an unlock.
 *   p4_img  decodes pictures for the screen in the shared block of
 *           sg_mem (sg_mem_arena_take(SG_ARENA_DECODE)); only the result
 *           comes from the heap. Asked for the block at once (an unlock's
 *           Argon2id), it cancels the decode and tries again later. The
 *           viewer's picture (and one too large for a copy in the heap
 *           now) is read into the block too, the decode above it.
 *
 * The table of files (state, the running download) and the pictures are
 * behind one mutex, never held across a download, a decode or a read of
 * the card. Nothing logs a name, a message id or a host.
 *
 * Copyright (C) 2026 Sascha Dämgen, IT & MORE Systems
 * SPDX-License-Identifier: AGPL-3.0
 */
#include "p4_files.h"
#include "ui_img_cache.h"
#include "p4_tor.h"
#include "p4_broker.h"
#include "p4_wifi.h"
#include "ui_main.h"
#include "screens/ui_screens.h"    /* ui_work */
#include "theme/ui_tokens.h"
#include "sg_files.h"
#include "sg_relays.h"
#include "sg_send.h"
#include "sg_outfile.h"
#include "p4_send.h"
#include "sg_meta.h"
#include "sg_image.h"
#include "sg_mem.h"
#include "sg_transport.h"

#include <string.h>
#include <math.h>
#include <time.h>
#include <stdio.h>
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "sodium.h"

static const char *TAG = "P4_FILES";

#define ENT_MAX         64          /* files the table follows at once */
#define PIC_MAX         40          /* pictures held at once (rows on screen, the viewer) */
#define DL_STACK        (16 * 1024)     /* Phone 19d: 5 KB used of 32 KB (Phone 19c) */
#define IMG_STACK       (12 * 1024)     /* Phone 19d: 2 KB used of 24 KB (Phone 19c) */
#define STOP_WAIT_MS    10000
#define ARENA_WAIT_MS   3000
#define RETRY_MS        5000
#define TRIES_MAX       3           /* network errors: attempts before FAILED */
#define LOAD_MAX        (32u * 1024 * 1024)    /* a picture read for decoding */
#define LOAD_KEEP       (4u * 1024 * 1024)     /* Phone 18f: PSRAM that stays free when one is read */

/* Phone 18f: the largest picture read for a decode now: never so large
 * that the rest of the device (an upload's buffers, the network) finds
 * no PSRAM (a 12 MB photo read for a 144 px tile took all of it) */
static size_t load_max(void)
{
    size_t big = heap_caps_get_largest_free_block(MALLOC_CAP_SPIRAM);
    size_t m = big > LOAD_KEEP ? big - LOAD_KEEP : 0;
    return m < LOAD_MAX ? m : LOAD_MAX;
}

typedef struct {
    bool used;
    int8_t slot;
    char id[SG_XFTP_MSGID_MAX + 1];
    p4_file_state_t state;
    p4_load_t how;
    bool asked;                     /* its warning was shown */
    bool user_stop;                 /* the user stopped its download */
    uint8_t tries;
    int error;
    int64_t not_before;             /* a retry waits until then (us) */
    uint32_t seq;                   /* age */
    const sg_files_dl_t *dl;        /* LOADING into the store */
    sg_xftp_ram_t *ram;             /* LOADING or RAM: no card */
} ent_t;

typedef struct {
    bool used;
    int8_t slot;                    /* -1: a vault item */
    char id[SG_XFTP_MSGID_MAX + 1];
    uint32_t item;
    p4_pic_t which;
    p4_pic_state_t state;
    bool busy;                      /* being decoded */
    uint16_t refs;
    int64_t idle_until;             /* released: kept until then for a list drawn again (us) */
    uint32_t handle;
    sg_image_t img;
    lv_image_dsc_t dsc;
} pic_t;

static SemaphoreHandle_t s_mx;
static ent_t *s_ent;
static pic_t *s_pic;
static uint32_t s_seq, s_handles;
static volatile uint32_t s_gen;
static volatile bool s_run;
static TaskHandle_t s_dl_task, s_img_task;
static SemaphoreHandle_t s_dl_gone, s_img_gone;
#if CONFIG_SIMPLEGO_TEST_SERIAL_BY_DEVICE
static int s_last_slot = -1;                /* the last file loaded (the bench) */
static char s_last_id[SG_XFTP_MSGID_MAX + 1];
static volatile int s_bench;                /* runs asked for */
static volatile bool s_fail_next;           /* Phone 24c: "files fail": the next download ends as failed */
/* Phone 24f: "files servers N" (0 to 3): every file not loaded yet looks as
 * if it lay on N + 1 servers this profile does not know (its warning shows
 * "%s and N more servers"; the first host a lab name). RAM only: no
 * approval, no file, no index entry changes; 0 turns it off. */
static volatile int s_srv_extra;
#define SRV_LAB_HOST "xftp.lab.test"
#endif

/* how many of a file's servers need the user's approval (the test switch
 * above adds its own) */
static int unapproved(int h, bool tor)
{
    int n = sg_xftp_rx_unapproved(h, tor);
#if CONFIG_SIMPLEGO_TEST_SERIAL_BY_DEVICE
    if (s_srv_extra > 0 && n >= 0) n = (n > 0 ? n : 1) + s_srv_extra;
#endif
    return n;
}

/* Phone 24e: recovery of lost files (the download task runs it) */
static volatile bool s_rec_req, s_rec_stop;
static p4_recover_t s_rec;              /* under s_mx; seq goes on across locks */

static void lock(void) { xSemaphoreTakeRecursive(s_mx, portMAX_DELAY); }
static void unlock(void) { xSemaphoreGiveRecursive(s_mx); }
static void changed(void) { __atomic_add_fetch(&s_gen, 1, __ATOMIC_SEQ_CST); }

uint32_t p4_files_gen(void)
{
    return __atomic_load_n(&s_gen, __ATOMIC_SEQ_CST);
}

static bool tor_mode(void)
{
    return simplego_core_transport_mode() == SG_TRANSPORT_TOR_STRICT;
}

static bool id_ok(int slot, const char *id)
{
    return slot >= 0 && slot < 128 && id && id[0] && strlen(id) <= SG_XFTP_MSGID_MAX;
}

/* ======================================================================
 * the table (under the mutex)
 * ====================================================================*/

static ent_t *ent_find(int slot, const char *id)
{
    if (!s_ent) return NULL;
    for (int i = 0; i < ENT_MAX; i++) {
        ent_t *e = &s_ent[i];
        if (e->used && e->slot == slot && strcmp(e->id, id) == 0) return e;
    }
    return NULL;
}

static bool ent_busy(const ent_t *e)
{
    return e->state == P4_FILE_LOADING || e->state == P4_FILE_QUEUED || e->state == P4_FILE_RAM;
}

static void ent_clear(ent_t *e)
{
    if (e->ram) {
        sg_xftp_ram_free(e->ram);
        heap_caps_free(e->ram);
    }
    sodium_memzero(e, sizeof(*e));
}

/* the entry of a file, a new one in the place of the oldest that is not
 * busy when the table is full */
static ent_t *ent_get(int slot, const char *id)
{
    if (!s_ent) return NULL;
    ent_t *e = ent_find(slot, id);
    if (e) return e;
    ent_t *old = NULL;
    for (int i = 0; i < ENT_MAX; i++) {
        ent_t *c = &s_ent[i];
        if (!c->used) {
            old = c;
            break;
        }
        if (!ent_busy(c) && (!old || c->seq < old->seq)) old = c;
    }
    if (!old) return NULL;
    ent_clear(old);
    old->used = true;
    old->slot = (int8_t)slot;
    snprintf(old->id, sizeof(old->id), "%s", id);
    old->seq = ++s_seq;
    return old;
}

static void ent_set(ent_t *e, p4_file_state_t st)
{
    if (e->state != st) {
        e->state = st;
        changed();
    }
}

static void queue(ent_t *e, p4_load_t how)
{
    e->how = how;
    e->tries = 0;
    e->error = 0;
    e->not_before = 0;
    e->seq = ++s_seq;
    ent_set(e, P4_FILE_QUEUED);
    if (s_dl_task) xTaskNotifyGive(s_dl_task);
}

/* What happens with a file whose description is complete: the rules of
 * p4_files.h. arrived: it came now (its warning may show by itself);
 * else it was kept from before (the Load plate). */
static void decide(int slot, const char *id, bool arrived)
{
    int h = sg_xftp_rx_find(slot, id);
    if (h < 0) return;
    sg_xftp_rx_info_t info;
    if (sg_xftp_rx_info(h, &info) != 0) return;
    sg_files_chat_t ch;
    bool kept = sg_files_ready() && sg_files_chat_get(slot, id, &ch) == SG_FILES_OK;
    if (kept && (ch.state == SG_FILES_CHAT_STORED || ch.state == SG_FILES_CHAT_REMOVED)) return;
    ent_t *e = ent_get(slot, id);
    if (!e) return;
    if (info.state == SG_XFTP_RX_CANCELLED) {
        if (!ent_busy(e)) ent_set(e, P4_FILE_GONE);
        return;
    }
    if (info.state == SG_XFTP_RX_FAILED) {
        e->error = info.error;
        if (!ent_busy(e)) ent_set(e, P4_FILE_FAILED);
        return;
    }
    if (info.state != SG_XFTP_RX_READY || ent_busy(e)) return;
    if (e->state != P4_FILE_NONE && e->state != P4_FILE_WAITING) return;   /* asked, declined, ... */
    bool picture = info.kind == SG_XFTP_KIND_IMAGE;
    if (!sg_files_ready()) {
        if (picture && info.size <= P4_FILES_RAM_MAX) queue(e, P4_LOAD_TAP);
        else ent_set(e, P4_FILE_NO_CARD);
        return;
    }
    bool automatic = picture || info.kind == SG_XFTP_KIND_VOICE || info.size <= P4_FILES_AUTO_MAX;
    if (!automatic) ent_set(e, P4_FILE_TAP);
    else if (unapproved(h, tor_mode()) > 0) ent_set(e, arrived ? P4_FILE_ASK : P4_FILE_DECLINED);
    else queue(e, P4_LOAD_TAP);
}

/* Files that wait for the warning only because of their servers: once
 * all of them are allowed (an "Always" for this file or another one from
 * the same server, a server approved elsewhere) they load as if they had
 * just come, and no warning shows for them. Under the lock. */
static void release_asks(void)
{
    bool tor = tor_mode();
    for (int i = 0; s_ent && i < ENT_MAX; i++) {
        ent_t *e = &s_ent[i];
        if (!e->used || e->state != P4_FILE_ASK || ent_busy(e)) continue;
        int h = sg_xftp_rx_find(e->slot, e->id);
        if (h >= 0 && unapproved(h, tor) == 0) queue(e, P4_LOAD_TAP);
    }
}

void p4_files_on_event(const sg_event_t *e)
{
    if (!s_mx || !s_run || e->type != SG_EVT_FILE) return;
    char id[SG_XFTP_MSGID_MAX + 1];
    snprintf(id, sizeof(id), "%.*s", SG_XFTP_MSGID_MAX, e->text);
    if (!id_ok(e->contact_idx, id)) return;
    lock();
    decide(e->contact_idx, id, true);
    unlock();
    changed();
}

void p4_files_on_expired(int slot, const char *msg_id)
{
    if (!s_mx || !id_ok(slot, msg_id)) return;
    lock();
    ent_t *e = ent_find(slot, msg_id);
    if (e) ent_clear(e);
    int h = sg_xftp_rx_find(slot, msg_id);
    if (h >= 0) {
        sg_xftp_rx_cancel(h);
        sg_xftp_rx_forget(h);
    }
    unlock();
    changed();
}

/* ======================================================================
 * what the UI reads
 * ====================================================================*/

bool p4_files_get(int slot, const char *msg_id, p4_file_t *out)
{
    if (!out) return false;
    memset(out, 0, sizeof(*out));
    out->duration = -1;
    if (!s_mx || !id_ok(slot, msg_id)) return false;
    lock();
    bool known = false;
    sg_files_chat_t ch;
    if (sg_files_ready() && sg_files_chat_get(slot, msg_id, &ch) == SG_FILES_OK && ch.state != SG_FILES_CHAT_NONE) {
        known = true;
        out->kind = ch.kind;
        out->size = ch.size;
        out->duration = ch.duration;
        out->item = ch.item;
        out->has_preview = ch.has_preview;
        snprintf(out->name, sizeof(out->name), "%s", ch.name);
        if (ch.state == SG_FILES_CHAT_STORED) out->state = P4_FILE_STORED;
        else if (ch.state == SG_FILES_CHAT_REMOVED) out->state = P4_FILE_REMOVED;
        else out->state = P4_FILE_DECLINED;     /* pending, not followed now */
    }
    int h = sg_xftp_rx_find(slot, msg_id);
    sg_xftp_rx_info_t info;
    if (h >= 0 && sg_xftp_rx_info(h, &info) == 0) {
        if (!known) {
            out->kind = info.kind;
            out->size = info.size;
            out->duration = info.duration;
            out->has_preview = info.has_preview;
            snprintf(out->name, sizeof(out->name), "%s", info.name);
        }
        if (!known || out->state == P4_FILE_DECLINED) {
            if (info.state == SG_XFTP_RX_WAITING) out->state = P4_FILE_WAITING;
            else if (info.state == SG_XFTP_RX_CANCELLED) out->state = P4_FILE_GONE;
            else if (!known) out->state = P4_FILE_DECLINED;
        }
        known = true;
    }
    ent_t *e = ent_find(slot, msg_id);
    if (e && known && out->state != P4_FILE_STORED && out->state != P4_FILE_REMOVED && e->state != P4_FILE_NONE) {
        out->state = e->state;
        out->error = e->error;
        if (e->state == P4_FILE_LOADING) {
            if (e->dl) out->done = sg_files_download_written(e->dl);
            else if (e->ram) out->done = e->ram->len;
        }
    }
    unlock();
    return known;
}

static int restore(int slot, const char *id);

int p4_files_load(int slot, const char *msg_id, p4_load_t how)
{
    if (!s_mx || !s_run || !id_ok(slot, msg_id)) return -1;
    lock();
    ent_t *e = ent_get(slot, msg_id);
    int rc = -1;
    if (e && !ent_busy(e)) {
        int h = sg_xftp_rx_find(slot, msg_id);
        /* a file kept from before a restart: its description back in the
         * table here, so an "Always" is stored on this task (the
         * download task's stack is in PSRAM, which must not write the
         * flash: addendum 3, the device restarted) */
        if (h < 0 && how == P4_LOAD_ALWAYS) h = restore(slot, msg_id);
        rc = 0;
        if (h >= 0 && how == P4_LOAD_TAP && unapproved(h, tor_mode()) > 0) {
            e->asked = true;
            ent_set(e, P4_FILE_ASK);
            rc = 1;
        } else {
            if (h >= 0 && how == P4_LOAD_ALWAYS && sg_xftp_rx_approve(h) != 0) {
                ESP_LOGW(TAG, "approval not stored");
            }
            queue(e, how);
            /* the other files from these servers go too */
            if (how == P4_LOAD_ALWAYS) release_asks();
        }
    } else if (e) {
        rc = 0;                         /* loading already */
    }
    unlock();
    return rc;
}

void p4_files_decline(int slot, const char *msg_id)
{
    if (!s_mx || !id_ok(slot, msg_id)) return;
    lock();
    ent_t *e = ent_get(slot, msg_id);
    if (e && !ent_busy(e)) {
        e->asked = true;
        ent_set(e, P4_FILE_DECLINED);
    }
    unlock();
}

void p4_files_cancel(int slot, const char *msg_id)
{
    if (!s_mx || !id_ok(slot, msg_id)) return;
    lock();
    ent_t *e = ent_find(slot, msg_id);
    if (e && e->state == P4_FILE_LOADING) {
        int h = sg_xftp_rx_find(slot, msg_id);
        e->user_stop = true;
        if (h >= 0) sg_xftp_rx_cancel(h);
    } else if (e && e->state == P4_FILE_QUEUED) {
        ent_set(e, P4_FILE_DECLINED);
    }
    unlock();
}

bool p4_files_unknown_host(int slot, const char *msg_id, char *out, size_t cap)
{
    if (!s_mx || !id_ok(slot, msg_id) || !out || cap == 0) return false;
    out[0] = '\0';
    lock();
    int h = sg_xftp_rx_find(slot, msg_id);
    bool ok = h >= 0 && sg_xftp_rx_unknown_host(h, tor_mode(), out, cap);
#if CONFIG_SIMPLEGO_TEST_SERIAL_BY_DEVICE
    if (h >= 0 && !ok && s_srv_extra > 0) ok = snprintf(out, cap, "%s", SRV_LAB_HOST) > 0;
#endif
    unlock();
    return ok;
}

int p4_files_unknown_count(int slot, const char *msg_id)
{
    if (!s_mx || !id_ok(slot, msg_id)) return 0;
    lock();
    int h = sg_xftp_rx_find(slot, msg_id);
    int n = h >= 0 ? unapproved(h, tor_mode()) : 0;
    unlock();
    return n < 0 ? 0 : n;
}

bool p4_files_take_ask(int slot, char *msg_id)
{
    if (!s_mx || !s_ent || !msg_id) return false;
    lock();
    release_asks();             /* no warning for a server allowed meanwhile */
    ent_t *best = NULL;
    for (int i = 0; i < ENT_MAX; i++) {
        ent_t *e = &s_ent[i];
        if (e->used && e->slot == slot && e->state == P4_FILE_ASK && !e->asked && (!best || e->seq < best->seq))
            best = e;
    }
    if (best) {
        best->asked = true;
        snprintf(msg_id, SG_XFTP_MSGID_MAX + 1, "%s", best->id);
    }
    unlock();
    return best != NULL;
}

int p4_files_remove(int slot, const char *msg_id)
{
    if (!s_mx || !id_ok(slot, msg_id)) return -1;
    lock();
    ent_t *e = ent_find(slot, msg_id);
    int rc = 0;
    if (e && e->state == P4_FILE_LOADING) {
        rc = -1;                        /* not while it loads */
    } else {
        if (e) ent_clear(e);
        if (sg_files_ready()) rc = sg_files_chat_remove(slot, msg_id);
        int h = sg_xftp_rx_find(slot, msg_id);
        if (h >= 0) sg_xftp_rx_forget(h);
    }
    unlock();
    changed();
    return rc;
}

/* ======================================================================
 * the download task
 * ====================================================================*/

/* a pending file from the store back into the core's table */
static int restore(int slot, const char *id)
{
    int h = sg_xftp_rx_find(slot, id);
    if (h >= 0) return h;
    sg_files_chat_t ch;
    if (!sg_files_ready() || sg_files_chat_get(slot, id, &ch) != SG_FILES_OK || ch.state != SG_FILES_CHAT_PENDING)
        return -1;
    char *descr = NULL;
    uint8_t *prev = NULL;
    size_t dl = 0, pl = 0;
    if (sg_files_chat_pending_data(slot, id, &descr, &dl, &prev, &pl) != SG_FILES_OK) return -1;
    h = sg_xftp_rx_restore(slot, id, ch.kind, ch.size, ch.duration, ch.name, descr, dl, prev, pl);
    sg_files_free((uint8_t *)descr, dl);
    if (prev) sg_files_free(prev, pl);
    return h;
}

static void restore_all(void)
{
    if (!sg_files_ready()) return;
    char (*ids)[SG_XFTP_MSGID_MAX + 1] = heap_caps_calloc(ENT_MAX, SG_XFTP_MSGID_MAX + 1, MALLOC_CAP_SPIRAM);
    int *slots = heap_caps_calloc(ENT_MAX, sizeof(int), MALLOC_CAP_SPIRAM);
    if (!ids || !slots) {
        heap_caps_free(ids);
        heap_caps_free(slots);
        return;
    }
    int n = sg_files_chat_pending_list(-1, ids, slots, ENT_MAX);
    int back = 0;
    for (int i = 0; i < n && i < ENT_MAX && s_run; i++) {
        if (restore(slots[i], ids[i]) < 0) continue;
        back++;
        lock();
        decide(slots[i], ids[i], false);
        unlock();
    }
    sodium_memzero(ids, (size_t)ENT_MAX * (SG_XFTP_MSGID_MAX + 1));
    heap_caps_free(ids);
    heap_caps_free(slots);
    if (n > 0) ESP_LOGI(TAG, "%d pending file(s) kept, %d back in the table", n, back);
    changed();
}

static const char *kind_name(sg_xftp_kind_t k)
{
    switch (k) {
    case SG_XFTP_KIND_IMAGE: return "picture";
    case SG_XFTP_KIND_VOICE: return "voice message";
    case SG_XFTP_KIND_VIDEO: return "video";
    default: return "file";
    }
}

static bool transient(int rc)
{
    return rc == SG_XFTP_ERR_CONNECT || rc == SG_XFTP_ERR_TIMEOUT || rc == SG_XFTP_ERR_IO ||
           rc == SG_XFTP_ERR_NOT_READY;
}

/* the oldest queued file that may go now: its key into slot/id */
static bool next_queued(int *slot, char *id, p4_load_t *how)
{
    int64_t now = esp_timer_get_time();
    lock();
    ent_t *best = NULL;
    for (int i = 0; s_ent && i < ENT_MAX; i++) {
        ent_t *e = &s_ent[i];
        if (e->used && e->state == P4_FILE_QUEUED && e->not_before <= now && (!best || e->seq < best->seq)) best = e;
    }
    if (best) {
        *slot = best->slot;
        snprintf(id, SG_XFTP_MSGID_MAX + 1, "%s", best->id);
        *how = best->how;
    }
    unlock();
    return best != NULL;
}

static void set_state(int slot, const char *id, p4_file_state_t st, int err)
{
    lock();
    ent_t *e = ent_find(slot, id);
    if (e) {
        e->error = err;
        ent_set(e, st);
    }
    unlock();
}

static void servers_note(void *arg)
{
    sg_file_servers_note((int)(intptr_t)arg);
}

static void load_one(int slot, const char *id, p4_load_t how)
{
    int h = restore(slot, id);
    if (h < 0) {
        set_state(slot, id, P4_FILE_FAILED, SG_XFTP_ERR_DESCR);
        return;
    }
    sg_xftp_rx_info_t info;
    if (sg_xftp_rx_info(h, &info) != 0) return;
    if (info.state == SG_XFTP_RX_WAITING) {
        set_state(slot, id, P4_FILE_WAITING, 0);
        return;
    }
    if (info.state == SG_XFTP_RX_CANCELLED) {
        set_state(slot, id, P4_FILE_GONE, SG_XFTP_ERR_CANCELLED);
        return;
    }
    bool tor = tor_mode();
    if (how != P4_LOAD_ONCE && unapproved(h, tor) > 0) {
        if (how == P4_LOAD_ALWAYS) {
            /* the approval is stored where "Always" was chosen (never on
             * this task: its stack is in PSRAM, and the flash may not be
             * written from it); if it is missing, this file loads once */
            ESP_LOGW(TAG, "an approval was not stored with its choice: this file loads once");
        } else {
            lock();
            ent_t *e = ent_find(slot, id);
            if (e) {
                e->asked = false;       /* the UI shows the warning */
                ent_set(e, P4_FILE_ASK);
            }
            unlock();
            return;
        }
    }

    /* where it goes */
    sg_xftp_sink_t sink;
    sg_files_dl_t *dl = NULL;
    sg_xftp_ram_t *ram = NULL;
    bool store = sg_files_ready() &&
                 sg_files_download_begin(slot, id, sg_contact_name(slot), &dl, &sink) == SG_FILES_OK;
    if (!store) {
        if (info.kind != SG_XFTP_KIND_IMAGE || info.size > P4_FILES_RAM_MAX) {
            set_state(slot, id, P4_FILE_NO_CARD, 0);
            return;
        }
        ram = heap_caps_calloc(1, sizeof(*ram), MALLOC_CAP_SPIRAM);
        if (!ram) {
            set_state(slot, id, P4_FILE_FAILED, SG_XFTP_ERR_NOMEM);
            return;
        }
        sg_xftp_ram_init(ram, P4_FILES_RAM_MAX);
        sg_xftp_ram_sink(ram, &sink);
    }
    lock();
    ent_t *e = ent_find(slot, id);
    if (e) {
        e->dl = dl;
        e->ram = ram;
        ent_set(e, P4_FILE_LOADING);
    }
    unlock();
    if (!e) {
        if (dl) sg_files_download_end(dl);
        if (ram) {
            sg_xftp_ram_free(ram);
            heap_caps_free(ram);
        }
        return;
    }

    sg_xftp_stats_t st;
    memset(&st, 0, sizeof(st));
    unsigned iram0 = (unsigned)(heap_caps_get_free_size(MALLOC_CAP_INTERNAL) / 1024);
    int64_t t0 = esp_timer_get_time();
    int rc;
#if CONFIG_SIMPLEGO_TEST_SERIAL_BY_DEVICE
    if (s_fail_next) {
        s_fail_next = false;
        rc = SG_XFTP_ERR_DESCR;         /* a failure that is not retried: the "Download failed" line */
    } else
#endif
    rc = how == P4_LOAD_ONCE ? sg_xftp_rx_download_once(h, &sink, &st) : sg_xftp_rx_download(h, &sink, &st);
    int64_t ms = (esp_timer_get_time() - t0) / 1000;
    unsigned kbps = ms > 0 ? (unsigned)(info.size * 1000 / 1024 / (uint64_t)ms) : 0;
    ESP_LOGI(TAG, "%s of %llu bytes: %s in %lld ms (%u KB/s; connecting %lu ms), %lu chunk(s), %lu connection(s), "
             "%s; internal RAM %u KB before, %u KB after, lowest ever %u KB", kind_name(info.kind),
             (unsigned long long)info.size, rc == 0 ? "loaded" : sg_xftp_strerror(rc), (long long)ms, kbps,
             (unsigned long)st.ms_connect_max, (unsigned long)st.chunks, (unsigned long)st.connections,
             store ? "into the store" : "into RAM", iram0,
             (unsigned)(heap_caps_get_free_size(MALLOC_CAP_INTERNAL) / 1024),
             (unsigned)(heap_caps_get_minimum_free_size(MALLOC_CAP_INTERNAL) / 1024));

    lock();
    e = ent_find(slot, id);
    if (e) e->dl = NULL;
#if CONFIG_SIMPLEGO_TEST_SERIAL_BY_DEVICE
    if (rc == SG_XFTP_OK) {
        s_last_slot = slot;
        snprintf(s_last_id, sizeof(s_last_id), "%s", id);
    }
#endif
    unlock();
    if (dl) sg_files_download_end(dl);
    /* Phone 19e: counted per file server, on a task with an internal stack
     * (it writes flash; this one's stack is in PSRAM) */
    if (rc == SG_XFTP_OK) ui_work(servers_note, NULL, (void *)(intptr_t)h);

    lock();
    e = ent_find(slot, id);
    if (!e) {
        if (ram) {
            sg_xftp_ram_free(ram);
            heap_caps_free(ram);
        }
    } else if (rc == SG_XFTP_OK) {
        e->error = 0;
        ent_set(e, store ? P4_FILE_STORED : P4_FILE_RAM);
    } else {
        if (e->ram) {
            sg_xftp_ram_free(e->ram);
            heap_caps_free(e->ram);
            e->ram = NULL;
        }
        e->error = rc;
        if (!s_run) {
            ent_set(e, P4_FILE_QUEUED);                 /* the lock: again after the unlock */
        } else if (rc == SG_XFTP_ERR_CANCELLED && e->user_stop) {
            e->user_stop = false;
            e->error = 0;
            ent_set(e, P4_FILE_DECLINED);               /* the Load plate again */
        } else if (rc == SG_XFTP_ERR_AUTH || rc == SG_XFTP_ERR_NO_FILE || rc == SG_XFTP_ERR_CANCELLED) {
            ent_set(e, P4_FILE_GONE);
        } else if (rc == SG_XFTP_ERR_NOT_APPROVED) {
            e->asked = false;
            ent_set(e, P4_FILE_ASK);
        } else if (transient(rc) && ++e->tries < TRIES_MAX) {
            e->not_before = esp_timer_get_time() + (int64_t)RETRY_MS * 1000 * e->tries;
            ent_set(e, P4_FILE_QUEUED);
        } else {
            ent_set(e, P4_FILE_FAILED);
        }
    }
    unlock();
    changed();
}

#if CONFIG_SIMPLEGO_TEST_SERIAL_BY_DEVICE
/* the bench: the last file loaded again, into a sink that only counts,
 * from the same server (the throughput before and after a change) */
typedef struct {
    uint64_t n, limit;
} count_t;
static int cnt_begin(void *c, uint64_t size, const char *name) { (void)name; (void)size; ((count_t *)c)->n = 0; return 0; }
static int cnt_write(void *c, const uint8_t *d, size_t n)
{
    (void)d;
    count_t *k = c;
    k->n += n;
    return k->limit && k->n >= k->limit ? -1 : 0;   /* enough measured */
}
static int cnt_commit(void *c) { (void)c; return 0; }
static void cnt_abort(void *c) { (void)c; }

static void bench(int runs, bool pending)
{
    lock();
    int slot = s_last_slot;
    char id[SG_XFTP_MSGID_MAX + 1];
    snprintf(id, sizeof(id), "%s", s_last_id);
    if (pending) {
        /* the newest file that waits for a tap (over 25 MB): kept with
         * its description, the same file on the same servers after a
         * restart; the first 4 MB are measured */
        slot = -1;
        ent_t *best = NULL;
        for (int i = 0; s_ent && i < ENT_MAX; i++) {
            if (s_ent[i].used && s_ent[i].state == P4_FILE_TAP && (!best || s_ent[i].seq > best->seq)) best = &s_ent[i];
        }
        if (best) {
            slot = best->slot;
            snprintf(id, sizeof(id), "%s", best->id);
        }
    }
    unlock();
    int h = slot >= 0 ? restore(slot, id) : -1;
    sg_xftp_rx_info_t info;
    if (h < 0 || sg_xftp_rx_info(h, &info) != 0) {
        ESP_LOGW(TAG, "bench: no file loaded in this session");
        return;
    }
    for (int i = 0; i < runs && s_run; i++) {
        count_t c = { 0, pending ? 4u * 1024 * 1024 : 0 };
        sg_xftp_sink_t sink = { cnt_begin, cnt_write, cnt_commit, cnt_abort, &c };
        sg_xftp_stats_t st;
        memset(&st, 0, sizeof(st));
        size_t lo0 = heap_caps_get_free_size(MALLOC_CAP_INTERNAL);
        int64_t t0 = esp_timer_get_time();
        int rc = sg_xftp_rx_download_once(h, &sink, &st);
        int64_t ms = (esp_timer_get_time() - t0) / 1000;
        int64_t data_ms = ms - st.ms_connect_max;
        ESP_LOGI(TAG, "bench %d/%d: %llu bytes %s in %lld ms (connecting %lu ms; %u KB/s overall, %u KB/s after "
                 "connecting), %lu chunk(s); internal RAM %u KB before, lowest ever %u KB", i + 1, runs,
                 (unsigned long long)c.n, rc == 0 || (pending && rc == SG_XFTP_ERR_SINK) ? "loaded" :
                 sg_xftp_strerror(rc), (long long)ms,
                 (unsigned long)st.ms_connect_max, ms > 0 ? (unsigned)(c.n * 1000 / 1024 / (uint64_t)ms) : 0,
                 data_ms > 0 ? (unsigned)(c.n * 1000 / 1024 / (uint64_t)data_ms) : 0, (unsigned long)st.chunks,
                 (unsigned)(lo0 / 1024), (unsigned)(heap_caps_get_minimum_free_size(MALLOC_CAP_INTERNAL) / 1024));
        vTaskDelay(pdMS_TO_TICKS(3000));    /* the server closes the cut connection first */
    }
    sodium_memzero(id, sizeof(id));
}

static volatile bool s_bench_pending;

/* "files sha": the SHA-256 of the last file loaded into the store, read
 * back through the store (its first 8 bytes; a test compares them with
 * the file it sent) */
static void test_sha(void)
{
    lock();
    int slot = s_last_slot;
    char id[SG_XFTP_MSGID_MAX + 1];
    snprintf(id, sizeof(id), "%s", s_last_id);
    unlock();
    uint8_t *buf = NULL;
    size_t len = 0;
    if (slot < 0 || sg_files_chat_load(slot, id, 64u * 1024 * 1024, &buf, &len) != SG_FILES_OK) {
        ESP_LOGW(TAG, "sha: no stored file loaded in this session");
        return;
    }
    uint8_t h[crypto_hash_sha256_BYTES];
    crypto_hash_sha256(h, buf, len);
    sg_files_free(buf, len);
    ESP_LOGI(TAG, "sha: %u bytes read back from the store, sha256 %02x%02x%02x%02x%02x%02x%02x%02x", (unsigned)len,
             h[0], h[1], h[2], h[3], h[4], h[5], h[6], h[7]);
}

/* "files keep" / "files scan": 48 bytes of a decoded picture's pixels
 * kept outside the scanned RAM; after a lock "files scan" looks for them
 * in every heap and the static data */
#include "esp_attr.h"
#include "esp_memory_utils.h"
#include <dirent.h>
#include <sys/stat.h>
#define TEST_DATA_DIR "/sdcard/simplego/data"     /* SG_PROFILE_DATA_DIR of the core */
#include "multi_heap.h"
RTC_NOINIT_ATTR static uint8_t s_test_px[48];
RTC_NOINIT_ATTR static uint32_t s_test_px_magic;

static void test_keep(void)
{
    lock();
    pic_t *best = NULL;
    for (int i = 0; s_pic && i < PIC_MAX; i++) {
        if (s_pic[i].used && s_pic[i].state == P4_PIC_READY && (!best || s_pic[i].img.len > best->img.len))
            best = &s_pic[i];
    }
    if (best) {
        /* a row in the middle, from its first third */
        const uint8_t *row = best->img.pixels + (size_t)best->img.stride * (best->img.height / 2);
        memcpy(s_test_px, row + best->img.stride / 3, sizeof(s_test_px));
        s_test_px_magic = 0x50495831u;
        ESP_LOGI(TAG, "keep: 48 pixel bytes of a %ux%u picture kept", best->img.width, best->img.height);
    } else {
        ESP_LOGW(TAG, "keep: no decoded picture");
    }
    unlock();
}

typedef struct {
    intptr_t start[24], end[24];
    int n;
} scan_heaps_t;

static bool scan_heap_cb(walker_heap_into_t hi, walker_block_info_t bi, void *user)
{
    (void)bi;
    scan_heaps_t *h = user;
    if (h->n > 0 && h->start[h->n - 1] == hi.start) return true;
    if (h->n < 24) {
        h->start[h->n] = hi.start;
        h->end[h->n] = hi.end;
        h->n++;
    }
    return true;
}

static int scan_for(const uint8_t *a, const uint8_t *b, const uint8_t *pat, size_t n)
{
    int hits = 0;
    for (const uint8_t *p = a; p + n <= b; p++) {
        if (*p == pat[0] && memcmp(p, pat, n) == 0) hits++;
    }
    return hits;
}

static void test_scan(void)
{
    if (s_test_px_magic != 0x50495831u) {
        ESP_LOGW(TAG, "scan: nothing kept (files keep first)");
        return;
    }
    extern int _data_start, _data_end, _bss_start, _bss_end;
    static scan_heaps_t h;
    memset(&h, 0, sizeof(h));
    heap_caps_walk_all(scan_heap_cb, &h);
    int hits = 0;
    size_t bytes = 0;
    for (int i = 0; i < h.n; i++) {
        hits += scan_for((const uint8_t *)h.start[i], (const uint8_t *)h.end[i], s_test_px, sizeof(s_test_px));
        bytes += h.end[i] - h.start[i];
    }
    hits += scan_for((const uint8_t *)&_data_start, (const uint8_t *)&_data_end, s_test_px, sizeof(s_test_px));
    hits += scan_for((const uint8_t *)&_bss_start, (const uint8_t *)&_bss_end, s_test_px, sizeof(s_test_px));
    ESP_LOGW(TAG, "scan: the kept pixels found %d times in %d heaps (%u KB) and the static data", hits, h.n,
             (unsigned)(bytes / 1024));
}

#endif

/* A decode works in the shared block; a picture whose coefficients do not
 * fit takes the rest from the PSRAM heap, only for the decode (sg_image
 * gives it all back before it returns), as long as DECODE_PSRAM_KEEP stays
 * free for everything else. An unlock's Argon2id reclaims the block: the
 * decode stops and gives back its heap part too. Still not enough: the
 * decoder takes the next smaller DCT scale (img.reduced). */
#define DECODE_PSRAM_KEEP (4u * 1024 * 1024)
#define DECODE_HEAP_MAX (8u * 1024 * 1024)

static sg_image_limits_t decode_limits(uint8_t *block, size_t *used)
{
    size_t free_ps = heap_caps_get_free_size(MALLOC_CAP_SPIRAM);
    size_t extra = free_ps > DECODE_PSRAM_KEEP ? free_ps - DECODE_PSRAM_KEEP : 0;
    if (extra > DECODE_HEAP_MAX) extra = DECODE_HEAP_MAX;
    sg_image_limits_t lim = { .bg_rgb = 0xFFFFFF, .pool = block, .pool_size = sg_mem_arena_size(),
                              .pool_used = used, .heap_extra = extra,
                              .mem_budget = sg_mem_arena_size() + extra + 2u * 1024 * 1024 };
    return lim;
}

#if CONFIG_SIMPLEGO_TEST_SERIAL_BY_DEVICE
/* "files pics": every photo of the vault, as the viewer would decode it
 * now: its size, kind, coefficient buffer, the result, the block used,
 * the free PSRAM (no names) */
static void diag_pic(uint32_t item, int idx)
{
    uint8_t *buf = NULL;
    size_t len = 0;
    if (sg_files_load(item, LOAD_MAX, &buf, &len) != SG_FILES_OK) {
        ESP_LOGW(TAG, "pics: #%d not readable", idx);
        return;
    }
    sg_image_info_t in;
    int prc = sg_image_probe(buf, len, &in);
    size_t ps_free = heap_caps_get_free_size(MALLOC_CAP_SPIRAM);
    size_t ps_big = heap_caps_get_largest_free_block(MALLOC_CAP_SPIRAM);
    sg_image_t img;
    memset(&img, 0, sizeof(img));
    size_t used = 0;
    int rc = -100;
    int64_t t0 = esp_timer_get_time();
    uint8_t *block = sg_mem_arena_take(SG_ARENA_DECODE, ARENA_WAIT_MS);
    if (block) {
        sg_image_limits_t lim = decode_limits(block, &used);
        rc = sg_image_decode_ex(buf, len, P4_PIC_VIEWER_W, P4_PIC_VIEWER_H, SG_IMAGE_FIT, SG_IMAGE_BGR888, &lim, &img);
        sg_mem_arena_give(SG_ARENA_DECODE, used);
    }
    int64_t ms = (esp_timer_get_time() - t0) / 1000;
    ESP_LOGI(TAG, "pics: #%d: %u bytes, %s %s %ux%u, orientation %u, coefficients %u KB whole; viewer: %s %ux%u "
             "(1/%u%s) in %lld ms, coefficients %u KB, block %u of %u KB, %u KB from the heap past it; PSRAM free "
             "%u KB (largest %u KB), at the lowest %u KB",
             idx, (unsigned)len, prc ? sg_image_strerror(prc) : in.format == SG_IMAGE_SRC_PNG ? "PNG" : "JPEG",
             in.progressive ? "progressive" : "baseline", in.width, in.height, in.orientation,
             (unsigned)(in.coef_bytes / 1024), block ? sg_image_strerror(rc) : "no block", img.width, img.height,
             img.scale_denom ? img.scale_denom : 1, img.reduced ? ", reduced" : "", (long long)ms,
             (unsigned)(img.coef_bytes / 1024), (unsigned)(used / 1024), (unsigned)(sg_mem_arena_size() / 1024),
             (unsigned)(img.heap_peak / 1024), (unsigned)(ps_free / 1024), (unsigned)(ps_big / 1024),
             (unsigned)((ps_free - img.heap_peak - img.len) / 1024));
    sg_image_free(&img);
    sg_files_free(buf, len);
}

static int diag_walk(uint32_t parent, int idx, int depth)
{
    if (depth > SG_FILES_DEPTH_MAX) return idx;
    sg_files_node_t *n = heap_caps_calloc(128, sizeof(*n), MALLOC_CAP_SPIRAM);
    if (!n) return idx;
    int k = sg_files_list(SG_AREA_PHOTOS, parent, n, 128);
    for (int i = 0; i < k && i < 128; i++) {
        if (n[i].folder) idx = diag_walk(n[i].id, idx, depth + 1);
        else if (n[i].kind == SG_XFTP_KIND_VIDEO) ESP_LOGI(TAG, "pics: #%d is a video (its preview is shown)", idx++);
        else diag_pic(n[i].id, idx++);
    }
    sodium_memzero(n, 128 * sizeof(*n));
    heap_caps_free(n);
    return idx;
}

/* "files fill AREA N": an own folder "T100" in AREA filled with copies of
 * the area's items up to N (a copy shares the stored file: nothing more on
 * the card); "files unfill AREA": that folder goes (addendum 3: the views
 * with 100 entries). Counts only in the log. */
static int fill_collect(int area, uint32_t parent, uint32_t *ids, int n, int cap, int depth)
{
    if (depth > SG_FILES_DEPTH_MAX) return n;
    sg_files_node_t *v = heap_caps_calloc(128, sizeof(*v), MALLOC_CAP_SPIRAM);
    if (!v) return n;
    int k = sg_files_list((sg_area_t)area, parent, v, 128);
    for (int i = 0; i < k && i < 128 && n < cap; i++) {
        if (v[i].folder) {
            if (strcmp(v[i].name, "T100") != 0) n = fill_collect(area, v[i].id, ids, n, cap, depth + 1);
        } else {
            ids[n++] = v[i].id;
        }
    }
    sodium_memzero(v, 128 * sizeof(*v));
    heap_caps_free(v);
    return n;
}

static uint32_t fill_folder(int area)
{
    sg_files_node_t *v = heap_caps_calloc(128, sizeof(*v), MALLOC_CAP_SPIRAM);
    uint32_t id = 0;
    int k = v ? sg_files_list((sg_area_t)area, 0, v, 128) : 0;
    for (int i = 0; i < k && i < 128 && !id; i++) {
        if (v[i].folder && strcmp(v[i].name, "T100") == 0) id = v[i].id;
    }
    if (v) heap_caps_free(v);
    return id;
}

static void test_fill(int area, int want)
{
    uint32_t src[64];
    int ns = fill_collect(area, 0, src, 0, 64, 0);
    uint32_t f = fill_folder(area);
    if (!f && sg_files_folder_new((sg_area_t)area, 0, "T100", &f) != SG_FILES_OK) f = 0;
    if (!ns || !f) {
        ESP_LOGW(TAG, "fill: %d item(s) to copy, folder %s", ns, f ? "there" : "not made");
        return;
    }
    int64_t t0 = esp_timer_get_time();
    int have = sg_files_count_in(f), made = 0;
    for (int i = 0; have < want && i < want * 2; i++) {
        uint32_t c = 0;
        if (sg_files_copy(src[i % ns], f, &c) == SG_FILES_OK) {
            have++;
            made++;
        }
    }
    ESP_LOGI(TAG, "fill: %d copies made, %d in the test folder, %lld ms", made, have,
             (long long)((esp_timer_get_time() - t0) / 1000));
}

/* Phone 18s: "files sendtest K S": the K-th newest vault item made ready
 * for contact slot S (its rule) and streamed out as it would be sent, into
 * RAM only: the plan, the neutral name, what goes, the bytes, the time, the
 * PSRAM it took; for a cleaned file up to 32 MB the result is read again
 * (no details left) and its content hash compared with the original's. */
typedef struct {
    crypto_hash_sha256_state h;
    uint64_t n;
    size_t psram0, psram_min;
    uint8_t *keep;
    size_t cap;
} st_sink_t;

static int st_write(void *ctx, const uint8_t *d, size_t n)
{
    st_sink_t *s = ctx;
    crypto_hash_sha256_update(&s->h, d, n);
    if (s->keep) {
        if (s->n + n > s->cap) return -1;
        memcpy(s->keep + s->n, d, n);
    }
    s->n += n;
    size_t f = heap_caps_get_free_size(MALLOC_CAP_SPIRAM);
    if (f < s->psram_min) s->psram_min = f;
    return 0;
}

static void test_send(int k, int slot)
{
    /* Phone 24d: the list on the heap (16 nodes with names of SG_FILES_NAME_MAX) */
    sg_files_node_t *v = heap_caps_malloc(16 * sizeof(*v), MALLOC_CAP_SPIRAM);
    int n = v ? sg_files_recent(v, 16) : 0;
    uint32_t id = k >= 0 && k < n && k < 16 ? v[k].id : 0;
    free(v);
    if (!id) {
        ESP_LOGW(TAG, "sendtest: no item %d (%d recent)", k, n);
        return;
    }
    bool strip = sg_send_strip_for(slot);
    int64_t t0 = esp_timer_get_time();
    size_t p0 = heap_caps_get_free_size(MALLOC_CAP_SPIRAM);
    sg_send_info_t si;
    int rc = sg_files_send_prepare(id, strip, (int64_t)time(NULL), &si);
    int64_t t1 = esp_timer_get_time();
    if (rc != SG_FILES_OK) {
        ESP_LOGW(TAG, "sendtest: prepare %d", rc);
        return;
    }
    st_sink_t sk = { .psram0 = p0, .psram_min = p0 };
    crypto_hash_sha256_init(&sk.h);
    bool verify = si.plan == SG_SEND_CLEAN && si.size <= (32u << 20);
    if (verify) {
        sk.cap = (size_t)si.size + 65536;
        sk.keep = heap_caps_malloc(sk.cap, MALLOC_CAP_SPIRAM);
        if (!sk.keep) verify = false;
        p0 = sk.psram0 = sk.psram_min = heap_caps_get_free_size(MALLOC_CAP_SPIRAM);
    }
    sg_meta_out_t o = { st_write, &sk };
    uint64_t sent = 0;
    rc = sg_files_send_stream(&si, &o, &sent);
    int64_t t2 = esp_timer_get_time();
    uint8_t h[32];
    crypto_hash_sha256_final(&sk.h, h);
    /* the neutral name is safe to log; an original name is not */
    // log-ok: the neutral name (type and time of sending), never the original's
    ESP_LOGI(TAG, "sendtest: slot %d %s, plan %d, name %s, categories 0x%02x, %llu -> %llu bytes, rc %d, "
             "prepare %lld ms, stream %lld ms, PSRAM peak %u KB, sha256 %02x%02x%02x%02x",
             slot, strip ? "cleaned" : "kept", si.plan, si.plan == SG_SEND_ORIGINAL ? "(the original's)" : si.name,
             si.categories, (unsigned long long)si.size, (unsigned long long)sent, rc,
             (long long)(t1 - t0) / 1000, (long long)(t2 - t1) / 1000, (unsigned)((p0 - sk.psram_min) / 1024),
             h[0], h[1], h[2], h[3]);
    if (verify && rc == SG_FILES_OK) {
        sg_meta_t *m = heap_caps_calloc(1, sizeof(*m), MALLOC_CAP_SPIRAM);
        sg_meta_src_t src;
        sg_meta_mem_t mm;
        sg_meta_src_mem(&src, &mm, sk.keep, (size_t)sk.n);
        int left = -1;
        if (m && sg_meta_read((sg_ftype_t)si.ftype, &src, m) == SG_META_OK) {
            left = 0;
            for (int i = 0; i < m->n; i++) left += m->items[i].field != SG_MF_ORIENTATION;
        }
        uint8_t h1[32] = { 0 }, h2[32] = { 0 };
        int hr = sg_meta_content_hash((sg_ftype_t)si.ftype, &src, h2);
        /* the original's content hash: streamed as it is into the same RAM */
        sg_send_info_t so = si;
        so.plan = SG_SEND_ORIGINAL;
        sk.n = 0;
        crypto_hash_sha256_init(&sk.h);
        if (!hr && sg_files_send_stream(&so, &o, NULL) == SG_FILES_OK) {
            sg_meta_src_mem(&src, &mm, sk.keep, (size_t)sk.n);
            hr = sg_meta_content_hash((sg_ftype_t)si.ftype, &src, h1);
        } else {
            hr = -1;
        }
        ESP_LOGI(TAG, "sendtest: read again: %d detail(s) left, orientation %d, content %s", left,
                 m ? m->orientation : 0, hr ? "not compared" : memcmp(h1, h2, 32) ? "DIFFERENT" : "identical");
        if (m) {
            sodium_memzero(m, sizeof(*m));
            heap_caps_free(m);
        }
    }
    if (sk.keep) {
        sodium_memzero(sk.keep, sk.cap);
        heap_caps_free(sk.keep);
    }
}

/* Phone 19t: "files drop SLOT": every received file of contact SLOT that is
 * not loaded and not loading goes, as the chat's delete does
 * (p4_files_remove: the store's entry and the description). Counts only. */
static void test_drop(int slot)
{
    int n = 0, busy = 0;
    for (int h = 0; h < SG_XFTP_RX_MAX; h++) {
        sg_xftp_rx_info_t info;
        if (sg_xftp_rx_info(h, &info) != 0 || info.contact != slot) continue;
        if (info.state == SG_XFTP_RX_LOADING || info.state == SG_XFTP_RX_DONE) {
            busy++;
            continue;
        }
        char id[SG_XFTP_MSGID_MAX + 1];
        snprintf(id, sizeof(id), "%s", info.msg_id);
        if (p4_files_remove(slot, id) == 0) n++;
        else busy++;
    }
    ESP_LOGI(TAG, "drop: %d waiting file(s) of contact %d removed, %d kept", n, slot, busy);
}

/* Phone 24d: "files sendreal S": the vault item of the last file loaded
 * into the store in this session (as "files sha") sent to the contact in
 * slot S as the send sheet sends it (the rule in effect, "Send anyway" for
 * one that cannot be cleaned), on a task of its own; the plan and the mark
 * logged, never a name */
static void sendreal_run(void *arg)
{
    int slot = (int)(intptr_t)arg;
    lock();
    int from = s_last_slot;
    char mid[SG_XFTP_MSGID_MAX + 1];
    snprintf(mid, sizeof(mid), "%s", s_last_id);
    unlock();
    sg_files_chat_t c;
    uint32_t id = 0;
    if (from >= 0 && sg_files_chat_get(from, mid, &c) == SG_FILES_OK && c.state == SG_FILES_CHAT_STORED) id = c.item;
    if (!id) {
        ESP_LOGW(TAG, "sendreal: no stored file loaded in this session");
        return;
    }
    static p4_prep_t prep;
    int got = 0;
    if (!p4_send_prepare(slot, &id, 1)) {
        ESP_LOGW(TAG, "sendreal: busy");
        return;
    }
    bool done = false;
    for (int t = 0; t < 600 && !(done = p4_send_prepared(&prep, &got)); t++) vTaskDelay(pdMS_TO_TICKS(100));
    if (!done || got != 1 || prep.rc != SG_FILES_OK) {
        ESP_LOGW(TAG, "sendreal: not prepared (rc %d)", done ? prep.rc : -1);
        return;
    }
    char oid[SG_OUTFILE_ID_MAX];
    int rc = sg_outfile_submit(slot, id, &prep.info, true, 0, oid);
    p4_send_wake();
    ESP_LOGI(TAG, "sendreal: to [%d]: plan %d, categories 0x%02x, mark %d, submit rc %d", slot, prep.info.plan,
             prep.info.categories, prep.info.mark, rc);
}

/* Phone 18s: "files strip global on|off", "files strip S inherit|on|off",
 * "files strip show S" */
static bool test_strip(const char *s)
{
    int slot;
    char w[16] = "";
    if (sscanf(s, "global %15s", w) == 1) {
        int rc = sg_send_set_strip_global(strcmp(w, "on") == 0);
        ESP_LOGI(TAG, "strip: global %s (rc %d)", sg_send_strip_global() ? "on" : "off", rc);
    } else if (sscanf(s, "show %d", &slot) == 1) {
        ESP_LOGI(TAG, "strip: global %s, contact [%d] choice %d, in effect %s",
                 sg_send_strip_global() ? "on" : "off", slot, sg_send_contact_override(slot),
                 sg_send_strip_for(slot) ? "cleaned" : "kept");
    } else if (sscanf(s, "%d %15s", &slot, w) == 2) {
        uint8_t v = strcmp(w, "on") == 0 ? SG_STRIP_ON : strcmp(w, "off") == 0 ? SG_STRIP_OFF : SG_STRIP_INHERIT;
        int rc = sg_send_set_contact_override(slot, v);
        ESP_LOGI(TAG, "strip: contact [%d] choice %d (rc %d), in effect %s", slot, sg_send_contact_override(slot), rc,
                 sg_send_strip_for(slot) ? "cleaned" : "kept");
    } else {
        return false;
    }
    return true;
}

/* Phone 24e: the core's test hooks (test builds) */
int sg_files_test_lose(int n);
int sg_files_test_damage(void);

bool p4_files_test_line(const char *line)
{
    int fa = 0, fn = 0;
    /* Phone 24e: "files lose N" (N stored files leave the index, stay on the card and in the ledger),
     * "files damage" (the index damaged and opened again: a new one, recovery due), "files recover",
     * "files recstop", "files recstate" */
    if (sscanf(line, "files lose %d", &fn) == 1 && fn > 0 && fn <= 64) {
        ESP_LOGI(TAG, "lose: %d stored file(s) left the index", sg_files_test_lose(fn));
        changed();
        return true;
    }
    /* Phone 24f: "files servers N": see s_srv_extra */
    if (sscanf(line, "files servers %d", &fn) == 1 && fn >= 0 && fn <= 3) {
        s_srv_extra = fn;
        ESP_LOGI(TAG, "servers: files not loaded yet look as on %d unknown server(s)%s", fn ? fn + 1 : 0,
                 fn ? "" : " (off)");
        return true;
    }
    if (strcmp(line, "files damage") == 0) {
        int rc = sg_files_test_damage();
        ESP_LOGI(TAG, "damage: index opened again (rc %d), recovery %s", rc, sg_files_recover_due() ? "due" : "not due");
        changed();
        return true;
    }
    if (strcmp(line, "files recover") == 0) {
        ESP_LOGI(TAG, "recover: %s", p4_files_recover_start() ? "started" : "busy");
        return true;
    }
    if (strcmp(line, "files recstop") == 0) {
        p4_files_recover_stop();
        return true;
    }
    if (strcmp(line, "files recstate") == 0) {
        p4_recover_t r;
        p4_files_recover_get(&r);
        ESP_LOGI(TAG, "recstate: state %d, %d of %d checked, %d back, automatic %d, seq %u, due %d", r.state, r.checked,
                 r.total, r.recovered, r.automatic, (unsigned)r.seq, sg_files_recover_due());
        return true;
    }
    if (sscanf(line, "files fill %d %d", &fa, &fn) == 2 && fa >= 0 && fa < SG_AREA_COUNT && fn > 0 && fn <= 200) {
        test_fill(fa, fn);
    } else if (sscanf(line, "files unfill %d", &fa) == 1 && fa >= 0 && fa < SG_AREA_COUNT) {
        uint32_t f = fill_folder(fa);
        ESP_LOGI(TAG, "unfill: %s", !f ? "no test folder" : sg_files_delete(f) == SG_FILES_OK ? "gone" : "failed");
    } else if (strcmp(line, "files pics") == 0) {
        int n = diag_walk(0, 0, 0);
        ESP_LOGI(TAG, "pics: %d photo(s) in the vault", n);
    } else if (sscanf(line, "files drop %d", &fa) == 1) test_drop(fa);
    else if (strcmp(line, "files servers") == 0) sg_xftp_rx_log_servers(tor_mode());
    /* the newest approval goes (a test starts again from an unknown server) */
    else if (strcmp(line, "files untrust") == 0) ESP_LOGI(TAG, "untrust: %d", sg_xftp_trusted_remove(0));
    else if (sscanf(line, "files sendtest %d %d", &fa, &fn) == 2) test_send(fa, fn);
    else if (sscanf(line, "files sendreal %d", &fa) == 1 && fa >= 0 && fa < 256) {
        bool ok = ui_work(sendreal_run, NULL, (void *)(intptr_t)fa);
        ESP_LOGI(TAG, "sendreal%s", ok ? "" : ": busy");
    }
    else if (strncmp(line, "files strip ", 12) == 0) return test_strip(line + 12);
    else if (strcmp(line, "files fail") == 0) {
        s_fail_next = true;     /* Phone 24c: test builds only */
        ESP_LOGI(TAG, "the next download will fail");
    }
    else if (strcmp(line, "files sha") == 0) test_sha();
    else if (strcmp(line, "files keep") == 0) test_keep();
    else if (strcmp(line, "files scan") == 0) test_scan();
    else if (strcmp(line, "files count") == 0) {
        /* the profile directory's files and bytes (both profiles share it) */
        DIR *d = opendir(TEST_DATA_DIR);
        int n = 0;
        long bytes = 0;
        struct dirent *de;
        while (d && (de = readdir(d))) {
            char path[300];
            struct stat st;
            snprintf(path, sizeof(path), "%s/%s", TEST_DATA_DIR, de->d_name);
            if (stat(path, &st) == 0 && S_ISREG(st.st_mode)) {
                n++;
                bytes += (long)st.st_size;
            }
        }
        if (d) closedir(d);
        ESP_LOGI(TAG, "count: %d file(s), %ld bytes on the card", n, bytes);
    } else if (strcmp(line, "files nocard") == 0) {
        /* as if the card were gone: the store closes (until "files card") */
        sg_files_close();
        ESP_LOGW(TAG, "nocard: the store is closed");
    } else if (strcmp(line, "files card") == 0) {
        ESP_LOGW(TAG, "card: the store %s", sg_files_open() == SG_FILES_OK ? "is open" : "did not open");
    } else return false;
    return true;
}

void p4_files_bench(int runs, bool pending)
{
    s_bench_pending = pending;
    s_bench = runs < 1 ? 1 : runs > 20 ? 20 : runs;
    if (s_dl_task) xTaskNotifyGive(s_dl_task);
}
#endif

/* addendum 4: the marks of stored files not read yet (counts only) */
static void marks(void)
{
    int k, first = -1;
    int64_t t0 = esp_timer_get_time();
    while (s_run && (k = sg_files_mark_pending(4)) > 0) {
        if (first < 0) first = k;
        changed();
        vTaskDelay(pdMS_TO_TICKS(5));
    }
    if (first > 0)
        ESP_LOGI(TAG, "marks: %d stored file(s) read for their details in %lld ms", first,
                 (long long)((esp_timer_get_time() - t0) / 1000));
}

/* ---- Phone 24e: recovery of lost files ---- */

static bool rec_stop(void *ctx)
{
    (void)ctx;
    vTaskDelay(1);                      /* a low pace: the card and the UI come first */
    return !s_run || s_rec_stop;
}

static void rec_progress(const sg_files_recover_t *p, void *ctx)
{
    (void)ctx;
    lock();
    s_rec.total = p->total;
    s_rec.checked = p->checked;
    s_rec.recovered = p->recovered;
    unlock();
    changed();
}

static void recover_run(bool automatic)
{
    s_rec_stop = false;
    lock();
    s_rec.state = P4_REC_RUNNING;
    s_rec.automatic = automatic;
    s_rec.total = -1;
    s_rec.checked = s_rec.recovered = 0;
    unlock();
    int64_t t0 = esp_timer_get_time();
    sg_files_recover_t st;
    int rc = sg_files_recover(ui_str(S_REC_FOLDER), rec_stop, rec_progress, NULL, &st);
    lock();
    s_rec.state = rc == SG_FILES_OK ? P4_REC_DONE : rc == SG_FILES_ERR_CANCELLED ? P4_REC_STOPPED : P4_REC_FAILED;
    s_rec.total = st.total;
    s_rec.checked = st.checked;
    s_rec.recovered = st.recovered;
    s_rec.seq++;
    unlock();
    ESP_LOGI(TAG, "recover%s: %d of %d back in %lld ms (rc %d)", automatic ? " (after the unlock)" : "", st.recovered,
             st.total, (long long)((esp_timer_get_time() - t0) / 1000), rc);
    changed();
    if (st.recovered > 0) marks();      /* their marks, as for a received file */
}

bool p4_files_recover_start(void)
{
    if (!s_mx || !s_dl_task) return false;
    lock();
    bool busy = s_rec.state == P4_REC_RUNNING || s_rec_req;
    if (!busy) {
        s_rec_req = true;
        s_rec.state = P4_REC_RUNNING;   /* shown at once */
        s_rec.automatic = false;
        s_rec.total = -1;
        s_rec.checked = s_rec.recovered = 0;
    }
    unlock();
    if (!busy) xTaskNotifyGive(s_dl_task);
    return !busy;
}

void p4_files_recover_stop(void)
{
    s_rec_stop = true;
}

void p4_files_recover_get(p4_recover_t *out)
{
    memset(out, 0, sizeof(*out));
    if (!s_mx) return;
    lock();
    *out = s_rec;
    unlock();
}

static void dl_task(void *arg)
{
    (void)arg;
    restore_all();
    /* addendum 4: stored files from before their type was read go where
     * their bytes say (once; counts only) */
    int moved = 0, typed = -1, k;
    while (s_run && (k = sg_files_classify(16, &moved)) > 0) {
        if (typed < 0) typed = k;
        vTaskDelay(pdMS_TO_TICKS(5));
    }
    if (typed > 0) ESP_LOGI(TAG, "classify: %d stored file(s) typed by their bytes, %d item(s) moved", typed, moved);
    marks();
    /* Phone 24e: the index was started anew (here or by an older firmware):
     * what the ledger lists comes back by itself, once the unlock is done
     * (it never takes time from the unlock itself) */
    if (s_run && sg_files_recover_due()) {
        for (int i = 0; i < 300 && s_run && !ui_lock_is_open(); i++) vTaskDelay(pdMS_TO_TICKS(100));
        for (int i = 0; i < 10 && s_run; i++) vTaskDelay(pdMS_TO_TICKS(100));
        if (s_run) recover_run(true);
    }
    while (s_run) {
        ulTaskNotifyTake(pdTRUE, pdMS_TO_TICKS(1000));
        if (s_run && s_rec_req) {
            s_rec_req = false;
            recover_run(false);
        }
#if CONFIG_SIMPLEGO_TEST_SERIAL_BY_DEVICE
        if (s_bench > 0) {
            int n = s_bench;
            s_bench = 0;
            bench(n, s_bench_pending);
        }
#endif
        while (s_run) {
            int slot;
            char id[SG_XFTP_MSGID_MAX + 1];
            p4_load_t how;
            if (!next_queued(&slot, id, &how)) break;
            if (!p4_wifi_is_up()) break;    /* waits for the network, queued */
            ui_images_trim_from_task(50);   /* room for the chunks (Phone 19f) */
            load_one(slot, id, how);
            sodium_memzero(id, sizeof(id));
            marks();        /* the new file's mark (and, if chosen, its details removed) */
        }
    }
    ui_stack_wipe();
    xSemaphoreGive(s_dl_gone);
    vTaskDeleteWithCaps(NULL);
}

/* ======================================================================
 * pictures
 * ====================================================================*/

static pic_t *pic_by_handle(int handle)
{
    if (!s_pic || handle <= 0) return NULL;
    for (int i = 0; i < PIC_MAX; i++) {
        if (s_pic[i].used && s_pic[i].handle == (uint32_t)handle) return &s_pic[i];
    }
    return NULL;
}

/* ---- the sharper picture lives in the shared block (addendum 3) ----
 * Decoded in the block with its pixels at the block's top end, then kept
 * there while the viewer zooms (no heap: in a chat full of pictures the
 * heap had no room for it). Whoever needs the block (a page change, an
 * unlock's Argon2id) gets it at once: the picture is zeroed and dropped,
 * the viewer falls back to its own. */
#define HD_MAX      (3u * 1024 * 1024)
static uint8_t *s_hd_px;
static size_t s_hd_n, s_hd_dirty;
static bool s_hd_holds;                 /* the block is held for it */

static void *hd_take(void *ctx, size_t n)
{
    uint8_t *base = ctx;
    size_t sz = sg_mem_arena_size();
    if (!base || n > HD_MAX || n > sz) return NULL;
    s_hd_px = base + ((sz - n) & ~(size_t)127);
    s_hd_n = n;
    return s_hd_px;
}

static void hd_give(void *ctx, void *p, size_t n)
{
    (void)ctx;
    if (p) sodium_memzero(p, n);
}

static sg_image_out_alloc_t s_hd_alloc = { .take = hd_take, .give = hd_give };

/* the block back (the picture's pixels zeroed already), under the lock */
static void hd_release_block(void)
{
    if (!s_hd_holds) return;
    s_hd_holds = false;
    s_hd_px = NULL;
    sg_mem_arena_give(SG_ARENA_DECODE, s_hd_dirty);
}

static void pic_clear(pic_t *p)
{
    bool hd = p->which == P4_PIC_VIEWER_HD && p->img.out_alloc == &s_hd_alloc;
    sg_image_free(&p->img);
    if (hd) hd_release_block();
    memset(p, 0, sizeof(*p));
}

/* someone needs the block: the sharper picture goes at once (its entry
 * stays, not ready, so the viewer lets go of it) */
static void hd_drop(void)
{
    for (int i = 0; s_pic && i < PIC_MAX; i++) {
        pic_t *p = &s_pic[i];
        if (p->used && p->which == P4_PIC_VIEWER_HD && p->img.out_alloc == &s_hd_alloc) {
            sg_image_free(&p->img);
            memset(&p->dsc, 0, sizeof(p->dsc));
            p->state = P4_PIC_BAD;
        }
    }
    hd_release_block();
}

static int s_slot_open;                 /* conversations open (p4_files_slots_open) */
static const sg_image_out_alloc_t SLOT_ALLOC;

#define PIC_GRACE_US    (2000 * 1000)   /* a conversation drawn again takes its pictures back */

/* released pictures whose grace is over go (and all of them if force) */
static void pic_expire(bool force)
{
    int64_t now = esp_timer_get_time();
    for (int i = 0; s_pic && i < PIC_MAX; i++) {
        pic_t *p = &s_pic[i];
        if (p->used && !p->refs && !p->busy && (force || p->idle_until <= now)) pic_clear(p);
    }
}

static int pic_get(int slot, const char *msg_id, uint32_t item, p4_pic_t which)
{
    lock();
    pic_t *p = NULL;
    for (int i = 0; i < PIC_MAX; i++) {
        pic_t *c = &s_pic[i];
        if (c->used && c->slot == slot && c->which == which && c->item == item && strcmp(c->id, msg_id) == 0) {
            p = c;
            break;
        }
    }
    pic_expire(false);
    if (!p) {
        for (int i = 0; i < PIC_MAX && !p; i++) {
            if (!s_pic[i].used) p = &s_pic[i];
        }
        if (!p) {
            /* full: the released ones go first */
            pic_expire(true);
            for (int i = 0; i < PIC_MAX && !p; i++) {
                if (!s_pic[i].used) p = &s_pic[i];
            }
        }
        if (p) {
            p->used = true;
            p->slot = (int8_t)slot;
            snprintf(p->id, sizeof(p->id), "%s", msg_id);
            p->item = item;
            p->which = which;
            p->state = P4_PIC_WAIT;
            if (++s_handles == 0) s_handles = 1;
            p->handle = s_handles;
            if (s_img_task) xTaskNotifyGive(s_img_task);
        }
    }
    int h = 0;
    if (p) {
        p->refs++;
        h = (int)p->handle;
    }
    unlock();
    return h;
}

int p4_files_pic_get(int slot, const char *msg_id, p4_pic_t which)
{
    if (!s_mx || !s_run || !s_pic || !id_ok(slot, msg_id) || which >= P4_PIC_KINDS) return 0;
    return pic_get(slot, msg_id, 0, which);
}

int p4_files_pic_item(uint32_t item, p4_pic_t which)
{
    if (!s_mx || !s_run || !s_pic || !item || which >= P4_PIC_KINDS) return 0;
    return pic_get(-1, "", item, which);
}

p4_pic_state_t p4_files_pic_state(int handle, const lv_image_dsc_t **img)
{
    if (img) *img = NULL;
    if (!s_mx) return P4_PIC_BAD;
    lock();
    pic_t *p = pic_by_handle(handle);
    p4_pic_state_t st = p ? p->state : P4_PIC_BAD;
    if (p && st == P4_PIC_READY && img) *img = &p->dsc;
    unlock();
    return st;
}

bool p4_files_pic_source(int handle, uint16_t *w, uint16_t *h)
{
    if (!s_mx || !w || !h) return false;
    lock();
    pic_t *p = pic_by_handle(handle);
    bool ok = p && p->state == P4_PIC_READY;
    if (ok) {
        bool turned = p->img.orientation >= 5 && p->img.orientation <= 8;
        *w = turned ? p->img.src_height : p->img.src_width;
        *h = turned ? p->img.src_width : p->img.src_height;
    }
    unlock();
    return ok;
}

void p4_files_pic_release(int handle)
{
    if (!s_mx) return;
    lock();
    pic_t *p = pic_by_handle(handle);
    if (p && p->refs > 0 && --p->refs == 0 && !p->busy) {
        /* a ready picture stays a moment: the list may be drawn again */
        if (p->state == P4_PIC_READY && s_run) p->idle_until = esp_timer_get_time() + PIC_GRACE_US;
        else pic_clear(p);
        if (s_slot_open == 0 && p->used && p->img.out_alloc == &SLOT_ALLOC) {
            pic_clear(p);               /* Phone 19u: no grace with no conversation open (the places go back) */
        }
    }
    unlock();
}

/* the picture task waits a little at each decode step while the screen is
 * touched or just was (a scroll and its throw keep PSRAM's bandwidth:
 * addendum 3, the vault's lists at 60 fps while thumbnails decode) */
static volatile bool s_img_may_pause;    /* the decode running: a vault thumbnail */

static void img_pause(void)
{
    if (s_img_may_pause && lv_display_get_inactive_time(NULL) < 400) vTaskDelay(pdMS_TO_TICKS(8));
}

/* A vault thumbnail's corners rounded into the colour it is shown on (the
 * grid: the page's ground; a row: a card), anti-aliased (4 x 4 samples):
 * the tiles need no clip_corner, which drew a mask layer per tile and held
 * the grid's scroll at 47 fps (addendum 3). BGR888. */
static void round_corners(const sg_image_t *img, int r, uint32_t rgb)
{
    if (!img->pixels || img->width < 2 * r || img->height < 2 * r) return;
    const uint8_t bg[3] = { (uint8_t)(rgb & 0xFF), (uint8_t)((rgb >> 8) & 0xFF), (uint8_t)((rgb >> 16) & 0xFF) };
    int w = img->width, h = img->height;
    for (int y = 0; y < r; y++) {
        for (int x = 0; x < r; x++) {
            int in = 0;
            for (int sy = 0; sy < 4; sy++) {
                for (int sx = 0; sx < 4; sx++) {
                    float dx = r - (x + (sx + 0.5f) / 4), dy = r - (y + (sy + 0.5f) / 4);
                    in += dx * dx + dy * dy <= (float)(r * r);
                }
            }
            if (in == 16) continue;
            int cx[4] = { x, w - 1 - x, x, w - 1 - x }, cy[4] = { y, y, h - 1 - y, h - 1 - y };
            for (int k = 0; k < 4; k++) {
                uint8_t *p = img->pixels + (size_t)cy[k] * img->stride + (size_t)cx[k] * 3;
                for (int c = 0; c < 3; c++) p[c] = (uint8_t)((p[c] * in + bg[c] * (16 - in) + 8) / 16);
            }
        }
    }
}

/* the bytes of a picture to decode (a copy the caller frees) */
static bool pic_data(int slot, const char *id, uint32_t item, p4_pic_t which, uint8_t **buf, size_t *len,
                     bool *store_buf)
{
    *buf = NULL;
    *len = 0;
    *store_buf = false;
    if (slot < 0) {
        /* a vault item: its stored file; a video: the preview its message
         * carried (addendum 3; the video itself is not decoded) */
        sg_files_node_t n;
        if (sg_files_ready() && sg_files_get(item, &n) == SG_FILES_OK && n.kind == SG_XFTP_KIND_VIDEO) {
            if (sg_files_item_preview(item, buf, len) != SG_FILES_OK) return false;
            *store_buf = true;
            return true;
        }
        if (sg_files_ready() && sg_files_load(item, load_max(), buf, len) == SG_FILES_OK) {
            *store_buf = true;
            return true;
        }
        return false;
    }
    if (which == P4_PIC_PREVIEW || which == P4_PIC_CHIP || which == P4_PIC_VIEWPREV) {
        if (sg_files_ready() && sg_files_chat_preview(slot, id, buf, len) == SG_FILES_OK) {
            *store_buf = true;
            return true;
        }
        lock();
        int h = sg_xftp_rx_find(slot, id);
        size_t n = 0;
        const uint8_t *pv = h >= 0 ? sg_xftp_rx_preview(h, &n) : NULL;
        if (pv && n) {
            *buf = heap_caps_malloc(n, MALLOC_CAP_SPIRAM);
            if (*buf) {
                memcpy(*buf, pv, n);
                *len = n;
            }
        }
        unlock();
        return *buf != NULL;
    }
    lock();
    ent_t *e = ent_find(slot, id);
    if (e && e->state == P4_FILE_RAM && e->ram) {
        size_t n = 0;
        const uint8_t *d = sg_xftp_ram_data(e->ram, &n);
        if (d && n) {
            *buf = heap_caps_malloc(n, MALLOC_CAP_SPIRAM);
            if (*buf) {
                memcpy(*buf, d, n);
                *len = n;
            }
        }
    }
    unlock();
    if (*buf) return true;
    if (sg_files_ready() && sg_files_chat_load(slot, id, load_max(), buf, len) == SG_FILES_OK) {
        *store_buf = true;
        return true;
    }
    return false;
}

/* Phone 19u: a picture read into the block stops at its next step when
 * someone asks for the block (any ask: the read runs again later) */
static volatile bool s_read_stop;

static bool read_stop(void *ctx)
{
    (void)ctx;
    return s_read_stop || !s_run;
}

static void arena_asked(bool now)
{
    /* an unlock's Argon2id or a page change needs the block: the decode
     * stops and runs again later; a sharper picture kept in it goes */
    s_read_stop = true;
    if (now) sg_image_cancel_all();
    if (s_hd_holds) {
        lock();
        hd_drop();
        unlock();
    }
}

/* ---- the chat's pictures in a place of their own (addendum 3) ----
 * A chat full of pictures keeps a bubble picture (300 x 200) for every
 * row, and pictures come and go as rows are drawn: in the heap they left
 * it in pieces (4 MB free, the largest 368 KB, so the viewer's picture
 * found no room). They get fixed places in one block; past them, the heap.
 * Phone 19u: the block (2.8 MB) is taken by the first bubble picture and
 * given back once no conversation is open and no picture is in it (the
 * conversation's close, the lock, the Tor start), as the bubble cache does.
 * Every place is zeroed when its picture goes, so the block goes back
 * zeroed. */
#define SLOT_BYTES  ((size_t)P4_PIC_BUBBLE_W * P4_PIC_BUBBLE_H * 3)
#define SLOT_N      16
static uint8_t *s_slots;
static uint32_t s_slot_used;            /* a bit a place */
static int s_slot_peak;
static bool s_slot_nomem;               /* no block this time: logged once */
static uint32_t s_slot_takes;

/* under the lock: the block back once nothing needs it (its places were
 * zeroed one by one as their pictures went) */
static void slots_give_back(void)
{
    if (!s_slots || s_slot_used || s_slot_open > 0) return;
    heap_caps_free(s_slots);
    s_slots = NULL;
    ESP_LOGI(TAG, "bubble picture places given back (%u KB; at most %d in use)",
             (unsigned)(SLOT_N * SLOT_BYTES / 1024), s_slot_peak);
}

/* under the lock: with no conversation open, the released pictures in the
 * places go now (no grace), then the block */
static void slots_trim(void)
{
    if (s_slot_open > 0) return;
    for (int i = 0; s_pic && i < PIC_MAX; i++) {
        pic_t *p = &s_pic[i];
        if (p->used && !p->refs && !p->busy && p->img.out_alloc == &SLOT_ALLOC) pic_clear(p);
    }
    slots_give_back();
}

void p4_files_slots_open(void)
{
    if (!s_mx) return;
    lock();
    s_slot_open++;
    s_slot_nomem = false;
    unlock();
}

void p4_files_slots_close(void)
{
    if (!s_mx) return;
    lock();
    if (s_slot_open > 0) s_slot_open--;
    slots_trim();
    unlock();
}

void p4_files_slots_drop(void)
{
    if (!s_mx) return;
    lock();
    s_slot_open = 0;
    slots_trim();
    unlock();
}

void p4_files_slots_stats(size_t *held, int *used, int *peak, uint32_t *takes)
{
    if (s_mx) lock();
    if (held) *held = s_slots ? (size_t)SLOT_N * SLOT_BYTES : 0;
    if (used) *used = __builtin_popcount(s_slot_used);
    if (peak) *peak = s_slot_peak;
    if (takes) *takes = s_slot_takes;
    if (s_mx) unlock();
}

static void *slot_alloc(void *ctx, size_t n)
{
    (void)ctx;
    if (n != SLOT_BYTES) return NULL;
    void *p = NULL;
    lock();
    if (!s_slots && !s_slot_nomem) {
        int64_t t0 = esp_timer_get_time();
        s_slots = heap_caps_malloc((size_t)SLOT_N * SLOT_BYTES, MALLOC_CAP_SPIRAM);
        if (s_slots) {
            s_slot_takes++;
            ESP_LOGI(TAG, "bubble picture places taken (%u KB) in %lld us",
                     (unsigned)(SLOT_N * SLOT_BYTES / 1024), (long long)(esp_timer_get_time() - t0));
        } else {
            s_slot_nomem = true;
            ESP_LOGW(TAG, "no block for the bubble pictures (largest free %u KB): they come from the heap",
                     (unsigned)(heap_caps_get_largest_free_block(MALLOC_CAP_SPIRAM) / 1024));
        }
    }
    for (int i = 0; s_slots && i < SLOT_N; i++) {
        if (!(s_slot_used & (1u << i))) {
            s_slot_used |= 1u << i;
            p = s_slots + (size_t)i * SLOT_BYTES;
            int k = __builtin_popcount(s_slot_used);
            if (k > s_slot_peak) s_slot_peak = k;
            break;
        }
    }
    unlock();
    return p;
}

static void slot_free(void *ctx, void *p, size_t n)
{
    (void)ctx;
    (void)n;
    if (!p) return;
    lock();
    if (s_slots && (uint8_t *)p >= s_slots) {
        size_t off = (size_t)((uint8_t *)p - s_slots);
        if (off < (size_t)SLOT_N * SLOT_BYTES) {
            sodium_memzero(p, SLOT_BYTES);
            s_slot_used &= ~(1u << (off / SLOT_BYTES));
            slots_give_back();
        }
    }
    unlock();
}

static const sg_image_out_alloc_t SLOT_ALLOC = { .take = slot_alloc, .give = slot_free };

/* the sharper picture for a zoom: twice the viewer's box, else 1.5 times,
 * never past the picture's own size, and only while 4 MB of PSRAM stay
 * free beside it (the 17b memory rule) */
static bool hd_box_of(const sg_image_info_t *info, uint16_t *bw, uint16_t *bh, size_t *bytes);

static bool hd_box(const uint8_t *buf, size_t len, uint16_t *bw, uint16_t *bh, size_t *bytes)
{
    sg_image_info_t in;
    if (sg_image_probe(buf, len, &in) != SG_IMAGE_OK) return false;
    return hd_box_of(&in, bw, bh, bytes);
}

static bool hd_box_of(const sg_image_info_t *info, uint16_t *bw, uint16_t *bh, size_t *bytes)
{
    sg_image_info_t in = *info;
    if (!in.width || !in.height) return false;
    /* twice the viewer's box, never past the picture's own size, at most
     * HD_MAX of the block (the rest is the decode's) */
    float sc = (float)(P4_PIC_VIEWER_W * 2) / in.width;
    if ((float)(P4_PIC_VIEWER_H * 2) / in.height < sc) sc = (float)(P4_PIC_VIEWER_H * 2) / in.height;
    if (sc > 1) sc = 1;
    float area = (float)in.width * in.height * sc * sc * 3;
    if (area > HD_MAX) sc *= sqrtf(HD_MAX / area) * 0.99f;
    uint32_t fw = (uint32_t)(in.width * sc), fh = (uint32_t)(in.height * sc);
    if (fw <= P4_PIC_VIEWER_W && fh <= P4_PIC_VIEWER_H) return false;   /* no sharper than the viewer's */
    *bw = (uint16_t)fw;
    *bh = (uint16_t)fh;
    *bytes = (size_t)fw * fh * 3;
    return true;
}

/* ---- the picture from the store, through the shared block (Phone 19u) ----
 * The viewer's picture is no longer copied into the heap (which needed
 * LOAD_KEEP free beside it and found no room with Tor's region reserved).
 * A JPEG is decoded straight from the store in 32 KB steps
 * (sg_image_decode_reader): the decode has the whole block, the file is
 * never whole in memory. A PNG is read whole into the block's start and
 * decoded in the rest, if that leaves READ_POOL_MIN. Any other picture too
 * large for a copy in the heap now comes the same way. Both stop at their
 * next step when the block is asked for and run again later. */
#define READ_POOL_MIN   (4u * 1024 * 1024)

typedef struct {
    sg_files_reader_t *r;
    bool watch;                 /* the block is held: an ask for it stops the read */
    bool stopped;
    int64_t read_us;
} prd_t;

static int prd_read(void *ctx, uint8_t *buf, size_t cap, size_t *got)
{
    prd_t *x = ctx;
    *got = 0;
    if (x->watch && read_stop(NULL)) {
        x->stopped = true;
        return -1;
    }
    int64_t t = esp_timer_get_time();
    int rc = sg_files_reader_read(x->r, buf, cap, got);
    x->read_us += esp_timer_get_time() - t;
    return rc == SG_FILES_OK ? 0 : -1;
}

static int prd_rewind(void *ctx)
{
    prd_t *x = ctx;
    return sg_files_reader_rewind(x->r) == SG_FILES_OK ? 0 : -1;
}

/* after a decode from the reader: the rest of the file to its verified
 * end (the decoder stops at the picture's end marker) */
static bool prd_end(prd_t *x)
{
    uint8_t rest[256];                  /* on the picture task's stack (PSRAM), not in internal RAM */
    size_t got = 0;
    bool end = false;
    for (int i = 0; i < 64 && !end; i++) {
        if (sg_files_reader_read(x->r, rest, sizeof(rest), &got) != SG_FILES_OK) break;
        end = got == 0;
    }
    sodium_memzero(rest, sizeof(rest));
    return end;                         /* more than a few KB after the picture: refused */
}

/* the size of the stored file a picture is decoded from, 0: none (a
 * preview, a video's picture, a file held in RAM without a card) */
static uint64_t pic_file_size(int slot, const char *id, uint32_t item, p4_pic_t which)
{
    if (!sg_files_ready()) return 0;
    if (slot < 0) {
        sg_files_node_t n;
        if (sg_files_get(item, &n) != SG_FILES_OK || n.folder || n.kind == SG_XFTP_KIND_VIDEO) return 0;
        return n.size;
    }
    if (which == P4_PIC_PREVIEW || which == P4_PIC_CHIP || which == P4_PIC_VIEWPREV) return 0;
    lock();
    ent_t *e = ent_find(slot, id);
    bool ram = e && e->state == P4_FILE_RAM && e->ram;
    unlock();
    sg_files_chat_t c;
    if (ram || sg_files_chat_get(slot, id, &c) != SG_FILES_OK || c.state != SG_FILES_CHAT_STORED) return 0;
    /* Phone 24d: the stored file's own size: a picture the device sent is the
     * vault's original, its chat size the (cleaned, smaller) copy that went */
    return c.stored ? c.stored : c.size;
}

static void decode_one(pic_t *p)
{
    int slot = p->slot;
    char id[SG_XFTP_MSGID_MAX + 1];
    snprintf(id, sizeof(id), "%s", p->id);
    uint32_t item = p->item;
    p4_pic_t which = p->which;
    unlock();

    uint8_t *buf = NULL;
    size_t len = 0;
    bool store_buf = false;
    int rc = SG_IMAGE_ERR_FORMAT;
    sg_image_t img;
    memset(&img, 0, sizeof(img));
    bool retry = false;
    bool hd = which == P4_PIC_VIEWER_HD;
    bool viewer = which == P4_PIC_VIEWER || which == P4_PIC_VIEWPREV || hd;
    /* Phone 19u: the viewer's picture from the store through the block (a
     * JPEG decoded from the reader, a PNG read whole into it); another one
     * only when the heap has no room for its copy now */
    uint64_t fsz = pic_file_size(slot, id, item, which);
    bool from_store = fsz && sg_mem_arena_size() > READ_POOL_MIN && (which == P4_PIC_VIEWER || hd || fsz > load_max());
    bool in_block = false;              /* a PNG: the whole file into the block */
    bool streamed = false;              /* a JPEG: decoded from the reader */
    prd_t prd = { 0 };
    sg_image_reader_t srd = { prd_read, prd_rewind, &prd };
    sg_image_info_t sin;
    memset(&sin, 0, sizeof(sin));
    if (from_store) {
        int orc = slot < 0 ? sg_files_reader_open(item, &prd.r, NULL) : sg_files_chat_reader_open(slot, id, &prd.r, NULL);
        int prc = orc == SG_FILES_OK ? sg_image_probe_reader(&srd, &sin) : SG_IMAGE_ERR_ARG;
        streamed = prc == SG_IMAGE_OK;
        in_block = !streamed && orc == SG_FILES_OK && sin.format == SG_IMAGE_SRC_PNG &&
                   fsz <= sg_mem_arena_size() - READ_POOL_MIN;
        if (!streamed) {
            sg_files_reader_close(prd.r);
            prd.r = NULL;
        }
    }
    if (streamed || in_block || pic_data(slot, id, item, which, &buf, &len, &store_buf)) {
        int64_t t0 = esp_timer_get_time();
        s_read_stop = false;
        uint8_t *block = sg_mem_arena_take(SG_ARENA_DECODE, ARENA_WAIT_MS);
        int64_t t1 = esp_timer_get_time();
        if (!block) retry = true;       /* held too long: later */
        prd.watch = true;
        size_t off = 0;                 /* the decode's start: past the file in the block */
        bool file_in = false;           /* the file's bytes are at the block's start */
        int64_t read_ms = -1;
        if (block && in_block) {
            int rd = slot < 0 ? sg_files_load_into(item, block, (size_t)fsz, &len, read_stop, NULL)
                              : sg_files_chat_load_into(slot, id, block, (size_t)fsz, &len, read_stop, NULL);
            int64_t t = esp_timer_get_time();
            read_ms = (t - t1) / 1000;
            t1 = t;
            if (rd == SG_FILES_OK) {
                buf = block;
                file_in = true;
                off = (len + 127) & ~(size_t)127;
            } else {
                /* nothing of it left in the block (the store zeroed it) */
                ESP_LOGI(TAG, "picture's file into the block: %s after %lld ms",
                         rd == SG_FILES_ERR_CANCELLED ? "stopped, the block was asked for" : "not read",
                         (long long)read_ms);
                sg_mem_arena_give(SG_ARENA_DECODE, 0);
                block = NULL;
                len = 0;
                if (rd == SG_FILES_ERR_CANCELLED && s_run) retry = true;
            }
        }
        if (block) {
            size_t used = 0;
            /* Phone 19w: the result's memory first, from the broker (what
             * nothing shows: the chat under the viewer); the places' block
             * with the first bubble picture */
            if (which == P4_PIC_VIEWER || which == P4_PIC_VIEWPREV) {
                /* the picture fitted into the viewer's box (its size as
                 * shown, after the orientation): at most that */
                size_t out = (size_t)P4_PIC_VIEWER_W * P4_PIC_VIEWER_H * 3;
                sg_image_info_t vi;
                bool known = streamed ? (vi = sin, true) : buf && len && sg_image_probe(buf, len, &vi) == SG_IMAGE_OK;
                if (known && vi.width && vi.height) {
                    float sc = (float)P4_PIC_VIEWER_W / vi.width;
                    if ((float)P4_PIC_VIEWER_H / vi.height < sc) sc = (float)P4_PIC_VIEWER_H / vi.height;
                    size_t fw = (size_t)(vi.width * sc) + 1, fh = (size_t)(vi.height * sc) + 1;
                    if (fw * fh * 3 < out) out = fw * fh * 3;
                }
                if (!p4_broker_met(out + 256 * 1024, out + 4096))
                    p4_broker_need(out + 256 * 1024, out + 4096, "the viewer's picture", 200);
            } else if ((which == P4_PIC_BUBBLE || which == P4_PIC_PREVIEW) && !s_slots && !s_slot_nomem) {
                size_t all = (size_t)SLOT_N * SLOT_BYTES;
                p4_broker_need(all + 256 * 1024, all + 4096, "the bubble pictures' places", 200);
            }
            size_t ps_free = heap_caps_get_free_size(MALLOC_CAP_SPIRAM);
            sg_image_limits_t lim = decode_limits(block + off, &used);
            lim.pool_size = (sg_mem_arena_size() - off) & ~(size_t)127;
            if (which == P4_PIC_BUBBLE || which == P4_PIC_PREVIEW) lim.out_alloc = &SLOT_ALLOC;
            bool small = which == P4_PIC_CHIP || which == P4_PIC_ROW || which == P4_PIC_SEND;
            bool thumb = which == P4_PIC_THUMB || which == P4_PIC_PICK;
            uint16_t sm = which == P4_PIC_ROW || which == P4_PIC_SEND ? 48 : 44;   /* a row's: 48 (addendum 3) */
            uint16_t th = which == P4_PIC_PICK ? 144 : 136;
            uint16_t bw = viewer ? P4_PIC_VIEWER_W : small ? sm : thumb ? th : P4_PIC_BUBBLE_W;
            uint16_t bh = viewer ? P4_PIC_VIEWER_H : small ? sm : thumb ? th : P4_PIC_BUBBLE_H;
            bool fit = viewer || which == P4_PIC_SEND;
            size_t hd_bytes = 0;
            if (hd && !(streamed ? hd_box_of(&sin, &bw, &bh, &hd_bytes) : hd_box(buf, len, &bw, &bh, &hd_bytes))) {
                rc = SG_IMAGE_ERR_NOMEM;        /* nothing sharper to have: the viewer keeps its picture */
            } else {
                if (hd) {
                    /* the result at the block's top end, the decode below it
                     * (above the file) */
                    lim.pool_size = (sg_mem_arena_size() - off - hd_bytes) & ~(size_t)127;
                    s_hd_alloc.ctx = block;
                    lim.out_alloc = &s_hd_alloc;
                }
                s_img_may_pause = which == P4_PIC_THUMB || which == P4_PIC_ROW || which == P4_PIC_PICK;
                if (streamed) {
                    rc = sg_image_decode_reader(&srd, bw, bh, fit ? SG_IMAGE_FIT : SG_IMAGE_COVER, SG_IMAGE_BGR888,
                                                &lim, &img);
                    if (prd.stopped) {
                        rc = SG_IMAGE_ERR_CANCELLED;    /* the block was asked for: again later */
                    } else if (rc == SG_IMAGE_OK && !prd_end(&prd)) {
                        rc = SG_IMAGE_ERR_CORRUPT;      /* the file's end did not verify */
                    }
                    if (rc != SG_IMAGE_OK) sg_image_free(&img);
                    len = (size_t)fsz;
                } else {
                    rc = sg_image_decode_ex(buf, len, bw, bh, fit ? SG_IMAGE_FIT : SG_IMAGE_COVER, SG_IMAGE_BGR888,
                                            &lim, &img);
                }
                s_img_may_pause = false;
            }
            if (file_in) {
                /* the file is done with: zeroed now, not only at the give
                 * (a sharper picture keeps the block) */
                sodium_memzero(block, len);
                buf = NULL;
            }
            if (hd && rc == SG_IMAGE_OK && img.out_alloc == &s_hd_alloc) {
                /* kept in the block while the viewer zooms */
                lock();
                s_hd_holds = true;
                s_hd_dirty = off + used;
                unlock();
            } else {
                sg_mem_arena_give(SG_ARENA_DECODE, off + used);
            }
            int64_t t2 = esp_timer_get_time();
            char how[64] = "";
            if (file_in) snprintf(how, sizeof(how), "; the file read into the block in %lld ms", (long long)read_ms);
            if (streamed) snprintf(how, sizeof(how), "; streamed from the store, reads %lld ms",
                                   (long long)(prd.read_us / 1000));
            ESP_LOGI(TAG, "decode (%s) of %u bytes: %s, %ux%u%s%s in %lld ms (waited %lld ms for the block, %u KB "
                     "of it used, %u KB from the heap past it, PSRAM at the lowest %u KB)%s",
                     which == P4_PIC_VIEWER ? "viewer" : which == P4_PIC_VIEWPREV ? "viewer's preview" :
                     which == P4_PIC_VIEWER_HD ? "viewer, sharper" :
                     which == P4_PIC_PREVIEW ? "preview" :
                     which == P4_PIC_CHIP ? "chip" : which == P4_PIC_THUMB ? "thumbnail" :
                     which == P4_PIC_ROW ? "row" : which == P4_PIC_PICK ? "picker" :
                     which == P4_PIC_SEND ? "sent preview" : "bubble",
                     (unsigned)len, sg_image_strerror(rc), img.width, img.height,
                     img.scale_denom > 1 ? " (from a reduced DCT)" : "",
                     img.reduced ? " (a smaller scale: memory)" : "", (long long)((t2 - t1) / 1000),
                     (long long)((t1 - t0) / 1000 - (read_ms > 0 ? read_ms : 0)), (unsigned)((off + used) / 1024),
                     (unsigned)(img.heap_peak / 1024), (unsigned)((ps_free - img.heap_peak - img.len) / 1024), how);
            if (rc == SG_IMAGE_ERR_CANCELLED && s_run) retry = true;
            if (rc == SG_IMAGE_OK && which == P4_PIC_THUMB) round_corners(&img, 14, UI_C_BACKGROUND);
            if (rc == SG_IMAGE_OK && which == P4_PIC_ROW) round_corners(&img, 12, UI_C_SURFACE);
            if (rc == SG_IMAGE_OK && which == P4_PIC_PICK) round_corners(&img, 14, UI_C_BACKGROUND);
        }
    }
    sg_files_reader_close(prd.r);
    if (buf) {
        if (store_buf) {
            sg_files_free(buf, len);
        } else {
            sodium_memzero(buf, len);
            heap_caps_free(buf);
        }
    }
    sodium_memzero(id, sizeof(id));

    lock();
    p->busy = false;
    if (p->refs == 0 || !s_run) {
        bool hd = img.out_alloc == &s_hd_alloc;
        sg_image_free(&img);
        if (hd) hd_release_block();     /* nobody wants it any more */
        pic_clear(p);
    } else if (retry) {
        sg_image_free(&img);
        p->state = P4_PIC_WAIT;
    } else if (rc == SG_IMAGE_OK) {
        p->img = img;
        memset(&p->dsc, 0, sizeof(p->dsc));
        p->dsc.header.magic = LV_IMAGE_HEADER_MAGIC;
        p->dsc.header.cf = LV_COLOR_FORMAT_RGB888;
        p->dsc.header.w = img.width;
        p->dsc.header.h = img.height;
        p->dsc.header.stride = img.stride;
        p->dsc.data_size = img.len;
        p->dsc.data = img.pixels;
        p->state = P4_PIC_READY;
    } else {
        p->state = rc == SG_IMAGE_ERR_NOMEM || rc == SG_IMAGE_ERR_DIMENSIONS ? P4_PIC_TOO_LARGE : P4_PIC_BAD;
    }
    changed();
    if (retry) {
        unlock();
        vTaskDelay(pdMS_TO_TICKS(250));
        lock();
    }
}

static void img_task(void *arg)
{
    (void)arg;
    sg_mem_arena_on_reclaim(SG_ARENA_DECODE, arena_asked);
    while (s_run) {
        ulTaskNotifyTake(pdTRUE, pdMS_TO_TICKS(1000));
        lock();
        pic_expire(false);              /* released pictures past their grace */
        while (s_run && s_pic) {
            /* the newest wish first: the viewer, the row just shown */
            pic_t *p = NULL;
            for (int i = 0; i < PIC_MAX; i++) {
                pic_t *c = &s_pic[i];
                if (c->used && c->state == P4_PIC_WAIT && !c->busy && c->refs > 0 &&
                    (!p || c->which == P4_PIC_VIEWER || c->which == P4_PIC_VIEWPREV || c->which == P4_PIC_VIEWER_HD ||
                     c->handle > p->handle))
                    p = c;
            }
            if (!p) break;
            p->busy = true;
            decode_one(p);              /* unlocks while it works */
            /* a chat full of pictures decodes for seconds: core 0's idle
             * task (the task watchdog) and the tasks below get their turn */
            unlock();
            vTaskDelay(1);
            lock();
        }
        unlock();
    }
    sg_mem_arena_on_reclaim(SG_ARENA_DECODE, NULL);
    ui_stack_wipe();
    xSemaphoreGive(s_img_gone);
    vTaskDeleteWithCaps(NULL);
}

/* ======================================================================
 * start, lock
 * ====================================================================*/

void p4_files_start(void)
{
    /* Phone 24f: "Recovered" folders show the language's name (the lock
     * wipes the core's statics, so again at each unlock) */
    sg_files_set_recovered_name(ui_str(S_REC_FOLDER));
    if (!s_mx) s_mx = xSemaphoreCreateRecursiveMutex();
    if (!s_dl_gone) s_dl_gone = xSemaphoreCreateBinary();
    if (!s_img_gone) s_img_gone = xSemaphoreCreateBinary();
    lock();
    s_ent = heap_caps_calloc(ENT_MAX, sizeof(ent_t), MALLOC_CAP_SPIRAM);
    s_pic = heap_caps_calloc(PIC_MAX, sizeof(pic_t), MALLOC_CAP_SPIRAM);
    s_slot_used = 0;
    s_rec.state = P4_REC_IDLE;          /* Phone 24e: seq goes on (a notice is not shown twice) */
    s_rec.total = -1;
    s_rec.checked = s_rec.recovered = 0;
    s_rec_req = s_rec_stop = false;
    unlock();
    sg_image_set_pause(img_pause);
    s_slot_nomem = false;               /* Phone 19u: the places come with the first bubble picture */
    if (!s_ent || !s_pic) {
        ESP_LOGE(TAG, "no memory for the file table");
        return;
    }
    sg_xftp_resume();
    s_run = true;
    if (xTaskCreatePinnedToCoreWithCaps(dl_task, "p4_dl", DL_STACK, NULL, 4, &s_dl_task, 0, MALLOC_CAP_SPIRAM) !=
        pdPASS) {
        s_dl_task = NULL;
        ESP_LOGE(TAG, "download task not started");
    }
    if (xTaskCreatePinnedToCoreWithCaps(img_task, "p4_img", IMG_STACK, NULL, 3, &s_img_task, 0, MALLOC_CAP_SPIRAM) !=
        pdPASS) {
        s_img_task = NULL;
        ESP_LOGE(TAG, "picture task not started");
    }
    ESP_LOGI(TAG, "files: store %s, downloads and pictures on their tasks", sg_files_ready() ? "open" : "not open");
}

/* the task wipes its stack (PSRAM) and deletes itself */
static void task_end(TaskHandle_t *t, SemaphoreHandle_t gone, const char *what, bool *ok)
{
    if (!*t) return;
    xTaskNotifyGive(*t);
    if (xSemaphoreTake(gone, pdMS_TO_TICKS(STOP_WAIT_MS)) != pdTRUE) {
        ESP_LOGE(TAG, "the %s task did not stop", what);
        *ok = false;
        return;
    }
    *t = NULL;
}

bool p4_files_stop(void)
{
    if (!s_mx) return true;
    int64_t t0 = esp_timer_get_time();
    s_run = false;
    sg_xftp_cancel_all();
    sg_image_cancel_all();
    bool ok = true;
    task_end(&s_dl_task, s_dl_gone, "download", &ok);
    task_end(&s_img_task, s_img_gone, "picture", &ok);
    for (int i = 0; i < 200 && sg_image_busy() > 0; i++) vTaskDelay(pdMS_TO_TICKS(10));
    if (sg_image_busy() > 0) {
        ESP_LOGE(TAG, "a decode is still running");
        ok = false;
    }
    ESP_LOGI(TAG, "files stopped in %lld ms", (long long)((esp_timer_get_time() - t0) / 1000));
    return ok;
}

void p4_files_wipe(void)
{
    if (!s_mx) return;
    lock();
    int pics = 0;
    for (int i = 0; s_pic && i < PIC_MAX; i++) {
        if (s_pic[i].used) pics++;
        pic_clear(&s_pic[i]);
    }
    for (int i = 0; s_ent && i < ENT_MAX; i++) ent_clear(&s_ent[i]);
    heap_caps_free(s_pic);
    heap_caps_free(s_ent);
    s_pic = NULL;
    s_ent = NULL;
    if (s_slots) {
        sodium_memzero(s_slots, (size_t)SLOT_N * SLOT_BYTES);
        heap_caps_free(s_slots);
    }
    s_slots = NULL;
    s_slot_used = 0;
    s_slot_open = 0;
    s_seq = 0;
    /* Phone 24e: nothing of this profile's recovery is told to the next one */
    s_rec.state = P4_REC_IDLE;
    s_rec.total = -1;
    s_rec.checked = s_rec.recovered = 0;
    s_rec.seq++;
    unlock();
    changed();
    ESP_LOGI(TAG, "files wiped (%d picture(s) freed)", pics);
}
