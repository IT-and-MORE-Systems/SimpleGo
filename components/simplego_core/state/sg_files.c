/**
 * SimpleGo - sg_files.c
 * Received files and the vault's areas and folders (sg_files.h)
 *
 * The index (sealed, logical name "files.bin", .tmp and .old beside it):
 *   "SGF1" | version (1) | flags (1) | next id (u32) |
 *   blob count (u32) | node count (u32) | chat count (u32) |
 *   blobs:  id (u64) | size (u64) | refs (u16) | state (1) | kind (1)
 *   nodes:  id (u32) | parent (u32) | area (1) | folder (1) | flags (1) |
 *           contact (i8) | kind (1) | note (u32) | size (u64) |
 *           added (i64) | duration (i32) | blob (u64) | name (u8 + bytes)
 *   chats:  slot (1) | state (1) | kind (1) | msg id (u8 + bytes) |
 *           blob (u64) | descr (u64) | preview (u64) | item (u32) |
 *           size (u64) | duration (i32) | name (u8 + bytes)
 * all little-endian. Sealed with the profile's file key under the name of
 * the .bin file (so .old opens the same way).
 *
 * Phone 24d: names are kept up to SG_FILES_NAME_MAX - 1 bytes, but the
 * index holds at most 63 of each (shortened in the middle, as sg_name.h),
 * which is what every older firmware reads: one that finds a longer name
 * takes the whole index as damaged and starts a new one. The longer names
 * are in a file of their own ("files.nam", sealed under its own name):
 *   "SGN1" | count (u32) | entries: kind (1: an item, 2: a chat's file) |
 *           item id (u32) or slot (1) and msg id (u8 + bytes) | name (u8 + bytes)
 * A name there is taken only for an item or chat file that is still in the
 * index with that name's shortened form (an older firmware may have
 * renamed or deleted it meanwhile).
 *
 * Phone 24f: a "Recovered" folder is a system folder: found by its flag
 * (SG_FILES_FOLDER_RECOVERED), shown with the name of the current language
 * (sg_files_set_recovered_name) unless the user renamed it (then
 * SG_FILES_FOLDER_NAMED, and its own name shows). The index still keeps a
 * name for it (the language's when it was made): that is what an older
 * firmware shows, and it reads the flag byte whole, keeping both bits.
 *
 * Phone 34: deleting. A stored file is destroyed only once the index on
 * the card says that it goes (state BLOB_WRITING, "remove it at the next
 * open", which every older firmware reads the same way), so a power cut
 * leaves either the whole file, listed, or one the next open finishes.
 * And no lock waits for more than one file: smp_tasks_stopping() is read
 * before each. What a stopped deletion of a folder did not reach stays
 * listed; what is out of the index already is finished at the next open.
 *
 * Copyright (C) 2026 Sascha Dämgen, IT & MORE Systems
 * SPDX-License-Identifier: AGPL-3.0
 */
#include "sg_files.h"
#include "sg_ftype.h"
#include "sg_meta.h"
#include "sg_send.h"
#include "sg_store.h"
#include "sg_vault.h"
#include "sg_profile.h"
#include "sg_profile_keys.h"
#include "sg_name.h"
#include "smp_storage.h"
#include "core_platform.h"
#ifdef ESP_PLATFORM
#include "smp_tasks.h"
#else
bool smp_tasks_stopping(void);      /* the host tests have their own */
#endif

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <sys/stat.h>
#include "sodium.h"

#ifdef ESP_PLATFORM
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "esp_log.h"
#include "esp_heap_caps.h"
/* Phone 19u: the index's arrays in PSRAM at any size (a small calloc would
 * land in the internal RAM) */
#define IDX_CALLOC(n, s) heap_caps_calloc(n, s, MALLOC_CAP_SPIRAM)
static const char *TAG = "SG_FILES";
#define FLOGI(...) ESP_LOGI(TAG, __VA_ARGS__)
#define FLOGW(...) ESP_LOGW(TAG, __VA_ARGS__)
/* the mutex: its memory is static (the P4's lock resets the core's
 * statics, and the first caller after that makes it again) */
static StaticSemaphore_t s_mx_buf;
static SemaphoreHandle_t volatile s_mx;
static bool s_mx_claimed;
static portMUX_TYPE s_mx_mux = portMUX_INITIALIZER_UNLOCKED;
static void mx_take(void)
{
    if (!s_mx) {
        taskENTER_CRITICAL(&s_mx_mux);
        bool mine = !s_mx_claimed;
        s_mx_claimed = true;
        taskEXIT_CRITICAL(&s_mx_mux);
        if (mine) s_mx = xSemaphoreCreateRecursiveMutexStatic(&s_mx_buf);
        while (!s_mx) vTaskDelay(1);
    }
    xSemaphoreTakeRecursive(s_mx, portMAX_DELAY);
}
static void mx_give(void) { xSemaphoreGiveRecursive(s_mx); }
#else
#define FLOGI(...) do { printf("I SG_FILES: " __VA_ARGS__); printf("\n"); } while (0)
#define FLOGW(...) do { printf("W SG_FILES: " __VA_ARGS__); printf("\n"); } while (0)
static void mx_take(void) {}
static void mx_give(void) {}
#endif

#ifndef SG_STORE_DIR
#define SG_STORE_DIR SG_PROFILE_DATA_DIR
#endif

#define IDX_MAGIC     "SGF1"
#define IDX_VERSION   3             /* 2 (addendum 4): a stored file's type and mark, an item's ttl;
                                     * 3 (addendum 5): the same, sound files typed again for Audio */
#define IDX_NO_COPY   0x01          /* flags: auto copy off */
#define IDX_CLEAN     0x02          /* flags: remove metadata from received files (addendum 4) */
#define IDX_SEND_KEEP 0x04          /* flags: metadata kept when sending (Phone 18s; default: removed) */
#define IDX_MAX_BYTES (4u * 1024u * 1024u)
#define IDX_NAME_OLD  64            /* Phone 24d: a name in the index, with the NUL (older firmware's limit) */
#define NAM_MAGIC     "SGN1"
#define IDX_LEDGER    0x08          /* flags: Phone 24e: the ledger was written from this index's line */

enum { BLOB_WRITING = 0, BLOB_OK = 1 };

typedef struct {
    uint64_t id;
    uint64_t size;
    uint16_t refs;
    uint8_t state;
    uint8_t kind;
    uint8_t ftype;              /* sg_ftype_t (addendum 4) */
    uint8_t mark;               /* sg_files_mark_t */
    bool doomed;                /* Phone 34, RAM only: it goes (saved as BLOB_WRITING); destroyed
                                 * after the save, once refs is 0 */
    uint16_t going;             /* the same: references a folder's deletion takes */
} blob_t;

typedef struct {
    uint32_t id, parent;
    uint8_t area;
    uint8_t folder;
    uint8_t flags;
    int8_t contact;
    uint8_t kind;
    uint32_t note;
    uint64_t size;
    int64_t added;
    int32_t duration;
    uint64_t blob;
    int32_t ttl;                /* a disappearing message's (s), 0 none */
    char name[SG_FILES_NAME_MAX];
} node_t;

typedef struct {
    uint8_t slot;
    uint8_t state;
    uint8_t kind;
    char msg_id[SG_XFTP_MSGID_MAX + 1];
    uint64_t blob, descr, preview;
    uint32_t item;
    uint64_t size;
    int32_t duration;
    int32_t ttl;
    char name[SG_FILES_NAME_MAX];
} cref_t;

typedef struct {
    uint8_t flags;
    uint32_t next_id;
    uint32_t nblobs, nnodes, nrefs;
    uint32_t cap_blobs, cap_nodes, cap_refs;   /* Phone 19u: what the arrays hold now */
    blob_t *blobs;
    node_t *nodes;
    cref_t *refs;
} idx_t;

static idx_t *s_x;
/* Phone 24f: the shown name of "Recovered" folders ("": the stored one) */
static char s_rec_label[SG_FILES_NAME_MAX];

/* stored files received since the unlock whose mark is not read yet: the
 * automatic removal of metadata applies to them (RAM only, addendum 4) */
#define FRESH_MAX 16
static uint64_t s_fresh[FRESH_MAX];

struct sg_files_dl {
    int slot;
    char msg_id[SG_XFTP_MSGID_MAX + 1];
    char contact[SG_FILES_NAME_MAX];
    sg_store_w_t *w;
    uint64_t blob;
    uint64_t size;
    volatile uint64_t written;
    bool committed;
    uint8_t *head;              /* its first bytes (sg_ftype_sniff), in memory only */
    size_t head_n, head_cap;
};

/* ---------------------------------------------------------------------
 * Small things
 * ------------------------------------------------------------------- */

sg_area_t sg_files_area_of(sg_xftp_kind_t kind)
{
    switch (kind) {
    case SG_XFTP_KIND_IMAGE: return SG_AREA_PHOTOS;
    case SG_XFTP_KIND_VIDEO: return SG_AREA_VIDEOS;     /* addendum 4: an area of its own */
    case SG_XFTP_KIND_VOICE: return SG_AREA_VOICE;
    default: return SG_AREA_FILES;
    }
}

/* a name into a node or a chat's reference: control characters as spaces;
 * Phone 24d: a long one loses its middle, never its extension (sg_name.h,
 * as the chat's record keeps a file's name) */
static void copy_name(char *out, const char *s)
{
    sg_name_fit(out, SG_FILES_NAME_MAX, s, false);
}

static bool name_ok(const char *s)
{
    if (!s) return false;
    for (const char *p = s; *p; p++) {
        if (*p != ' ') return true;
    }
    return false;
}

static int64_t now_s(void)
{
    return (int64_t)time(NULL);
}

static bool idx_name(const char *ext, char out[13])
{
    char logical[16];
    snprintf(logical, sizeof(logical), "files.%s", ext);
    return sg_profile_file_name(logical, out);
}

/* ---------------------------------------------------------------------
 * Serialising
 * ------------------------------------------------------------------- */

typedef struct {
    uint8_t *b;
    size_t len, cap;
    bool bad;
} wbuf_t;

static void put(wbuf_t *w, const void *d, size_t n)
{
    if (w->bad) return;
    if (w->len + n > w->cap) {
        size_t nc = w->cap ? w->cap * 2 : 4096;
        while (nc < w->len + n) nc *= 2;
        uint8_t *nb = malloc(nc);
        if (!nb) {
            w->bad = true;
            return;
        }
        if (w->b) {
            memcpy(nb, w->b, w->len);
            sodium_memzero(w->b, w->cap);
            free(w->b);
        }
        w->b = nb;
        w->cap = nc;
    }
    memcpy(w->b + w->len, d, n);
    w->len += n;
}

static void put_le(wbuf_t *w, uint64_t v, int n)
{
    uint8_t t[8];
    for (int i = 0; i < n; i++) t[i] = (uint8_t)(v >> (8 * i));
    put(w, t, (size_t)n);
}

static void put_str(wbuf_t *w, const char *s, size_t max)
{
    size_t n = strnlen(s, max - 1);
    put_le(w, n, 1);
    put(w, s, n);
}

typedef struct {
    const uint8_t *b;
    size_t len, pos;
    bool bad;
} rbuf_t;

static uint64_t get_le(rbuf_t *r, int n)
{
    if (r->bad || r->pos + (size_t)n > r->len) {
        r->bad = true;
        return 0;
    }
    uint64_t v = 0;
    for (int i = n - 1; i >= 0; i--) v = (v << 8) | r->b[r->pos + (size_t)i];
    r->pos += (size_t)n;
    return v;
}

static void get_str(rbuf_t *r, char *out, size_t max)
{
    size_t n = (size_t)get_le(r, 1);
    if (r->bad || n > max - 1 || r->pos + n > r->len) {
        r->bad = true;
        out[0] = '\0';
        return;
    }
    memcpy(out, r->b + r->pos, n);
    out[n] = '\0';
    r->pos += n;
}

static void idx_free(idx_t *x)
{
    if (!x) return;
    if (x->blobs) {
        sodium_memzero(x->blobs, x->cap_blobs * sizeof(blob_t));
        free(x->blobs);
    }
    if (x->nodes) {
        sodium_memzero(x->nodes, x->cap_nodes * sizeof(node_t));
        free(x->nodes);
    }
    if (x->refs) {
        sodium_memzero(x->refs, x->cap_refs * sizeof(cref_t));
        free(x->refs);
    }
    sodium_memzero(x, sizeof(*x));
    free(x);
}

/* Phone 19u: the arrays grow with the index (doubling, at most their
 * _MAX), so a vault with few files holds a few KB, not 0.9 MB. A grown
 * array is a new block: the old one is zeroed and freed, so a pointer into
 * it is stale afterwards. Who adds holds no pointer into the same array
 * across the add (node_find again after it), or makes room first
 * (idx_room). */
#define IDX_FIRST_CAP 32u
#ifndef IDX_CALLOC
#define IDX_CALLOC(n, s) calloc(n, s)
#endif

static bool grow(void **arr, uint32_t *cap, uint32_t need, uint32_t max, size_t elem)
{
    if (need <= *cap) return true;
    if (need > max) return false;
    uint32_t nc = *cap ? *cap : IDX_FIRST_CAP;
    while (nc < need) nc *= 2;
    if (nc > max) nc = max;
    void *a = IDX_CALLOC(nc, elem);
    if (!a) return false;
    if (*arr) {
        memcpy(a, *arr, (size_t)*cap * elem);
        sodium_memzero(*arr, (size_t)*cap * elem);
        free(*arr);
    }
    *arr = a;
    *cap = nc;
    return true;
}

/* room for more entries in x (false: past the _MAX, or no memory) */
static bool idx_room(idx_t *x, uint32_t blobs, uint32_t nodes, uint32_t refs)
{
    return grow((void **)&x->blobs, &x->cap_blobs, x->nblobs + blobs, SG_FILES_BLOBS_MAX, sizeof(blob_t)) &&
           grow((void **)&x->nodes, &x->cap_nodes, x->nnodes + nodes, SG_FILES_NODES_MAX, sizeof(node_t)) &&
           grow((void **)&x->refs, &x->cap_refs, x->nrefs + refs, SG_FILES_REFS_MAX, sizeof(cref_t));
}

static idx_t *idx_new(void)
{
    idx_t *x = calloc(1, sizeof(*x));
    if (!x) return NULL;
    if (!idx_room(x, 1, 1, 1)) {
        idx_free(x);
        return NULL;
    }
    x->next_id = 1;
    return x;
}

/* Phone 24d: a name as the index holds it (what an older firmware reads) */
static void short_name(char out[IDX_NAME_OLD], const char *name)
{
    sg_name_fit(out, IDX_NAME_OLD, name, false);
}

static void put_name(wbuf_t *w, const char *name)
{
    char s[IDX_NAME_OLD];
    short_name(s, name);
    put_str(w, s, sizeof(s));
}

static void serialise(const idx_t *x, wbuf_t *w)
{
    put(w, IDX_MAGIC, 4);
    put_le(w, IDX_VERSION, 1);
    put_le(w, x->flags, 1);
    put_le(w, x->next_id, 4);
    put_le(w, x->nblobs, 4);
    put_le(w, x->nnodes, 4);
    put_le(w, x->nrefs, 4);
    for (uint32_t i = 0; i < x->nblobs; i++) {
        const blob_t *b = &x->blobs[i];
        put_le(w, b->id, 8);
        put_le(w, b->size, 8);
        put_le(w, b->refs, 2);
        put_le(w, b->doomed ? BLOB_WRITING : b->state, 1);
        put_le(w, b->kind, 1);
        put_le(w, b->ftype, 1);
        put_le(w, b->mark, 1);
    }
    for (uint32_t i = 0; i < x->nnodes; i++) {
        const node_t *n = &x->nodes[i];
        put_le(w, n->id, 4);
        put_le(w, n->parent, 4);
        put_le(w, n->area, 1);
        put_le(w, n->folder, 1);
        put_le(w, n->flags, 1);
        put_le(w, (uint8_t)n->contact, 1);
        put_le(w, n->kind, 1);
        put_le(w, n->note, 4);
        put_le(w, n->size, 8);
        put_le(w, (uint64_t)n->added, 8);
        put_le(w, (uint32_t)n->duration, 4);
        put_le(w, n->blob, 8);
        put_le(w, (uint32_t)n->ttl, 4);
        put_name(w, n->name);
    }
    for (uint32_t i = 0; i < x->nrefs; i++) {
        const cref_t *c = &x->refs[i];
        put_le(w, c->slot, 1);
        put_le(w, c->state, 1);
        put_le(w, c->kind, 1);
        put_str(w, c->msg_id, sizeof(c->msg_id));
        put_le(w, c->blob, 8);
        put_le(w, c->descr, 8);
        put_le(w, c->preview, 8);
        put_le(w, c->item, 4);
        put_le(w, c->size, 8);
        put_le(w, (uint32_t)c->duration, 4);
        put_le(w, (uint32_t)c->ttl, 4);
        put_name(w, c->name);
    }
}

static bool deserialise(idx_t *x, const uint8_t *b, size_t len)
{
    rbuf_t r = { .b = b, .len = len };
    if (len < 4 || memcmp(b, IDX_MAGIC, 4) != 0) return false;
    r.pos = 4;
    /* version 1 (before addendum 4): no types, marks or ttl (all 0: read
     * again by sg_files_classify) */
    uint32_t ver = (uint32_t)get_le(&r, 1);
    if (ver < 1 || ver > IDX_VERSION) return false;
    bool v2 = ver >= 2;
    x->flags = (uint8_t)get_le(&r, 1);
    x->next_id = (uint32_t)get_le(&r, 4);
    x->nblobs = (uint32_t)get_le(&r, 4);
    x->nnodes = (uint32_t)get_le(&r, 4);
    x->nrefs = (uint32_t)get_le(&r, 4);
    if (r.bad || x->nblobs > SG_FILES_BLOBS_MAX || x->nnodes > SG_FILES_NODES_MAX || x->nrefs > SG_FILES_REFS_MAX)
        return false;
    {
        /* the arrays for the counts read (x is new: its counts were 0) */
        uint32_t nb = x->nblobs, nn = x->nnodes, nr = x->nrefs;
        x->nblobs = x->nnodes = x->nrefs = 0;
        bool room = idx_room(x, nb, nn, nr);
        x->nblobs = nb;
        x->nnodes = nn;
        x->nrefs = nr;
        if (!room) {
            x->nblobs = x->nnodes = x->nrefs = 0;
            return false;
        }
    }
    for (uint32_t i = 0; i < x->nblobs; i++) {
        blob_t *bl = &x->blobs[i];
        bl->id = get_le(&r, 8);
        bl->size = get_le(&r, 8);
        bl->refs = (uint16_t)get_le(&r, 2);
        bl->state = (uint8_t)get_le(&r, 1);
        bl->kind = (uint8_t)get_le(&r, 1);
        if (v2) {
            bl->ftype = (uint8_t)get_le(&r, 1);
            bl->mark = (uint8_t)get_le(&r, 1);
            /* version 2 knew no Audio area: files it found nothing in, sound
             * files and videos (an MP4 may hold sound only) are read again
             * by sg_files_classify (addendum 5) */
            if (ver == 2 && (bl->ftype == SG_FT_OTHER || bl->ftype == SG_FT_MP3 || bl->ftype == SG_FT_M4A ||
                             bl->ftype == SG_FT_MP4)) {
                bl->ftype = SG_FT_UNCHECKED;
                bl->mark = SG_MARK_UNCHECKED;       /* read again with its new type */
            }
        }
    }
    for (uint32_t i = 0; i < x->nnodes; i++) {
        node_t *n = &x->nodes[i];
        n->id = (uint32_t)get_le(&r, 4);
        n->parent = (uint32_t)get_le(&r, 4);
        n->area = (uint8_t)get_le(&r, 1);
        n->folder = (uint8_t)get_le(&r, 1);
        n->flags = (uint8_t)get_le(&r, 1);
        n->contact = (int8_t)(uint8_t)get_le(&r, 1);
        n->kind = (uint8_t)get_le(&r, 1);
        n->note = (uint32_t)get_le(&r, 4);
        n->size = get_le(&r, 8);
        n->added = (int64_t)get_le(&r, 8);
        n->duration = (int32_t)(uint32_t)get_le(&r, 4);
        n->blob = get_le(&r, 8);
        if (v2) n->ttl = (int32_t)(uint32_t)get_le(&r, 4);
        get_str(&r, n->name, sizeof(n->name));
        if (n->area >= SG_AREA_COUNT || n->id == 0) r.bad = true;
    }
    for (uint32_t i = 0; i < x->nrefs; i++) {
        cref_t *c = &x->refs[i];
        c->slot = (uint8_t)get_le(&r, 1);
        c->state = (uint8_t)get_le(&r, 1);
        c->kind = (uint8_t)get_le(&r, 1);
        get_str(&r, c->msg_id, sizeof(c->msg_id));
        c->blob = get_le(&r, 8);
        c->descr = get_le(&r, 8);
        c->preview = get_le(&r, 8);
        c->item = (uint32_t)get_le(&r, 4);
        c->size = get_le(&r, 8);
        c->duration = (int32_t)(uint32_t)get_le(&r, 4);
        if (v2) c->ttl = (int32_t)(uint32_t)get_le(&r, 4);
        get_str(&r, c->name, sizeof(c->name));
    }
    return !r.bad && r.pos == len;
}

/* ---------------------------------------------------------------------
 * The index on the card
 * ------------------------------------------------------------------- */

static int read_whole(const char *path, uint8_t **out, size_t *len)
{
    *out = NULL;
    *len = 0;
    if (!sg_platform_storage_lock(5000)) return -1;
    FILE *f = fopen(path, "rb");
    int rc = -1;
    if (f) {
        fseek(f, 0, SEEK_END);
        long size = ftell(f);
        fseek(f, 0, SEEK_SET);
        if (size > SG_SEAL_OVERHEAD && (unsigned long)size <= IDX_MAX_BYTES + 4096) {
            uint8_t *b = malloc((size_t)size);
            if (b && fread(b, 1, (size_t)size, f) == (size_t)size) {
                *out = b;
                *len = (size_t)size;
                rc = 0;
            } else {
                free(b);
            }
        }
        fclose(f);
    }
    sg_platform_storage_unlock();
    return rc;
}

/* opens a sealed index file: 1 ok, 0 not there, -1 damaged */
static int idx_load_one(const char *ext, const char *bin83, idx_t *x)
{
    char n83[13], path[64];
    if (!idx_name(ext, n83)) return -1;
    snprintf(path, sizeof(path), "%s/%s", SG_STORE_DIR, n83);
    struct stat st;
    if (!sg_platform_storage_lock(5000)) return -1;
    bool there = stat(path, &st) == 0;
    sg_platform_storage_unlock();
    if (!there) return 0;
    uint8_t *raw = NULL;
    size_t rl = 0;
    if (read_whole(path, &raw, &rl) != 0) return -1;
    /* the padding (to 4 KB) follows the sealed part: its length first */
    int rc = -1;
    if (rl >= 4 + SG_SEAL_OVERHEAD) {
        size_t sl = (size_t)raw[0] | ((size_t)raw[1] << 8) | ((size_t)raw[2] << 16) | ((size_t)raw[3] << 24);
        if (sl >= SG_SEAL_OVERHEAD && sl <= rl - 4) {
            size_t pl = sl - SG_SEAL_OVERHEAD;
            uint8_t *pt = malloc(pl ? pl : 1);
            if (pt && sg_profile_file_open(bin83, raw + 4, sl, pt) == 0) rc = deserialise(x, pt, pl) ? 1 : -1;
            if (pt) {
                sodium_memzero(pt, pl);
                free(pt);
            }
        }
    }
    free(raw);
    return rc;
}

static int names_save(const idx_t *x);
static int led_save(void);

static int idx_save(void)
{
    idx_t *x = s_x;
    char bin83[13], tmp83[13], old83[13];
    if (!idx_name("bin", bin83) || !idx_name("tmp", tmp83) || !idx_name("old", old83)) return SG_FILES_ERR_CLOSED;
    wbuf_t w = { 0 };
    serialise(x, &w);
    if (w.bad || w.len > IDX_MAX_BYTES) {
        if (w.b) {
            sodium_memzero(w.b, w.cap);
            free(w.b);
        }
        return SG_FILES_ERR_NOMEM;
    }
    size_t sl = w.len + SG_SEAL_OVERHEAD;
    size_t total = ((4 + sl + 4095) / 4096) * 4096;
    uint8_t *out = calloc(1, total);
    int rc = SG_FILES_ERR_NOMEM;
    if (out) {
        out[0] = (uint8_t)sl;
        out[1] = (uint8_t)(sl >> 8);
        out[2] = (uint8_t)(sl >> 16);
        out[3] = (uint8_t)(sl >> 24);
        if (sg_profile_file_seal(bin83, w.b, w.len, out + 4) != 0) {
            rc = SG_FILES_ERR_CLOSED;
        } else {
            randombytes_buf(out + 4 + sl, total - 4 - sl);
            char tp[64], bp[64], op[64];
            snprintf(tp, sizeof(tp), "%s/%s", SG_STORE_DIR, tmp83);
            snprintf(bp, sizeof(bp), "%s/%s", SG_STORE_DIR, bin83);
            snprintf(op, sizeof(op), "%s/%s", SG_STORE_DIR, old83);
            rc = SG_FILES_ERR_IO;
            if (sg_platform_storage_lock(5000)) {
                FILE *f = fopen(tp, "wb");
                bool ok = f && fwrite(out, 1, total, f) == total;
                if (f && fclose(f) != 0) ok = false;
                if (ok) {
                    remove(op);
                    struct stat st;
                    bool had = stat(bp, &st) == 0;
                    if (!had || rename(bp, op) == 0) {
                        if (rename(tp, bp) == 0) {
                            remove(op);
                            rc = SG_FILES_OK;
                        } else if (had) {
                            rename(op, bp);
                        }
                    }
                }
                if (rc != SG_FILES_OK) remove(tp);
                sg_platform_storage_unlock();
            }
        }
        sodium_memzero(out, total);
        free(out);
    }
    sodium_memzero(w.b, w.cap);
    free(w.b);
    if (rc != SG_FILES_OK) FLOGW("index not saved (%d)", rc);
    else {
        names_save(x);          /* Phone 24d: after the index (an older one keeps working without) */
        led_save();             /* Phone 24e: what recovery would bring back */
    }
    return rc;
}

/* ---------------------------------------------------------------------
 * Phone 24d: the names longer than the index holds ("files.nam")
 * ------------------------------------------------------------------- */

static int names_save(const idx_t *x)
{
    char nam83[13], nmt83[13];
    if (!idx_name("nam", nam83) || !idx_name("nmt", nmt83)) return SG_FILES_ERR_CLOSED;
    char np[64], tp[64];
    snprintf(np, sizeof(np), "%s/%s", SG_STORE_DIR, nam83);
    snprintf(tp, sizeof(tp), "%s/%s", SG_STORE_DIR, nmt83);
    wbuf_t w = { 0 };
    put(&w, NAM_MAGIC, 4);
    put_le(&w, 0, 4);                   /* the count, set below */
    uint32_t count = 0;
    for (uint32_t i = 0; i < x->nnodes; i++) {
        const node_t *n = &x->nodes[i];
        if (strlen(n->name) < IDX_NAME_OLD) continue;
        put_le(&w, 1, 1);
        put_le(&w, n->id, 4);
        put_str(&w, n->name, sizeof(n->name));
        count++;
    }
    for (uint32_t i = 0; i < x->nrefs; i++) {
        const cref_t *c = &x->refs[i];
        if (strlen(c->name) < IDX_NAME_OLD) continue;
        put_le(&w, 2, 1);
        put_le(&w, c->slot, 1);
        put_str(&w, c->msg_id, sizeof(c->msg_id));
        put_str(&w, c->name, sizeof(c->name));
        count++;
    }
    int rc = SG_FILES_OK;
    if (w.bad) {
        rc = SG_FILES_ERR_NOMEM;
    } else if (!count) {
        if (sg_platform_storage_lock(5000)) {
            remove(np);
            sg_platform_storage_unlock();
        }
    } else {
        for (int k = 0; k < 4; k++) w.b[4 + k] = (uint8_t)(count >> (8 * k));
        size_t sl = w.len + SG_SEAL_OVERHEAD, total = 4 + sl;
        uint8_t *out = calloc(1, total);
        rc = SG_FILES_ERR_NOMEM;
        if (out) {
            for (int k = 0; k < 4; k++) out[k] = (uint8_t)(sl >> (8 * k));
            rc = SG_FILES_ERR_CLOSED;
            if (sg_profile_file_seal(nam83, w.b, w.len, out + 4) == 0) {
                rc = SG_FILES_ERR_IO;
                if (sg_platform_storage_lock(5000)) {
                    FILE *fp = fopen(tp, "wb");
                    bool ok = fp && fwrite(out, 1, total, fp) == total;
                    if (fp && fclose(fp) != 0) ok = false;
                    if (ok) {
                        remove(np);
                        if (rename(tp, np) == 0) rc = SG_FILES_OK;
                    }
                    if (rc != SG_FILES_OK) remove(tp);
                    sg_platform_storage_unlock();
                }
            }
            sodium_memzero(out, total);
            free(out);
        }
    }
    if (w.b) {
        sodium_memzero(w.b, w.cap);
        free(w.b);
    }
    if (rc != SG_FILES_OK) FLOGW("long names not saved (%d)", rc);
    return rc;
}

static node_t *node_find(uint32_t id);
static cref_t *cref_find(int slot, const char *msg_id);

/* the long names back into the index just loaded, each where the index
 * still has its shortened form */
static void names_load(void)
{
    char nam83[13], path[64];
    if (!idx_name("nam", nam83)) return;
    snprintf(path, sizeof(path), "%s/%s", SG_STORE_DIR, nam83);
    struct stat st;
    if (!sg_platform_storage_lock(5000)) return;
    bool there = stat(path, &st) == 0;
    sg_platform_storage_unlock();
    if (!there) return;
    uint8_t *raw = NULL;
    size_t rl = 0;
    if (read_whole(path, &raw, &rl) != 0) return;
    size_t sl = rl >= 4 ? ((size_t)raw[0] | ((size_t)raw[1] << 8) | ((size_t)raw[2] << 16) | ((size_t)raw[3] << 24)) : 0;
    uint8_t *pt = NULL;
    size_t pl = 0;
    if (sl >= SG_SEAL_OVERHEAD && sl <= rl - 4) {
        pl = sl - SG_SEAL_OVERHEAD;
        pt = malloc(pl ? pl : 1);
        if (pt && sg_profile_file_open(nam83, raw + 4, sl, pt) != 0) {
            sodium_memzero(pt, pl);
            free(pt);
            pt = NULL;
        }
    }
    free(raw);
    if (!pt) {
        FLOGW("long names not read");
        return;
    }
    rbuf_t r = { .b = pt, .len = pl };
    int taken = 0;
    if (pl >= 8 && memcmp(pt, NAM_MAGIC, 4) == 0) {
        r.pos = 4;
        uint32_t count = (uint32_t)get_le(&r, 4);
        char *name = malloc(SG_FILES_NAME_MAX);
        char mid[SG_XFTP_MSGID_MAX + 1], s[IDX_NAME_OLD];
        for (uint32_t i = 0; name && i < count && !r.bad; i++) {
            uint8_t kind = (uint8_t)get_le(&r, 1);
            char *have = NULL;
            if (kind == 1) {
                node_t *n = node_find((uint32_t)get_le(&r, 4));
                have = n ? n->name : NULL;
            } else if (kind == 2) {
                int slot = (int)get_le(&r, 1);
                get_str(&r, mid, sizeof(mid));
                cref_t *c = r.bad ? NULL : cref_find(slot, mid);
                have = c ? c->name : NULL;
            } else {
                r.bad = true;
            }
            get_str(&r, name, SG_FILES_NAME_MAX);
            if (r.bad || !have) continue;
            short_name(s, name);
            if (strcmp(have, s) != 0) continue;     /* renamed meanwhile */
            memcpy(have, name, SG_FILES_NAME_MAX);
            taken++;
        }
        if (name) {
            sodium_memzero(name, SG_FILES_NAME_MAX);
            free(name);
        }
        sodium_memzero(mid, sizeof(mid));
    }
    sodium_memzero(pt, pl);
    free(pt);
    (void)taken;
}

/* ---------------------------------------------------------------------
 * Phone 24e: the ledger of the profile's stored files ("files.led")
 *
 * Every stored file of the vault (an item's or a chat's; not a
 * description, a preview or a disappearing message's file) is listed in
 * a file of its own, sealed with the profile's file key under its own
 * name and padded to 4 KB like the index:
 *   "SGL1" | count (u32) | entries: blob id (u64) | size (u64) | kind (1) |
 *           ftype (1) | duration (i32) | added (i64) | name (u8 + bytes)
 * An older firmware does not know the file and leaves it alone. When the
 * index loses files, the ledger still names them; recovery opens each one
 * listed and missing from the index with its own key and adds it back.
 * The card's directory is never read for it, so the other profile's files
 * are never opened, counted or timed.
 *
 * The ledger is written after the index whenever what it lists changed,
 * as the index's files and the lost ones it listed before (those whose
 * stored file is gone are dropped). The index's flag IDX_LEDGER says the
 * ledger was written from this index's line: an index without it (a new
 * one after damage, here or by an older firmware) makes recovery due; the
 * flag is set when a recovery ran to its end.
 * ------------------------------------------------------------------- */

#define LED_MAGIC "SGL1"

typedef struct {
    uint64_t id;
    uint64_t size;
    uint8_t kind;
    uint8_t ftype;
    int32_t duration;
    int64_t added;
    char name[SG_FILES_NAME_MAX];
} led_t;

/* the lost files the ledger listed (in none of the index's), loaded with
 * the first write of the ledger or by recovery; RAM only */
static led_t *s_lost;
static uint32_t s_nlost, s_cap_lost;
static bool s_lost_loaded;
static uint8_t s_led_hash[32];          /* of the ledger last written or read (0: none) */
static bool s_rec_due;                  /* the index came without IDX_LEDGER */

static void lost_free(void)
{
    if (s_lost) {
        sodium_memzero(s_lost, (size_t)s_cap_lost * sizeof(led_t));
        free(s_lost);
    }
    s_lost = NULL;
    s_nlost = s_cap_lost = 0;
    s_lost_loaded = false;
    sodium_memzero(s_led_hash, sizeof(s_led_hash));
}

static bool lost_add(const led_t *e)
{
    if (!grow((void **)&s_lost, &s_cap_lost, s_nlost + 1, SG_FILES_BLOBS_MAX, sizeof(led_t))) return false;
    s_lost[s_nlost++] = *e;
    return true;
}

static void lost_remove_at(uint32_t i)
{
    s_lost[i] = s_lost[s_nlost - 1];
    sodium_memzero(&s_lost[--s_nlost], sizeof(led_t));
}

static bool blob_exists(uint64_t id)
{
    char n83[13], path[64];
    if (!sg_store_name(id, n83)) return false;
    snprintf(path, sizeof(path), "%s/%s", SG_STORE_DIR, n83);
    struct stat st;
    if (!sg_platform_storage_lock(5000)) return true;       /* not known: kept */
    bool there = stat(path, &st) == 0;
    sg_platform_storage_unlock();
    return there;
}

/* a sealed side file into a new buffer (*pt, *pl: wipe and free): 1 ok,
 * 0 not there, -1 damaged or not this profile's */
static int side_load(const char *ext, uint8_t **pt, size_t *pl)
{
    *pt = NULL;
    *pl = 0;
    char n83[13], path[64];
    if (!idx_name(ext, n83)) return -1;
    snprintf(path, sizeof(path), "%s/%s", SG_STORE_DIR, n83);
    struct stat st;
    if (!sg_platform_storage_lock(5000)) return -1;
    bool there = stat(path, &st) == 0;
    sg_platform_storage_unlock();
    if (!there) return 0;
    uint8_t *raw = NULL;
    size_t rl = 0;
    if (read_whole(path, &raw, &rl) != 0) return -1;
    int rc = -1;
    size_t sl = rl >= 4 ? ((size_t)raw[0] | ((size_t)raw[1] << 8) | ((size_t)raw[2] << 16) | ((size_t)raw[3] << 24)) : 0;
    if (sl >= SG_SEAL_OVERHEAD && sl <= rl - 4) {
        size_t n = sl - SG_SEAL_OVERHEAD;
        uint8_t *b = malloc(n ? n : 1);
        if (b && sg_profile_file_open(n83, raw + 4, sl, b) == 0) {
            *pt = b;
            *pl = n;
            rc = 1;
        } else if (b) {
            sodium_memzero(b, n);
            free(b);
        }
    }
    free(raw);
    return rc;
}

/* a side file sealed and written in place of the old one (through tmp),
 * padded to 4 KB when pad */
static int side_save(const char *ext, const char *tmp_ext, const uint8_t *pt, size_t pl, bool pad)
{
    char n83[13], t83[13];
    if (!idx_name(ext, n83) || !idx_name(tmp_ext, t83)) return SG_FILES_ERR_CLOSED;
    char np[64], tp[64];
    snprintf(np, sizeof(np), "%s/%s", SG_STORE_DIR, n83);
    snprintf(tp, sizeof(tp), "%s/%s", SG_STORE_DIR, t83);
    size_t sl = pl + SG_SEAL_OVERHEAD;
    size_t total = pad ? ((4 + sl + 4095) / 4096) * 4096 : 4 + sl;
    uint8_t *out = calloc(1, total);
    if (!out) return SG_FILES_ERR_NOMEM;
    int rc = SG_FILES_ERR_CLOSED;
    for (int k = 0; k < 4; k++) out[k] = (uint8_t)(sl >> (8 * k));
    if (sg_profile_file_seal(n83, pt, pl, out + 4) == 0) {
        if (total > 4 + sl) randombytes_buf(out + 4 + sl, total - 4 - sl);
        rc = SG_FILES_ERR_IO;
        if (sg_platform_storage_lock(5000)) {
            FILE *fp = fopen(tp, "wb");
            bool ok = fp && fwrite(out, 1, total, fp) == total;
            if (fp && fclose(fp) != 0) ok = false;
            if (ok) {
                remove(np);
                if (rename(tp, np) == 0) rc = SG_FILES_OK;
            }
            if (rc != SG_FILES_OK) remove(tp);
            sg_platform_storage_unlock();
        }
    }
    sodium_memzero(out, total);
    free(out);
    return rc;
}

static int cmp_u64(const void *a, const void *b)
{
    uint64_t x = *(const uint64_t *)a, y = *(const uint64_t *)b;
    return x < y ? -1 : x > y;
}

/* the index's stored file ids, sorted (for "is it in the index") */
static uint64_t *index_ids(uint32_t *n)
{
    *n = s_x->nblobs;
    uint64_t *ids = IDX_CALLOC(*n ? *n : 1, sizeof(uint64_t));
    if (!ids) return NULL;
    for (uint32_t i = 0; i < *n; i++) ids[i] = s_x->blobs[i].id;
    qsort(ids, *n, sizeof(uint64_t), cmp_u64);
    return ids;
}

static bool in_ids(const uint64_t *ids, uint32_t n, uint64_t id)
{
    return n && bsearch(&id, ids, n, sizeof(uint64_t), cmp_u64) != NULL;
}

static bool led_entry(rbuf_t *r, led_t *e)
{
    memset(e, 0, sizeof(*e));
    e->id = get_le(r, 8);
    e->size = get_le(r, 8);
    e->kind = (uint8_t)get_le(r, 1);
    e->ftype = (uint8_t)get_le(r, 1);
    e->duration = (int32_t)(uint32_t)get_le(r, 4);
    e->added = (int64_t)get_le(r, 8);
    get_str(r, e->name, sizeof(e->name));
    if (e->ftype >= SG_FT_COUNT) e->ftype = SG_FT_UNCHECKED;
    return !r->bad && e->id != 0;
}

/* the ledger's lost files into s_lost (once per opening): those it lists
 * that the index does not hold and whose stored file is still there */
static void lost_load(void)
{
    if (s_lost_loaded) return;
    s_lost_loaded = true;
    uint8_t *pt = NULL;
    size_t pl = 0;
    int rc = side_load("led", &pt, &pl);
    if (rc != 1) {
        if (rc < 0) FLOGW("ledger not read");
        return;
    }
    rbuf_t r = { .b = pt, .len = pl };
    if (pl >= 8 && memcmp(pt, LED_MAGIC, 4) == 0) {
        r.pos = 4;
        uint32_t count = (uint32_t)get_le(&r, 4), nids = 0;
        uint64_t *ids = index_ids(&nids);
        led_t *e = malloc(sizeof(*e));
        for (uint32_t i = 0; ids && e && i < count && i < SG_FILES_BLOBS_MAX; i++) {
            if (!led_entry(&r, e)) break;
            /* in the index, or its stored file gone (deleted by an older firmware) */
            if (in_ids(ids, nids, e->id) || !blob_exists(e->id)) continue;
            if (!lost_add(e)) break;
        }
        if (e) {
            sodium_memzero(e, sizeof(*e));
            free(e);
        }
        if (ids) free(ids);
    }
    /* as written: a ledger that lists the same is not written again */
    crypto_hash_sha256(s_led_hash, pt, pl);
    sodium_memzero(pt, pl);
    free(pt);
}

/* what an index entry's file is known as: from its first item, else its
 * chat; a disappearing message's file is not listed */
typedef struct {
    uint64_t blob;
    const char *name;
    int64_t added;
    int32_t duration;
    bool timed;
    bool item;
} use_t;

static int cmp_use(const void *a, const void *b)
{
    const use_t *x = a, *y = b;
    if (x->blob != y->blob) return x->blob < y->blob ? -1 : 1;
    return (int)y->item - (int)x->item;     /* items first */
}

static void put_led(wbuf_t *w, uint64_t id, uint64_t size, uint8_t kind, uint8_t ftype, int32_t dur, int64_t added,
                    const char *name)
{
    put_le(w, id, 8);
    put_le(w, size, 8);
    put_le(w, kind, 1);
    put_le(w, ftype, 1);
    put_le(w, (uint32_t)dur, 4);
    put_le(w, (uint64_t)added, 8);
    put_str(w, name, SG_FILES_NAME_MAX);
}

/* the ledger after the index (the mutex is held); nothing is written when
 * it lists the same as before */
static int led_save(void)
{
    lost_load();
    uint32_t nu = 0;
    use_t *u = IDX_CALLOC(s_x->nnodes + s_x->nrefs + 1, sizeof(use_t));
    if (!u) return SG_FILES_ERR_NOMEM;
    for (uint32_t i = 0; i < s_x->nnodes; i++) {
        const node_t *n = &s_x->nodes[i];
        if (n->folder || !n->blob || n->note) continue;
        u[nu++] = (use_t){ n->blob, n->name, n->added, n->duration, n->ttl > 0, true };
    }
    for (uint32_t i = 0; i < s_x->nrefs; i++) {
        const cref_t *c = &s_x->refs[i];
        if (!c->blob || c->state != SG_FILES_CHAT_STORED) continue;
        u[nu++] = (use_t){ c->blob, c->name, 0, c->duration, c->ttl > 0, false };
    }
    qsort(u, nu, sizeof(use_t), cmp_use);
    wbuf_t w = { 0 };
    put(&w, LED_MAGIC, 4);
    put_le(&w, 0, 4);
    uint32_t count = 0;
    for (uint32_t i = 0; i < s_x->nblobs; i++) {
        const blob_t *b = &s_x->blobs[i];
        if (b->state != BLOB_OK || b->doomed) continue;
        use_t key = { .blob = b->id };
        /* the first use of it (items sort first) */
        uint32_t lo = 0, hi = nu;
        while (lo < hi) {
            uint32_t mid = (lo + hi) / 2;
            if (u[mid].blob < key.blob) lo = mid + 1;
            else hi = mid;
        }
        if (lo >= nu || u[lo].blob != b->id) continue;      /* a description or a preview */
        bool timed = false;
        for (uint32_t k = lo; k < nu && u[k].blob == b->id; k++) timed |= u[k].timed;
        if (timed) continue;
        put_led(&w, b->id, b->size, b->kind, b->ftype, u[lo].duration, u[lo].added, u[lo].name);
        count++;
    }
    for (uint32_t i = 0; i < s_nlost; i++) {
        const led_t *e = &s_lost[i];
        put_led(&w, e->id, e->size, e->kind, e->ftype, e->duration, e->added, e->name);
        count++;
    }
    sodium_memzero(u, (size_t)(s_x->nnodes + s_x->nrefs + 1) * sizeof(use_t));
    free(u);
    int rc = SG_FILES_OK;
    if (w.bad) {
        rc = SG_FILES_ERR_NOMEM;
    } else {
        for (int k = 0; k < 4; k++) w.b[4 + k] = (uint8_t)(count >> (8 * k));
        uint8_t h[32];
        crypto_hash_sha256(h, w.b, w.len);
        static const uint8_t none[32];
        /* a profile that never had a ledger and lists nothing writes none
         * (an emergency profile not used leaves nothing on the card) */
        bool first_empty = count == 0 && sodium_memcmp(s_led_hash, none, sizeof(none)) == 0;
        if (!first_empty && sodium_memcmp(h, s_led_hash, sizeof(h)) != 0) {
            rc = side_save("led", "ldt", w.b, w.len, true);
            if (rc == SG_FILES_OK) memcpy(s_led_hash, h, sizeof(h));
            else FLOGW("ledger not saved (%d)", rc);
        }
    }
    if (w.b) {
        sodium_memzero(w.b, w.cap);
        free(w.b);
    }
    return rc;
}

/* ---------------------------------------------------------------------
 * Lookups
 * ------------------------------------------------------------------- */

static node_t *node_find(uint32_t id)
{
    if (!id) return NULL;
    for (uint32_t i = 0; i < s_x->nnodes; i++) {
        if (s_x->nodes[i].id == id) return &s_x->nodes[i];
    }
    return NULL;
}

static blob_t *blob_find(uint64_t id)
{
    if (!id) return NULL;
    for (uint32_t i = 0; i < s_x->nblobs; i++) {
        if (s_x->blobs[i].id == id) return &s_x->blobs[i];
    }
    return NULL;
}

static cref_t *cref_find(int slot, const char *msg_id)
{
    if (!msg_id || slot < 0 || slot > 255) return NULL;
    for (uint32_t i = 0; i < s_x->nrefs; i++) {
        cref_t *c = &s_x->refs[i];
        if (c->slot == (uint8_t)slot && strcmp(c->msg_id, msg_id) == 0) return c;
    }
    return NULL;
}

static uint32_t new_id(void)
{
    uint32_t id = s_x->next_id++;
    if (s_x->next_id == 0) s_x->next_id = 1;
    while (id == 0 || node_find(id)) id = s_x->next_id++;
    return id;
}

static blob_t *blob_add(uint64_t id, uint64_t size, uint8_t kind, uint8_t state)
{
    if (!idx_room(s_x, 1, 0, 0)) return NULL;
    blob_t *b = &s_x->blobs[s_x->nblobs++];
    memset(b, 0, sizeof(*b));
    b->id = id;
    b->size = size;
    b->kind = kind;
    b->state = state;
    return b;
}

static void blob_remove_at(uint32_t i)
{
    s_x->blobs[i] = s_x->blobs[s_x->nblobs - 1];
    memset(&s_x->blobs[--s_x->nblobs], 0, sizeof(blob_t));
}

/* one reference less; with the last the file is doomed: idx_commit()
 * destroys it after the index is saved */
static void blob_unref(uint64_t id)
{
    if (!id) return;
    for (uint32_t i = 0; i < s_x->nblobs; i++) {
        blob_t *b = &s_x->blobs[i];
        if (b->id != id) continue;
        if (b->refs) b->refs--;
        if (!b->refs) b->doomed = true;
        return;
    }
}

/* the doomed files nothing refers to any more, one by one; a lock on its
 * way ends it before the next (the next open goes on); asked: the caller
 * has just looked for one. The index on the card lists them as going.
 * Moves entries of the blob array. */
static void purge(bool asked)
{
    for (uint32_t i = 0; i < s_x->nblobs;) {
        const blob_t *b = &s_x->blobs[i];
        if (!b->doomed || b->refs) {
            i++;
            continue;
        }
        if (!asked && smp_tasks_stopping()) return;
        asked = false;
        sg_store_delete(b->id);
        blob_remove_at(i);
    }
}

/* the index saved, then the files that went from it destroyed */
static int idx_commit(void)
{
    int rc = idx_save();
    if (rc == SG_FILES_OK) purge(false);
    return rc;
}

/* a file whose entry never reached the card */
static void blob_undo(uint64_t id)
{
    blob_t *b = blob_find(id);
    if (!b) return;
    sg_store_delete(id);
    blob_remove_at((uint32_t)(b - s_x->blobs));
}

static void blob_ref(uint64_t id)
{
    blob_t *b = blob_find(id);
    if (b && b->refs < UINT16_MAX) b->refs++;
}

static int depth_of(uint32_t id)
{
    int d = 0;
    for (node_t *n = node_find(id); n && d <= SG_FILES_DEPTH_MAX + 1; n = node_find(n->parent)) d++;
    return d;
}

/* levels of folders below a folder (itself: 1) */
static int height_of(uint32_t id)
{
    int h = 1;
    for (uint32_t i = 0; i < s_x->nnodes; i++) {
        node_t *n = &s_x->nodes[i];
        if (n->parent == id && n->folder) {
            int c = 1 + height_of(n->id);
            if (c > h) h = c;
        }
    }
    return h;
}

/* the name a node shows: a system folder's from the language (Phone 24f) */
static const char *shown_name(const node_t *n)
{
    if (n->folder && (n->flags & SG_FILES_FOLDER_RECOVERED) && !(n->flags & SG_FILES_FOLDER_NAMED) && s_rec_label[0])
        return s_rec_label;
    return n->name;
}

static void to_pub(const node_t *n, sg_files_node_t *o)
{
    memset(o, 0, sizeof(*o));
    o->id = n->id;
    o->parent = n->parent;
    o->area = n->area;
    o->folder = n->folder != 0;
    o->flags = n->flags;
    o->contact = n->contact;
    o->kind = (sg_xftp_kind_t)n->kind;
    o->note = n->note;
    o->size = n->size;
    o->added = n->added;
    o->duration = n->duration;
    o->ttl = n->ttl;
    memcpy(o->name, shown_name(n), sizeof(o->name));
    const blob_t *b = !n->folder && n->blob ? blob_find(n->blob) : NULL;
    if (b) {
        o->ftype = b->ftype;
        o->mark = b->mark;
    }
}

/* ---------------------------------------------------------------------
 * Opening
 * ------------------------------------------------------------------- */

static uint32_t contact_folder(uint8_t area, int slot, const char *name);
static void node_remove(uint32_t id);

/* what refers to a file that went: its items go, a chat's entry becomes
 * "removed" (the caller saves) */
static void uses_drop(uint64_t id)
{
    for (uint32_t i = 0; i < s_x->nnodes;) {
        if (s_x->nodes[i].folder || s_x->nodes[i].blob != id) {
            i++;
            continue;
        }
        uint32_t item = s_x->nodes[i].id;
        s_x->nodes[i].blob = 0;             /* its reference is dropped with the file */
        node_remove(item);
    }
    for (uint32_t i = 0; i < s_x->nrefs; i++) {
        cref_t *c = &s_x->refs[i];
        if (c->preview == id) c->preview = 0;
        if (c->blob != id && c->descr != id) continue;
        c->blob = c->descr = 0;
        c->state = SG_FILES_CHAT_REMOVED;
    }
}

static void migrate_notes(void)
{
    sg_note_info_t *notes = calloc(SG_VAULT_MAX_NOTES, sizeof(*notes));
    if (!notes) return;
    int n = sg_vault_list(notes, SG_VAULT_MAX_NOTES);
    for (int i = 0; i < n && idx_room(s_x, 0, 1, 0); i++) {
        node_t *nd = &s_x->nodes[s_x->nnodes++];
        memset(nd, 0, sizeof(*nd));
        nd->id = new_id();
        nd->area = SG_AREA_NOTES;
        nd->contact = -1;
        nd->note = notes[i].id;
        nd->added = notes[i].edited;
        nd->duration = -1;
        copy_name(nd->name, notes[i].title);
    }
    if (n > 0) FLOGI("%d note(s) taken into the vault's Notes", n);
    sodium_memzero(notes, SG_VAULT_MAX_NOTES * sizeof(*notes));
    free(notes);
}

int sg_files_open(void)
{
    mx_take();
    if (s_x) {
        mx_give();
        return SG_FILES_OK;
    }
    if (!sg_profile_is_open() || !smp_storage_sd_available()) {
        mx_give();
        return SG_FILES_ERR_CLOSED;
    }
    char bin83[13];
    if (!idx_name("bin", bin83)) {
        mx_give();
        return SG_FILES_ERR_CLOSED;
    }
    idx_t *x = idx_new();
    if (!x) {
        mx_give();
        return SG_FILES_ERR_NOMEM;
    }
    int rc = idx_load_one("bin", bin83, x);
    if (rc != 1) {
        idx_t *y = idx_new();
        int r2 = y ? idx_load_one("old", bin83, y) : -1;
        if (r2 == 1) {
            idx_free(x);
            x = y;
            rc = 1;
        } else {
            idx_free(y);
            if (rc == -1 || r2 == -1) {
                /* damaged: start again rather than lose the device's use.
                 * Phone 24e: the stored files stay on the card; the new
                 * index has no IDX_LEDGER, so recovery brings back what the
                 * ledger lists (sg_files_recover) */
                FLOGW("file index damaged, a new one is started");
            }
            idx_free(x);
            x = idx_new();
            if (!x) {
                mx_give();
                return SG_FILES_ERR_NOMEM;
            }
            rc = 0;
        }
    }
    s_x = x;
    if (rc == 1) names_load();          /* Phone 24d: the names longer than the index holds */
    /* Phone 24e: an index without the flag (a new one, or one an older
     * firmware started) may have lost files the ledger lists */
    s_rec_due = !(s_x->flags & IDX_LEDGER);
    bool dirty = false;
    if (rc == 0) {
        migrate_notes();
        /* a new index is written once it holds something: a profile that
         * never stored a file or a note (an emergency profile not used)
         * leaves nothing on the card */
        dirty = s_x->nnodes > 0;
    }
    /* files a lock or a power cut left half-written, or half-deleted
     * (Phone 34: with what still refers to them) */
    for (uint32_t i = 0; i < s_x->nblobs; i++) {
        blob_t *b = &s_x->blobs[i];
        if (b->state != BLOB_WRITING) continue;
        if (b->refs) uses_drop(b->id);
        b->refs = 0;
        b->doomed = true;
        dirty = true;
    }
    if (dirty) {
        purge(false);
        idx_save();
    }
    mx_give();
    return SG_FILES_OK;
}

void sg_files_close(void)
{
    mx_take();
    idx_free(s_x);
    s_x = NULL;
    memset(s_fresh, 0, sizeof(s_fresh));
    lost_free();                        /* Phone 24e */
    s_rec_due = false;
    mx_give();
}

bool sg_files_ready(void)
{
    return s_x != NULL;
}

/* takes the mutex: false (and released) when closed */
static bool enter(void)
{
    mx_take();
    if (s_x && sg_profile_is_open()) return true;
    mx_give();
    return false;
}

static volatile bool s_no_vault;

void sg_files_set_vault(bool shown)
{
    s_no_vault = !shown;
}

bool sg_files_auto_copy(void)
{
    if (!enter()) return true;
    bool on = !(s_x->flags & IDX_NO_COPY);
    mx_give();
    return on;
}

int sg_files_set_auto_copy(bool on)
{
    if (!enter()) return SG_FILES_ERR_CLOSED;
    uint8_t old = s_x->flags;
    if (on) s_x->flags &= (uint8_t)~IDX_NO_COPY;
    else s_x->flags |= IDX_NO_COPY;
    int rc = idx_save();
    if (rc != SG_FILES_OK) s_x->flags = old;
    mx_give();
    return rc;
}

int sg_files_own_files(char (*out)[13], int cap)
{
    int n = 0;
    /* Phone 24d: the long names; Phone 24e: the ledger */
    static const char *const ext[] = { "bin", "old", "tmp", "nam", "nmt", "led", "ldt" };
    for (int k = 0; k < 7 && n < cap; k++) {
        if (idx_name(ext[k], out[n])) n++;
    }
    mx_take();
    bool opened = false;
    if (!s_x && sg_profile_is_open()) {
        mx_give();
        opened = sg_files_open() == SG_FILES_OK;
        mx_take();
    }
    for (uint32_t i = 0; s_x && i < s_x->nblobs && n < cap; i++) {
        if (sg_store_name(s_x->blobs[i].id, out[n])) n++;
    }
    (void)opened;
    mx_give();
    return n;
}

/* ---------------------------------------------------------------------
 * The vault
 * ------------------------------------------------------------------- */

static int cmp_name(const node_t *a, const node_t *b)
{
    return strcasecmp(shown_name(a), shown_name(b));
}

/* order: contact folders, own folders (each by name), items newest first */
static int rank(const node_t *n)
{
    if (!n->folder) return 2;
    return (n->flags & SG_FILES_FOLDER_CONTACT) ? 0 : 1;
}

static int cmp_nodes(const void *pa, const void *pb)
{
    const node_t *a = *(const node_t *const *)pa, *b = *(const node_t *const *)pb;
    int ra = rank(a), rb = rank(b);
    if (ra != rb) return ra - rb;
    if (ra < 2) return cmp_name(a, b);
    if (a->added != b->added) return a->added > b->added ? -1 : 1;
    return a->id > b->id ? -1 : 1;
}

int sg_files_list(sg_area_t area, uint32_t parent, sg_files_node_t *out, int cap)
{
    if (area >= SG_AREA_COUNT || (cap > 0 && !out)) return SG_FILES_ERR_ARG;
    if (!enter()) return SG_FILES_ERR_CLOSED;
    const node_t **v = malloc(sizeof(*v) * (s_x->nnodes ? s_x->nnodes : 1));
    if (!v) {
        mx_give();
        return SG_FILES_ERR_NOMEM;
    }
    int n = 0;
    for (uint32_t i = 0; i < s_x->nnodes; i++) {
        const node_t *nd = &s_x->nodes[i];
        if (nd->area == area && nd->parent == parent) v[n++] = nd;
    }
    qsort(v, (size_t)n, sizeof(*v), cmp_nodes);
    for (int i = 0; i < n && i < cap; i++) to_pub(v[i], &out[i]);
    free(v);
    mx_give();
    return n;
}

int sg_files_get(uint32_t id, sg_files_node_t *out)
{
    if (!out) return SG_FILES_ERR_ARG;
    if (!enter()) return SG_FILES_ERR_CLOSED;
    node_t *n = node_find(id);
    if (n) to_pub(n, out);
    mx_give();
    return n ? SG_FILES_OK : SG_FILES_ERR_NOT_FOUND;
}

void sg_files_set_recovered_name(const char *name)
{
    mx_take();
    copy_name(s_rec_label, name ? name : "");
    mx_give();
}

int sg_files_count_area(sg_area_t area)
{
    if (!enter()) return 0;
    int c = 0;
    for (uint32_t i = 0; i < s_x->nnodes; i++) {
        if (s_x->nodes[i].area == area && !s_x->nodes[i].folder) c++;
    }
    mx_give();
    return c;
}

static int count_in(uint32_t folder)
{
    int c = 0;
    for (uint32_t i = 0; i < s_x->nnodes; i++) {
        node_t *n = &s_x->nodes[i];
        if (n->parent != folder) continue;
        c += n->folder ? count_in(n->id) : 1;
    }
    return c;
}

/* an item to another area (addendum 4): into the contact's folder there if
 * it was in one, else the area's top; a contact folder it emptied goes */
static void move_area(uint32_t id, sg_area_t to)
{
    node_t *n = node_find(id);
    if (!n || n->folder || n->area == to) return;
    uint32_t old = n->parent, parent = 0;
    const node_t *f = old ? node_find(old) : NULL;
    bool from_contact = f && (f->flags & SG_FILES_FOLDER_CONTACT);
    if (from_contact) {
        char name[SG_FILES_NAME_MAX];
        memcpy(name, f->name, sizeof(name));
        parent = contact_folder((uint8_t)to, f->contact, name);
        sodium_memzero(name, sizeof(name));
    }
    n = node_find(id);
    if (!n) return;
    n->area = (uint8_t)to;
    n->parent = parent;
    bool empty = from_contact;
    for (uint32_t k = 0; k < s_x->nnodes && empty; k++) empty = s_x->nodes[k].parent != old;
    if (empty) node_remove(old);
}

int sg_files_classify(int max, int *moved)
{
    /* Phone 24d: the names on the heap (16 of SG_FILES_NAME_MAX) */
    char (*names)[SG_FILES_NAME_MAX] = calloc(16, SG_FILES_NAME_MAX);
    if (!names) return 0;
    if (!enter()) {
        free(names);
        return 0;
    }
    /* the stored files not typed yet, and a name for each (the extension
     * when the bytes say nothing) */
    int pending = 0, n = 0;
    uint64_t ids[16];
    if (max > 16) max = 16;
    for (uint32_t i = 0; i < s_x->nblobs; i++) {
        const blob_t *b = &s_x->blobs[i];
        if (b->state != BLOB_OK || b->ftype != SG_FT_UNCHECKED) continue;
        /* a file (a vault item's or a chat's), not a description or a preview */
        const char *nm = NULL;
        for (uint32_t k = 0; k < s_x->nnodes && !nm; k++) {
            if (!s_x->nodes[k].folder && s_x->nodes[k].blob == b->id) nm = s_x->nodes[k].name;
        }
        for (uint32_t k = 0; k < s_x->nrefs && !nm; k++) {
            if (s_x->refs[k].blob == b->id) nm = s_x->refs[k].name;
        }
        if (!nm) continue;
        pending++;
        if (n >= max) continue;
        ids[n] = b->id;
        copy_name(names[n], nm);
        n++;
    }
    mx_give();
    uint8_t *head = n ? malloc(SG_FTYPE_HEAD) : NULL;
    for (int i = 0; i < n; i++) {
        size_t got = 0;
        sg_store_r_t *r = NULL;
        if (head && sg_store_open(ids[i], &r) == SG_STORE_OK) {
            while (got < SG_FTYPE_HEAD) {
                size_t k = 0;
                if (sg_store_read(r, head + got, SG_FTYPE_HEAD - got, &k) != SG_STORE_OK || k == 0) break;
                got += k;
            }
            sg_store_close(r);
        }
        sg_ftype_t t = sg_ftype_sniff(head, got, names[i]);
        if (t == SG_FT_UNCHECKED) t = SG_FT_OTHER;
        if (!enter()) break;
        blob_t *b = blob_find(ids[i]);
        if (b) {
            b->ftype = (uint8_t)t;
            /* every item of it where its bytes say (notes are none) */
            for (uint32_t k = 0; k < s_x->nnodes; k++) {
                node_t *nd = &s_x->nodes[k];
                if (nd->folder || nd->blob != ids[i] || nd->area == SG_AREA_NOTES) continue;
                sg_area_t to = (sg_area_t)sg_ftype_area(t, (sg_xftp_kind_t)nd->kind);
                if (to != nd->area) {
                    move_area(nd->id, to);
                    if (moved) (*moved)++;
                    k = (uint32_t)-1;       /* the array may have changed */
                }
            }
        }
        idx_save();
        mx_give();
    }
    if (head) {
        sodium_memzero(head, SG_FTYPE_HEAD);
        free(head);
    }
    sodium_memzero(names, 16 * SG_FILES_NAME_MAX);
    free(names);
    return pending;
}

/* ---------------------------------------------------------------------
 * Metadata (addendum 4): marks, details, removing them
 * ------------------------------------------------------------------- */


static void fresh_add(uint64_t id)
{
    for (int i = 0; i < FRESH_MAX; i++) {
        if (!s_fresh[i]) {
            s_fresh[i] = id;
            return;
        }
    }
}

static bool fresh_take(uint64_t id)
{
    for (int i = 0; i < FRESH_MAX; i++) {
        if (s_fresh[i] == id) {
            s_fresh[i] = 0;
            return true;
        }
    }
    return false;
}

/* a stored file as a source for sg_meta: read in order, opened again to
 * go back */
typedef struct {
    uint64_t id;
    sg_store_r_t *r;
    uint64_t pos;
    uint8_t skip[4096];
} bsrc_t;

static int bsrc_fill(bsrc_t *b, uint8_t *buf, size_t n)
{
    while (n) {
        size_t got = 0;
        if (sg_store_read(b->r, buf, n, &got) != SG_STORE_OK || got == 0) return -1;
        buf += got;
        n -= got;
        b->pos += got;
    }
    return 0;
}

static int bsrc_read(void *ctx, uint64_t off, uint8_t *buf, size_t n)
{
    bsrc_t *b = ctx;
    if (!b->r || off < b->pos) {
        if (b->r) sg_store_close(b->r);
        b->r = NULL;
        b->pos = 0;
        if (sg_store_open(b->id, &b->r) != SG_STORE_OK) return -1;
    }
    while (b->pos < off) {
        size_t k = off - b->pos < sizeof(b->skip) ? (size_t)(off - b->pos) : sizeof(b->skip);
        if (bsrc_fill(b, b->skip, k)) return -1;
    }
    return bsrc_fill(b, buf, n);
}

static bsrc_t *bsrc_new(uint64_t id, uint64_t size, sg_meta_src_t *src)
{
    bsrc_t *b = calloc(1, sizeof(*b));
    if (!b) return NULL;
    b->id = id;
    src->size = size;
    src->read = bsrc_read;
    src->ctx = b;
    return b;
}

static void bsrc_free(bsrc_t *b)
{
    if (!b) return;
    if (b->r) sg_store_close(b->r);
    sodium_memzero(b, sizeof(*b));
    free(b);
}

/* the details of stored file id (its type t, size bytes) */
static int blob_meta(uint64_t id, uint8_t t, uint64_t size, sg_meta_t *m)
{
    sg_meta_src_t src;
    bsrc_t *b = bsrc_new(id, size, &src);
    if (!b) return SG_FILES_ERR_NOMEM;
    sg_meta_read((sg_ftype_t)t, &src, m);
    bsrc_free(b);
    return SG_FILES_OK;
}

static int blob_hash(uint64_t id, uint8_t t, uint64_t size, uint8_t h[32])
{
    sg_meta_src_t src;
    bsrc_t *b = bsrc_new(id, size, &src);
    if (!b) return SG_FILES_ERR_NOMEM;
    int rc = sg_meta_content_hash((sg_ftype_t)t, &src, h);
    bsrc_free(b);
    return rc;
}

static int store_write(void *ctx, const uint8_t *d, size_t n)
{
    return sg_store_write((sg_store_w_t *)ctx, d, n) == SG_STORE_OK ? 0 : -1;
}

static void meta_details(const sg_meta_t *m, int *n)
{
    *n = 0;
    for (int i = 0; i < m->n; i++) *n += m->items[i].field != SG_MF_ORIENTATION;
    if (m->more) (*n)++;
}

/* the cleaning of stored file old (the index's entry for it, by id) */
static sg_files_clean_t clean_blob(uint64_t old)
{
    if (!enter()) return SG_CLEAN_FAILED;
    blob_t *b = blob_find(old);
    uint8_t t = b ? b->ftype : 0, kind = b ? b->kind : 0;
    uint64_t size = b ? b->size : 0;
    bool ok = b && b->state == BLOB_OK && t != SG_FT_UNCHECKED;
    mx_give();
    if (!ok) return SG_CLEAN_FAILED;
    sg_meta_t *m = calloc(1, sizeof(*m));
    if (!m) return SG_CLEAN_FAILED;
    blob_meta(old, t, size, m);
    int details = 0;
    meta_details(m, &details);
    sg_files_clean_t res = SG_CLEAN_FAILED;
    if (!m->readable || !m->can_clean) {
        res = m->readable && !details ? SG_CLEAN_NOTHING : SG_CLEAN_NOT_POSSIBLE;
    } else if (!details) {
        res = SG_CLEAN_NOTHING;
    }
    uint8_t mark = m->mark;
    sodium_memzero(m, sizeof(*m));
    if (res != SG_CLEAN_FAILED) {
        if (enter()) {
            blob_t *bb = blob_find(old);
            if (bb && bb->mark != mark) {
                bb->mark = mark;
                idx_save();
            }
            mx_give();
        }
        free(m);
        return res;
    }
    /* the new file, in the index before anything is written (a power cut
     * leaves it for the next open to remove) */
    uint64_t nid = 0;
    sg_store_w_t *w = NULL;
    if (sg_store_create(&nid, &w) != SG_STORE_OK) {
        free(m);
        return SG_CLEAN_FAILED;
    }
    bool added = false;
    if (enter()) {
        added = blob_add(nid, 0, kind, BLOB_WRITING) && idx_save() == SG_FILES_OK;
        mx_give();
    }
    uint64_t len = 0;
    int rc = added ? 0 : -1;
    if (!rc) {
        sg_meta_src_t src;
        bsrc_t *bs = bsrc_new(old, size, &src);
        sg_meta_out_t out = { store_write, w };
        rc = bs ? sg_meta_clean((sg_ftype_t)t, &src, &out) : -1;
        bsrc_free(bs);
    }
    if (!rc) {
        rc = sg_store_finish(w, &len) == SG_STORE_OK ? 0 : -1;
        w = NULL;
    }
    if (w) sg_store_abort(w);
    /* read back: no details left, the content the same */
    if (!rc) {
        blob_meta(nid, t, len, m);
        meta_details(m, &details);
        if (!m->readable || details) rc = -1;
        uint8_t h1[32], h2[32];
        if (!rc && (blob_hash(old, t, size, h1) || blob_hash(nid, t, len, h2) || memcmp(h1, h2, 32))) rc = -1;
        sodium_memzero(h1, sizeof(h1));
        sodium_memzero(h2, sizeof(h2));
    }
    free(m);
    /* in the original's place, for every item and chat */
    if (enter()) {
        blob_t *ob = blob_find(old), *nb = blob_find(nid);
        if (!rc && ob && nb) {
            nb->state = BLOB_OK;
            nb->size = len;
            nb->ftype = t;
            nb->mark = SG_MARK_CLEAN;
            nb->refs = ob->refs;
            for (uint32_t i = 0; i < s_x->nnodes; i++) {
                if (!s_x->nodes[i].folder && s_x->nodes[i].blob == old) {
                    s_x->nodes[i].blob = nid;
                    s_x->nodes[i].size = len;
                }
            }
            for (uint32_t i = 0; i < s_x->nrefs; i++) {
                if (s_x->refs[i].blob == old) {
                    s_x->refs[i].blob = nid;
                    s_x->refs[i].size = len;
                }
            }
            ob->refs = 0;
            ob->doomed = true;
            if (idx_commit() == SG_FILES_OK) res = SG_CLEAN_DONE;
        } else {
            if (nb) blob_remove_at((uint32_t)(nb - s_x->blobs));
            sg_store_delete(nid);
            idx_save();
        }
        mx_give();
    } else {
        sg_store_delete(nid);
    }
    return res;
}

int sg_files_mark_pending(int max)
{
    if (!enter()) return 0;
    int pending = 0, n = 0;
    uint64_t ids[16];
    uint8_t types[16];
    uint64_t sizes[16];
    if (max > 16) max = 16;
    for (uint32_t i = 0; i < s_x->nblobs; i++) {
        const blob_t *b = &s_x->blobs[i];
        if (b->state != BLOB_OK || b->mark != SG_MARK_UNCHECKED || b->ftype == SG_FT_UNCHECKED) continue;
        /* a file (an item's or a chat's), not a description or a preview */
        bool file = false;
        for (uint32_t k = 0; k < s_x->nnodes && !file; k++) file = !s_x->nodes[k].folder && s_x->nodes[k].blob == b->id;
        for (uint32_t k = 0; k < s_x->nrefs && !file; k++) file = s_x->refs[k].blob == b->id;
        if (!file) continue;
        pending++;
        if (n < max) {
            ids[n] = b->id;
            types[n] = b->ftype;
            sizes[n] = b->size;
            n++;
        }
    }
    bool auto_clean = (s_x->flags & IDX_CLEAN) != 0;
    mx_give();
    sg_meta_t *m = calloc(1, sizeof(*m));
    if (!m) return pending;
    for (int i = 0; i < n; i++) {
        blob_meta(ids[i], types[i], sizes[i], m);
        bool fresh = fresh_take(ids[i]);
        if (enter()) {
            blob_t *b = blob_find(ids[i]);
            if (b) {
                b->mark = m->mark;
                idx_save();
            }
            mx_give();
        }
        if (fresh && auto_clean && m->can_clean && (m->mark == SG_MARK_META || m->mark == SG_MARK_LOCATION))
            clean_blob(ids[i]);
        sodium_memzero(m, sizeof(*m));
    }
    free(m);
    return pending;
}

int sg_files_meta(uint32_t item, struct sg_meta *out)
{
    if (!out) return SG_FILES_ERR_ARG;
    if (!enter()) return SG_FILES_ERR_CLOSED;
    node_t *n = node_find(item);
    blob_t *b = n && !n->folder ? blob_find(n->blob) : NULL;
    uint64_t id = b ? b->id : 0, size = b ? b->size : 0;
    uint8_t t = b ? b->ftype : 0;
    mx_give();
    if (!id) return SG_FILES_ERR_NOT_FOUND;
    int rc = blob_meta(id, t, size, out);
    /* the mark as it is now */
    if (!rc && enter()) {
        blob_t *bb = blob_find(id);
        if (bb && bb->mark != out->mark) {
            bb->mark = out->mark;
            idx_save();
        }
        mx_give();
    }
    return rc;
}

sg_files_clean_t sg_files_clean(uint32_t item)
{
    if (!enter()) return SG_CLEAN_FAILED;
    node_t *n = node_find(item);
    uint64_t id = n && !n->folder ? n->blob : 0;
    mx_give();
    if (!id) return SG_CLEAN_FAILED;
    return clean_blob(id);
}

bool sg_files_auto_clean(void)
{
    if (!enter()) return false;
    bool on = (s_x->flags & IDX_CLEAN) != 0;
    mx_give();
    return on;
}

int sg_files_set_auto_clean(bool on)
{
    if (!enter()) return SG_FILES_ERR_CLOSED;
    uint8_t old = s_x->flags;
    if (on) s_x->flags |= IDX_CLEAN;
    else s_x->flags &= (uint8_t)~IDX_CLEAN;
    int rc = idx_save();
    if (rc != SG_FILES_OK) s_x->flags = old;
    mx_give();
    return rc;
}

/*----------------------------------------------------------------------------
 * Sending (Phone 18s, sg_send.h)
 *--------------------------------------------------------------------------*/

bool sg_send_strip_global(void)
{
    if (!enter()) return true;
    bool on = !(s_x->flags & IDX_SEND_KEEP);
    mx_give();
    return on;
}

int sg_send_set_strip_global(bool on)
{
    if (!enter()) return SG_FILES_ERR_CLOSED;
    uint8_t old = s_x->flags;
    if (on) s_x->flags &= (uint8_t)~IDX_SEND_KEEP;
    else s_x->flags |= IDX_SEND_KEEP;
    int rc = idx_save();
    if (rc != SG_FILES_OK) s_x->flags = old;
    mx_give();
    return rc;
}

/* a stored file's plan and name; its details read in memory only */
static int send_prepare_blob(uint64_t blob, uint8_t kind, const char *orig, bool strip, int64_t utc,
                             sg_send_info_t *out)
{
    if (!enter()) return SG_FILES_ERR_CLOSED;
    blob_t *b = blob_find(blob);
    bool ok = b && b->state == BLOB_OK;
    uint8_t t = ok ? b->ftype : 0;
    uint64_t size = ok ? b->size : 0;
    mx_give();
    if (!ok) return SG_FILES_ERR_NOT_FOUND;
    if (t == SG_FT_UNCHECKED) {
        /* not typed yet (an index from before addendum 4): by its bytes */
        sg_store_r_t *r = NULL;
        uint8_t *head = malloc(SG_FTYPE_HEAD);
        size_t got = 0;
        if (head && sg_store_open(blob, &r) == SG_STORE_OK) {
            while (got < SG_FTYPE_HEAD) {
                size_t k = 0;
                if (sg_store_read(r, head + got, SG_FTYPE_HEAD - got, &k) != SG_STORE_OK || k == 0) break;
                got += k;
            }
            sg_store_close(r);
        }
        t = (uint8_t)sg_ftype_sniff(head, got, orig);
        if (head) {
            sodium_memzero(head, SG_FTYPE_HEAD);
            free(head);
        }
    }
    sg_meta_t *m = calloc(1, sizeof(*m));
    if (!m) return SG_FILES_ERR_NOMEM;
    /* Phone 24d: the details are read with strip off too: the chat keeps
     * what the copy that goes holds (sg_outfile.c) */
    if (t != SG_FT_TEXT) blob_meta(blob, t, size, m);
    memset(out, 0, sizeof(*out));
    out->blob = blob;
    out->ftype = t;
    out->size = size;
    out->readable = strip && m->readable;
    out->mark = t == SG_FT_TEXT ? SG_MARK_CLEAN : m->mark;
    out->plan = sg_send_plan_of(strip, (sg_ftype_t)t, m);
    out->categories = strip ? sg_send_categories(m) : 0;
    sodium_memzero(m, sizeof(*m));
    free(m);
    if (out->plan == SG_SEND_ORIGINAL) {
        sg_name_fit(out->name, sizeof(out->name), orig ? orig : "", false);
    } else if (sg_send_name(out->name, sizeof(out->name), (sg_ftype_t)t, (sg_xftp_kind_t)kind, orig, utc,
                            sg_send_clash(utc)) < 0) {
        return SG_FILES_ERR_ARG;
    }
    return SG_FILES_OK;
}

int sg_files_send_prepare(uint32_t item, bool strip, int64_t utc, sg_send_info_t *out)
{
    if (!out) return SG_FILES_ERR_ARG;
    if (!enter()) return SG_FILES_ERR_CLOSED;
    node_t *n = node_find(item);
    uint64_t blob = n && !n->folder ? n->blob : 0;
    uint8_t kind = n ? n->kind : 0;
    char name[SG_FILES_NAME_MAX] = "";
    if (n) snprintf(name, sizeof(name), "%s", n->name);
    mx_give();
    if (!blob) return SG_FILES_ERR_NOT_FOUND;
    return send_prepare_blob(blob, kind, name, strip, utc, out);
}

int sg_files_chat_send_prepare(int slot, const char *msg_id, bool strip, int64_t utc, sg_send_info_t *out)
{
    if (!out) return SG_FILES_ERR_ARG;
    if (!enter()) return SG_FILES_ERR_CLOSED;
    cref_t *c = cref_find(slot, msg_id);
    uint64_t blob = c && c->state == SG_FILES_CHAT_STORED ? c->blob : 0;
    uint8_t kind = c ? c->kind : 0;
    char name[SG_FILES_NAME_MAX] = "";
    if (c) snprintf(name, sizeof(name), "%s", c->name);
    mx_give();
    if (!blob) return SG_FILES_ERR_NOT_FOUND;
    return send_prepare_blob(blob, kind, name, strip, utc, out);
}

/* counts what goes to the caller's sink */
typedef struct {
    const sg_meta_out_t *out;
    uint64_t n;
} send_sink_t;

static int send_write(void *ctx, const uint8_t *d, size_t n)
{
    send_sink_t *s = ctx;
    if (s->out->write(s->out->ctx, d, n)) return -1;
    s->n += n;
    return 0;
}

int sg_files_send_stream(const sg_send_info_t *info, const sg_meta_out_t *out, uint64_t *sent)
{
    if (sent) *sent = 0;
    if (!info || !out || !out->write || !info->blob) return SG_FILES_ERR_ARG;
    send_sink_t ss = { out, 0 };
    sg_meta_out_t o = { send_write, &ss };
    int rc;
    if (info->plan == SG_SEND_CLEAN) {
        sg_meta_src_t src;
        bsrc_t *bs = bsrc_new(info->blob, info->size, &src);
        if (!bs) return SG_FILES_ERR_NOMEM;
        int mr = sg_meta_clean((sg_ftype_t)info->ftype, &src, &o);
        bsrc_free(bs);
        rc = mr == SG_META_OK ? SG_FILES_OK : mr == SG_META_ERR_NOMEM ? SG_FILES_ERR_NOMEM
           : mr == SG_META_ERR_TOO_LARGE ? SG_FILES_ERR_TOO_LARGE : SG_FILES_ERR_IO;
    } else {
        /* the original's bytes, block by block */
        sg_store_r_t *r = NULL;
        if (sg_store_open(info->blob, &r) != SG_STORE_OK) return SG_FILES_ERR_IO;
        uint8_t *buf = malloc(16384);
        rc = buf ? SG_FILES_OK : SG_FILES_ERR_NOMEM;
        uint64_t left = info->size;
        while (rc == SG_FILES_OK && left) {
            size_t got = 0;
            size_t want = left < 16384 ? (size_t)left : 16384;
            if (sg_store_read(r, buf, want, &got) != SG_STORE_OK || got == 0) rc = SG_FILES_ERR_IO;
            else if (send_write(&ss, buf, got)) rc = SG_FILES_ERR_IO;
            else left -= got;
        }
        if (buf) {
            sodium_memzero(buf, 16384);
            free(buf);
        }
        sg_store_close(r);
    }
    if (sent) *sent = ss.n;
    return rc;
}

int sg_files_marked(int mark, uint32_t *ids, int cap)
{
    if (!enter()) return 0;
    int k = 0;
    for (uint32_t i = 0; i < s_x->nnodes; i++) {
        const node_t *n = &s_x->nodes[i];
        if (n->folder || !n->blob) continue;
        const blob_t *b = blob_find(n->blob);
        if (!b || b->mark != mark) continue;
        if (ids && k < cap) ids[k] = n->id;
        k++;
    }
    mx_give();
    return k;
}

#ifdef SG_FILES_TEST_HOOKS
/* host test only: an item as an older version filed it (in area, in the
 * contact folder of slot there, its type not read) */
int sg_files_test_refile(uint32_t id, sg_area_t area, int slot, const char *name)
{
    if (!enter()) return SG_FILES_ERR_CLOSED;
    uint32_t f = contact_folder((uint8_t)area, slot, name);
    node_t *n = node_find(id);
    if (n && f) {
        n->area = (uint8_t)area;
        n->parent = f;
        blob_t *b = blob_find(n->blob);
        if (b) b->ftype = SG_FT_UNCHECKED;      /* its type not read yet */
    }
    int rc = n && f ? idx_save() : SG_FILES_ERR_NOT_FOUND;
    mx_give();
    return rc;
}
#endif

int sg_files_item_preview(uint32_t id, uint8_t **buf, size_t *len)
{
    if (!buf || !len) return SG_FILES_ERR_ARG;
    *buf = NULL;
    *len = 0;
    if (!enter()) return SG_FILES_ERR_CLOSED;
    uint64_t p = 0;
    for (uint32_t k = 0; k < s_x->nrefs && !p; k++) {
        if (s_x->refs[k].item == id) p = s_x->refs[k].preview;
    }
    mx_give();
    if (!p) return SG_FILES_ERR_NOT_FOUND;
    return sg_store_load(p, 64 * 1024, buf, len) == SG_STORE_OK ? SG_FILES_OK : SG_FILES_ERR_IO;
}

int sg_files_count_in(uint32_t folder)
{
    if (!enter()) return 0;
    int c = count_in(folder);
    mx_give();
    return c;
}

int sg_files_recent(sg_files_node_t *out, int cap)
{
    if (cap > 0 && !out) return SG_FILES_ERR_ARG;
    if (!enter()) return SG_FILES_ERR_CLOSED;
    int n = 0;
    for (int k = 0; k < cap; k++) {
        const node_t *best = NULL;
        for (uint32_t i = 0; i < s_x->nnodes; i++) {
            const node_t *nd = &s_x->nodes[i];
            if (nd->folder) continue;
            bool taken = false;
            for (int j = 0; j < n && !taken; j++) taken = out[j].id == nd->id;
            if (taken) continue;
            if (!best || nd->added > best->added || (nd->added == best->added && nd->id > best->id)) best = nd;
        }
        if (!best) break;
        to_pub(best, &out[n++]);
    }
    mx_give();
    return n;
}

int sg_files_folder_path(uint32_t id, char *out, size_t cap)
{
    if (!out || cap == 0) return SG_FILES_ERR_ARG;
    out[0] = '\0';
    if (!enter()) return SG_FILES_ERR_CLOSED;
    node_t *n = node_find(id);
    if (!n) {
        mx_give();
        return SG_FILES_ERR_NOT_FOUND;
    }
    const node_t *chain[SG_FILES_DEPTH_MAX + 2];
    int k = 0;
    for (node_t *p = n->folder ? n : node_find(n->parent); p && k < SG_FILES_DEPTH_MAX + 1; p = node_find(p->parent))
        chain[k++] = p;
    size_t len = 0;
    for (int i = k - 1; i >= 0; i--) {
        int w = snprintf(out + len, cap - len, "%s%s", len ? " / " : "", shown_name(chain[i]));
        if (w < 0 || (size_t)w >= cap - len) break;
        len += (size_t)w;
    }
    mx_give();
    return SG_FILES_OK;
}

int sg_files_depth(uint32_t id)
{
    if (!enter()) return 0;
    int d = depth_of(id);
    mx_give();
    return d;
}

static node_t *node_add(void)
{
    if (!idx_room(s_x, 0, 1, 0)) return NULL;
    node_t *n = &s_x->nodes[s_x->nnodes++];
    memset(n, 0, sizeof(*n));
    n->id = new_id();
    n->contact = -1;
    n->duration = -1;
    n->added = now_s();
    return n;
}

static int folder_new_locked(uint8_t area, uint32_t parent, const char *name, uint8_t flags, int contact,
                             uint32_t *id)
{
    if (parent) {
        node_t *p = node_find(parent);
        if (!p || !p->folder || p->area != area) return SG_FILES_ERR_NOT_FOUND;
        if (depth_of(parent) + 1 > SG_FILES_DEPTH_MAX) return SG_FILES_ERR_DEPTH;
    }
    node_t *n = node_add();
    if (!n) return SG_FILES_ERR_FULL;
    n->area = area;
    n->parent = parent;
    n->folder = 1;
    n->flags = flags;
    n->contact = (int8_t)contact;
    copy_name(n->name, name);
    if (id) *id = n->id;
    return SG_FILES_OK;
}

int sg_files_folder_new(sg_area_t area, uint32_t parent, const char *name, uint32_t *id)
{
    if (area >= SG_AREA_COUNT || !name_ok(name)) return SG_FILES_ERR_ARG;
    if (!enter()) return SG_FILES_ERR_CLOSED;
    uint32_t nid = 0;
    int rc = folder_new_locked((uint8_t)area, parent, name, 0, -1, &nid);
    if (rc == SG_FILES_OK) {
        rc = idx_save();
        if (rc != SG_FILES_OK) {
            s_x->nnodes--;
        } else if (id) {
            *id = nid;
        }
    }
    mx_give();
    return rc;
}

int sg_files_rename(uint32_t id, const char *name)
{
    if (!name_ok(name)) return SG_FILES_ERR_ARG;
    if (!enter()) return SG_FILES_ERR_CLOSED;
    node_t *n = node_find(id);
    int rc = SG_FILES_ERR_NOT_FOUND;
    if (n) {
        char old[SG_FILES_NAME_MAX];
        uint8_t old_flags = n->flags;
        memcpy(old, n->name, sizeof(old));
        copy_name(n->name, name);
        /* Phone 24f: a system folder renamed shows the user's name from now on
         * (it stays the folder recovery uses) */
        if (n->folder && (n->flags & SG_FILES_FOLDER_RECOVERED)) n->flags |= SG_FILES_FOLDER_NAMED;
        rc = idx_save();
        if (rc != SG_FILES_OK) {
            memcpy(n->name, old, sizeof(old));
            n->flags = old_flags;
        }
    }
    mx_give();
    return rc;
}

static bool is_below(uint32_t id, uint32_t maybe_ancestor)
{
    for (node_t *n = node_find(id); n; n = node_find(n->parent)) {
        if (n->id == maybe_ancestor) return true;
    }
    return false;
}

int sg_files_move(uint32_t id, uint32_t parent)
{
    if (!enter()) return SG_FILES_ERR_CLOSED;
    node_t *n = node_find(id);
    int rc = SG_FILES_OK;
    if (!n) {
        rc = SG_FILES_ERR_NOT_FOUND;
    } else if (parent) {
        node_t *p = node_find(parent);
        if (!p || !p->folder || p->area != n->area) rc = SG_FILES_ERR_NOT_FOUND;
        else if (n->folder && is_below(parent, id)) rc = SG_FILES_ERR_DEPTH;
        else if (n->folder && depth_of(parent) + height_of(id) > SG_FILES_DEPTH_MAX) rc = SG_FILES_ERR_DEPTH;
    }
    if (rc == SG_FILES_OK && n->parent != parent) {
        uint32_t old = n->parent;
        n->parent = parent;
        rc = idx_save();
        if (rc != SG_FILES_OK) n->parent = old;
    }
    mx_give();
    return rc;
}

/* copies node id under parent; *made counts new nodes (undone on failure) */
static int copy_locked(uint32_t id, uint32_t parent, uint32_t *new_id_out)
{
    node_t *n = node_find(id);
    if (!n) return SG_FILES_ERR_NOT_FOUND;
    node_t src = *n;
    node_t *c = node_add();
    if (!c) return SG_FILES_ERR_FULL;
    uint32_t cid = c->id;
    *c = src;
    c->id = cid;
    c->parent = parent;
    c->added = now_s();
    if (!src.folder) {
        if (src.blob) blob_ref(src.blob);
        if (src.note) {
            /* a note's copy is an item for the same note */
        }
    } else {
        /* Phone 24f: a copy of a system folder is an own folder with the
         * name the original shows now */
        copy_name(c->name, shown_name(&src));
        c->flags &= (uint8_t)~(SG_FILES_FOLDER_CONTACT | SG_FILES_FOLDER_RECOVERED | SG_FILES_FOLDER_NAMED);
        c->contact = -1;
        /* the children of the source as they are now (the new folder's id
         * is not among them) */
        uint32_t n0 = s_x->nnodes;
        for (uint32_t i = 0; i < n0; i++) {
            if (s_x->nodes[i].parent == src.id && s_x->nodes[i].id != cid) {
                int rc = copy_locked(s_x->nodes[i].id, cid, NULL);
                if (rc != SG_FILES_OK) return rc;
            }
        }
    }
    if (new_id_out) *new_id_out = cid;
    return SG_FILES_OK;
}

static void delete_locked(uint32_t id);

int sg_files_copy(uint32_t id, uint32_t parent, uint32_t *new_id_out)
{
    if (!enter()) return SG_FILES_ERR_CLOSED;
    node_t *n = node_find(id);
    int rc = SG_FILES_OK;
    if (!n) {
        rc = SG_FILES_ERR_NOT_FOUND;
    } else if (parent) {
        node_t *p = node_find(parent);
        if (!p || !p->folder || p->area != n->area) rc = SG_FILES_ERR_NOT_FOUND;
        else if (n->folder && is_below(parent, id)) rc = SG_FILES_ERR_DEPTH;
        else if (n->folder && depth_of(parent) + height_of(id) > SG_FILES_DEPTH_MAX) rc = SG_FILES_ERR_DEPTH;
    }
    uint32_t cid = 0;
    if (rc == SG_FILES_OK) {
        rc = copy_locked(id, parent, &cid);
        if (rc == SG_FILES_OK) rc = idx_save();
        if (rc != SG_FILES_OK && cid) delete_locked(cid);
        else if (rc != SG_FILES_OK) {
            /* the first node could not be made: nothing to undo */
        }
    }
    if (rc == SG_FILES_OK && new_id_out) *new_id_out = cid;
    mx_give();
    return rc;
}

static void node_remove(uint32_t id)
{
    for (uint32_t i = 0; i < s_x->nnodes; i++) {
        if (s_x->nodes[i].id != id) continue;
        node_t n = s_x->nodes[i];
        s_x->nodes[i] = s_x->nodes[s_x->nnodes - 1];
        memset(&s_x->nodes[--s_x->nnodes], 0, sizeof(node_t));
        if (!n.folder && n.blob) blob_unref(n.blob);
        /* a chat that showed "In the vault: ..." for it no longer does */
        for (uint32_t k = 0; k < s_x->nrefs; k++) {
            cref_t *r = &s_x->refs[k];
            if (r->item != n.id) continue;
            r->item = 0;
            /* a removed message kept its preview for the vault's video */
            if (r->state == SG_FILES_CHAT_REMOVED && r->preview) {
                blob_unref(r->preview);
                r->preview = 0;
            }
        }
        sodium_memzero(&n, sizeof(n));
        return;
    }
}

/* a node and everything inside it; destroy: each file at once, and a lock
 * on its way ends it before the next one (false) */
static bool tree_remove(uint32_t id, bool destroy)
{
    node_t *n = node_find(id);
    if (!n) return true;
    if (n->folder) {
        for (;;) {
            uint32_t child = 0;
            for (uint32_t i = 0; i < s_x->nnodes && !child; i++) {
                if (s_x->nodes[i].parent == id) child = s_x->nodes[i].id;
            }
            if (!child) break;
            if (!tree_remove(child, destroy)) return false;
        }
    }
    if (destroy && smp_tasks_stopping()) return false;
    node_remove(id);
    if (destroy) purge(true);
    return true;
}

static void delete_locked(uint32_t id)
{
    tree_remove(id, false);
}

/* counts the references that go with a node and everything inside it (as
 * node_remove drops them) */
static void tree_going(uint32_t id)
{
    for (uint32_t i = 0; i < s_x->nnodes; i++) {
        if (s_x->nodes[i].parent == id) tree_going(s_x->nodes[i].id);
    }
    const node_t *n = node_find(id);
    if (!n || n->folder) return;
    blob_t *b = blob_find(n->blob);
    if (b) b->going++;
    for (uint32_t k = 0; k < s_x->nrefs; k++) {
        const cref_t *r = &s_x->refs[k];
        if (r->item != id || r->state != SG_FILES_CHAT_REMOVED) continue;
        b = blob_find(r->preview);
        if (b) b->going++;
    }
}

/* A folder: the index first says which files go, then each goes with its
 * item, then the index is saved without them: two saves for any number of
 * files. Stopped in between, the rest keeps its items. */
static int folder_delete(uint32_t id)
{
    uint32_t files = 0;
    tree_going(id);
    for (uint32_t i = 0; i < s_x->nblobs; i++) {
        blob_t *b = &s_x->blobs[i];
        if (b->going && b->going >= b->refs) {
            b->doomed = true;
            files++;
        }
        b->going = 0;
    }
    int rc = files ? idx_save() : SG_FILES_OK;
    bool all = rc == SG_FILES_OK && tree_remove(id, true);
    for (uint32_t i = 0; i < s_x->nblobs; i++) {
        if (s_x->blobs[i].refs) s_x->blobs[i].doomed = false;
    }
    if (rc != SG_FILES_OK) return rc;
    rc = idx_save();
    return all ? rc : SG_FILES_ERR_CANCELLED;
}

int sg_files_delete(uint32_t id)
{
    if (!enter()) return SG_FILES_ERR_CLOSED;
    int rc = SG_FILES_ERR_NOT_FOUND;
    const node_t *n = node_find(id);
    if (n && smp_tasks_stopping()) {
        rc = SG_FILES_ERR_CANCELLED;
    } else if (n && n->folder) {
        rc = folder_delete(id);
    } else if (n) {
        node_remove(id);
        rc = idx_commit();
    }
    mx_give();
    return rc;
}

int sg_files_load(uint32_t id, size_t max, uint8_t **buf, size_t *len)
{
    if (!buf || !len) return SG_FILES_ERR_ARG;
    *buf = NULL;
    *len = 0;
    if (!enter()) return SG_FILES_ERR_CLOSED;
    node_t *n = node_find(id);
    uint64_t blob = n && !n->folder ? n->blob : 0;
    mx_give();
    if (!blob) return SG_FILES_ERR_NOT_FOUND;
    int rc = sg_store_load(blob, max, buf, len);
    return rc == SG_STORE_OK ? SG_FILES_OK : rc == SG_STORE_ERR_TOO_LARGE ? SG_FILES_ERR_TOO_LARGE
                                         : rc == SG_STORE_ERR_AUTH ? SG_FILES_ERR_AUTH : SG_FILES_ERR_IO;
}

static int into_rc(int rc)
{
    return rc == SG_STORE_OK ? SG_FILES_OK : rc == SG_STORE_ERR_TOO_LARGE ? SG_FILES_ERR_TOO_LARGE
         : rc == SG_STORE_ERR_AUTH ? SG_FILES_ERR_AUTH : rc == SG_STORE_ERR_CANCELLED ? SG_FILES_ERR_CANCELLED
         : rc == SG_STORE_ERR_ARG ? SG_FILES_ERR_ARG : SG_FILES_ERR_IO;
}

/* ---- Phone 19u: a stored file read in order ---- */
struct sg_files_reader {
    uint64_t blob;
    sg_store_r_t *r;
    bool failed;
};

static int reader_new(uint64_t blob, sg_files_reader_t **out)
{
    sg_files_reader_t *x = calloc(1, sizeof(*x));
    if (!x) return SG_FILES_ERR_NOMEM;
    x->blob = blob;
    int rc = into_rc(sg_store_open(blob, &x->r));
    if (rc != SG_FILES_OK) {
        free(x);
        return rc;
    }
    *out = x;
    return SG_FILES_OK;
}

int sg_files_reader_open(uint32_t id, sg_files_reader_t **r, uint64_t *size)
{
    if (!r) return SG_FILES_ERR_ARG;
    *r = NULL;
    if (size) *size = 0;
    if (!enter()) return SG_FILES_ERR_CLOSED;
    node_t *n = node_find(id);
    uint64_t blob = n && !n->folder ? n->blob : 0;
    uint64_t sz = blob ? n->size : 0;
    mx_give();
    if (!blob) return SG_FILES_ERR_NOT_FOUND;
    int rc = reader_new(blob, r);
    if (rc == SG_FILES_OK && size) *size = sz;
    return rc;
}

int sg_files_reader_read(sg_files_reader_t *r, uint8_t *buf, size_t cap, size_t *got)
{
    if (!got) return SG_FILES_ERR_ARG;
    *got = 0;
    if (!r || !r->r || (!buf && cap)) return SG_FILES_ERR_ARG;
    if (r->failed) return SG_FILES_ERR_AUTH;
    int rc = into_rc(sg_store_read(r->r, buf, cap, got));
    if (rc != SG_FILES_OK) r->failed = true;
    return rc;
}

int sg_files_reader_rewind(sg_files_reader_t *r)
{
    if (!r) return SG_FILES_ERR_ARG;
    sg_store_close(r->r);
    r->r = NULL;
    r->failed = false;
    int rc = into_rc(sg_store_open(r->blob, &r->r));
    if (rc != SG_FILES_OK) r->failed = true;
    return rc;
}

void sg_files_reader_close(sg_files_reader_t *r)
{
    if (!r) return;
    sg_store_close(r->r);
    sodium_memzero(r, sizeof(*r));
    free(r);
}

int sg_files_load_into(uint32_t id, uint8_t *dst, size_t cap, size_t *len, sg_files_stop_t stop, void *ctx)
{
    if (!len) return SG_FILES_ERR_ARG;
    *len = 0;
    if (!enter()) return SG_FILES_ERR_CLOSED;
    node_t *n = node_find(id);
    uint64_t blob = n && !n->folder ? n->blob : 0;
    mx_give();
    if (!blob) return SG_FILES_ERR_NOT_FOUND;
    return into_rc(sg_store_load_into(blob, dst, cap, len, stop, ctx));
}

void sg_files_free(uint8_t *buf, size_t len)
{
    sg_store_free(buf, len);
}

int sg_files_note_put(uint32_t note, const char *title, int64_t edited, uint32_t parent)
{
    if (!note) return SG_FILES_ERR_ARG;
    if (!enter()) return SG_FILES_ERR_CLOSED;
    node_t *found = NULL;
    for (uint32_t i = 0; i < s_x->nnodes; i++) {
        node_t *n = &s_x->nodes[i];
        if (!n->folder && n->area == SG_AREA_NOTES && n->note == note) {
            /* every copy shows the note's title */
            copy_name(n->name, title);
            n->added = edited;
            found = n;
        }
    }
    int rc = SG_FILES_OK;
    if (!found) {
        node_t *p = parent ? node_find(parent) : NULL;
        if (parent && (!p || !p->folder || p->area != SG_AREA_NOTES)) parent = 0;
        node_t *n = node_add();
        if (!n) {
            rc = SG_FILES_ERR_FULL;
        } else {
            n->area = SG_AREA_NOTES;
            n->parent = parent;
            n->note = note;
            n->added = edited;
            copy_name(n->name, title);
        }
    }
    if (rc == SG_FILES_OK) rc = idx_save();
    mx_give();
    return rc;
}

void sg_files_note_gone(uint32_t note)
{
    if (!enter()) return;
    bool any = false;
    for (uint32_t i = 0; i < s_x->nnodes;) {
        node_t *n = &s_x->nodes[i];
        if (!n->folder && n->area == SG_AREA_NOTES && n->note == note) {
            node_remove(n->id);
            any = true;
        } else {
            i++;
        }
    }
    if (any) idx_save();
    mx_give();
}

/* ---------------------------------------------------------------------
 * Attachments in chats
 * ------------------------------------------------------------------- */

static cref_t *cref_add(int slot, const char *msg_id)
{
    if (!idx_room(s_x, 0, 0, 1)) return NULL;
    cref_t *c = &s_x->refs[s_x->nrefs++];
    memset(c, 0, sizeof(*c));
    c->slot = (uint8_t)slot;
    c->duration = -1;
    snprintf(c->msg_id, sizeof(c->msg_id), "%s", msg_id);
    return c;
}

static void cref_drop(cref_t *c)
{
    blob_unref(c->blob);
    blob_unref(c->descr);
    blob_unref(c->preview);
    uint32_t i = (uint32_t)(c - s_x->refs);
    s_x->refs[i] = s_x->refs[s_x->nrefs - 1];
    memset(&s_x->refs[--s_x->nrefs], 0, sizeof(cref_t));
}

static bool msg_id_ok(const char *id)
{
    size_t n = id ? strlen(id) : 0;
    return n > 0 && n <= SG_XFTP_MSGID_MAX;
}

int sg_files_chat_offer(int slot, const char *msg_id, const sg_xftp_rx_info_t *info, const char *descr,
                        size_t descr_len, const uint8_t *preview, size_t preview_len)
{
    if (slot < 0 || slot > 255 || !msg_id_ok(msg_id) || !info || !descr || !descr_len) return SG_FILES_ERR_ARG;
    if (!enter()) return SG_FILES_ERR_CLOSED;
    if (cref_find(slot, msg_id)) {
        mx_give();
        return SG_FILES_OK;
    }
    if (s_x->nrefs >= SG_FILES_REFS_MAX || s_x->nblobs + 2 > SG_FILES_BLOBS_MAX) {
        mx_give();
        return SG_FILES_ERR_FULL;
    }
    mx_give();
    /* the store's writes without the mutex */
    uint64_t d = 0, p = 0;
    int rc = sg_store_put((const uint8_t *)descr, descr_len, &d);
    if (rc == SG_STORE_OK && preview && preview_len) rc = sg_store_put(preview, preview_len, &p);
    if (rc != SG_STORE_OK) {
        if (d) sg_store_delete(d);
        return rc == SG_STORE_ERR_NOKEY ? SG_FILES_ERR_CLOSED : SG_FILES_ERR_IO;
    }
    if (!enter()) {
        sg_store_delete(d);
        if (p) sg_store_delete(p);
        return SG_FILES_ERR_CLOSED;
    }
    rc = SG_FILES_OK;
    /* Phone 19u: room for both blobs first (bd is held across the second add) */
    bool room = idx_room(s_x, 2, 0, 1);
    cref_t *c = cref_find(slot, msg_id) || !room ? NULL : cref_add(slot, msg_id);
    blob_t *bd = c ? blob_add(d, descr_len, 0, BLOB_OK) : NULL;
    blob_t *bp = (bd && p) ? blob_add(p, preview_len, 0, BLOB_OK) : NULL;
    if (!c || !bd || (p && !bp)) {
        if (c) s_x->nrefs--;
        if (bd) s_x->nblobs--;
        sg_store_delete(d);
        if (p) sg_store_delete(p);
        rc = c || !room ? SG_FILES_ERR_FULL : SG_FILES_OK;
    } else {
        bd->refs = 1;
        if (bp) bp->refs = 1;
        c->state = SG_FILES_CHAT_PENDING;
        c->kind = (uint8_t)info->kind;
        c->size = info->size;
        c->duration = info->duration;
        c->ttl = info->ttl > 0 ? info->ttl : 0;     /* a disappearing message (addendum 4) */
        copy_name(c->name, info->name);
        c->descr = d;
        c->preview = p;
        rc = idx_save();
        if (rc != SG_FILES_OK) {
            cref_drop(c);
            blob_undo(d);
            blob_undo(p);
        }
    }
    mx_give();
    return rc;
}

int sg_files_chat_get(int slot, const char *msg_id, sg_files_chat_t *out)
{
    if (!out) return SG_FILES_ERR_ARG;
    memset(out, 0, sizeof(*out));
    if (!enter()) return SG_FILES_ERR_CLOSED;
    cref_t *c = cref_find(slot, msg_id);
    if (c) {
        out->state = (sg_files_chat_state_t)c->state;
        out->kind = (sg_xftp_kind_t)c->kind;
        out->size = c->size;
        out->duration = c->duration;
        memcpy(out->name, c->name, sizeof(out->name));
        out->has_preview = c->preview != 0 && c->state != SG_FILES_CHAT_REMOVED;
        out->item = c->item;
        const blob_t *b = c->state == SG_FILES_CHAT_STORED && c->blob ? blob_find(c->blob) : NULL;
        out->stored = b ? b->size : 0;
    }
    mx_give();
    return c ? SG_FILES_OK : SG_FILES_ERR_NOT_FOUND;
}

int sg_files_chat_pending_data(int slot, const char *msg_id, char **descr, size_t *descr_len, uint8_t **preview,
                               size_t *preview_len)
{
    if (!descr || !descr_len) return SG_FILES_ERR_ARG;
    *descr = NULL;
    *descr_len = 0;
    if (preview) *preview = NULL;
    if (preview_len) *preview_len = 0;
    if (!enter()) return SG_FILES_ERR_CLOSED;
    cref_t *c = cref_find(slot, msg_id);
    uint64_t d = c && c->state == SG_FILES_CHAT_PENDING ? c->descr : 0;
    uint64_t p = c ? c->preview : 0;
    mx_give();
    if (!d) return SG_FILES_ERR_NOT_FOUND;
    uint8_t *b = NULL;
    size_t l = 0;
    int rc = sg_store_load(d, 1024 * 1024, &b, &l);
    if (rc != SG_STORE_OK) return SG_FILES_ERR_IO;
    char *t = malloc(l + 1);
    if (!t) {
        sg_store_free(b, l);
        return SG_FILES_ERR_NOMEM;
    }
    memcpy(t, b, l);
    t[l] = '\0';
    sg_store_free(b, l);
    *descr = t;
    *descr_len = l;
    if (p && preview && preview_len && sg_store_load(p, 64 * 1024, preview, preview_len) != SG_STORE_OK) {
        *preview = NULL;
        *preview_len = 0;
    }
    return SG_FILES_OK;
}

int sg_files_chat_pending_list(int slot, char (*out)[SG_XFTP_MSGID_MAX + 1], int *slots, int cap)
{
    if (cap > 0 && !out) return SG_FILES_ERR_ARG;
    if (!enter()) return SG_FILES_ERR_CLOSED;
    int n = 0;
    for (uint32_t i = 0; i < s_x->nrefs && n < cap; i++) {
        cref_t *c = &s_x->refs[i];
        if (c->state != SG_FILES_CHAT_PENDING || (slot >= 0 && c->slot != (uint8_t)slot)) continue;
        memcpy(out[n], c->msg_id, sizeof(c->msg_id));
        if (slots) slots[n] = c->slot;
        n++;
    }
    mx_give();
    return n;
}

int sg_files_chat_load(int slot, const char *msg_id, size_t max, uint8_t **buf, size_t *len)
{
    if (!buf || !len) return SG_FILES_ERR_ARG;
    *buf = NULL;
    *len = 0;
    if (!enter()) return SG_FILES_ERR_CLOSED;
    cref_t *c = cref_find(slot, msg_id);
    uint64_t b = c && c->state == SG_FILES_CHAT_STORED ? c->blob : 0;
    mx_give();
    if (!b) return SG_FILES_ERR_NOT_FOUND;
    int rc = sg_store_load(b, max, buf, len);
    return rc == SG_STORE_OK ? SG_FILES_OK : rc == SG_STORE_ERR_TOO_LARGE ? SG_FILES_ERR_TOO_LARGE
                                         : rc == SG_STORE_ERR_AUTH ? SG_FILES_ERR_AUTH : SG_FILES_ERR_IO;
}

int sg_files_chat_reader_open(int slot, const char *msg_id, sg_files_reader_t **r, uint64_t *size)
{
    if (!r) return SG_FILES_ERR_ARG;
    *r = NULL;
    if (size) *size = 0;
    if (!enter()) return SG_FILES_ERR_CLOSED;
    cref_t *c = cref_find(slot, msg_id);
    uint64_t b = c && c->state == SG_FILES_CHAT_STORED ? c->blob : 0;
    uint64_t sz = b ? c->size : 0;
    mx_give();
    if (!b) return SG_FILES_ERR_NOT_FOUND;
    int rc = reader_new(b, r);
    if (rc == SG_FILES_OK && size) *size = sz;
    return rc;
}

int sg_files_chat_load_into(int slot, const char *msg_id, uint8_t *dst, size_t cap, size_t *len,
                            sg_files_stop_t stop, void *ctx)
{
    if (!len) return SG_FILES_ERR_ARG;
    *len = 0;
    if (!enter()) return SG_FILES_ERR_CLOSED;
    cref_t *c = cref_find(slot, msg_id);
    uint64_t b = c && c->state == SG_FILES_CHAT_STORED ? c->blob : 0;
    mx_give();
    if (!b) return SG_FILES_ERR_NOT_FOUND;
    return into_rc(sg_store_load_into(b, dst, cap, len, stop, ctx));
}

int sg_files_chat_preview(int slot, const char *msg_id, uint8_t **buf, size_t *len)
{
    if (!buf || !len) return SG_FILES_ERR_ARG;
    *buf = NULL;
    *len = 0;
    if (!enter()) return SG_FILES_ERR_CLOSED;
    cref_t *c = cref_find(slot, msg_id);
    uint64_t p = c && c->state != SG_FILES_CHAT_REMOVED ? c->preview : 0;
    mx_give();
    if (!p) return SG_FILES_ERR_NOT_FOUND;
    return sg_store_load(p, 64 * 1024, buf, len) == SG_STORE_OK ? SG_FILES_OK : SG_FILES_ERR_IO;
}

int sg_files_chat_remove(int slot, const char *msg_id)
{
    if (!enter()) return SG_FILES_ERR_CLOSED;
    cref_t *c = cref_find(slot, msg_id);
    int rc = SG_FILES_ERR_NOT_FOUND;
    if (c) {
        /* the reference goes; the entry stays as "removed" so the chat
         * does not offer the file again */
        blob_unref(c->blob);
        blob_unref(c->descr);
        /* a video in the vault keeps its preview (the vault shows it), and
         * its link to the item, until the item goes */
        bool keep = c->item && c->kind == SG_XFTP_KIND_VIDEO && node_find(c->item);
        if (!keep) {
            blob_unref(c->preview);
            c->preview = 0;
            c->item = 0;
        }
        c->blob = c->descr = 0;
        c->state = SG_FILES_CHAT_REMOVED;
        rc = idx_commit();
    }
    mx_give();
    return rc;
}

/* Phone 18s: a disappearing message's time is up. Its vault items go
 * (the one it was filed as, and every item of the same stored file that
 * carries the timer mark), then the chat's reference: the stored file
 * goes with its last reference. Stopped by a lock: SG_FILES_ERR_CANCELLED,
 * the chat's reference is still there and the caller asks again. */
int sg_files_chat_expire(int slot, const char *msg_id)
{
    if (!enter()) return SG_FILES_ERR_CLOSED;
    cref_t *c = cref_find(slot, msg_id);
    if (!c) {
        mx_give();
        return SG_FILES_ERR_NOT_FOUND;
    }
    uint64_t blob = c->blob;
    uint32_t item = c->item;
    uint32_t ids[32];
    int n = 0;
    for (uint32_t i = 0; i < s_x->nnodes && n < 32; i++) {
        const node_t *nd = &s_x->nodes[i];
        if (nd->folder) continue;
        if ((item && nd->id == item) || (blob && nd->blob == blob && nd->ttl > 0)) ids[n++] = nd->id;
    }
    mx_give();
    int rc = SG_FILES_OK;
    for (int i = 0; i < n; i++) {
        int r = sg_files_delete(ids[i]);
        if (r == SG_FILES_ERR_CANCELLED) return r;
        if (r != SG_FILES_OK && r != SG_FILES_ERR_NOT_FOUND) rc = r;
    }
    int r = sg_files_chat_remove(slot, msg_id);
    if (r != SG_FILES_OK && r != SG_FILES_ERR_NOT_FOUND) rc = r;
    FLOGI("a disappearing message's file: %d vault item(s) and the chat's reference gone", n);
    return rc;
}

/* the area a chat's file goes to: its bytes' (addendum 4), else its kind's */
static sg_area_t cref_area(const cref_t *c)
{
    const blob_t *b = c->blob ? blob_find(c->blob) : NULL;
    if (!b || b->ftype == SG_FT_UNCHECKED) return sg_files_area_of((sg_xftp_kind_t)c->kind);
    return (sg_area_t)sg_ftype_area((sg_ftype_t)b->ftype, (sg_xftp_kind_t)c->kind);
}

/* a new item for blob in folder (0: the area's top) */
static node_t *item_add(const cref_t *c, uint32_t folder)
{
    node_t *n = node_add();
    if (!n) return NULL;
    n->area = (uint8_t)cref_area(c);
    n->parent = folder;
    n->ttl = c->ttl;
    n->kind = c->kind;
    n->size = c->size;
    n->duration = c->duration;
    n->blob = c->blob;
    copy_name(n->name, c->name);
    blob_ref(c->blob);
    return n;
}

int sg_files_chat_save(int slot, const char *msg_id, uint32_t folder, uint32_t *item)
{
    if (!enter()) return SG_FILES_ERR_CLOSED;
    cref_t *c = cref_find(slot, msg_id);
    int rc = SG_FILES_OK;
    if (!c || c->state != SG_FILES_CHAT_STORED || !c->blob) {
        rc = SG_FILES_ERR_NOT_FOUND;
    } else if (folder) {
        node_t *p = node_find(folder);
        if (!p || !p->folder || p->area != cref_area(c)) rc = SG_FILES_ERR_NOT_FOUND;
    }
    if (rc == SG_FILES_OK) {
        node_t *n = item_add(c, folder);
        if (!n) {
            rc = SG_FILES_ERR_FULL;
        } else {
            uint32_t id = n->id;
            if (!c->item) c->item = id;
            rc = idx_save();
            if (rc != SG_FILES_OK) {
                node_remove(id);
            } else if (item) {
                *item = id;
            }
        }
    }
    mx_give();
    return rc;
}

int sg_files_chat_link_sent(int slot, const char *msg_id, uint32_t item, const char *name, uint64_t size)
{
    if (slot < 0 || slot > 255 || !msg_id_ok(msg_id)) return SG_FILES_ERR_ARG;
    if (!enter()) return SG_FILES_ERR_CLOSED;
    int rc = SG_FILES_OK;
    node_t *n = node_find(item);
    if (!n || n->folder || !n->blob) {
        rc = SG_FILES_ERR_NOT_FOUND;
    } else if (!cref_find(slot, msg_id)) {
        cref_t *c = cref_add(slot, msg_id);
        if (!c) {
            rc = SG_FILES_ERR_FULL;
        } else {
            c->state = SG_FILES_CHAT_STORED;
            c->kind = n->kind;
            c->blob = n->blob;
            blob_ref(n->blob);
            c->item = item;
            c->size = size ? size : n->size;
            c->duration = n->duration;
            copy_name(c->name, name_ok(name) ? name : n->name);
            rc = idx_save();
            if (rc != SG_FILES_OK) cref_drop(c);
        }
    }
    mx_give();
    return rc;
}

void sg_files_chat_cleared(int slot)
{
    if (!enter()) return;
    for (uint32_t i = 0; i < s_x->nrefs;) {
        cref_t *c = &s_x->refs[i];
        if (c->slot != (uint8_t)slot) {
            i++;
        } else if (c->item && c->kind == SG_XFTP_KIND_VIDEO && node_find(c->item)) {
            /* its preview is the vault item's (sg_files_chat_remove) */
            blob_unref(c->blob);
            blob_unref(c->descr);
            c->blob = c->descr = 0;
            c->state = SG_FILES_CHAT_REMOVED;
            i++;
        } else {
            cref_drop(c);
        }
    }
    idx_commit();
    mx_give();
}

void sg_files_contact_gone(int slot, const char *last_name)
{
    if (!enter()) return;
    for (uint32_t i = 0; i < s_x->nrefs;) {
        if (s_x->refs[i].slot == (uint8_t)slot) cref_drop(&s_x->refs[i]);
        else i++;
    }
    for (uint32_t i = 0; i < s_x->nnodes; i++) {
        node_t *n = &s_x->nodes[i];
        if (n->folder && n->contact == slot) {
            n->contact = -1;
            if (name_ok(last_name)) copy_name(n->name, last_name);
        }
    }
    idx_commit();
    mx_give();
}

/* the contact folder of slot in area, made when there is none */
static uint32_t contact_folder(uint8_t area, int slot, const char *name)
{
    for (uint32_t i = 0; i < s_x->nnodes; i++) {
        node_t *n = &s_x->nodes[i];
        if (n->folder && n->area == area && n->contact == slot && (n->flags & SG_FILES_FOLDER_CONTACT)) {
            if (name_ok(name)) copy_name(n->name, name);
            return n->id;
        }
    }
    uint32_t id = 0;
    if (folder_new_locked(area, 0, name_ok(name) ? name : "?", SG_FILES_FOLDER_CONTACT, slot, &id) != SG_FILES_OK)
        return 0;
    return id;
}

static int dl_begin(void *ctx, uint64_t size, const char *name)
{
    (void)name;
    sg_files_dl_t *dl = ctx;
    if (dl->w) return -1;
    if (!enter()) return -1;
    if (s_x->nblobs >= SG_FILES_BLOBS_MAX) {
        mx_give();
        return -1;
    }
    mx_give();
    uint64_t id = 0;
    if (sg_store_create(&id, &dl->w) != SG_STORE_OK) return -1;
    /* in the index before anything is written: a lock or a power cut in
     * between leaves a file the next open removes */
    if (!enter()) {
        sg_store_abort(dl->w);
        dl->w = NULL;
        return -1;
    }
    blob_t *b = blob_add(id, size, 0, BLOB_WRITING);
    int rc = b ? idx_save() : SG_FILES_ERR_FULL;
    if (rc != SG_FILES_OK) {
        if (b) s_x->nblobs--;
        mx_give();
        sg_store_abort(dl->w);
        dl->w = NULL;
        return -1;
    }
    mx_give();
    dl->blob = id;
    dl->size = size;
    dl->written = 0;
    /* its first bytes for its type (addendum 4) */
    dl->head_cap = size < SG_FTYPE_HEAD ? (size_t)size : SG_FTYPE_HEAD;
    dl->head_n = 0;
    dl->head = dl->head_cap ? malloc(dl->head_cap) : NULL;
    return 0;
}

static void dl_head_free(sg_files_dl_t *dl)
{
    if (dl->head) {
        sodium_memzero(dl->head, dl->head_cap);
        free(dl->head);
    }
    dl->head = NULL;
    dl->head_n = dl->head_cap = 0;
}

static int dl_write(void *ctx, const uint8_t *d, size_t n)
{
    sg_files_dl_t *dl = ctx;
    if (!dl->w || dl->written + n > dl->size) return -1;
    if (sg_store_write(dl->w, d, n) != SG_STORE_OK) return -1;
    if (dl->head && dl->head_n < dl->head_cap) {
        size_t k = dl->head_cap - dl->head_n < n ? dl->head_cap - dl->head_n : n;
        memcpy(dl->head + dl->head_n, d, k);
        dl->head_n += k;
    }
    dl->written += n;
    return 0;
}

static void dl_forget_blob(sg_files_dl_t *dl)
{
    if (!dl->blob || !enter()) return;
    for (uint32_t i = 0; i < s_x->nblobs; i++) {
        if (s_x->blobs[i].id == dl->blob) {
            blob_remove_at(i);
            idx_save();
            break;
        }
    }
    mx_give();
    dl->blob = 0;
}

static int dl_commit(void *ctx)
{
    sg_files_dl_t *dl = ctx;
    if (!dl->w || dl->written != dl->size) return -1;
    uint64_t len = 0;
    int src = sg_store_finish(dl->w, &len);
    dl->w = NULL;
    if (src != SG_STORE_OK || len != dl->size) {
        if (src == SG_STORE_OK) sg_store_delete(dl->blob);
        dl_forget_blob(dl);
        return -1;
    }
    if (!enter()) {
        /* the profile went: the file stays half-known and the next open
         * of the index removes it */
        return -1;
    }
    int rc = -1;
    blob_t *b = blob_find(dl->blob);
    cref_t *c = cref_find(dl->slot, dl->msg_id);
    if (b && c) {
        b->state = BLOB_OK;
        b->kind = c->kind;
        b->refs = 1;
        /* what it really is, from its first bytes (addendum 4) */
        b->ftype = (uint8_t)sg_ftype_sniff(dl->head, dl->head_n, c->name);
        if (b->ftype == SG_FT_UNCHECKED) b->ftype = SG_FT_OTHER;
        b->mark = SG_MARK_UNCHECKED;
        fresh_add(b->id);           /* its mark next (sg_files_mark_pending) */
        blob_unref(c->descr);
        c->descr = 0;
        c->blob = dl->blob;
        c->state = SG_FILES_CHAT_STORED;
        c->size = dl->size;
        if (!(s_x->flags & IDX_NO_COPY) && !s_no_vault) {
            uint8_t area = (uint8_t)cref_area(c);
            uint32_t folder = contact_folder(area, dl->slot, dl->contact);
            node_t *n = folder ? item_add(c, folder) : NULL;
            if (n) c->item = n->id;
        }
        rc = idx_commit() == SG_FILES_OK ? 0 : -1;
        dl->committed = rc == 0;
    } else if (b) {
        /* the chat's entry went meanwhile (the contact was deleted) */
        b->doomed = true;
        idx_commit();
    }
    mx_give();
    return rc;
}

static void dl_abort(void *ctx)
{
    sg_files_dl_t *dl = ctx;
    if (dl->w) {
        sg_store_abort(dl->w);
        dl->w = NULL;
    }
    if (!dl->committed) dl_forget_blob(dl);
    dl->written = 0;
    dl_head_free(dl);
}

int sg_files_download_begin(int slot, const char *msg_id, const char *contact_name, sg_files_dl_t **out,
                            sg_xftp_sink_t *sink)
{
    if (!out || !sink || !msg_id_ok(msg_id) || slot < 0 || slot > 255) return SG_FILES_ERR_ARG;
    *out = NULL;
    if (!enter()) return SG_FILES_ERR_CLOSED;
    cref_t *c = cref_find(slot, msg_id);
    bool ok = c && c->state == SG_FILES_CHAT_PENDING;
    mx_give();
    if (!ok) return SG_FILES_ERR_NOT_FOUND;
    sg_files_dl_t *dl = calloc(1, sizeof(*dl));
    if (!dl) return SG_FILES_ERR_NOMEM;
    dl->slot = slot;
    snprintf(dl->msg_id, sizeof(dl->msg_id), "%s", msg_id);
    copy_name(dl->contact, contact_name);
    sink->begin = dl_begin;
    sink->write = dl_write;
    sink->commit = dl_commit;
    sink->abort = dl_abort;
    sink->ctx = dl;
    *out = dl;
    return SG_FILES_OK;
}

uint64_t sg_files_download_written(const sg_files_dl_t *dl)
{
    return dl ? dl->written : 0;
}

void sg_files_download_end(sg_files_dl_t *dl)
{
    if (!dl) return;
    if (dl->w) dl_abort(dl);
    dl_head_free(dl);
    sodium_memzero(dl, sizeof(*dl));
    free(dl);
}

/* ---------------------------------------------------------------------
 * Phone 24e: recovery (sg_files.h)
 * ------------------------------------------------------------------- */

bool sg_files_recover_due(void)
{
    if (!enter()) return false;
    bool due = s_rec_due;
    mx_give();
    return due;
}

static void lost_drop(uint64_t id)
{
    for (uint32_t i = 0; i < s_nlost; i++) {
        if (s_lost[i].id == id) {
            lost_remove_at(i);
            return;
        }
    }
}

/* a lost file opened with its own key and read to its verified end: its
 * length and its first bytes (for its type); SG_STORE_* */
static int rec_open(uint64_t id, uint8_t *head, size_t *head_n, uint64_t *len, bool (*stop)(void *), void *ctx)
{
    *head_n = 0;
    *len = 0;
    sg_store_r_t *r = NULL;
    int rc = sg_store_open(id, &r);
    if (rc != SG_STORE_OK) return rc;
    uint8_t *buf = malloc(SG_STORE_STEP);
    rc = buf ? SG_STORE_OK : SG_STORE_ERR_NOMEM;
    uint64_t total = 0;
    while (rc == SG_STORE_OK) {
        if (stop && stop(ctx)) {
            rc = SG_STORE_ERR_CANCELLED;
            break;
        }
        size_t got = 0;
        rc = sg_store_read(r, buf, SG_STORE_STEP, &got);
        if (rc != SG_STORE_OK || got == 0) break;       /* 0: the end, after the last block verified */
        if (*head_n < SG_FTYPE_HEAD) {
            size_t k = SG_FTYPE_HEAD - *head_n < got ? SG_FTYPE_HEAD - *head_n : got;
            memcpy(head + *head_n, buf, k);
            *head_n += k;
        }
        total += got;
    }
    sg_store_close(r);
    if (buf) {
        sodium_memzero(buf, SG_STORE_STEP);
        free(buf);
    }
    if (rc != SG_STORE_OK) {
        sodium_memzero(head, *head_n);
        *head_n = 0;
        return rc;
    }
    *len = total;
    return SG_STORE_OK;
}

/* the area's "Recovered" folder, made at the top when there is none (0: no
 * room). Phone 24f: found by its flag wherever it is (Sascha: a moved one is
 * used where it was moved to); with more than one, the one at the top first */
static uint32_t rec_folder(uint8_t area, const char *name)
{
    uint32_t any = 0;
    for (uint32_t i = 0; i < s_x->nnodes; i++) {
        const node_t *n = &s_x->nodes[i];
        if (!n->folder || n->area != area || !(n->flags & SG_FILES_FOLDER_RECOVERED)) continue;
        if (!n->parent) return n->id;
        if (!any) any = n->id;
    }
    if (any) return any;
    uint32_t id = 0;
    if (folder_new_locked(area, 0, name, SG_FILES_FOLDER_RECOVERED, -1, &id) != SG_FILES_OK) return 0;
    return id;
}

static bool name_in(uint32_t folder, const char *name)
{
    for (uint32_t i = 0; i < s_x->nnodes; i++) {
        const node_t *n = &s_x->nodes[i];
        if (n->parent == folder && strcmp(n->name, name) == 0) return true;
    }
    return false;
}

/* the name it comes back with: the ledger's, else one from its date and
 * type; " (2)" and on before the extension when the folder has it */
static void rec_name(char out[SG_FILES_NAME_MAX], const led_t *e, sg_ftype_t t, int64_t added, uint32_t folder)
{
    char base[SG_FILES_NAME_MAX];
    if (name_ok(e->name)) {
        copy_name(base, e->name);
    } else {
        /* the date in UTC (days to the civil date, H. Hinnant's method) */
        int64_t days = (added > 0 ? added : 0) / 86400, secs = (added > 0 ? added : 0) % 86400;
        int64_t z = days + 719468, era = z / 146097, doe = z - era * 146097;
        int64_t yoe = (doe - doe / 1460 + doe / 36524 - doe / 146096) / 365;
        int64_t doy = doe - (365 * yoe + yoe / 4 - yoe / 100), mp = (5 * doy + 2) / 153;
        int d = (int)(doy - (153 * mp + 2) / 5 + 1), m = (int)(mp < 10 ? mp + 3 : mp - 9);
        int y = (int)(yoe + era * 400 + (m <= 2));
        const char *lb = sg_ftype_label(t);
        char ext[12] = "";
        if (lb) {
            ext[0] = '.';
            for (size_t i = 0; lb[i] && i + 2 < sizeof(ext); i++) {
                char c = lb[i];
                ext[i + 1] = (char)(c >= 'A' && c <= 'Z' ? c + 32 : c);
                ext[i + 2] = '\0';
            }
        }
        snprintf(base, sizeof(base), "%04d-%02d-%02d %02d.%02d%s", y, m, d, (int)(secs / 3600), (int)(secs / 60 % 60),
                 ext);
    }
    copy_name(out, base);
    if (!name_in(folder, out)) return;
    /* the extension: a '.' with 1 to 10 bytes after it, not at the start */
    const char *dot = strrchr(base, '.');
    size_t bl = strlen(base);
    if (!dot || dot == base || bl - (size_t)(dot - base) > 11) dot = base + bl;
    char *cand = malloc(SG_FILES_NAME_MAX + 16);
    for (int k = 2; cand && k < 1000; k++) {
        snprintf(cand, SG_FILES_NAME_MAX + 16, "%.*s (%d)%s", (int)(dot - base), base, k, dot);
        copy_name(out, cand);
        if (!name_in(folder, out)) break;
    }
    if (cand) {
        sodium_memzero(cand, SG_FILES_NAME_MAX + 16);
        free(cand);
    }
}

/* a lost file that opened: back as an item in its area's "Recovered"
 * folder (the mutex is held); SG_FILES_* */
static int rec_add(const led_t *e, uint64_t len, const uint8_t *head, size_t head_n, const char *folder)
{
    if (blob_find(e->id)) {         /* back already (another way) */
        lost_drop(e->id);
        return SG_FILES_OK;
    }
    if (s_x->nblobs + 1 > SG_FILES_BLOBS_MAX || s_x->nnodes + 2 > SG_FILES_NODES_MAX || !idx_room(s_x, 1, 2, 0))
        return SG_FILES_ERR_FULL;
    sg_ftype_t t = sg_ftype_sniff(head, head_n, e->name);
    if (t == SG_FT_UNCHECKED) t = SG_FT_OTHER;
    uint8_t area = (uint8_t)sg_ftype_area(t, (sg_xftp_kind_t)e->kind);
    if (area >= SG_AREA_COUNT || area == SG_AREA_NOTES) area = SG_AREA_FILES;
    uint32_t nodes0 = s_x->nnodes;
    uint32_t fid = rec_folder(area, folder);
    if (!fid) return SG_FILES_ERR_FULL;
    int64_t added = e->added > 0 ? e->added : now_s();
    char *name = malloc(SG_FILES_NAME_MAX);
    if (!name) return SG_FILES_ERR_NOMEM;
    rec_name(name, e, t, added, fid);           /* before the item is there */
    blob_t *b = blob_add(e->id, len, e->kind, BLOB_OK);
    node_t *n = b ? node_add() : NULL;
    if (!n) {
        if (b) s_x->nblobs--;
        free(name);
        return SG_FILES_ERR_FULL;
    }
    b->refs = 1;
    b->ftype = (uint8_t)t;
    b->mark = SG_MARK_UNCHECKED;        /* read next, as a received file's (sg_files_mark_pending) */
    n->area = area;
    n->parent = fid;
    n->kind = e->kind;
    n->size = len;
    n->duration = e->duration;
    n->added = added;
    n->blob = e->id;
    memcpy(n->name, name, SG_FILES_NAME_MAX);
    sodium_memzero(name, SG_FILES_NAME_MAX);
    free(name);
    int rc = idx_save();
    if (rc != SG_FILES_OK) {
        /* undone without touching the stored file (it stays lost, listed) */
        s_x->nnodes--;
        memset(&s_x->nodes[s_x->nnodes], 0, sizeof(node_t));
        if (s_x->nnodes > nodes0) {             /* the folder made for it */
            s_x->nnodes--;
            memset(&s_x->nodes[s_x->nnodes], 0, sizeof(node_t));
        }
        blob_t *bb = blob_find(e->id);
        if (bb) blob_remove_at((uint32_t)(bb - s_x->blobs));
        return rc;
    }
    lost_drop(e->id);
    return SG_FILES_OK;
}

int sg_files_recover(const char *folder, bool (*stop)(void *ctx), sg_files_recover_cb_t progress, void *ctx,
                     sg_files_recover_t *out)
{
    sg_files_recover_t st = { 0 };
    if (out) *out = st;
    if (!name_ok(folder)) return SG_FILES_ERR_ARG;
    if (!enter()) return SG_FILES_ERR_CLOSED;
    lost_load();
    uint32_t n = s_nlost;
    led_t *todo = n ? IDX_CALLOC(n, sizeof(led_t)) : NULL;
    if (n && !todo) {
        mx_give();
        return SG_FILES_ERR_NOMEM;
    }
    if (n) memcpy(todo, s_lost, (size_t)n * sizeof(led_t));
    mx_give();
    st.total = (int)n;
    if (progress) progress(&st, ctx);
    uint8_t *head = n ? malloc(SG_FTYPE_HEAD) : NULL;
    int rc = (!n || head) ? SG_FILES_OK : SG_FILES_ERR_NOMEM;
    for (uint32_t i = 0; i < n && rc == SG_FILES_OK; i++) {
        if (stop && stop(ctx)) {
            rc = SG_FILES_ERR_CANCELLED;
            break;
        }
        uint64_t len = 0;
        size_t hn = 0;
        int orc = rec_open(todo[i].id, head, &hn, &len, stop, ctx);
        if (orc == SG_STORE_ERR_CANCELLED) {
            rc = SG_FILES_ERR_CANCELLED;
            break;
        }
        if (!enter()) {
            rc = SG_FILES_ERR_CLOSED;
            break;
        }
        if (orc == SG_STORE_OK) {
            int a = rec_add(&todo[i], len, head, hn, folder);
            if (a == SG_FILES_OK) st.recovered++;
            else rc = a;            /* full, or the card: a later run goes on */
        } else if (orc != SG_STORE_ERR_IO || !blob_exists(todo[i].id)) {
            /* gone, damaged or not this profile's key: no longer listed
             * (nothing about it is kept or told) */
            lost_drop(todo[i].id);
        }
        mx_give();
        sodium_memzero(head, hn);
        st.checked++;
        if (progress) progress(&st, ctx);
    }
    if (rc == SG_FILES_OK && enter()) {
        s_x->flags |= IDX_LEDGER;
        s_rec_due = false;
        /* the flag and the ledger as they are now; an index that holds
         * nothing stays unwritten (an unused profile leaves nothing) */
        static const uint8_t none[32];
        if (s_x->nnodes || s_x->nblobs) rc = idx_save();
        else if (sodium_memcmp(s_led_hash, none, sizeof(none)) != 0) rc = led_save();     /* what was dropped */
        mx_give();
    }
    if (head) free(head);
    if (todo) {
        sodium_memzero(todo, (size_t)n * sizeof(led_t));
        free(todo);
    }
    if (out) *out = st;
    if (n) FLOGI("recover: %d of %d lost file(s) back (rc %d)", st.recovered, st.total, rc);
    return rc;
}

#if defined(SG_FILES_TEST_HOOKS) || CONFIG_SIMPLEGO_TEST_LINK_PASTE
/* Test builds: an item's stored file id (host tests only need it) */
uint64_t sg_files_test_blob(uint32_t item)
{
    if (!enter()) return 0;
    node_t *n = node_find(item);
    uint64_t id = n && !n->folder ? n->blob : 0;
    mx_give();
    return id;
}

/* Test builds: up to n stored files lost from the index as an older
 * firmware's new index loses them: every item and chat of each goes from
 * the index, the stored file stays on the card and in the ledger. Returns
 * how many went. */
int sg_files_test_lose(int n)
{
    if (!enter()) return SG_FILES_ERR_CLOSED;
    lost_load();
    int gone = 0;
    for (uint32_t i = 0; i < s_x->nnodes && gone < n;) {
        node_t *nd = &s_x->nodes[i];
        blob_t *b = !nd->folder && nd->blob && !nd->ttl ? blob_find(nd->blob) : NULL;
        if (!b || b->state != BLOB_OK) {
            i++;
            continue;
        }
        led_t e = { .id = b->id, .size = b->size, .kind = b->kind, .ftype = b->ftype, .duration = nd->duration,
                    .added = nd->added };
        memcpy(e.name, nd->name, sizeof(e.name));
        uint64_t id = b->id;
        blob_remove_at((uint32_t)(b - s_x->blobs));
        for (uint32_t k = 0; k < s_x->nnodes;) {
            if (!s_x->nodes[k].folder && s_x->nodes[k].blob == id) {
                s_x->nodes[k] = s_x->nodes[s_x->nnodes - 1];
                memset(&s_x->nodes[--s_x->nnodes], 0, sizeof(node_t));
            } else {
                k++;
            }
        }
        for (uint32_t k = 0; k < s_x->nrefs;) {
            cref_t *c = &s_x->refs[k];
            if (c->blob == id) {
                blob_unref(c->descr);
                blob_unref(c->preview);
                s_x->refs[k] = s_x->refs[s_x->nrefs - 1];
                memset(&s_x->refs[--s_x->nrefs], 0, sizeof(cref_t));
            } else {
                k++;
            }
        }
        lost_add(&e);
        sodium_memzero(&e, sizeof(e));
        gone++;
        i = 0;
    }
    int rc = gone ? idx_commit() : SG_FILES_OK;
    mx_give();
    return rc == SG_FILES_OK ? gone : rc;
}

/* Test builds: the index damaged as an older firmware's parser finds it
 * (a byte of its sealed part changed, no .old), then opened again: a new
 * index is started and recovery is due */
int sg_files_test_damage(void)
{
    char bin83[13], old83[13];
    if (!enter()) return SG_FILES_ERR_CLOSED;
    bool named = idx_name("bin", bin83) && idx_name("old", old83);
    mx_give();
    if (!named) return SG_FILES_ERR_CLOSED;
    sg_files_close();
    char bp[64], op[64];
    snprintf(bp, sizeof(bp), "%s/%s", SG_STORE_DIR, bin83);
    snprintf(op, sizeof(op), "%s/%s", SG_STORE_DIR, old83);
    int rc = SG_FILES_ERR_IO;
    if (sg_platform_storage_lock(5000)) {
        remove(op);
        FILE *f = fopen(bp, "r+b");
        if (f) {
            if (fseek(f, 4 + 30, SEEK_SET) == 0) {
                int c = fgetc(f);
                if (c != EOF && fseek(f, 4 + 30, SEEK_SET) == 0 && fputc(c ^ 0x10, f) != EOF) rc = SG_FILES_OK;
            }
            fclose(f);
        }
        sg_platform_storage_unlock();
    }
    int orc = sg_files_open();
    return rc == SG_FILES_OK ? orc : rc;
}
#endif
