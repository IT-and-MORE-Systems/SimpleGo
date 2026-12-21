/**
 * SimpleGo - sg_outfile.c
 * Phone 18f: files the device sends, see sg_outfile.h
 *
 * The queue lives in RAM (a table under one mutex) and in one sealed
 * record of the profile, "ofq", written by the App Task only (flash is
 * not written from the upload task, whose stack is in PSRAM). What the
 * upload made (the recipient's description, the preview) stays in RAM:
 * after a restart or a lock the file is uploaded again.
 *
 * Copyright (C) 2026 Sascha Dämgen, IT & MORE Systems
 * SPDX-License-Identifier: AGPL-3.0
 */
#include "sdkconfig.h"
#if CONFIG_SIMPLEGO_FILES

#include "sg_outfile.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "sodium.h"

#include "simplego_core.h"
#include "sg_transport.h"
#include "sg_transport_core.h"
#include "smp_chat.h"
#include "smp_chat_rx.h"
#include "smp_contacts.h"
#include "smp_handshake.h"
#include "smp_history.h"
#include "smp_peer.h"
#include "smp_storage.h"
#include "smp_tasks.h"
#include "smp_types.h"
#include "xftp_client.h"
#include "xftp_policy.h"
#include "sg_info_int.h"
#include "sg_name.h"

static const char *TAG = "SG_OUT";

#define OFQ_KEY        "ofq"
#define OFQ_MAGIC      0x3251464Fu          /* "OFQ2": Phone 24d, names of SG_FILES_NAME_MAX */
#define OFQ_MAGIC_V1   0x3151464Fu          /* "OFQ1": names of 64 bytes (read, then stored as OFQ2) */
#define OFQ_NAME_V1    64
#define PART_CHARS     9000u                /* description characters per x.msg.file.descr */
#define PREVIEW_MAX    9000u                /* data URI characters (the message must fit under PQ) */
#define BODY_CAP       14000u
#define SERVERS_MAX    12
#define RETRY_FIRST_MS 5000
#define RETRY_MAX_MS   60000

/* ---- the stored record ---- */

#define F_STRIP      0x01
#define F_WARN_OK    0x02
#define F_SENT_NEW   0x04

typedef struct {
    uint8_t slot, state, plan, ftype, categories, kind, flags, parts_sent;
    uint32_t item;
    int32_t duration;
    uint64_t size;
    int64_t ts;
    char msg_id[SG_OUTFILE_ID_MAX];
    char name[SG_FILES_NAME_MAX];
} ofq_rec_t;

typedef struct {
    uint32_t magic;
    uint8_t n;
    uint8_t pad[3];
    ofq_rec_t r[SG_OUTFILE_MAX];
} ofq_t;

_Static_assert(sizeof(ofq_t) <= 4096, "the queue record fits one sealed record");

/* the queue as firmware before Phone 24d stored it */
typedef struct {
    uint8_t slot, state, plan, ftype, categories, kind, flags, parts_sent;
    uint32_t item;
    int32_t duration;
    uint64_t size;
    int64_t ts;
    char msg_id[SG_OUTFILE_ID_MAX];
    char name[OFQ_NAME_V1];
} ofq_rec_v1_t;

typedef struct {
    uint32_t magic;
    uint8_t n;
    uint8_t pad[3];
    ofq_rec_v1_t r[SG_OUTFILE_MAX];
} ofq_v1_t;

/* ---- the table ---- */

typedef struct {
    bool used;
    ofq_rec_t r;
    uint32_t ui_seq;
    bool hist;              /* the chat line is written */
    bool hist_failed;       /* written as failed */
    volatile bool cancel;   /* the user's cancel (the upload reads it) */
    bool cancel_req;
    bool retry_req;
    bool done;              /* sent: the App Task finishes it */
    bool gone;              /* cancelled: the App Task removes it */
    uint64_t up_done, up_total;
    uint64_t sent_size;     /* the bytes the recipient gets */
    int error;
    bool onion_only;
    char *descr;
    size_t descr_len;
    char *preview;          /* data URI */
    size_t preview_len;
    int64_t next_try_ms;
    uint32_t pause_ms;
    /* Phone 24d: what the upload applied (RAM: a restart uploads again):
     * SG_INFO_SENT_*, the mark of the copy that went, SG_SEND_CAT_* */
    char sent_plan;
    uint8_t sent_mark;
    uint8_t sent_cats;
} job_t;

/* Phone 24d: in PSRAM (16 jobs with names of SG_FILES_NAME_MAX were 5 KB
 * of internal RAM), made by the first lock() */
static job_t *s_jobs;
static SemaphoreHandle_t s_mx;
static StaticSemaphore_t s_mx_buf;
static volatile uint32_t s_gen;
static volatile bool s_dirty;
static volatile bool s_online;
static volatile bool s_loaded;
static volatile int s_busy_slot = -1;      /* the job the upload task works on */
static sg_outfile_preview_fn s_preview;

static void lock(void)
{
    if (!s_mx) {
        /* the first call comes from the App Task (load) or the UI; the
         * creation itself is not raced (both run after the core start) */
        s_mx = xSemaphoreCreateMutexStatic(&s_mx_buf);
    }
    xSemaphoreTake(s_mx, portMAX_DELAY);
    if (!s_jobs) s_jobs = heap_caps_calloc(SG_OUTFILE_MAX, sizeof(job_t), MALLOC_CAP_SPIRAM);
}
static void unlock(void) { xSemaphoreGive(s_mx); }
static void bump(void) { s_gen++; }

static int64_t now_ms(void) { return esp_timer_get_time() / 1000; }

static void job_free_ram(job_t *j)
{
    if (j->descr) {
        sodium_memzero(j->descr, j->descr_len);
        free(j->descr);
    }
    if (j->preview) {
        sodium_memzero(j->preview, j->preview_len);
        free(j->preview);
    }
    j->descr = j->preview = NULL;
    j->descr_len = j->preview_len = 0;
}

static void job_clear(job_t *j)
{
    job_free_ram(j);
    sodium_memzero(j, sizeof(*j));
}

static job_t *job_find(int slot, const char *msg_id)
{
    if (!msg_id || !s_jobs) return NULL;
    for (int i = 0; s_jobs && i < SG_OUTFILE_MAX; i++) {
        job_t *j = &s_jobs[i];
        if (j->used && j->r.slot == (uint8_t)slot && strcmp(j->r.msg_id, msg_id) == 0) return j;
    }
    return NULL;
}

/* ---------------------------------------------------------------------
 * The UI's side
 * ------------------------------------------------------------------- */

int sg_outfile_submit(int slot, uint32_t item, const sg_send_info_t *info, bool warn_ok, uint32_t ui_seq,
                      char msg_id_out[SG_OUTFILE_ID_MAX])
{
    if (!info || !msg_id_out || slot < 0 || slot >= MAX_CONTACTS || !item) return -1;
    if (!s_loaded) return -1;
    if (info->plan == SG_SEND_WARN && !warn_ok) return -1;
    if (info->size > SG_OUTFILE_SIZE_MAX) return -1;
    if (!contacts_db.contacts || !contacts_db.contacts[slot].active) return -1;
    sg_files_node_t n;
    if (sg_files_get(item, &n) != SG_FILES_OK || n.folder) return -1;
    char id[SG_OUTFILE_ID_MAX];
    if (!chat_rx_new_msg_id(id)) return -1;
    lock();
    job_t *j = NULL;
    for (int i = 0; s_jobs && i < SG_OUTFILE_MAX && !j; i++)
        if (!s_jobs[i].used) j = &s_jobs[i];
    if (j) {
        memset(j, 0, sizeof(*j));
        j->used = true;
        j->r.slot = (uint8_t)slot;
        j->r.state = SG_OUT_WAITING;
        j->r.plan = (uint8_t)info->plan;
        j->r.ftype = info->ftype;
        j->r.categories = info->categories;
        j->r.kind = (uint8_t)n.kind;
        j->r.flags = (info->plan == SG_SEND_CLEAN || info->plan == SG_SEND_RENAME || info->plan == SG_SEND_WARN
                          ? F_STRIP : 0) | (warn_ok ? F_WARN_OK : 0);
        j->r.item = item;
        j->r.duration = n.duration;
        j->r.size = info->size;
        j->r.ts = (int64_t)time(NULL);
        memcpy(j->r.msg_id, id, sizeof(j->r.msg_id));
        sg_name_fit(j->r.name, sizeof(j->r.name), info->name, false);
        j->ui_seq = ui_seq;
        j->pause_ms = RETRY_FIRST_MS;
        memcpy(msg_id_out, id, SG_OUTFILE_ID_MAX);
        s_dirty = true;
        bump();
    }
    unlock();
    sodium_memzero(id, sizeof(id));
    if (!j) return -1;
    ESP_LOGI(TAG, "a file queued for contact [%d]", slot);
    smp_app_wake();
    return 0;
}

bool sg_outfile_get(int slot, const char *msg_id, sg_outfile_info_t *out)
{
    if (!out || !s_mx) return false;
    memset(out, 0, sizeof(*out));
    lock();
    job_t *j = job_find(slot, msg_id);
    if (j && !j->gone) {
        out->state = j->done ? SG_OUT_SENDING : (sg_outfile_state_t)j->r.state;
        out->done = j->up_done;
        out->total = j->up_total;
        out->size = j->sent_size ? j->sent_size : j->r.size;
        out->error = j->error;
        out->item = j->r.item;
        out->onion_only = j->onion_only;
        memcpy(out->name, j->r.name, sizeof(out->name));
    }
    unlock();
    return j && out->state != SG_OUT_NONE;
}

uint32_t sg_outfile_gen(void) { return s_gen; }

int sg_outfile_count(int slot)
{
    if (!s_mx) return 0;
    int n = 0;
    lock();
    for (int i = 0; s_jobs && i < SG_OUTFILE_MAX; i++)
        if (s_jobs[i].used && !s_jobs[i].gone && (slot < 0 || s_jobs[i].r.slot == (uint8_t)slot)) n++;
    unlock();
    return n;
}

void sg_outfile_cancel(int slot, const char *msg_id)
{
    if (!s_mx) return;
    lock();
    job_t *j = job_find(slot, msg_id);
    if (j && !(j->r.flags & F_SENT_NEW)) {
        j->cancel = true;
        j->cancel_req = true;
        bump();
    }
    unlock();
    smp_app_wake();
}

void sg_outfile_retry(int slot, const char *msg_id)
{
    if (!s_mx) return;
    lock();
    job_t *j = job_find(slot, msg_id);
    if (j && j->r.state == SG_OUT_FAILED) {
        j->retry_req = true;
        bump();
    }
    unlock();
    smp_app_wake();
}

void sg_outfile_set_preview(sg_outfile_preview_fn fn) { s_preview = fn; }

/* ---------------------------------------------------------------------
 * The upload task
 * ------------------------------------------------------------------- */

bool sg_outfile_ready(void)
{
    if (!s_mx || !s_online || !s_loaded) return false;
    bool any = false;
    int64_t t = now_ms();
    lock();
    for (int i = 0; s_jobs && i < SG_OUTFILE_MAX && !any; i++) {
        job_t *j = &s_jobs[i];
        any = j->used && !j->gone && !j->cancel && j->hist && j->r.state == SG_OUT_WAITING && t >= j->next_try_ms;
    }
    unlock();
    return any;
}

/* the source of the upload: the vault's file, cleaned on the way */
typedef struct {
    sg_send_info_t info;
    uint64_t count;
} src_ctx_t;

static int count_write(void *ctx, const uint8_t *d, size_t n)
{
    (void)d;
    ((src_ctx_t *)ctx)->count += n;
    return 0;
}

static int produce(void *ctx, const sg_meta_out_t *out)
{
    src_ctx_t *c = ctx;
    return sg_files_send_stream(&c->info, out, NULL) == SG_FILES_OK ? 0 : -1;
}

typedef struct {
    job_t *j;
} prog_t;

static void progress(void *ctx, uint64_t done, uint64_t total)
{
    prog_t *p = ctx;
    lock();
    p->j->up_done = done;
    p->j->up_total = total;
    bump();
    unlock();
}

static bool all_onion(const char *hosts)
{
    const char *p = hosts;
    bool any = false;
    while (*p) {
        const char *e = strchr(p, ',');
        size_t n = e ? (size_t)(e - p) : strlen(p);
        if (n < 6 || memcmp(p + n - 6, ".onion", 6) != 0) return false;
        any = true;
        p += n + (e ? 1 : 0);
    }
    return any;
}

static const char *kind_type(sg_xftp_kind_t k)
{
    switch (k) {
    case SG_XFTP_KIND_IMAGE: return "image";
    case SG_XFTP_KIND_VIDEO: return "video";
    case SG_XFTP_KIND_VOICE: return "voice";
    default:                 return "file";
    }
}

/* the message's preview as a data URI ("" for kinds that carry none) */
static void make_preview(job_t *j, uint32_t item, sg_xftp_kind_t kind, bool strip)
{
    if (kind != SG_XFTP_KIND_IMAGE && kind != SG_XFTP_KIND_VIDEO) return;
    uint8_t *bin = NULL;
    size_t bl = 0;
    bool png = false;
    if (!s_preview || !s_preview(item, kind, strip, &bin, &bl, &png) || !bin || !bl) {
        free(bin);
        return;
    }
    static const char jpg[] = "data:image/jpg;base64,", pngp[] = "data:image/png;base64,";
    const char *pre = png ? pngp : jpg;
    size_t need = strlen(pre) + sodium_base64_encoded_len(bl, sodium_base64_VARIANT_ORIGINAL);
    if (need <= PREVIEW_MAX) {
        char *u = malloc(need);
        if (u) {
            strcpy(u, pre);
            sodium_bin2base64(u + strlen(pre), need - strlen(pre), bin, bl, sodium_base64_VARIANT_ORIGINAL);
            lock();
            j->preview = u;
            j->preview_len = strlen(u);
            unlock();
        }
    } else {
        ESP_LOGW(TAG, "preview too large (%u bytes): none", (unsigned)bl);
    }
    sodium_memzero(bin, bl);
    free(bin);
}

static job_t *take_next(void)
{
    int64_t t = now_ms();
    job_t *best = NULL;
    lock();
    for (int i = 0; s_jobs && i < SG_OUTFILE_MAX; i++) {
        job_t *j = &s_jobs[i];
        if (!j->used || j->gone || j->cancel || !j->hist || j->r.state != SG_OUT_WAITING || t < j->next_try_ms)
            continue;
        if (!best || j->r.ts < best->r.ts) best = j;      /* oldest first */
    }
    if (best) {
        best->r.state = SG_OUT_UPLOADING;
        best->up_done = best->up_total = 0;
        best->error = 0;
        bump();
    }
    unlock();
    return best;
}

/* the upload's end: the App Task takes it from here */
static void upload_end(job_t *j, int rc, char *descr, size_t dl, uint64_t sent_size, bool onion)
{
    lock();
    if (j->cancel) {
        j->gone = true;
    } else if (rc == SG_XFTP_OK && j->r.parts_sent) {
        /* parts of an earlier upload's description went (before a restart):
         * a new description cannot continue them */
        j->r.state = SG_OUT_FAILED;
        j->error = SG_XFTP_ERR_DESCR;
    } else if (rc == SG_XFTP_OK) {
        j->descr = descr;
        j->descr_len = dl;
        descr = NULL;
        j->sent_size = sent_size;
        j->onion_only = onion;
        j->r.state = SG_OUT_SENDING;
        j->next_try_ms = 0;
        j->pause_ms = RETRY_FIRST_MS;
    } else if (rc == SG_XFTP_ERR_CANCELLED || rc == SG_XFTP_ERR_NOT_READY) {
        /* the lock, or Tor not ready: it waits, nothing failed */
        j->r.state = SG_OUT_WAITING;
        j->next_try_ms = now_ms() + j->pause_ms;
        j->pause_ms = j->pause_ms * 2 > RETRY_MAX_MS ? RETRY_MAX_MS : j->pause_ms * 2;
    } else {
        j->r.state = SG_OUT_FAILED;
        j->error = rc;
    }
    s_dirty = true;
    bump();
    unlock();
    if (descr) {
        sodium_memzero(descr, dl);
        free(descr);
    }
    smp_app_wake();
}

bool sg_outfile_work(void)
{
    if (!s_online) return false;
    job_t *j = take_next();
    if (!j) return false;
    /* the fields of j that this task reads are not changed by others while
     * it is UPLOADING (only cancel, which it watches) */
    int slot = j->r.slot;
    s_busy_slot = slot;
    uint32_t item = j->r.item;
    bool strip = (j->r.flags & F_STRIP) != 0;
    sg_xftp_kind_t kind = (sg_xftp_kind_t)j->r.kind;
    int64_t t0 = now_ms();

    src_ctx_t *src = calloc(1, sizeof(*src));
    xftp_server_t *srv = calloc(SERVERS_MAX, sizeof(xftp_server_t));
    int rc = src && srv ? SG_XFTP_OK : SG_XFTP_ERR_NOMEM;
    if (rc == SG_XFTP_OK) {
        int fr = sg_files_send_prepare(item, strip, j->r.ts, &src->info);
        if (fr != SG_FILES_OK) {
            rc = fr == SG_FILES_ERR_NOT_FOUND ? SG_XFTP_ERR_SINK : SG_XFTP_ERR_IO;
            ESP_LOGW(TAG, "the vault's file is not there (%d)", fr);
        } else {
            /* Phone 24d: what goes, for the chat's record (rule 8: only what
             * is applied to the bytes below). A cleaned copy holds nothing
             * the reader finds (test_sg_meta: read, cleaned, read again) */
            char plan;
            uint8_t mark, cats = 0;
            if (j->r.plan == SG_SEND_ORIGINAL) {
                plan = SG_INFO_SENT_ORIGINAL;
                mark = src->info.mark;
            } else if (j->r.plan == SG_SEND_RENAME || src->info.plan == SG_SEND_RENAME) {
                plan = SG_INFO_SENT_RENAMED;
                mark = SG_MARK_CLEAN;
            } else if (j->r.plan == SG_SEND_CLEAN && src->info.plan == SG_SEND_CLEAN) {
                plan = SG_INFO_SENT_CLEANED;
                mark = SG_MARK_CLEAN;
                cats = src->info.categories;
            } else {
                plan = SG_INFO_SENT_AS_IS;
                mark = src->info.mark;
                cats = src->info.categories;
            }
            lock();
            j->sent_plan = plan;
            j->sent_mark = mark;
            j->sent_cats = cats;
            unlock();
            /* the plan and the name as the user saw them */
            if (src->info.plan == SG_SEND_WARN) src->info.plan = SG_SEND_ORIGINAL;
            if (j->r.plan == SG_SEND_ORIGINAL || j->r.plan == SG_SEND_RENAME || j->r.plan == SG_SEND_WARN)
                src->info.plan = SG_SEND_ORIGINAL;
            snprintf(src->info.name, sizeof(src->info.name), "%s", j->r.name);
        }
    }
    uint64_t size = 0;
    if (rc == SG_XFTP_OK) {
        if (src->info.plan == SG_SEND_CLEAN) {
            /* the cleaned size goes into the file header first: one pass to count */
            sg_meta_out_t cnt = { .write = count_write, .ctx = src };
            if (sg_files_send_stream(&src->info, &cnt, NULL) != SG_FILES_OK) rc = SG_XFTP_ERR_IO;
            size = src->count;
        } else {
            size = src->info.size;
        }
        if (rc == SG_XFTP_OK && size > SG_OUTFILE_SIZE_MAX) rc = SG_XFTP_ERR_TOO_LARGE;
    }
    if (rc == SG_XFTP_OK) make_preview(j, item, kind, strip);

    xftp_put_result_t res;
    memset(&res, 0, sizeof(res));
    int ns = 0;
    if (rc == SG_XFTP_OK) {
        ns = xftp_policy_upload_servers(srv, SERVERS_MAX);
        if (ns <= 0) rc = SG_XFTP_ERR_CONNECT;
    }
    if (rc == SG_XFTP_OK) {
        xftp_put_src_t ps = { .produce = produce, .ctx = src, .size = size, .name = src->info.name };
        prog_t pg = { j };
        xftp_put_opts_t po;
        memset(&po, 0, sizeof(po));
        po.tr = sg_core_net();
        po.tor = simplego_core_transport_mode() == SG_TRANSPORT_TOR_STRICT;
        po.peer_slot = (int16_t)slot;
        po.slot_generation = sg_core_slot_generation(slot);
        po.servers = srv;
        po.nservers = ns;
        po.first = (int)(randombytes_uniform((uint32_t)ns));   /* as the apps: a random one */
        po.cancel = &j->cancel;
        po.progress = progress;
        po.progress_ctx = &pg;
        rc = xftp_upload(&ps, &po, &res);
    }
    bool onion = rc == SG_XFTP_OK && res.server >= 0 && all_onion(srv[res.server].hosts);
    ESP_LOGI(TAG, "upload for contact [%d]: %s, %llu bytes, %u chunks, %u passes, %u ms (digest %u, create %u, "
             "upload %u)", slot, sg_xftp_strerror(rc), (unsigned long long)size, (unsigned)res.chunks,
             (unsigned)res.passes, (unsigned)(now_ms() - t0), (unsigned)res.ms_digest, (unsigned)res.ms_create,
             (unsigned)res.ms_upload);
    /* the description moves from the XFTP heap to the job's */
    char *d = NULL;
    size_t dl = 0;
    if (rc == SG_XFTP_OK) {
        d = malloc(res.descr_len + 1);
        if (d) {
            memcpy(d, res.descr, res.descr_len + 1);
            dl = res.descr_len;
        } else {
            rc = SG_XFTP_ERR_NOMEM;
        }
    }
    xftp_put_free(&res);
    if (src) {
        sodium_memzero(src, sizeof(*src));
        free(src);
    }
    free(srv);
    upload_end(j, rc, d, dl, size, onion);
    s_busy_slot = -1;
    return true;
}

/* ---------------------------------------------------------------------
 * The App Task
 * ------------------------------------------------------------------- */

static void store(void)
{
    ofq_t *q = calloc(1, sizeof(*q));
    if (!q) return;
    q->magic = OFQ_MAGIC;
    lock();
    for (int i = 0; s_jobs && i < SG_OUTFILE_MAX; i++) {
        job_t *j = &s_jobs[i];
        if (!j->used || j->gone || j->done) continue;
        q->r[q->n] = j->r;
        /* an upload or a send under way starts again after a restart */
        if (q->r[q->n].state != SG_OUT_FAILED) q->r[q->n].state = SG_OUT_WAITING;
        q->n++;
    }
    s_dirty = false;
    unlock();
    if (q->n) {
        if (smp_storage_save_blob_sync(OFQ_KEY, q, sizeof(*q)) != ESP_OK) {
            ESP_LOGE(TAG, "queue not stored");
            s_dirty = true;
        }
    } else {
        smp_storage_delete(OFQ_KEY);
    }
    sodium_memzero(q, sizeof(*q));
    free(q);
}

void sg_outfile_load(void)
{
    lock();
    for (int i = 0; s_jobs && i < SG_OUTFILE_MAX; i++) job_clear(&s_jobs[i]);
    unlock();
    ofq_t *q = calloc(1, sizeof(*q));
    size_t got = 0;
    bool ok = q && smp_storage_load_blob(OFQ_KEY, q, sizeof(*q), &got) == ESP_OK;
    if (ok && got == sizeof(ofq_v1_t) && q->magic == OFQ_MAGIC_V1) {
        /* Phone 24d: the queue of an older firmware: its names (64 bytes) into
         * the new records; stored as OFQ2 with the next change */
        ofq_v1_t *o = malloc(sizeof(*o));
        if (o) {
            memcpy(o, q, sizeof(*o));
            memset(q, 0, sizeof(*q));
            q->magic = OFQ_MAGIC;
            q->n = o->n <= SG_OUTFILE_MAX ? o->n : 0;
            for (int i = 0; i < q->n; i++) {
                const ofq_rec_v1_t *a = &o->r[i];
                ofq_rec_t *b = &q->r[i];
                b->slot = a->slot;
                b->state = a->state;
                b->plan = a->plan;
                b->ftype = a->ftype;
                b->categories = a->categories;
                b->kind = a->kind;
                b->flags = a->flags;
                b->parts_sent = a->parts_sent;
                b->item = a->item;
                b->duration = a->duration;
                b->size = a->size;
                b->ts = a->ts;
                memcpy(b->msg_id, a->msg_id, sizeof(b->msg_id));
                memcpy(b->name, a->name, OFQ_NAME_V1);
                b->name[OFQ_NAME_V1 - 1] = '\0';
            }
            got = sizeof(*q);
            sodium_memzero(o, sizeof(*o));
            free(o);
        }
    }
    if (ok && got == sizeof(*q) && q->magic == OFQ_MAGIC && q->n <= SG_OUTFILE_MAX) {
        lock();
        for (int i = 0; s_jobs && i < q->n; i++) {
            job_t *j = &s_jobs[i];
            j->used = true;
            j->r = q->r[i];
            j->r.msg_id[SG_OUTFILE_ID_MAX - 1] = '\0';
            j->r.name[SG_FILES_NAME_MAX - 1] = '\0';
            j->hist = true;                     /* written when it was queued */
            j->hist_failed = j->r.state == SG_OUT_FAILED;
            j->pause_ms = RETRY_FIRST_MS;
        }
        unlock();
        ESP_LOGI(TAG, "%u queued file(s) from the profile", (unsigned)q->n);
    }
    if (q) {
        sodium_memzero(q, sizeof(*q));
        free(q);
    }
    s_loaded = s_jobs != NULL;          /* without its table (no PSRAM) nothing is queued */
    bump();
}

/* the record of a file (sg_info_int.h); with its send record once it went */
static void file_record(history_message_t *m, const char *name, uint64_t size, uint8_t kind, int32_t duration,
                        char plan, uint8_t mark, uint8_t cats)
{
    sg_info_file_t rec = {
        .name = name,
        .size = size,
        .caption = "",
        .kind = kind_type((sg_xftp_kind_t)kind),
        .duration = duration,
        .sent_plan = plan,
        .sent_mark = mark,
        .sent_categories = cats,
    };
    m->text_len = (uint16_t)sg_info_file_record(m->text, sizeof(m->text), &rec);
}

/* the chat line of a queued file: an outgoing file record, pending (no
 * send record yet: nothing went) */
static void hist_write(const job_t *j)
{
    history_message_t *m = heap_caps_calloc(1, sizeof(*m), MALLOC_CAP_SPIRAM);
    if (!m) return;
    m->direction = HISTORY_DIR_SENT;
    m->delivery_status = HISTORY_STATUS_PENDING;
    m->timestamp = j->r.ts;
    m->flags = HISTORY_FLAG_INFO | HISTORY_FLAG_INFO_REC;
    snprintf(m->msg_id, sizeof(m->msg_id), "%s", j->r.msg_id);
    file_record(m, j->r.name, j->r.size, j->r.kind, j->r.duration, SG_INFO_SENT_NONE, 0, 0);
    smp_history_append(j->r.slot, m);
    sodium_memzero(m, sizeof(*m));
    heap_caps_free(m);
}

typedef struct {
    uint8_t status;
    bool rewrite;           /* the record again: the size sent and the send record */
    uint64_t size;
    const char *name;
    uint8_t kind;
    int32_t duration;
    char plan;              /* the send record (SG_INFO_SENT_*) */
    uint8_t mark, cats;
} hupd_t;

static bool hist_upd(history_message_t *m, void *ctx)
{
    const hupd_t *u = ctx;
    bool ch = m->delivery_status != u->status;
    m->delivery_status = u->status;
    if (u->rewrite) {
        file_record(m, u->name, u->size, u->kind, u->duration, u->plan, u->mark, u->cats);
        ch = true;
    }
    return ch;
}

static bool hist_remove(history_message_t *m, void *ctx)
{
    (void)ctx;
    if (m->flags & HISTORY_FLAG_REMOVED) return false;
    sodium_memzero(m->text, sizeof(m->text));
    m->text_len = 0;
    m->reactions[0] = '\0';
    m->flags |= HISTORY_FLAG_REMOVED;
    return true;
}

/* status; sent: the record again with the size that went and the send
 * record */
static void hist_set(const job_t *j, uint8_t status, bool sent)
{
    hupd_t u = { status, sent, j->sent_size, j->r.name, j->r.kind, j->r.duration,
                 j->sent_plan, j->sent_mark, j->sent_cats };
    smp_history_update_by_id(j->r.slot, j->r.msg_id, hist_upd, &u);
}

/* x.msg.new, then the description's parts; false: try again later */
static bool send_messages(job_t *j)
{
    contact_t *c = &contacts_db.contacts[j->r.slot];
    char *body = heap_caps_malloc(BODY_CAP, MALLOC_CAP_SPIRAM);
    if (!body) return false;
    bool ok = true;
    if (!(j->r.flags & F_SENT_NEW)) {
        chat_file_msg_t fm = {
            .msg_id = j->r.msg_id,
            .type = kind_type((sg_xftp_kind_t)j->r.kind),
            .text = "",
            .preview = j->preview,
            .duration = (j->r.kind == SG_XFTP_KIND_VOICE || j->r.kind == SG_XFTP_KIND_VIDEO)
                            ? (j->r.duration >= 0 ? j->r.duration : 0) : -1,
            .name = j->r.name,
            .size = j->sent_size,
        };
        /* image and video need a preview (MCImage, MCVideo): without one
         * the file goes as a file */
        if ((j->r.kind == SG_XFTP_KIND_IMAGE || j->r.kind == SG_XFTP_KIND_VIDEO) && !j->preview) {
            fm.type = "file";
            fm.duration = -1;
        }
        int bl = smp_chat_file_msg_json(body, BODY_CAP, &fm);
        peer_send_result_t r = bl > 0 ? peer_send_chat_json(c, body, (size_t)bl) : PEER_SEND_FAILED;
        if (r != PEER_SEND_OK) {
            ok = false;
            if (r == PEER_SEND_FAILED) j->error = SG_XFTP_ERR_SINK;
        } else {
            j->r.flags |= F_SENT_NEW;
            s_dirty = true;
            if (j->ui_seq) {
                smp_notify_ui_delivery_status(j->ui_seq, MSG_STATUS_SENT, j->r.slot);
                smp_register_msg_mapping(j->r.slot, j->ui_seq, handshake_get_last_msg_id());
            }
        }
    }
    size_t parts = (j->descr_len + PART_CHARS - 1) / PART_CHARS;
    while (ok && j->r.parts_sent < parts) {
        size_t off = (size_t)j->r.parts_sent * PART_CHARS;
        size_t n = j->descr_len - off < PART_CHARS ? j->descr_len - off : PART_CHARS;
        char id[SG_OUTFILE_ID_MAX];
        if (!chat_rx_new_msg_id(id)) { ok = false; break; }
        int bl = smp_chat_file_descr_json(body, BODY_CAP, id, j->r.msg_id, j->descr + off, n,
                                          j->r.parts_sent + 1, j->r.parts_sent + 1 == parts);
        peer_send_result_t r = bl > 0 ? peer_send_chat_json(c, body, (size_t)bl) : PEER_SEND_FAILED;
        if (r != PEER_SEND_OK) {
            ok = false;
            if (r == PEER_SEND_FAILED) j->error = SG_XFTP_ERR_SINK;
            break;
        }
        j->r.parts_sent++;
    }
    sodium_memzero(body, BODY_CAP);
    heap_caps_free(body);
    return ok;
}

void sg_outfile_app_work(bool offline)
{
    if (!s_loaded) return;
    s_online = !offline;
    bool reload[MAX_CONTACTS];
    memset(reload, 0, sizeof(reload));
    int64_t t = now_ms();
    for (int i = 0; s_jobs && i < SG_OUTFILE_MAX; i++) {
        job_t *j = &s_jobs[i];
        lock();
        bool used = j->used;
        unlock();
        if (!used) continue;
        int slot = j->r.slot;
        /* a new one: its chat line */
        if (!j->hist) {
            hist_write(j);
            lock();
            j->hist = true;
            bump();
            unlock();
            reload[slot] = true;
            smp_notify_file_out(slot, j->r.msg_id);
        }
        /* cancelled: before the upload (now), or by the upload's end */
        lock();
        bool drop = j->gone || (j->cancel_req && j->r.state != SG_OUT_UPLOADING && !(j->r.flags & F_SENT_NEW));
        unlock();
        if (drop) {
            smp_history_update_by_id((uint8_t)slot, j->r.msg_id, hist_remove, NULL);
            char id[SG_OUTFILE_ID_MAX];
            memcpy(id, j->r.msg_id, sizeof(id));
            lock();
            job_clear(j);
            s_dirty = true;
            bump();
            unlock();
            ESP_LOGI(TAG, "a file for contact [%d] cancelled: nothing went", slot);
            reload[slot] = true;
            smp_notify_file_out(slot, id);
            continue;
        }
        if (j->retry_req) {
            lock();
            j->retry_req = false;
            j->r.state = SG_OUT_WAITING;
            j->error = 0;
            j->next_try_ms = 0;
            j->pause_ms = RETRY_FIRST_MS;
            s_dirty = true;
            bump();
            unlock();
        }
        if (j->r.state == SG_OUT_FAILED && !j->hist_failed) {
            hist_set(j, HISTORY_STATUS_FAILED, false);
            j->hist_failed = true;
            reload[slot] = true;
            smp_notify_file_out(slot, j->r.msg_id);
            ESP_LOGW(TAG, "a file for contact [%d] failed: %s", slot, sg_xftp_strerror(j->error));
        } else if (j->r.state != SG_OUT_FAILED && j->hist_failed) {
            hist_set(j, HISTORY_STATUS_PENDING, false);
            j->hist_failed = false;
            reload[slot] = true;
        }
        if (j->r.state == SG_OUT_SENDING && !offline && t >= j->next_try_ms) {
            if (send_messages(j)) {
                hist_set(j, HISTORY_STATUS_SENT, true);
                if (sg_files_chat_link_sent(slot, j->r.msg_id, j->r.item, j->r.name, j->sent_size) != SG_FILES_OK)
                    ESP_LOGW(TAG, "the sent file's chat reference was not stored");
                ESP_LOGI(TAG, "a file sent to contact [%d]", slot);
                char id[SG_OUTFILE_ID_MAX];
                memcpy(id, j->r.msg_id, sizeof(id));
                lock();
                job_clear(j);
                s_dirty = true;
                bump();
                unlock();
                reload[slot] = true;
                smp_notify_file_out(slot, id);
            } else if (j->error == SG_XFTP_ERR_SINK) {
                lock();
                j->r.state = SG_OUT_FAILED;
                s_dirty = true;
                bump();
                unlock();
            } else {
                j->next_try_ms = t + j->pause_ms;
                j->pause_ms = j->pause_ms * 2 > RETRY_MAX_MS ? RETRY_MAX_MS : j->pause_ms * 2;
            }
        }
    }
    if (s_dirty) store();
    for (int s = 0; s < MAX_CONTACTS; s++) {
        if (reload[s] && smp_get_active_contact() == s && !smp_history_show_new(s)) smp_request_load_history(s);
    }
}

void sg_outfile_stop(void)
{
    if (s_dirty && s_loaded) store();
    lock();
    for (int i = 0; s_jobs && i < SG_OUTFILE_MAX; i++) job_clear(&s_jobs[i]);
    unlock();
    s_loaded = false;
    s_online = false;
    bump();
}

void sg_outfile_contact_gone(int slot)
{
    if (!s_mx) return;
    lock();
    for (int i = 0; s_jobs && i < SG_OUTFILE_MAX; i++) {
        job_t *j = &s_jobs[i];
        if (!j->used || j->r.slot != (uint8_t)slot) continue;
        if (j->r.state == SG_OUT_UPLOADING) {
            j->cancel = true;           /* the upload's end removes it */
            j->cancel_req = true;
        } else {
            job_clear(j);
        }
        s_dirty = true;
    }
    bump();
    unlock();
    smp_app_wake();
}

#endif /* CONFIG_SIMPLEGO_FILES */
