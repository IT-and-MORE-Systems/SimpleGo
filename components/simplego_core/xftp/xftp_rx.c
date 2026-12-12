/**
 * SimpleGo - xftp_rx.c
 * Received files: offers, previews, description parts, downloads
 * (xftp_rx.h, sg_xftp.h)
 *
 * Copyright (C) 2026 Sascha Dämgen, IT & MORE Systems
 * SPDX-License-Identifier: AGPL-3.0
 */

#include "xftp_rx.h"
#include "xftp_mem.h"
#include "xftp_policy.h"

#include <string.h>
#include "sodium.h"

#ifdef ESP_PLATFORM
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "sg_transport_core.h"
#include "simplego_core.h"
#include "smp_tasks.h"
#include "esp_log.h"
#if CONFIG_SIMPLEGO_FILES
#include "sg_files.h"
#endif
static const char *TAG = "XFTP_RX";
#define RLOGI(...) ESP_LOGI(TAG, __VA_ARGS__)
#define RLOGW(...) ESP_LOGW(TAG, __VA_ARGS__)

static StaticSemaphore_t s_lock_buf;
static SemaphoreHandle_t volatile s_lock;
static bool s_lock_claimed;
static portMUX_TYPE s_lock_mux = portMUX_INITIALIZER_UNLOCKED;
static void rx_lock(void)
{
    if (!s_lock) {
        /* the first caller creates the mutex (not inside the critical
         * section: creating it gives it once), any other waits for it */
        taskENTER_CRITICAL(&s_lock_mux);
        bool mine = !s_lock_claimed;
        s_lock_claimed = true;
        taskEXIT_CRITICAL(&s_lock_mux);
        if (mine) s_lock = xSemaphoreCreateMutexStatic(&s_lock_buf);
        while (!s_lock) vTaskDelay(1);
    }
    xSemaphoreTake(s_lock, portMAX_DELAY);
}
static void rx_unlock(void) { xSemaphoreGive(s_lock); }
#else
#include <stdio.h>
#define RLOGI(...) do { printf("I XFTP_RX: " __VA_ARGS__); printf("\n"); } while (0)
#define RLOGW(...) do { printf("W XFTP_RX: " __VA_ARGS__); printf("\n"); } while (0)
static void rx_lock(void) {}
static void rx_unlock(void) {}
#endif

typedef struct {
    sg_xftp_rx_info_t info;
    uint32_t seq;               /* age: the oldest idle file goes first */
    uint8_t *preview;           /* the image bytes of the data URI */
    size_t preview_cap, preview_len;
    char *descr;                /* the parts so far, NUL-terminated */
    size_t descr_len, descr_cap;
    int32_t part_no;            /* the last part */
    bool complete;
    bool parsed;
    xftp_descr_t d;
    volatile bool cancel;       /* the sender cancelled, or forgotten while loading */
    volatile bool stop;         /* the user stopped the download (sg_xftp_rx_cancel) */
    bool forget;                /* free it when the download returns */
    bool keep_text;             /* complete: the text waits to be kept (sg_files) */
} rx_file_t;

static rx_file_t *s_rx[SG_XFTP_RX_MAX];
static uint32_t s_seq;

/* ---------------------------------------------------------------------
 * Table
 * ------------------------------------------------------------------- */

static void file_free(int h)
{
    rx_file_t *f = s_rx[h];
    if (!f) return;
    xftp_descr_free(&f->d);
    xftp_free(f->preview, f->preview_cap);
    xftp_free(f->descr, f->descr_cap);
    xftp_free(f, sizeof(*f));
    s_rx[h] = NULL;
}

static int find_locked(int contact, const char *msg_id)
{
    if (!msg_id) return -1;
    for (int i = 0; i < SG_XFTP_RX_MAX; i++) {
        rx_file_t *f = s_rx[i];
        if (f && f->info.contact == contact && strcmp(f->info.msg_id, msg_id) == 0) return i;
    }
    return -1;
}

static int slot_locked(void)
{
    int oldest = -1;
    for (int i = 0; i < SG_XFTP_RX_MAX; i++) {
        if (!s_rx[i]) return i;
        if (s_rx[i]->info.state == SG_XFTP_RX_LOADING) continue;
        if (oldest < 0 || s_rx[i]->seq < s_rx[oldest]->seq) oldest = i;
    }
    if (oldest >= 0) file_free(oldest);
    return oldest;
}

static bool msg_id_ok(const char *id)
{
    size_t n = id ? strlen(id) : 0;
    if (n == 0 || n > SG_XFTP_MSGID_MAX) return false;
    for (size_t i = 0; i < n; i++) {
        char c = id[i];
        bool ok = (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') ||
                  c == '+' || c == '/' || c == '=' || c == '-' || c == '_';
        if (!ok) return false;
    }
    return true;
}

static void copy_name(char *out, size_t cap, const char *s)
{
    size_t n = strlen(s);
    if (n > cap - 1) {
        n = cap - 1;
        while (n > 0 && ((uint8_t)s[n] & 0xC0) == 0x80) n--;
    }
    for (size_t i = 0; i < n; i++) {
        uint8_t c = (uint8_t)s[i];
        out[i] = (c < 0x20 || c == 0x7f || c == '/' || c == '\\') ? '_' : (char)c;
    }
    out[n] = '\0';
}

/* the data URI of a preview: "data:image/jpg;base64," or ".../png;..."
 * (simplex-chat Types.hs 941-957), at most 14,000 characters */
static void set_preview(rx_file_t *f, const char *uri)
{
    static const char jpg[] = "data:image/jpg;base64,";
    static const char png[] = "data:image/png;base64,";
    if (!uri) return;
    size_t n = strlen(uri);
    if (n > XFTP_RX_PREVIEW_MAX) return;
    bool is_png;
    if (n > sizeof(jpg) - 1 && memcmp(uri, jpg, sizeof(jpg) - 1) == 0) is_png = false;
    else if (n > sizeof(png) - 1 && memcmp(uri, png, sizeof(png) - 1) == 0) is_png = true;
    else return;
    const char *b = uri + sizeof(jpg) - 1;      /* both prefixes are as long */
    size_t bl = n - (sizeof(jpg) - 1);
    size_t cap = bl / 4 * 3 + 3;
    uint8_t *p = xftp_alloc(cap);
    if (!p) return;
    int l = xftp_b64_decode(b, bl, p, cap);
    if (l <= 0) {
        xftp_free(p, cap);
        return;
    }
    f->preview = p;
    f->preview_cap = cap;
    f->preview_len = (size_t)l;
    f->info.has_preview = true;
    f->info.preview_png = is_png;
}

static sg_xftp_kind_t kind_of(const char *t)
{
    if (strcmp(t, "image") == 0) return SG_XFTP_KIND_IMAGE;
    if (strcmp(t, "voice") == 0) return SG_XFTP_KIND_VOICE;
    if (strcmp(t, "video") == 0) return SG_XFTP_KIND_VIDEO;
    return SG_XFTP_KIND_FILE;
}

static void fail(rx_file_t *f, int err)
{
    f->info.state = SG_XFTP_RX_FAILED;
    f->info.error = err;
    xftp_free(f->descr, f->descr_cap);
    f->descr = NULL;
    f->descr_len = f->descr_cap = 0;
}

/* Append one part (text, number, complete) under the rules of the chat. */
static void add_part(rx_file_t *f, const char *text, int32_t no, bool complete)
{
    if (f->info.state != SG_XFTP_RX_WAITING) return;
    if (no != f->part_no + 1 || f->complete || no > XFTP_RX_MAX_PARTS) {
        RLOGW("description part out of order or over the limit: file refused");
        fail(f, SG_XFTP_ERR_DESCR);
        return;
    }
    size_t tl = strlen(text);
    if (tl > XFTP_DESCR_TEXT_MAX - f->descr_len) {
        RLOGW("description over 1 M characters: file refused");
        fail(f, SG_XFTP_ERR_DESCR);
        return;
    }
    if (f->descr_len + tl + 1 > f->descr_cap) {
        size_t cap = f->descr_cap ? f->descr_cap : 4096;
        while (cap < f->descr_len + tl + 1) cap *= 2;
        if (cap > XFTP_DESCR_TEXT_MAX + 1) cap = XFTP_DESCR_TEXT_MAX + 1;
        char *n = xftp_alloc(cap);
        if (!n) { fail(f, SG_XFTP_ERR_NOMEM); return; }
        if (f->descr_len) memcpy(n, f->descr, f->descr_len);
        xftp_free(f->descr, f->descr_cap);
        f->descr = n;
        f->descr_cap = cap;
    }
    memcpy(f->descr + f->descr_len, text, tl);
    f->descr_len += tl;
    f->descr[f->descr_len] = '\0';
    f->part_no = no;
    f->complete = complete;
    if (!complete) return;

    int r = xftp_descr_parse(f->descr, f->descr_len, &f->d);
    if (r == XFTP_D_OK && f->keep_text) {
        /* the caller hands the text to the file store and wipes it */
    } else {
        /* the text holds the keys: gone once parsed */
        xftp_free(f->descr, f->descr_cap);
        f->descr = NULL;
        f->descr_len = f->descr_cap = 0;
        f->keep_text = false;
    }
    if (r != XFTP_D_OK) {
        RLOGW("%s: file refused", xftp_descr_strerror(r));
        fail(f, SG_XFTP_ERR_DESCR);
        return;
    }
    f->parsed = true;
    f->info.state = SG_XFTP_RX_READY;
    RLOGI("file description complete: %u chunk(s), %u server(s)", (unsigned)f->d.nchunks,
          (unsigned)f->d.nservers);
}

int xftp_rx_on_chat_event(int contact, const chat_event_t *ev)
{
    if (!ev || contact < 0) return -1;
    int h = -1;
    rx_lock();
    switch (ev->type) {
    case CHAT_EV_FILE: {
        if (!ev->has_descr || !msg_id_ok(ev->msg_id)) break;
        if (find_locked(contact, ev->msg_id) >= 0) break;       /* a repeat */
        h = slot_locked();
        if (h < 0) break;
        rx_file_t *f = xftp_alloc(sizeof(rx_file_t));
        if (!f) { h = -1; break; }
        s_rx[h] = f;
        f->seq = ++s_seq;
        f->info.contact = contact;
        memcpy(f->info.msg_id, ev->msg_id, strlen(ev->msg_id) + 1);
        f->info.kind = kind_of(ev->content_type ? ev->content_type : "");
        f->info.state = SG_XFTP_RX_WAITING;
        f->info.size = ev->size;
        f->info.duration = ev->duration;
        f->info.ttl = ev->ttl;
        copy_name(f->info.name, sizeof(f->info.name), ev->name ? ev->name : "");
        f->part_no = -1;
#if CONFIG_SIMPLEGO_FILES
        f->keep_text = true;
#endif
        if (f->info.kind == SG_XFTP_KIND_IMAGE || f->info.kind == SG_XFTP_KIND_VIDEO)
            set_preview(f, ev->image);
        /* the x.msg.new carries part 0 (normally empty) */
        add_part(f, ev->descr_text ? ev->descr_text : "", ev->descr_part_no, ev->descr_complete);
        RLOGI("file offered: %s, %llu bytes%s", f->info.kind == SG_XFTP_KIND_IMAGE ? "picture" : "file",
              (unsigned long long)f->info.size, f->info.has_preview ? ", with preview" : "");
        break;
    }
    case CHAT_EV_FILE_DESCR:
        h = find_locked(contact, ev->ref_id);
        if (h >= 0) add_part(s_rx[h], ev->descr_text ? ev->descr_text : "", ev->descr_part_no,
                             ev->descr_complete);
        break;
    case CHAT_EV_FILE_CANCEL:
        h = find_locked(contact, ev->ref_id);
        if (h >= 0) {
            rx_file_t *f = s_rx[h];
            f->cancel = true;
            if (f->info.state != SG_XFTP_RX_LOADING && f->info.state != SG_XFTP_RX_DONE) {
                xftp_descr_free(&f->d);
                f->parsed = false;
                xftp_free(f->descr, f->descr_cap);
                f->descr = NULL;
                f->descr_len = f->descr_cap = 0;
                f->info.state = SG_XFTP_RX_CANCELLED;
            }
            RLOGI("file cancelled by the sender");
        }
        break;
    default:
        break;
    }
    /* what the device hears of, and what the file store keeps, after the
     * lock: the store writes to the card */
    char mid[SG_XFTP_MSGID_MAX + 1] = "";
    bool notify = false;
    sg_xftp_rx_info_t info;
    char *text = NULL;
    size_t text_len = 0, text_cap = 0;
    uint8_t *prev = NULL;
    size_t prev_len = 0;
    if (h >= 0 && s_rx[h]) {
        rx_file_t *f = s_rx[h];
        notify = f->info.state != SG_XFTP_RX_WAITING || ev->type == CHAT_EV_FILE_CANCEL;
        memcpy(mid, f->info.msg_id, sizeof(mid));
        info = f->info;
        if (f->keep_text && f->parsed && f->descr) {
            text = f->descr;
            text_len = f->descr_len;
            text_cap = f->descr_cap;
            f->descr = NULL;
            f->descr_len = f->descr_cap = 0;
            f->keep_text = false;
            if (f->preview_len && (prev = xftp_alloc(f->preview_len)) != NULL) {
                memcpy(prev, f->preview, f->preview_len);
                prev_len = f->preview_len;
            }
        }
    }
    rx_unlock();
    if (text) {
#if CONFIG_SIMPLEGO_FILES
        if (sg_files_ready() &&
            sg_files_chat_offer(contact, mid, &info, text, text_len, prev, prev_len) != SG_FILES_OK)
            RLOGW("file not kept for later (no card or the store refused)");
#else
        (void)text_len;
#endif
        xftp_free(text, text_cap);
        xftp_free(prev, prev_len);
    }
#ifdef ESP_PLATFORM
    if (notify) smp_notify_file(contact, mid);
#else
    (void)notify;
    (void)info;
#endif
    return h;
}

int sg_xftp_rx_restore(int contact, const char *msg_id, sg_xftp_kind_t kind, uint64_t size, int32_t duration,
                       const char *name, const char *descr, size_t descr_len, const uint8_t *preview,
                       size_t preview_len)
{
    if (contact < 0 || !msg_id_ok(msg_id) || !descr || !descr_len || descr_len > XFTP_DESCR_TEXT_MAX)
        return -1;
    rx_lock();
    int h = find_locked(contact, msg_id);
    if (h >= 0) {
        rx_unlock();
        return h;
    }
    h = slot_locked();
    rx_file_t *f = h >= 0 ? xftp_alloc(sizeof(rx_file_t)) : NULL;
    if (!f) {
        rx_unlock();
        return -1;
    }
    s_rx[h] = f;
    f->seq = ++s_seq;
    f->info.contact = contact;
    memcpy(f->info.msg_id, msg_id, strlen(msg_id) + 1);
    f->info.kind = kind;
    f->info.size = size;
    f->info.duration = duration;
    copy_name(f->info.name, sizeof(f->info.name), name ? name : "");
    if (preview && preview_len && preview_len <= XFTP_RX_PREVIEW_MAX &&
        (f->preview = xftp_alloc(preview_len)) != NULL) {
        memcpy(f->preview, preview, preview_len);
        f->preview_cap = f->preview_len = preview_len;
        f->info.has_preview = true;
        f->info.preview_png = preview_len > 4 && preview[0] == 0x89 && preview[1] == 'P';
    }
    int r = xftp_descr_parse(descr, descr_len, &f->d);
    if (r != XFTP_D_OK) {
        fail(f, SG_XFTP_ERR_DESCR);
    } else {
        f->parsed = true;
        f->complete = true;
        f->info.state = SG_XFTP_RX_READY;
    }
    rx_unlock();
    return h;
}

int xftp_rx_servers(int h, xftp_server_t *out, int cap)
{
    int n = 0;
    rx_lock();
    const xftp_descr_t *d = xftp_rx_descr(h);
    for (unsigned i = 0; d && i < d->nservers && n < cap; i++) out[n++] = d->servers[i];
    rx_unlock();
    return n;
}

const xftp_descr_t *xftp_rx_descr(int h)
{
    if (h < 0 || h >= SG_XFTP_RX_MAX || !s_rx[h] || !s_rx[h]->parsed) return NULL;
    return &s_rx[h]->d;
}

void xftp_rx_clear(void)
{
    rx_lock();
    for (int i = 0; i < SG_XFTP_RX_MAX; i++) file_free(i);
    rx_unlock();
}

/* ---------------------------------------------------------------------
 * API
 * ------------------------------------------------------------------- */

int sg_xftp_rx_find(int contact, const char *msg_id)
{
    rx_lock();
    int h = find_locked(contact, msg_id);
    rx_unlock();
    return h;
}

int sg_xftp_rx_info(int h, sg_xftp_rx_info_t *out)
{
    if (h < 0 || h >= SG_XFTP_RX_MAX || !out) return SG_XFTP_ERR_ARG;
    rx_lock();
    int rc = s_rx[h] ? SG_XFTP_OK : SG_XFTP_ERR_ARG;
    if (s_rx[h]) *out = s_rx[h]->info;
    rx_unlock();
    return rc;
}

const uint8_t *sg_xftp_rx_preview(int h, size_t *len)
{
    if (h < 0 || h >= SG_XFTP_RX_MAX || !s_rx[h] || !s_rx[h]->preview) return NULL;
    if (len) *len = s_rx[h]->preview_len;
    return s_rx[h]->preview;
}

int sg_xftp_rx_unapproved(int h, bool tor)
{
    const xftp_descr_t *d = xftp_rx_descr(h);
    if (!d) return SG_XFTP_ERR_ARG;
    int n = 0;
    for (unsigned i = 0; i < d->nservers; i++) n += !xftp_policy_allowed(&d->servers[i], tor);
    return n;
}

int sg_xftp_rx_approve(int h)
{
    const xftp_descr_t *d = xftp_rx_descr(h);
    if (!d) return SG_XFTP_ERR_ARG;
    for (unsigned i = 0; i < d->nservers; i++)
        if (xftp_policy_approve(&d->servers[i]) != 0) return SG_XFTP_ERR_NOMEM;
    return SG_XFTP_OK;
}

/* Phone 18 addendum 2: the servers of every file in the table, for a
 * test: each server is a letter by its key hash (never its host), with
 * its port, how many host names it lists, and whether it is known, approved
 * and allowed. Two entries of one letter with different host lists or
 * ports are named. */
void sg_xftp_rx_log_servers(bool tor)
{
    static uint8_t keys[26][32];
    static uint8_t hosts_h[26][32];
    static uint16_t ports[26];
    int nk = 0;
    rx_lock();
    for (int h = 0; h < SG_XFTP_RX_MAX; h++) {
        rx_file_t *f = s_rx[h];
        if (!f) continue;
        if (!f->parsed) {
            RLOGI("servers: file %d (%s, state %d): no description yet", h,
                  f->info.kind == SG_XFTP_KIND_IMAGE ? "picture" : "file", (int)f->info.state);
            continue;
        }
        const xftp_descr_t *d = &f->d;
        static char line[320];
        int n = snprintf(line, sizeof(line), "servers: file %d (%s, %u chunk(s), %u replica(s)):", h,
                         f->info.kind == SG_XFTP_KIND_IMAGE ? "picture" : "file", (unsigned)d->nchunks,
                         (unsigned)d->nreplicas);
        for (unsigned i = 0; i < d->nservers && n < (int)sizeof(line) - 110; i++) {
            const xftp_server_t *s = &d->servers[i];
            uint8_t hh[32];
            crypto_hash_sha256(hh, (const uint8_t *)s->hosts, strlen(s->hosts));
            int k = 0;
            while (k < nk && memcmp(keys[k], s->key_hash, 32) != 0) k++;
            bool other_form = false;
            if (k == nk && nk < 26) {
                memcpy(keys[nk], s->key_hash, 32);
                memcpy(hosts_h[nk], hh, 32);
                ports[nk] = s->port;
                nk++;
            } else if (k < nk) {
                other_form = memcmp(hosts_h[k], hh, 32) != 0 || ports[k] != s->port;
            }
            int hosts = 1;
            for (const char *c = s->hosts; *c; c++) hosts += *c == ',';
            int pop = xftp_policy_preset_op(s);
            int ha = xftp_policy_approved(s) ? -1 : xftp_policy_host_approval(s);
            n += snprintf(line + n, sizeof(line) - (size_t)n, " %c(port %u, %d host(s), %s%s%s%s%s)", 'A' + k,
                          (unsigned)s->port, hosts,
                          xftp_policy_known(s) ? "known" : xftp_policy_approved(s) ? "approved" : "unknown",
                          pop == XFTP_OP_FLUX ? ", a Flux preset" : pop == XFTP_OP_SIMPLEX ? ", a SimpleX preset" : "",
                          ha >= 0 ? ", its host approved under another identity" : "",
                          xftp_policy_allowed(s, tor) ? "" : ", asks", other_form ? ", another form" : "");
        }
        RLOGI("%s", line);
    }
    rx_unlock();
    /* the profile: which operators its relays use, what was approved */
    static uint8_t ops[XFTP_APPROVED_MAX];
    int na = xftp_policy_approvals(ops, XFTP_APPROVED_MAX), nf = 0, ns = 0;
    for (int i = 0; i < na && i < XFTP_APPROVED_MAX; i++) {
        nf += ops[i] == XFTP_OP_FLUX;
        ns += ops[i] == XFTP_OP_SIMPLEX;
    }
    for (int i = 0; i < na && i < XFTP_APPROVED_MAX; i++) {
        static const char *const kinds[] = { "no host", "a host under simplex.im", "a host under simplexonflux.com",
                                             "an onion", "an IP address", "another name" };
        int k = xftp_policy_approval_kind(i);
        RLOGI("servers: approval %d: %s", i + 1, kinds[k >= 0 && k <= 5 ? k : 0]);
    }
    int used = xftp_policy_ops_used();
    RLOGI("servers: the relays use %s%s%s; %d server(s) approved: %d Flux preset(s), %d SimpleX preset(s), %d other(s)",
          used & XFTP_OP_SIMPLEX ? "SimpleX Chat" : "", (used & 3) == 3 ? " and " : "",
          used & XFTP_OP_FLUX ? "Flux" : used ? "" : "no operator", na, nf, ns, na - nf - ns);
    sodium_memzero(keys, sizeof(keys));
    sodium_memzero(hosts_h, sizeof(hosts_h));
}

void sg_xftp_rx_cancel(int h)
{
    if (h < 0 || h >= SG_XFTP_RX_MAX) return;
    rx_lock();
    rx_file_t *f = s_rx[h];
    if (f && f->info.state == SG_XFTP_RX_LOADING) {
        f->stop = true;
        f->cancel = true;           /* what the download polls */
    }
    rx_unlock();
}

void sg_xftp_rx_forget(int h)
{
    if (h < 0 || h >= SG_XFTP_RX_MAX) return;
    rx_lock();
    rx_file_t *f = s_rx[h];
    if (f) {
        if (f->info.state == SG_XFTP_RX_LOADING) {
            f->cancel = true;
            f->forget = true;
        } else {
            file_free(h);
        }
    }
    rx_unlock();
}

int xftp_rx_download_opts(int h, const xftp_get_opts_t *o, const sg_xftp_sink_t *sink,
                          sg_xftp_stats_t *stats)
{
    if (h < 0 || h >= SG_XFTP_RX_MAX || !o || !sink) return SG_XFTP_ERR_ARG;
    rx_lock();
    rx_file_t *f = s_rx[h];
    int rc = SG_XFTP_OK;
    if (!f) rc = SG_XFTP_ERR_ARG;
    else if (f->info.state == SG_XFTP_RX_CANCELLED || f->cancel) rc = SG_XFTP_ERR_CANCELLED;
    else if (f->info.state == SG_XFTP_RX_LOADING) rc = SG_XFTP_ERR_ARG;
    else if (!f->parsed) rc = SG_XFTP_ERR_DESCR;
    if (rc == SG_XFTP_OK) {
        f->info.state = SG_XFTP_RX_LOADING;
        f->seq = ++s_seq;
    }
    rx_unlock();
    if (rc != SG_XFTP_OK) return rc;

    xftp_get_opts_t go = *o;
    go.peer_slot = (int16_t)f->info.contact;
    go.expect_size = f->info.size;
    go.cancel = &f->cancel;
    rc = xftp_download(&f->d, &go, sink, stats);

    rx_lock();
    if (f->stop && !f->forget && rc == SG_XFTP_ERR_CANCELLED) {
        /* stopped by the user: ready to load again */
        f->stop = false;
        f->cancel = false;
        f->info.state = SG_XFTP_RX_READY;
    } else if (f->cancel && rc == SG_XFTP_ERR_CANCELLED) f->info.state = SG_XFTP_RX_CANCELLED;
    else if (rc == SG_XFTP_OK) f->info.state = SG_XFTP_RX_DONE;
    else { f->info.state = SG_XFTP_RX_FAILED; f->info.error = rc; }
    if (f->forget) file_free(h);
    rx_unlock();
    return rc;
}

#ifdef ESP_PLATFORM
static bool allow_all(const xftp_server_t *srv, bool tor, void *ctx)
{
    (void)srv; (void)tor; (void)ctx;
    return true;
}
#endif

bool sg_xftp_rx_unknown_host(int h, bool tor, char *out, size_t cap)
{
    if (!out || !cap) return false;
    out[0] = '\0';
    rx_lock();
    const xftp_descr_t *d = xftp_rx_descr(h);
    bool found = false;
    for (unsigned i = 0; d && i < d->nservers && !found; i++) {
        if (xftp_policy_allowed(&d->servers[i], tor)) continue;
        size_t n = strcspn(d->servers[i].hosts, ",");
        if (n > cap - 1) n = cap - 1;
        memcpy(out, d->servers[i].hosts, n);
        out[n] = '\0';
        found = true;
    }
    rx_unlock();
    return found;
}

static int download(int h, const sg_xftp_sink_t *sink, sg_xftp_stats_t *stats, bool once)
{
#ifdef ESP_PLATFORM
    xftp_get_opts_t o = {
        .tr = sg_core_net(),
        .tor = simplego_core_transport_mode() == SG_TRANSPORT_TOR_STRICT,
    };
    if (once) o.allowed = allow_all;
    sg_xftp_rx_info_t info;
    if (sg_xftp_rx_info(h, &info) != SG_XFTP_OK) return SG_XFTP_ERR_ARG;
    o.slot_generation = sg_core_slot_generation(info.contact);
    return xftp_rx_download_opts(h, &o, sink, stats);
#else
    (void)h; (void)sink; (void)stats; (void)once;
    return SG_XFTP_ERR_ARG;        /* the host tests use xftp_rx_download_opts */
#endif
}

int sg_xftp_rx_download(int h, const sg_xftp_sink_t *sink, sg_xftp_stats_t *stats)
{
    return download(h, sink, stats, false);
}

int sg_xftp_rx_download_once(int h, const sg_xftp_sink_t *sink, sg_xftp_stats_t *stats)
{
    return download(h, sink, stats, true);
}

void sg_xftp_cancel_all(void) { xftp_client_cancel_all(); }
void sg_xftp_resume(void) { xftp_client_resume(); }

/* ---------------------------------------------------------------------
 * The RAM sink
 * ------------------------------------------------------------------- */

static int ram_begin(void *ctx, uint64_t size, const char *name)
{
    (void)name;
    sg_xftp_ram_t *r = ctx;
    if (r->buf || size > r->cap) return -1;
    r->buf = xftp_alloc(size ? (size_t)size : 1);
    if (!r->buf) return -1;
    r->size = size;
    r->len = 0;
    return 0;
}

static int ram_write(void *ctx, const uint8_t *d, size_t n)
{
    sg_xftp_ram_t *r = ctx;
    if (!r->buf || n > r->size - r->len) return -1;
    memcpy(r->buf + r->len, d, n);
    r->len += n;
    return 0;
}

static int ram_commit(void *ctx)
{
    sg_xftp_ram_t *r = ctx;
    if (!r->buf || r->len != r->size) return -1;
    r->committed = true;
    return 0;
}

static void ram_abort(void *ctx)
{
    sg_xftp_ram_t *r = ctx;
    size_t cap = r->cap;
    if (r->buf) xftp_free(r->buf, r->size ? (size_t)r->size : 1);
    memset(r, 0, sizeof(*r));
    r->cap = cap;
}

void sg_xftp_ram_init(sg_xftp_ram_t *r, size_t cap)
{
    memset(r, 0, sizeof(*r));
    r->cap = cap;
}

void sg_xftp_ram_sink(sg_xftp_ram_t *r, sg_xftp_sink_t *out)
{
    out->begin = ram_begin;
    out->write = ram_write;
    out->commit = ram_commit;
    out->abort = ram_abort;
    out->ctx = r;
}

const uint8_t *sg_xftp_ram_data(const sg_xftp_ram_t *r, size_t *len)
{
    if (!r || !r->committed) return NULL;
    if (len) *len = r->len;
    return r->buf;
}

void sg_xftp_ram_free(sg_xftp_ram_t *r)
{
    if (!r) return;
    ram_abort(r);
}
