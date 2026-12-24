/**
 * SimpleGo - sg_store.c
 * The open profile's encrypted file store on the SD card (sg_store.h)
 *
 * Copyright (C) 2026 Sascha Dämgen, IT & MORE Systems
 * SPDX-License-Identifier: AGPL-3.0
 */
#if defined(__has_include)
#if __has_include("sdkconfig.h")
#include "sdkconfig.h"
#endif
#endif
#include "sg_store.h"
#include "sg_profile_keys.h"
#include "core_platform.h"
#include "sg_entropy.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#ifdef _WIN32
#include <io.h>
#define fsync(fd) _commit(fd)       /* the host tests */
#else
#include <unistd.h>
#endif
#include "sodium.h"

#ifndef SG_STORE_DIR
#define SG_STORE_DIR SG_PROFILE_DATA_DIR
#endif

#define LOCK_MS 5000

_Static_assert(SG_STORE_HEADER == crypto_secretstream_xchacha20poly1305_HEADERBYTES, "header");
_Static_assert(SG_STORE_ABYTES == crypto_secretstream_xchacha20poly1305_ABYTES, "abytes");

typedef crypto_secretstream_xchacha20poly1305_state ss_state_t;

struct sg_store_w {
    FILE *f;
    char path[64];
    uint64_t id;
    uint64_t total;
    ss_state_t st;
    size_t fill;              /* data waiting in pt after the length */
    bool first;               /* block 0 not yet written */
    bool failed;
    uint8_t pt[2 + SG_STORE_DATA];
    uint8_t ct[SG_STORE_BLOCK];
};

struct sg_store_r {
    FILE *f;
    uint64_t id;
    ss_state_t st;
    bool first;
    bool done;                /* FINAL verified */
    bool failed;
    size_t off, len;          /* the current message's data in pt */
    uint8_t pt[2 + SG_STORE_DATA];
    uint8_t ct[SG_STORE_BLOCK];
};

uint64_t sg_store_disk_size(uint64_t len)
{
    if (len <= SG_STORE_DATA0) return SG_STORE_BLOCK;
    return SG_STORE_BLOCK * (1 + (len - SG_STORE_DATA0 + SG_STORE_DATA - 1) / SG_STORE_DATA);
}

bool sg_store_name(uint64_t id, char out[13])
{
    char logical[24];
    snprintf(logical, sizeof(logical), "b%016llx.bin", (unsigned long long)id);
    return sg_profile_file_name(logical, out);
}

static bool path_of(uint64_t id, char *path, size_t cap)
{
    char n83[13];
    if (!sg_store_name(id, n83)) return false;
    snprintf(path, cap, "%s/%s", SG_STORE_DIR, n83);
    return true;
}

static void w_free(sg_store_w_t *w)
{
    sodium_memzero(w, sizeof(*w));
    free(w);
}

#ifdef SG_FILES_TEST_HOOKS
void (*sg_store_test_destroyed)(void);
#endif

/* Block 0 destroyed (random bytes, on the card before anything else
 * happens), then the file removed (the lock is held). Without block 0 the
 * others cannot be decrypted, and a card may keep old copies of whatever
 * is overwritten: sg_store.h says why the rest is left. */
static void destroy_file(const char *path)
{
    FILE *f = fopen(path, "r+b");
    if (f) {
        uint8_t junk[1024];
        for (size_t o = 0; o < SG_STORE_BLOCK; o += sizeof(junk)) {
            randombytes_buf(junk, sizeof(junk));
            if (fwrite(junk, 1, sizeof(junk), f) != sizeof(junk)) break;
        }
        if (fflush(f) == 0) fsync(fileno(f));
        fclose(f);
#ifdef SG_FILES_TEST_HOOKS
        if (sg_store_test_destroyed) sg_store_test_destroyed();
#endif
    }
    remove(path);
}

int sg_store_create(uint64_t *id, sg_store_w_t **out)
{
    if (!id || !out) return SG_STORE_ERR_ARG;
    *out = NULL;
    sg_store_w_t *w = calloc(1, sizeof(*w));
    if (!w) return SG_STORE_ERR_NOMEM;
    int rc = SG_STORE_ERR_IO;
    if (!sg_platform_storage_lock(LOCK_MS)) {
        w_free(w);
        return SG_STORE_ERR_IO;
    }
    /* a new random id whose keyed name is free on the card (the other
     * profile's files included) */
    for (int tries = 0; tries < 16; tries++) {
        uint64_t cand = 0;
        if (sg_entropy_fill(&cand, sizeof(cand)) != SG_ENTROPY_OK) break;
        if (cand == 0) continue;
        if (!path_of(cand, w->path, sizeof(w->path))) {
            rc = SG_STORE_ERR_NOKEY;
            break;
        }
        struct stat st;
        if (stat(w->path, &st) == 0) continue;
        w->f = fopen(w->path, "wb");
        if (!w->f) break;
        w->id = cand;
        rc = SG_STORE_OK;
        break;
    }
    sg_platform_storage_unlock();
    if (rc != SG_STORE_OK) {
        w_free(w);
        return rc;
    }
    uint8_t key[32];
    if (sg_profile_store_key(w->id, key) != 0) {
        sodium_memzero(key, sizeof(key));
        sg_store_abort(w);
        return SG_STORE_ERR_NOKEY;
    }
    crypto_secretstream_xchacha20poly1305_init_push(&w->st, w->ct, key);
    sodium_memzero(key, sizeof(key));
    w->first = true;
    *id = w->id;
    *out = w;
    return SG_STORE_OK;
}

#if CONFIG_SIMPLEGO_TEST_RX_LOAD
#include "esp_timer.h"
static sg_store_writes_t s_writes;      /* test builds: counted without a lock */

void sg_store_test_writes(sg_store_writes_t *out, bool reset)
{
    if (out) *out = s_writes;
    if (reset) memset(&s_writes, 0, sizeof(s_writes));
}

static void write_note(int64_t t_ask, int64_t t_got, int64_t t_end)
{
    uint32_t w = (uint32_t)(t_got - t_ask), us = (uint32_t)(t_end - t_got);
    s_writes.n++;
    s_writes.us += us;
    s_writes.us_waited += w;
    if (us > s_writes.us_max) s_writes.us_max = us;
    if (w > s_writes.us_waited_max) s_writes.us_waited_max = w;
}
#endif

/* encrypt the waiting data as one message and write its block */
static int w_flush(sg_store_w_t *w, bool final)
{
    size_t cap = w->first ? SG_STORE_DATA0 : SG_STORE_DATA;
    w->pt[0] = (uint8_t)w->fill;
    w->pt[1] = (uint8_t)(w->fill >> 8);
    memset(w->pt + 2 + w->fill, 0, cap - w->fill);
    size_t hdr = w->first ? SG_STORE_HEADER : 0;
    crypto_secretstream_xchacha20poly1305_push(&w->st, w->ct + hdr, NULL, w->pt, 2 + cap, NULL, 0,
                                               final ? crypto_secretstream_xchacha20poly1305_TAG_FINAL : 0);
    int rc = SG_STORE_OK;
#if CONFIG_SIMPLEGO_TEST_RX_LOAD
    int64_t t_ask = esp_timer_get_time();
#endif
    if (!sg_platform_storage_lock(LOCK_MS)) return SG_STORE_ERR_IO;
#if CONFIG_SIMPLEGO_TEST_RX_LOAD
    int64_t t_got = esp_timer_get_time();
#endif
    if (fwrite(w->ct, 1, SG_STORE_BLOCK, w->f) != SG_STORE_BLOCK) rc = SG_STORE_ERR_IO;
#if CONFIG_SIMPLEGO_TEST_RX_LOAD
    write_note(t_ask, t_got, esp_timer_get_time());
#endif
    sg_platform_storage_unlock();
    sodium_memzero(w->pt, sizeof(w->pt));
    w->fill = 0;
    w->first = false;
    return rc;
}

int sg_store_write(sg_store_w_t *w, const uint8_t *data, size_t len)
{
    if (!w || (!data && len) || w->failed) return SG_STORE_ERR_ARG;
    while (len) {
        size_t cap = w->first ? SG_STORE_DATA0 : SG_STORE_DATA;
        if (w->fill == cap) {
            int rc = w_flush(w, false);
            if (rc != SG_STORE_OK) {
                w->failed = true;
                return rc;
            }
            continue;
        }
        size_t n = cap - w->fill < len ? cap - w->fill : len;
        memcpy(w->pt + 2 + w->fill, data, n);
        w->fill += n;
        w->total += n;
        data += n;
        len -= n;
    }
    return SG_STORE_OK;
}

int sg_store_finish(sg_store_w_t *w, uint64_t *len)
{
    if (!w) return SG_STORE_ERR_ARG;
    int rc = w->failed ? SG_STORE_ERR_IO : w_flush(w, true);
    if (rc == SG_STORE_OK) {
        if (!sg_platform_storage_lock(LOCK_MS)) {
            rc = SG_STORE_ERR_IO;
        } else {
            if (fflush(w->f) != 0) rc = SG_STORE_ERR_IO;
            if (fclose(w->f) != 0) rc = SG_STORE_ERR_IO;
            w->f = NULL;
            sg_platform_storage_unlock();
        }
    }
    if (rc != SG_STORE_OK) {
        sg_store_abort(w);
        return rc;
    }
    if (len) *len = w->total;
    w_free(w);
    return SG_STORE_OK;
}

void sg_store_abort(sg_store_w_t *w)
{
    if (!w) return;
    if (sg_platform_storage_lock(LOCK_MS)) {
        if (w->f) fclose(w->f);
        w->f = NULL;
        destroy_file(w->path);
        sg_platform_storage_unlock();
    }
    w_free(w);
}

int sg_store_open(uint64_t id, sg_store_r_t **out)
{
    if (!out) return SG_STORE_ERR_ARG;
    *out = NULL;
    sg_store_r_t *r = calloc(1, sizeof(*r));
    if (!r) return SG_STORE_ERR_NOMEM;
    char path[64];
    if (!path_of(id, path, sizeof(path))) {
        free(r);
        return SG_STORE_ERR_NOKEY;
    }
    if (!sg_platform_storage_lock(LOCK_MS)) {
        free(r);
        return SG_STORE_ERR_IO;
    }
    r->f = fopen(path, "rb");
    sg_platform_storage_unlock();
    if (!r->f) {
        free(r);
        return SG_STORE_ERR_IO;
    }
    r->first = true;
    r->id = id;     /* the key is taken with the first block */
    *out = r;
    return SG_STORE_OK;
}

/* the next block, decrypted into pt; off/len set */
static int r_next(sg_store_r_t *r)
{
    if (!sg_platform_storage_lock(LOCK_MS)) return SG_STORE_ERR_IO;
    size_t got = fread(r->ct, 1, SG_STORE_BLOCK, r->f);
    sg_platform_storage_unlock();
    if (got != SG_STORE_BLOCK) return SG_STORE_ERR_AUTH;   /* cut off before FINAL */
    size_t hdr = 0;
    if (r->first) {
        uint8_t key[32];
        int k = sg_profile_store_key(r->id, key);
        if (k == 0) k = crypto_secretstream_xchacha20poly1305_init_pull(&r->st, r->ct, key);
        sodium_memzero(key, sizeof(key));
        if (k != 0) return SG_STORE_ERR_NOKEY;
        hdr = SG_STORE_HEADER;
    }
    size_t cap = r->first ? SG_STORE_DATA0 : SG_STORE_DATA;
    unsigned long long pl = 0;
    unsigned char tag = 0;
    if (crypto_secretstream_xchacha20poly1305_pull(&r->st, r->pt, &pl, &tag, r->ct + hdr, SG_STORE_BLOCK - hdr,
                                                   NULL, 0) != 0 ||
        pl != 2 + cap)
        return SG_STORE_ERR_AUTH;
    size_t n = (size_t)r->pt[0] | ((size_t)r->pt[1] << 8);
    if (n > cap) return SG_STORE_ERR_AUTH;
    bool final = tag == crypto_secretstream_xchacha20poly1305_TAG_FINAL;
    if (tag != 0 && !final) return SG_STORE_ERR_AUTH;
    /* a message that is not the last is full */
    if (!final && n != cap) return SG_STORE_ERR_AUTH;
    if (final) {
        /* nothing after the last block */
        uint8_t extra;
        if (!sg_platform_storage_lock(LOCK_MS)) return SG_STORE_ERR_IO;
        size_t more = fread(&extra, 1, 1, r->f);
        sg_platform_storage_unlock();
        if (more != 0) return SG_STORE_ERR_AUTH;
        r->done = true;
    }
    r->first = false;
    r->off = 2;
    r->len = n;
    return SG_STORE_OK;
}

int sg_store_read(sg_store_r_t *r, uint8_t *buf, size_t cap, size_t *got)
{
    if (!r || !got || (!buf && cap)) return SG_STORE_ERR_ARG;
    *got = 0;
    if (r->failed) return SG_STORE_ERR_AUTH;
    while (*got < cap) {
        if (r->len == 0) {
            if (r->done) break;
            int rc = r_next(r);
            if (rc != SG_STORE_OK) {
                r->failed = true;
                sodium_memzero(buf, *got);
                *got = 0;
                return rc;
            }
            continue;
        }
        size_t n = r->len < cap - *got ? r->len : cap - *got;
        memcpy(buf + *got, r->pt + r->off, n);
        r->off += n;
        r->len -= n;
        *got += n;
    }
    return SG_STORE_OK;
}

void sg_store_close(sg_store_r_t *r)
{
    if (!r) return;
    if (r->f && sg_platform_storage_lock(LOCK_MS)) {
        fclose(r->f);
        sg_platform_storage_unlock();
    }
    sodium_memzero(r, sizeof(*r));
    free(r);
}

/* the most data a stored file can hold, from its size on the card (the
 * exact length comes with the last block); TOO_LARGE when even the least
 * it holds is longer than max */
static int load_size(uint64_t id, size_t max, size_t *cap)
{
    char path[64];
    if (!path_of(id, path, sizeof(path))) return SG_STORE_ERR_NOKEY;
    struct stat st;
    if (!sg_platform_storage_lock(LOCK_MS)) return SG_STORE_ERR_IO;
    int s = stat(path, &st);
    sg_platform_storage_unlock();
    if (s != 0 || st.st_size < (off_t)SG_STORE_BLOCK || st.st_size % SG_STORE_BLOCK) return SG_STORE_ERR_IO;
    uint64_t blocks = (uint64_t)st.st_size / SG_STORE_BLOCK;
    uint64_t most = SG_STORE_DATA0 + (blocks - 1) * SG_STORE_DATA;
    if (most > SIZE_MAX - 1) return SG_STORE_ERR_TOO_LARGE;
    if (blocks > 1 && (uint64_t)SG_STORE_DATA0 + (blocks - 2) * SG_STORE_DATA > max)
        return SG_STORE_ERR_TOO_LARGE;
    *cap = (size_t)most < max ? (size_t)most : max;
    return SG_STORE_OK;
}

/* the end must follow: one more read gives nothing */
static int load_end(sg_store_r_t *r)
{
    uint8_t one;
    size_t more = 0;
    int rc = sg_store_read(r, &one, 1, &more);
    if (rc == SG_STORE_OK && more) rc = SG_STORE_ERR_TOO_LARGE;
    sodium_memzero(&one, 1);
    return rc;
}

int sg_store_load(uint64_t id, size_t max, uint8_t **buf, size_t *len)
{
    if (!buf || !len) return SG_STORE_ERR_ARG;
    *buf = NULL;
    *len = 0;
    size_t cap = 0;
    int sz = load_size(id, max, &cap);
    if (sz != SG_STORE_OK) return sz;
    uint8_t *b = malloc(cap ? cap : 1);
    if (!b) return SG_STORE_ERR_NOMEM;
    sg_store_r_t *r = NULL;
    int rc = sg_store_open(id, &r);
    size_t got = 0;
    if (rc == SG_STORE_OK) rc = sg_store_read(r, b, cap, &got);
    if (rc == SG_STORE_OK) rc = load_end(r);
    sg_store_close(r);
    if (rc != SG_STORE_OK) {
        sodium_memzero(b, cap);
        free(b);
        return rc;
    }
    *buf = b;
    *len = got;
    return SG_STORE_OK;
}

int sg_store_load_into(uint64_t id, uint8_t *dst, size_t cap, size_t *len, sg_store_stop_t stop, void *ctx)
{
    if (!len || (!dst && cap)) return SG_STORE_ERR_ARG;
    *len = 0;
    size_t most = 0;
    int rc = load_size(id, cap, &most);
    if (rc != SG_STORE_OK) return rc;
    sg_store_r_t *r = NULL;
    rc = sg_store_open(id, &r);
    size_t got = 0;
    while (rc == SG_STORE_OK) {
        if (stop && stop(ctx)) {
            rc = SG_STORE_ERR_CANCELLED;
            break;
        }
        size_t want = most - got < SG_STORE_STEP ? most - got : SG_STORE_STEP;
        if (want == 0) break;
        size_t n = 0;
        rc = sg_store_read(r, dst + got, want, &n);
        got += n;
        if (rc == SG_STORE_OK && n < want) break;   /* the end */
    }
    if (rc == SG_STORE_OK) rc = load_end(r);
    sg_store_close(r);
    if (rc != SG_STORE_OK) {
        sodium_memzero(dst, got);
        return rc;
    }
    *len = got;
    return SG_STORE_OK;
}

void sg_store_free(uint8_t *buf, size_t len)
{
    if (!buf) return;
    sodium_memzero(buf, len);
    free(buf);
}

int sg_store_delete(uint64_t id)
{
    char path[64];
    if (!path_of(id, path, sizeof(path))) return SG_STORE_ERR_NOKEY;
    if (!sg_platform_storage_lock(LOCK_MS)) return SG_STORE_ERR_IO;
    destroy_file(path);
    sg_platform_storage_unlock();
    return SG_STORE_OK;
}

int sg_store_put(const uint8_t *data, size_t len, uint64_t *id)
{
    sg_store_w_t *w = NULL;
    int rc = sg_store_create(id, &w);
    if (rc != SG_STORE_OK) return rc;
    rc = sg_store_write(w, data, len);
    if (rc != SG_STORE_OK) {
        sg_store_abort(w);
        return rc;
    }
    return sg_store_finish(w, NULL);
}
