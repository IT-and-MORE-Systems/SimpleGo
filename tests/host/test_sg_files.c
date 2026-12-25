/**
 * SimpleGo - test_sg_files.c
 * Host test of the encrypted file store (sg_store.c) and the file index
 * with the vault's areas and folders (sg_files.c), on a directory of the
 * host instead of the SD card. The profile's keys are stubbed here: two
 * "profiles" with their own keys.
 *
 * Copyright (C) 2026 Sascha Dämgen, IT & MORE Systems
 * SPDX-License-Identifier: AGPL-3.0
 */
#include "sg_store.h"
#include "sg_files.h"
#include "sg_ftype.h"
#include "sg_meta.h"
#include "sg_vault.h"
#include "sg_send.h"
#include "sg_entropy.h"
#include "sg_profile_keys.h"
#include "sg_name.h"

#include <dirent.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>
#include "sodium.h"

static int s_fail, s_ok;
#define CHECK(c, msg) do { if (c) { s_ok++; printf("ok   %s\n", msg); } \
                           else { s_fail++; printf("FAIL %s (line %d)\n", msg, __LINE__); } } while (0)

/* ---------------------------------------------------------------------
 * Stubs: the profile, the card, entropy, the notes
 * ------------------------------------------------------------------- */

static bool s_open = true, s_sd = true;
static uint8_t s_kname[32], s_kfile[32], s_kstore[32];

static void profile(int which)
{
    for (int i = 0; i < 32; i++) {
        s_kname[i] = (uint8_t)(which * 7 + i);
        s_kfile[i] = (uint8_t)(which * 11 + i + 1);
        s_kstore[i] = (uint8_t)(which * 13 + i + 2);
    }
}

bool sg_profile_is_open(void) { return s_open; }
bool smp_storage_sd_available(void) { return s_sd; }
bool sg_platform_storage_lock(uint32_t ms) { (void)ms; return true; }
void sg_platform_storage_unlock(void) {}

int sg_entropy_fill(void *buf, size_t len)
{
    randombytes_buf(buf, len);
    return SG_ENTROPY_OK;
}

bool sg_profile_file_name(const char *logical, char out[13])
{
    if (!s_open) return false;
    const char *dot = strrchr(logical, '.');
    size_t base = dot ? (size_t)(dot - logical) : strlen(logical);
    uint8_t h[32];
    crypto_auth_hmacsha256(h, (const uint8_t *)logical, base, s_kname);
    snprintf(out, 13, "%02x%02x%02x%02x.%s", h[0], h[1], h[2], h[3], dot ? dot + 1 : "bin");
    return true;
}

int sg_profile_file_seal(const char *name83, const void *pt, size_t len, uint8_t *out)
{
    if (!s_open) return -1;
    randombytes_buf(out, 24);
    return crypto_aead_xchacha20poly1305_ietf_encrypt(out + 24, NULL, pt, len, (const uint8_t *)name83,
                                                      strlen(name83), NULL, out, s_kfile);
}

int sg_profile_file_open(const char *name83, const uint8_t *in, size_t in_len, void *pt)
{
    if (!s_open || in_len < 40) return -1;
    return crypto_aead_xchacha20poly1305_ietf_decrypt(pt, NULL, NULL, in + 24, in_len - 24, (const uint8_t *)name83,
                                                      strlen(name83), in, s_kfile);
}

int sg_profile_store_key(uint64_t id, uint8_t key[32])
{
    if (!s_open) return -1;
    uint8_t in[13];
    memcpy(in, "blob:", 5);
    for (int i = 0; i < 8; i++) in[5 + i] = (uint8_t)(id >> (8 * i));
    return crypto_auth_hmacsha256(key, in, sizeof(in), s_kstore);
}

/* Phone 34: a lock on its way: yes from the ask after the next n on (-1: none) */
static int s_stop_at = -1;
bool smp_tasks_stopping(void);
bool smp_tasks_stopping(void)
{
    if (s_stop_at < 0) return false;
    if (s_stop_at == 0) return true;
    s_stop_at--;
    return false;
}

static sg_note_info_t s_notes[3];
static int s_nnotes;
int sg_vault_list(sg_note_info_t *out, int cap)
{
    int n = s_nnotes < cap ? s_nnotes : cap;
    memcpy(out, s_notes, (size_t)n * sizeof(*out));
    return n;
}

/* ---------------------------------------------------------------------
 * Helpers
 * ------------------------------------------------------------------- */

static int dir_files(long *bytes, bool *aligned)
{
    DIR *d = opendir(SG_STORE_DIR);
    struct dirent *e;
    int n = 0;
    if (bytes) *bytes = 0;
    if (aligned) *aligned = true;
    while (d && (e = readdir(d))) {
        if (e->d_name[0] == '.') continue;
        char p[300];
        snprintf(p, sizeof(p), "%s/%s", SG_STORE_DIR, e->d_name);
        struct stat st;
        if (stat(p, &st) == 0) {
            if (bytes) *bytes += st.st_size;
            if (aligned && st.st_size % 4096) *aligned = false;
        }
        n++;
    }
    if (d) closedir(d);
    return n;
}

static void dir_clear(void)
{
    DIR *d = opendir(SG_STORE_DIR);
    struct dirent *e;
    while (d && (e = readdir(d))) {
        if (e->d_name[0] == '.') continue;
        char p[300];
        snprintf(p, sizeof(p), "%s/%s", SG_STORE_DIR, e->d_name);
        remove(p);
    }
    if (d) closedir(d);
}

static void blob_path(uint64_t id, char *p, size_t cap)
{
    char n[13];
    sg_store_name(id, n);
    snprintf(p, cap, "%s/%s", SG_STORE_DIR, n);
}

static void flip(const char *p, long off)
{
    FILE *f = fopen(p, "r+b");
    fseek(f, off, SEEK_SET);
    int c = fgetc(f);
    fseek(f, off, SEEK_SET);
    fputc(c ^ 0x10, f);
    fclose(f);
}

/* Phone 19u: a stop for sg_store_load_into that says yes at its third ask */
static bool stop_third(void *ctx)
{
    int *n = ctx;
    return ++*n >= 3;
}

static bool is_zero(const uint8_t *p, size_t n)
{
    for (size_t i = 0; i < n; i++) {
        if (p[i]) return false;
    }
    return true;
}

static long fsize(const char *p)
{
    struct stat st;
    return stat(p, &st) == 0 ? (long)st.st_size : -1;
}

/* the whole directory in RAM and back: a power cut at that moment */
typedef struct {
    char name[64];
    uint8_t *data;
    long len;
} snap_t;
static snap_t s_snap[64];
static int s_nsnap;

static void snapshot(void)
{
    s_nsnap = 0;
    DIR *d = opendir(SG_STORE_DIR);
    struct dirent *e;
    while (d && (e = readdir(d)) && s_nsnap < 64) {
        if (e->d_name[0] == '.') continue;
        char p[300];
        snprintf(p, sizeof(p), "%s/%s", SG_STORE_DIR, e->d_name);
        snap_t *sn = &s_snap[s_nsnap++];
        snprintf(sn->name, sizeof(sn->name), "%.60s", e->d_name);
        sn->len = fsize(p);
        sn->data = malloc((size_t)sn->len + 1);
        FILE *f = fopen(p, "rb");
        fread(sn->data, 1, (size_t)sn->len, f);
        fclose(f);
    }
    if (d) closedir(d);
}

static void restore(void)
{
    dir_clear();
    for (int i = 0; i < s_nsnap; i++) {
        char p[300];
        snprintf(p, sizeof(p), "%.200s/%.60s", SG_STORE_DIR, s_snap[i].name);
        FILE *f = fopen(p, "wb");
        fwrite(s_snap[i].data, 1, (size_t)s_snap[i].len, f);
        fclose(f);
        free(s_snap[i].data);
    }
    s_nsnap = 0;
}

static int put_blob(const uint8_t *d, size_t len, uint64_t *id, size_t piece)
{
    sg_store_w_t *w = NULL;
    int rc = sg_store_create(id, &w);
    if (rc) return rc;
    for (size_t o = 0; o < len; o += piece) {
        size_t n = len - o < piece ? len - o : piece;
        if ((rc = sg_store_write(w, d + o, n)) != 0) {
            sg_store_abort(w);
            return rc;
        }
    }
    uint64_t got = 0;
    rc = sg_store_finish(w, &got);
    return rc ? rc : (got == len ? 0 : -99);
}

static bool contains(const uint8_t *hay, long hl, const uint8_t *needle, size_t nl)
{
    for (long i = 0; i + (long)nl <= hl; i++) {
        if (memcmp(hay + i, needle, nl) == 0) return true;
    }
    return false;
}

/* ---------------------------------------------------------------------
 * The store
 * ------------------------------------------------------------------- */

static void test_store(void)
{
    profile(1);
    dir_clear();
    static uint8_t data[300000], back[300000];
    randombytes_buf(data, sizeof(data));
    const size_t sizes[] = { 0, 1, SG_STORE_DATA0 - 1, SG_STORE_DATA0, SG_STORE_DATA0 + 1,
                             SG_STORE_DATA0 + SG_STORE_DATA, SG_STORE_DATA0 + SG_STORE_DATA + 1, 100000, 300000 };
    const size_t pieces[] = { 1, 7, 4096, 16384, 100000 };
    bool all = true, sized = true, loads = true, streams = true;
    for (size_t i = 0; i < sizeof(sizes) / sizeof(sizes[0]); i++) {
        uint64_t id = 0;
        size_t len = sizes[i];
        if (put_blob(data, len, &id, pieces[i % 5]) != 0) {
            all = false;
            continue;
        }
        char p[300];
        blob_path(id, p, sizeof(p));
        long fs = fsize(p);
        if (fs < 0 || fs % 4096 || (uint64_t)fs != sg_store_disk_size(len)) sized = false;
        uint8_t *b = NULL;
        size_t bl = 0;
        if (sg_store_load(id, sizeof(back), &b, &bl) != 0 || bl != len || (len && memcmp(b, data, len))) loads = false;
        sg_store_free(b, bl);
        sg_store_r_t *r = NULL;
        size_t total = 0, got = 0;
        if (sg_store_open(id, &r) != 0) streams = false;
        while (r && sg_store_read(r, back + total, 999, &got) == 0 && got) total += got;
        if (total != len || (len && memcmp(back, data, len))) streams = false;
        sg_store_close(r);
        sg_store_delete(id);
        if (fsize(p) >= 0) all = false;
    }
    CHECK(all, "store: files of 0 B to 300 KB written in pieces of 1 B to 100 KB, deleted");
    CHECK(sized, "store: every file a whole number of 4 KB blocks, as sg_store_disk_size says");
    CHECK(loads, "store: loaded back as written");
    CHECK(streams, "store: read in order as written");

    /* nothing plain on the card */
    uint64_t id = 0;
    static const char marker[] = "PLAINTEXT-MARKER-PLAINTEXT-MARKER";
    uint8_t mk[4096];
    for (size_t o = 0; o < sizeof(mk); o += sizeof(marker) - 1) {
        size_t n = sizeof(mk) - o < sizeof(marker) - 1 ? sizeof(mk) - o : sizeof(marker) - 1;
        memcpy(mk + o, marker, n);
    }
    put_blob(mk, sizeof(mk), &id, 4096);
    char p[300];
    blob_path(id, p, sizeof(p));
    FILE *f = fopen(p, "rb");
    static uint8_t raw[16384];
    long rl = f ? (long)fread(raw, 1, sizeof(raw), f) : 0;
    if (f) fclose(f);
    char n83[13];
    sg_store_name(id, n83);
    CHECK(rl == 8192 && !contains(raw, rl, (const uint8_t *)"PLAINTEXT", 9) && strlen(n83) == 12 &&
              strcmp(n83 + 8, ".bin") == 0,
          "store: no plain byte on the card, a keyed 8.3 name");

    /* tampering: every block, cut, longer, blocks swapped, file swapped */
    uint64_t big = 0;
    put_blob(data, 20000, &big, 3000);
    char bp[300];
    blob_path(big, bp, sizeof(bp));
    long bs = fsize(bp);
    bool refused = true;
    for (long o = 0; o < bs; o += 4096 / 3) {
        flip(bp, o);
        uint8_t *b = NULL;
        size_t bl = 0;
        if (sg_store_load(big, sizeof(back), &b, &bl) == 0) refused = false;
        sg_store_free(b, bl);
        flip(bp, o);
    }
    CHECK(refused, "store: a byte changed anywhere (header, any block, padding) refused");
    static uint8_t whole[32768];
    f = fopen(bp, "rb");
    size_t wl = fread(whole, 1, sizeof(whole), f);
    fclose(f);
    uint8_t *b = NULL;
    size_t bl = 0;
    f = fopen(bp, "wb");
    fwrite(whole, 1, wl - 4096, f);
    fclose(f);
    CHECK(sg_store_load(big, sizeof(back), &b, &bl) == SG_STORE_ERR_AUTH, "store: the last block cut off refused");
    f = fopen(bp, "wb");
    fwrite(whole, 1, wl, f);
    fwrite(whole + 4096, 1, 4096, f);
    fclose(f);
    CHECK(sg_store_load(big, sizeof(back), &b, &bl) != 0, "store: a block added refused");
    f = fopen(bp, "wb");
    fwrite(whole, 1, 4096, f);
    fwrite(whole + 8192, 1, 4096, f);
    fwrite(whole + 4096, 1, 4096, f);
    fwrite(whole + 12288, 1, wl - 12288, f);
    fclose(f);
    CHECK(sg_store_load(big, sizeof(back), &b, &bl) == SG_STORE_ERR_AUTH, "store: two blocks swapped refused");
    f = fopen(bp, "wb");
    fwrite(whole, 1, wl, f);
    fclose(f);
    CHECK(sg_store_load(big, sizeof(back), &b, &bl) == 0 && bl == 20000 && memcmp(b, data, 20000) == 0,
          "store: put back, it loads");
    sg_store_free(b, bl);
    /* another blob's file under this name */
    remove(bp);
    rename(p, bp);
    CHECK(sg_store_load(big, sizeof(back), &b, &bl) != 0, "store: another stored file under the name refused");
    CHECK(sg_store_load(id, sizeof(back), &b, &bl) != 0, "store: a file gone is an error");
    /* too large for the caller */
    put_blob(data, 20000, &big, 20000);
    CHECK(sg_store_load(big, 19999, &b, &bl) == SG_STORE_ERR_TOO_LARGE && !b, "store: over the caller's limit refused");
    CHECK(sg_store_load(big, 20000, &b, &bl) == 0 && bl == 20000, "store: exactly the caller's limit loads");
    sg_store_free(b, bl);
    /* Phone 19u: into the caller's buffer, in steps */
    {
        static uint8_t into[300000];
        size_t il = 99;
        CHECK(sg_store_load_into(big, into, 20000, &il, NULL, NULL) == 0 && il == 20000 &&
                  memcmp(into, data, 20000) == 0,
              "store into: exactly the buffer loads");
        memset(into, 0xAA, sizeof(into));
        CHECK(sg_store_load_into(big, into, 19999, &il, NULL, NULL) == SG_STORE_ERR_TOO_LARGE && il == 0 &&
                  is_zero(into, 19999),
              "store into: one byte short refused, what was read zeroed");
        uint64_t many = 0;
        put_blob(data, 300000, &many, 65536);
        memset(into, 0, sizeof(into));
        CHECK(sg_store_load_into(many, into, sizeof(into), &il, NULL, NULL) == 0 && il == 300000 &&
                  memcmp(into, data, 300000) == 0,
              "store into: 300,000 bytes in 10 steps");
        int asks = 0;
        memset(into, 0, sizeof(into));
        CHECK(sg_store_load_into(many, into, sizeof(into), &il, stop_third, &asks) == SG_STORE_ERR_CANCELLED &&
                  il == 0 && asks == 3 && is_zero(into, sizeof(into)),
              "store into: stopped before the third step, the two steps read zeroed");
        char mp[300];
        blob_path(many, mp, sizeof(mp));
        flip(mp, fsize(mp) - 100);
        memset(into, 0, sizeof(into));
        CHECK(sg_store_load_into(many, into, sizeof(into), &il, NULL, NULL) == SG_STORE_ERR_AUTH && il == 0 &&
                  is_zero(into, sizeof(into)),
              "store into: the last block changed refused, everything read zeroed");
        flip(mp, fsize(mp) - 100);
        CHECK(sg_store_load_into(many, NULL, 0, &il, NULL, NULL) == SG_STORE_ERR_TOO_LARGE,
              "store into: no buffer, too large");
        sodium_memzero(into, sizeof(into));
    }
    /* the other profile */
    profile(2);
    char other[13];
    sg_store_name(big, other);
    CHECK(strcmp(other, strrchr(bp, '/') + 1) != 0, "store: the other profile names the same id differently");
    snprintf(p, sizeof(p), "%s/%s", SG_STORE_DIR, other);
    remove(p);
    rename(bp, p);
    CHECK(sg_store_load(big, sizeof(back), &b, &bl) != 0, "store: the other profile cannot read it");
    profile(1);
    /* abort leaves nothing */
    dir_clear();
    sg_store_w_t *w = NULL;
    sg_store_create(&id, &w);
    sg_store_write(w, data, 10000);
    sg_store_abort(w);
    CHECK(dir_files(NULL, NULL) == 0, "store: an aborted file is removed");
    s_open = false;
    CHECK(sg_store_create(&id, &w) == SG_STORE_ERR_NOKEY && dir_files(NULL, NULL) == 0,
          "store: nothing without an open profile");
    s_open = true;
}

/* ---------------------------------------------------------------------
 * The index and the vault
 * ------------------------------------------------------------------- */

static const char DESCR[] = "a file description, as the chat sent it";

static int offer(int slot, const char *mid, sg_xftp_kind_t kind, const char *name, uint64_t size)
{
    sg_xftp_rx_info_t info = { 0 };
    info.contact = slot;
    info.kind = kind;
    info.size = size;
    info.duration = kind == SG_XFTP_KIND_VOICE ? 7 : kind == SG_XFTP_KIND_VIDEO ? 12 : -1;
    snprintf(info.name, sizeof(info.name), "%s", name);
    static const uint8_t prev[] = { 0xff, 0xd8, 0xff, 0xe0, 1, 2, 3 };
    bool pv = kind == SG_XFTP_KIND_IMAGE || kind == SG_XFTP_KIND_VIDEO;
    return sg_files_chat_offer(slot, mid, &info, DESCR, sizeof(DESCR) - 1, pv ? prev : NULL, pv ? sizeof(prev) : 0);
}

static int download(int slot, const char *mid, const char *contact, const uint8_t *d, size_t len, bool abort_half)
{
    sg_files_dl_t *dl = NULL;
    sg_xftp_sink_t s;
    int rc = sg_files_download_begin(slot, mid, contact, &dl, &s);
    if (rc) return rc;
    rc = s.begin(s.ctx, len, "x");
    for (size_t o = 0; rc == 0 && o < len; o += 16384) {
        size_t n = len - o < 16384 ? len - o : 16384;
        rc = s.write(s.ctx, d + o, n);
        if (abort_half && o > len / 2) {
            s.abort(s.ctx);
            sg_files_download_end(dl);
            return -100;
        }
    }
    rc = rc ? rc : s.commit(s.ctx);
    if (rc) s.abort(s.ctx);
    sg_files_download_end(dl);
    return rc;
}

int sg_files_test_refile(uint32_t id, sg_area_t area, int slot, const char *name);

static int find_named(sg_area_t area, uint32_t parent, const char *name, sg_files_node_t *out)
{
    sg_files_node_t v[64];
    int n = sg_files_list(area, parent, v, 64);
    for (int i = 0; i < n && i < 64; i++) {
        if (strcmp(v[i].name, name) == 0) {
            if (out) *out = v[i];
            return 1;
        }
    }
    return 0;
}

static void test_files(void)
{
    /* a profile that never stores anything leaves the card as it was */
    profile(2);
    dir_clear();
    s_nnotes = 0;
    CHECK(sg_files_open() == SG_FILES_OK && sg_files_ready() && dir_files(NULL, NULL) == 0,
          "files: an empty profile's index is not written (nothing on the card)");
    sg_files_close();
    profile(1);
    dir_clear();
    s_nnotes = 2;
    s_notes[0].id = 11;
    s_notes[0].edited = 1000;
    snprintf(s_notes[0].title, sizeof(s_notes[0].title), "Einkauf");
    s_notes[1].id = 12;
    s_notes[1].edited = 2000;
    snprintf(s_notes[1].title, sizeof(s_notes[1].title), "Ideen");

    s_sd = false;
    CHECK(sg_files_open() == SG_FILES_ERR_CLOSED && !sg_files_ready(), "files: nothing without a card");
    s_sd = true;
    CHECK(sg_files_open() == SG_FILES_OK && sg_files_ready(), "files: opened, a new index");
    sg_files_node_t v[16];
    int nn = sg_files_list(SG_AREA_NOTES, 0, v, 16);
    CHECK(nn == 2 && v[0].note == 12 && strcmp(v[0].name, "Ideen") == 0 && v[1].note == 11,
          "files: the notes taken into Notes, newest first");
    CHECK(sg_files_auto_copy(), "files: copy to the vault is on by default");

    /* a picture from slot 3 */
    static uint8_t pic[70000], back[70000];
    randombytes_buf(pic, sizeof(pic));
    pic[0] = 0;             /* bytes that say nothing (sg_ftype): the names decide */
    CHECK(offer(3, "msgA", SG_XFTP_KIND_IMAGE, "IMG_1.jpg", sizeof(pic)) == 0, "files: a picture offered, kept");
    sg_files_chat_t ci;
    CHECK(sg_files_chat_get(3, "msgA", &ci) == 0 && ci.state == SG_FILES_CHAT_PENDING && ci.has_preview &&
              ci.kind == SG_XFTP_KIND_IMAGE && strcmp(ci.name, "IMG_1.jpg") == 0,
          "files: pending with its preview");
    char *dt = NULL;
    size_t dl = 0;
    uint8_t *pv = NULL;
    size_t pl = 0;
    CHECK(sg_files_chat_pending_data(3, "msgA", &dt, &dl, &pv, &pl) == 0 && dl == sizeof(DESCR) - 1 &&
              strcmp(dt, DESCR) == 0 && pl == 7 && pv[0] == 0xff,
          "files: the description and preview come back from the store");
    sg_files_free((uint8_t *)dt, dl);
    sg_files_free(pv, pl);
    char ids[8][SG_XFTP_MSGID_MAX + 1];
    int slots[8];
    CHECK(sg_files_chat_pending_list(-1, ids, slots, 8) == 1 && slots[0] == 3 && strcmp(ids[0], "msgA") == 0,
          "files: the pending list");
    CHECK(offer(3, "msgA", SG_XFTP_KIND_IMAGE, "IMG_1.jpg", sizeof(pic)) == 0 && dir_files(NULL, NULL) == 3,
          "files: offered twice, kept once (index, description, preview)");

    CHECK(download(3, "msgA", "Anna", pic, sizeof(pic), false) == 0, "files: downloaded into the store");
    CHECK(sg_files_chat_get(3, "msgA", &ci) == 0 && ci.state == SG_FILES_CHAT_STORED && ci.item != 0,
          "files: stored and filed");
    sg_files_node_t folder, item;
    CHECK(find_named(SG_AREA_PHOTOS, 0, "Anna", &folder) && folder.folder &&
              (folder.flags & SG_FILES_FOLDER_CONTACT) && folder.contact == 3,
          "files: the contact folder Photos / Anna made, bound to the slot");
    CHECK(find_named(SG_AREA_PHOTOS, folder.id, "IMG_1.jpg", &item) && item.id == ci.item &&
              item.size == sizeof(pic),
          "files: the item in it");
    char path[128];
    CHECK(sg_files_folder_path(item.id, path, sizeof(path)) == 0 && strcmp(path, "Anna") == 0,
          "files: the item's folder path");
    uint8_t *b = NULL;
    size_t bl = 0;
    CHECK(sg_files_chat_load(3, "msgA", sizeof(back), &b, &bl) == 0 && bl == sizeof(pic) && !memcmp(b, pic, bl),
          "files: the chat loads it");
    sg_files_free(b, bl);
    CHECK(sg_files_load(item.id, sizeof(back), &b, &bl) == 0 && bl == sizeof(pic) && !memcmp(b, pic, bl),
          "files: the vault loads the same file");
    sg_files_free(b, bl);
    {
        static uint8_t into[70000];
        size_t il = 0;
        CHECK(sg_files_chat_load_into(3, "msgA", into, sizeof(into), &il, NULL, NULL) == 0 && il == sizeof(pic) &&
                  !memcmp(into, pic, il),
              "files into: the chat's file into a buffer");
        memset(into, 0, sizeof(into));
        CHECK(sg_files_load_into(item.id, into, sizeof(into), &il, NULL, NULL) == 0 && il == sizeof(pic) &&
                  !memcmp(into, pic, il),
              "files into: the vault's file into a buffer");
        CHECK(sg_files_load_into(item.id, into, sizeof(pic) - 1, &il, NULL, NULL) == SG_FILES_ERR_TOO_LARGE &&
                  is_zero(into, sizeof(pic) - 1),
              "files into: a buffer one byte short refused");
        int asks = 2;
        CHECK(sg_files_chat_load_into(3, "msgA", into, sizeof(into), &il, stop_third, &asks) ==
                  SG_FILES_ERR_CANCELLED,
              "files into: stopped");
        CHECK(sg_files_chat_load_into(3, "nope", into, sizeof(into), &il, NULL, NULL) == SG_FILES_ERR_NOT_FOUND,
              "files into: an unknown message");
        /* Phone 19u: read in order (a reader) */
        sg_files_reader_t *rd = NULL;
        uint64_t rsz = 0;
        bool same = sg_files_chat_reader_open(3, "msgA", &rd, &rsz) == 0 && rsz == sizeof(pic);
        for (int pass = 0; same && pass < 2; pass++) {
            size_t at = 0, got = 0;
            memset(into, 0, sizeof(into));
            while (sg_files_reader_read(rd, into + at, 1000, &got) == 0 && got) at += got;
            same = at == sizeof(pic) && !memcmp(into, pic, at) && sg_files_reader_read(rd, into, 10, &got) == 0 && !got;
            if (same && pass == 0) same = sg_files_reader_rewind(rd) == 0;
        }
        sg_files_reader_close(rd);
        CHECK(same, "files reader: the chat's file in 1000-byte steps, then again after a rewind");
        rd = NULL;
        CHECK(sg_files_reader_open(item.id, &rd, &rsz) == 0 && rsz == sizeof(pic), "files reader: the vault's item opens");
        sg_files_reader_close(rd);
        rd = NULL;
        CHECK(sg_files_chat_reader_open(3, "nope", &rd, &rsz) == SG_FILES_ERR_NOT_FOUND && !rd,
              "files reader: an unknown message");
        sodium_memzero(into, sizeof(into));
    }
    long bytes = 0;
    bool aligned = false;
    int nf = dir_files(&bytes, &aligned);
    CHECK(nf == 4 && aligned,
          "files: one stored file for chat and vault (index, ledger, preview, picture), all 4 KB blocks");

    /* a second picture lands in the same folder, a file elsewhere */
    offer(3, "msgB", SG_XFTP_KIND_IMAGE, "IMG_2.jpg", 5000);
    download(3, "msgB", "Anna B", pic, 5000, false);
    offer(3, "msgC", SG_XFTP_KIND_FILE, "report.bin", 9000);
    download(3, "msgC", "Anna B", pic, 9000, false);
    offer(4, "msgD", SG_XFTP_KIND_VOICE, "voice.m4a", 3000);
    download(4, "msgD", "Ben", pic, 3000, false);
    CHECK(sg_files_count_in(folder.id) == 2 && find_named(SG_AREA_PHOTOS, 0, "Anna B", NULL) &&
              find_named(SG_AREA_FILES, 0, "Anna B", NULL) && find_named(SG_AREA_VOICE, 0, "Ben", NULL),
          "files: one folder per contact and area, its name the contact's latest");
    CHECK(sg_files_count_area(SG_AREA_PHOTOS) == 2 && sg_files_count_area(SG_AREA_FILES) == 1 &&
              sg_files_count_area(SG_AREA_VOICE) == 1 && sg_files_count_area(SG_AREA_NOTES) == 2,
          "files: items per area");
    sg_files_node_t rec[3];
    CHECK(sg_files_recent(rec, 3) == 3 && !rec[0].folder && !rec[1].folder && rec[0].added >= rec[1].added,
          "files: recently added, newest first");

    /* delete from the chat: the vault copy stays */
    CHECK(sg_files_chat_remove(3, "msgA") == 0 && sg_files_chat_get(3, "msgA", &ci) == 0 &&
              ci.state == SG_FILES_CHAT_REMOVED,
          "files: deleted from the chat");
    CHECK(sg_files_load(item.id, sizeof(back), &b, &bl) == 0 && bl == sizeof(pic), "files: the vault copy stays");
    sg_files_free(b, bl);
    CHECK(sg_files_chat_preview(3, "msgA", &b, &bl) != 0, "files: the chat's preview went with it");
    CHECK(offer(3, "msgA", SG_XFTP_KIND_IMAGE, "IMG_1.jpg", sizeof(pic)) == 0 &&
              sg_files_chat_get(3, "msgA", &ci) == 0 && ci.state == SG_FILES_CHAT_REMOVED,
          "files: a removed file is not offered again");

    /* copy: a second reference, no second file */
    nf = dir_files(NULL, NULL);
    uint32_t mine = 0, copy = 0;
    CHECK(sg_files_folder_new(SG_AREA_PHOTOS, 0, "Urlaub", &mine) == 0 && sg_files_copy(item.id, mine, &copy) == 0 &&
              dir_files(NULL, NULL) == nf,
          "files: copied into an own folder without a new file");
    CHECK(sg_files_delete(item.id) == 0 && sg_files_load(copy, sizeof(back), &b, &bl) == 0 && bl == sizeof(pic),
          "files: the original deleted, the copy still loads");
    sg_files_free(b, bl);
    CHECK(sg_files_delete(copy) == 0 && dir_files(NULL, NULL) == nf - 1,
          "files: the last reference deleted, the file is gone");

    /* folders */
    uint32_t chain[10] = { 0 };
    int made = 0;
    for (int i = 0; i < 9; i++) {
        char nm[8];
        snprintf(nm, sizeof(nm), "L%d", i + 1);
        if (sg_files_folder_new(SG_AREA_FILES, i ? chain[i - 1] : 0, nm, &chain[i]) == 0) made++;
        else break;
    }
    CHECK(made == SG_FILES_DEPTH_MAX && sg_files_depth(chain[7]) == 8, "files: folders 8 levels deep, not 9");
    CHECK(sg_files_move(chain[0], chain[3]) == SG_FILES_ERR_DEPTH, "files: a folder not into its own subfolder");
    CHECK(sg_files_move(chain[0], chain[0]) == SG_FILES_ERR_DEPTH, "files: a folder not into itself");
    uint32_t side = 0;
    sg_files_folder_new(SG_AREA_FILES, 0, "Seite", &side);
    CHECK(sg_files_move(chain[0], side) == SG_FILES_ERR_DEPTH, "files: a move that makes it 9 deep refused");
    CHECK(sg_files_move(chain[5], side) == 0 && sg_files_depth(chain[7]) == 4, "files: a subtree moved");
    CHECK(sg_files_move(mine, side) == SG_FILES_ERR_NOT_FOUND, "files: not into another area");
    CHECK(sg_files_rename(side, "Neu") == 0 && find_named(SG_AREA_FILES, 0, "Neu", NULL) &&
              sg_files_rename(side, "   ") == SG_FILES_ERR_ARG,
          "files: renamed; a blank name refused");
    sg_files_node_t f2;
    find_named(SG_AREA_FILES, 0, "Anna B", &f2);
    sg_files_node_t pdf;
    find_named(SG_AREA_FILES, f2.id, "report.bin", &pdf);
    CHECK(sg_files_move(pdf.id, chain[6]) == 0 && sg_files_count_in(side) == 1 && sg_files_count_in(chain[5]) == 1,
          "files: an item moved deep down, counted in every folder above");
    uint32_t c2 = 0;
    CHECK(sg_files_copy(side, 0, &c2) == 0 && sg_files_count_in(c2) == 1 && sg_files_count_area(SG_AREA_FILES) == 2,
          "files: a folder copied with what is inside");
    nf = dir_files(NULL, NULL);
    CHECK(sg_files_delete(side) == 0 && sg_files_count_area(SG_AREA_FILES) == 1 && dir_files(NULL, NULL) == nf,
          "files: a folder deleted with its items; the file stays for the copy and the chat");
    CHECK(sg_files_delete(c2) == 0 && sg_files_count_area(SG_AREA_FILES) == 0 && dir_files(NULL, NULL) == nf,
          "files: the copy deleted; the file stays for the chat");
    CHECK(sg_files_chat_remove(3, "msgC") == 0 && dir_files(NULL, NULL) == nf - 1,
          "files: and goes with the chat's reference");

    /* save to another folder from the chat */
    sg_files_node_t pic2;
    find_named(SG_AREA_PHOTOS, folder.id, "IMG_2.jpg", &pic2);
    uint32_t saved = 0;
    CHECK(sg_files_chat_save(3, "msgB", mine, &saved) == 0 && find_named(SG_AREA_PHOTOS, mine, "IMG_2.jpg", NULL),
          "files: saved from the chat into an own folder");
    CHECK(sg_files_chat_save(4, "msgD", mine, NULL) == SG_FILES_ERR_NOT_FOUND,
          "files: not into a folder of another area");

    /* auto copy off */
    CHECK(sg_files_set_auto_copy(false) == 0 && !sg_files_auto_copy(), "files: copy to the vault turned off");
    offer(5, "msgE", SG_XFTP_KIND_IMAGE, "x.jpg", 100);
    download(5, "msgE", "Cleo", pic, 100, false);
    CHECK(sg_files_chat_get(5, "msgE", &ci) == 0 && ci.state == SG_FILES_CHAT_STORED && ci.item == 0 &&
              !find_named(SG_AREA_PHOTOS, 0, "Cleo", NULL),
          "files: stored for the chat only");
    sg_files_set_auto_copy(true);

    /* Phone 37: no vault on the device: the same, whatever the switch says; the
     * chat keeps it, a vault that comes later can still take it */
    sg_files_set_vault(false);
    int bare = dir_files(NULL, NULL);
    offer(6, "msgV", SG_XFTP_KIND_IMAGE, "v.jpg", 100);
    download(6, "msgV", "Vera", pic, 100, false);
    CHECK(sg_files_auto_copy() && sg_files_chat_get(6, "msgV", &ci) == 0 && ci.state == SG_FILES_CHAT_STORED &&
              ci.item == 0 && !find_named(SG_AREA_PHOTOS, 0, "Vera", NULL),
          "files: without a vault a received file stays in its chat");
    sg_files_set_vault(true);
    offer(6, "msgW", SG_XFTP_KIND_IMAGE, "w.jpg", 100);
    download(6, "msgW", "Vera", pic, 100, false);
    uint32_t late = 0;
    CHECK(sg_files_chat_get(6, "msgW", &ci) == 0 && ci.item != 0 &&
              sg_files_chat_save(6, "msgV", mine, &late) == 0 && late != 0,
          "files: with the vault again the next one is filed and the earlier one can be saved");
    CHECK(sg_files_delete(late) == 0 && sg_files_chat_get(6, "msgV", &ci) == 0 && ci.state == SG_FILES_CHAT_STORED,
          "files: the vault copy gone, the chat still has it");
    /* the history cleared */
    sg_files_chat_cleared(6);
    sg_files_node_t vf;
    CHECK(sg_files_chat_get(6, "msgV", &ci) == SG_FILES_ERR_NOT_FOUND &&
              sg_files_chat_get(6, "msgW", &ci) == SG_FILES_ERR_NOT_FOUND &&
              find_named(SG_AREA_PHOTOS, 0, "Vera", &vf) && vf.contact == 6 && sg_files_count_in(vf.id) == 1,
          "files: a cleared history takes the files of its chat, what is in the vault stays");
    CHECK(sg_files_delete(vf.id) == 0 && dir_files(NULL, NULL) == bare, "files: nothing of that chat is left");

    /* aborted download */
    nf = dir_files(NULL, NULL);
    offer(5, "msgF", SG_XFTP_KIND_FILE, "big.bin", 60000);
    int before = dir_files(NULL, NULL);
    CHECK(download(5, "msgF", "Cleo", pic, 60000, true) == -100 && dir_files(NULL, NULL) == before &&
              sg_files_chat_get(5, "msgF", &ci) == 0 && ci.state == SG_FILES_CHAT_PENDING,
          "files: an aborted download leaves nothing, the file stays pending");
    /* the sink refuses more than announced */
    {
        sg_files_dl_t *d = NULL;
        sg_xftp_sink_t s;
        sg_files_download_begin(5, "msgF", "Cleo", &d, &s);
        bool refused = s.begin(s.ctx, 100, "x") == 0 && s.write(s.ctx, pic, 101) != 0;
        s.abort(s.ctx);
        sg_files_download_end(d);
        CHECK(refused && dir_files(NULL, NULL) == before, "files: more than announced refused");
    }

    /* the contact deleted */
    nf = dir_files(NULL, NULL);
    sg_files_contact_gone(5, "Cleo");
    CHECK(sg_files_chat_get(5, "msgE", &ci) == SG_FILES_ERR_NOT_FOUND && dir_files(NULL, NULL) == nf - 3,
          "files: a deleted contact's chat files go (not in the vault)");
    sg_files_contact_gone(3, "Anna Last");
    sg_files_node_t fa;
    CHECK(find_named(SG_AREA_PHOTOS, 0, "Anna Last", &fa) && fa.contact == -1 && fa.id == folder.id &&
              (fa.flags & SG_FILES_FOLDER_CONTACT) && sg_files_count_in(fa.id) == 1,
          "files: its folder keeps the last name and the vault items");
    offer(3, "msgG", SG_XFTP_KIND_IMAGE, "new.jpg", 100);
    download(3, "msgG", "Dora", pic, 100, false);
    CHECK(find_named(SG_AREA_PHOTOS, 0, "Dora", NULL) && find_named(SG_AREA_PHOTOS, 0, "Anna Last", NULL),
          "files: a new contact in the slot gets its own folder");

    /* notes */
    CHECK(sg_files_note_put(13, "Neu", 3000, 0) == 0 && sg_files_count_area(SG_AREA_NOTES) == 3,
          "files: a new note gets an item");
    sg_files_note_gone(11);
    CHECK(sg_files_count_area(SG_AREA_NOTES) == 2, "files: a deleted note's item goes");

    /* half-written at a lock: removed at the next open */
    offer(4, "msgH", SG_XFTP_KIND_FILE, "h.bin", 50000);
    nf = dir_files(NULL, NULL);
    sg_files_dl_t *d = NULL;
    sg_xftp_sink_t s;
    sg_files_download_begin(4, "msgH", "Ben", &d, &s);
    s.begin(s.ctx, 50000, "x");
    s.write(s.ctx, pic, 20000);
    /* a power cut now: the card as it is, the index in RAM lost */
    snapshot();
    s.abort(s.ctx);
    sg_files_download_end(d);
    sg_files_close();
    restore();
    CHECK(!sg_files_ready() && sg_files_count_area(SG_AREA_PHOTOS) == 0, "files: closed, nothing answers");
    CHECK(dir_files(NULL, NULL) == nf + 1, "files: (the half-written file is on the card)");
    CHECK(sg_files_open() == 0 && dir_files(NULL, NULL) == nf, "files: reopened, the half-written file removed");
    CHECK(sg_files_chat_get(4, "msgH", &ci) == 0 && ci.state == SG_FILES_CHAT_PENDING &&
              find_named(SG_AREA_PHOTOS, 0, "Dora", NULL) && find_named(SG_AREA_PHOTOS, mine, "IMG_2.jpg", NULL) &&
              sg_files_count_area(SG_AREA_NOTES) == 2,
          "files: everything else back after the reopen");

    /* addendum 5: a sound file sent as a file goes to Audio; a voice
     * message stays a voice message; one typed before goes to Audio */
    {
        static uint8_t snd[400];
        memcpy(snd, "ID3\x03\0\0\0\0\0\0", 10);
        memcpy(snd + 10, "\xFF\xFB\x90\x64", 4);
        offer(9, "msgA1", SG_XFTP_KIND_FILE, "song.mp3", sizeof(snd));
        offer(9, "msgA2", SG_XFTP_KIND_VOICE, "voice.m4a", sizeof(snd));
        sg_files_node_t an;
        CHECK(download(9, "msgA1", "Ida", snd, sizeof(snd), false) == 0 && sg_files_chat_get(9, "msgA1", &ci) == 0 &&
                  sg_files_get(ci.item, &an) == 0 && an.area == SG_AREA_AUDIO && an.ftype == SG_FT_MP3 &&
                  find_named(SG_AREA_AUDIO, 0, "Ida", NULL),
              "audio: a sound file sent as a file, in the contact's folder of Audio");
        uint32_t song = ci.item;
        CHECK(download(9, "msgA2", "Ida", snd, sizeof(snd), false) == 0 && sg_files_chat_get(9, "msgA2", &ci) == 0 &&
                  sg_files_get(ci.item, &an) == 0 && an.area == SG_AREA_VOICE,
              "audio: a voice message stays in Voice messages, whatever its bytes");
        int mv = 0;
        CHECK(sg_files_test_refile(song, SG_AREA_FILES, 9, "Ida") == 0 && sg_files_classify(16, &mv) == 1 && mv == 1 &&
                  sg_files_get(song, &an) == 0 && an.area == SG_AREA_AUDIO && !find_named(SG_AREA_FILES, 0, "Ida", NULL),
              "audio: one filed under Files before goes to Audio");
    }

    /* addendum 4: an attachment of a disappearing message keeps its ttl */
    {
        sg_xftp_rx_info_t ti = { 0 };
        ti.contact = 8;
        ti.kind = SG_XFTP_KIND_FILE;
        ti.size = 100;
        ti.duration = -1;
        ti.ttl = 300;
        snprintf(ti.name, sizeof(ti.name), "%s", "gone.bin");
        sg_files_chat_offer(8, "msgT", &ti, DESCR, sizeof(DESCR) - 1, NULL, 0);
        sg_files_node_t tn;
        CHECK(download(8, "msgT", "Hans", pic, 100, false) == 0 && sg_files_chat_get(8, "msgT", &ci) == 0 &&
                  sg_files_get(ci.item, &tn) == 0 && tn.ttl == 300,
              "ttl: an attachment of a disappearing message is filed with its time to live");
        sg_files_close();
        CHECK(sg_files_open() == 0 && sg_files_get(ci.item, &tn) == 0 && tn.ttl == 300, "ttl: kept across a reopen");
    }

    /* Phone 18 addendum 4: a video has an area of its own; an item filed
     * before its bytes were read moves where they say */
    offer(6, "msgV", SG_XFTP_KIND_VIDEO, "clip.mp4", 30000);
    CHECK(download(6, "msgV", "Emil", pic, 30000, false) == 0 && sg_files_chat_get(6, "msgV", &ci) == 0 && ci.item,
          "videos: a video downloaded and filed");
    sg_files_node_t ef, vid;
    CHECK(find_named(SG_AREA_VIDEOS, 0, "Emil", &ef) && (ef.flags & SG_FILES_FOLDER_CONTACT) &&
              find_named(SG_AREA_VIDEOS, ef.id, "clip.mp4", &vid) && vid.kind == SG_XFTP_KIND_VIDEO &&
              vid.duration == 12 && vid.ftype == SG_FT_MP4 && !find_named(SG_AREA_PHOTOS, 0, "Emil", NULL),
          "videos: in the contact's folder of Videos, typed by its name (its bytes say nothing), with its length");
    static const uint8_t vprev[] = { 0xff, 0xd8, 0xff, 0xe0, 1, 2, 3 };
    CHECK(sg_files_item_preview(vid.id, &b, &bl) == 0 && bl == sizeof(vprev) && !memcmp(b, vprev, bl),
          "videos: the item's preview is the message's");
    sg_files_free(b, bl);
    CHECK(sg_files_chat_remove(6, "msgV") == 0 && sg_files_item_preview(vid.id, &b, &bl) == 0 && bl == sizeof(vprev),
          "videos: removed from the chat, the vault's video keeps its preview");
    sg_files_free(b, bl);
    CHECK(sg_files_load(vid.id, 30000, &b, &bl) == 0 && bl == 30000, "videos: and the video itself");
    sg_files_free(b, bl);
    CHECK(sg_files_chat_preview(6, "msgV", &b, &bl) != 0 && sg_files_chat_get(6, "msgV", &ci) == 0 && !ci.has_preview,
          "videos: the chat shows no preview for the removed message");
    /* filed under Photos before its type was read (as addendum 3 did) */
    int moved = 0;
    CHECK(sg_files_test_refile(vid.id, SG_AREA_PHOTOS, 6, "Emil") == 0 && find_named(SG_AREA_PHOTOS, 0, "Emil", NULL) &&
              sg_files_classify(16, &moved) == 1 && moved == 1 && !find_named(SG_AREA_PHOTOS, 0, "Emil", NULL) &&
              find_named(SG_AREA_VIDEOS, ef.id, "clip.mp4", NULL),
          "videos: read again, moved into the contact's folder of Videos, the emptied folder gone");
    CHECK(sg_files_classify(16, &moved) == 0, "videos: nothing left to read");
    sg_files_close();
    CHECK(sg_files_open() == 0 && find_named(SG_AREA_VIDEOS, ef.id, "clip.mp4", &vid) && vid.ftype == SG_FT_MP4,
          "videos: the move and the type were stored");
    nf = dir_files(NULL, NULL);
    CHECK(sg_files_delete(vid.id) == 0 && dir_files(NULL, NULL) == nf - 2 && sg_files_item_preview(vid.id, &b, &bl) != 0,
          "videos: deleted from the vault, the video and its preview gone from the card");

    /* addendum 4: a picture's details, its mark, removing them */
    {
        static const char xmp[] = "http://ns.adobe.com/xap/1.0/\0<x:xmpmeta exif:GPSLatitude=\"51,36.6N\"/>";
        static uint8_t jp[400];
        size_t jn = 0;
        jp[jn++] = 0xFF, jp[jn++] = 0xD8;
        jp[jn++] = 0xFF, jp[jn++] = 0xE1, jp[jn++] = 0, jp[jn++] = (uint8_t)(2 + sizeof(xmp) - 1);
        memcpy(jp + jn, xmp, sizeof(xmp) - 1), jn += sizeof(xmp) - 1;
        jp[jn++] = 0xFF, jp[jn++] = 0xFE, jp[jn++] = 0, jp[jn++] = 2 + 4;
        memcpy(jp + jn, "Anna", 4), jn += 4;
        jp[jn++] = 0xFF, jp[jn++] = 0xDA, jp[jn++] = 0, jp[jn++] = 4, jp[jn++] = 1, jp[jn++] = 0;
        memcpy(jp + jn, "\x11\x22\xFF\x00\x33", 5), jn += 5;
        jp[jn++] = 0xFF, jp[jn++] = 0xD9;
        offer(7, "msgM", SG_XFTP_KIND_IMAGE, "gps.jpg", jn);
        CHECK(download(7, "msgM", "Gina", jp, jn, false) == 0 && sg_files_chat_get(7, "msgM", &ci) == 0 && ci.item,
              "meta: a photo with a location stored");
        sg_files_node_t gp;
        sg_files_get(ci.item, &gp);
        CHECK(gp.ftype == SG_FT_JPEG && gp.mark == SG_MARK_UNCHECKED && sg_files_mark_pending(16) >= 1 &&
                  sg_files_get(ci.item, &gp) == 0 && gp.mark == SG_MARK_LOCATION,
              "meta: typed JPEG by its bytes, then marked: a location");
        uint32_t loc[4];
        CHECK(sg_files_marked(SG_MARK_LOCATION, loc, 4) == 1 && loc[0] == ci.item, "meta: listed among the located");
        sg_meta_t gm;
        CHECK(sg_files_meta(ci.item, &gm) == 0 && gm.mark == SG_MARK_LOCATION && gm.n >= 2,
              "meta: its details read for its page");
        uint32_t gcopy = 0;
        sg_files_copy(ci.item, 0, &gcopy);
        CHECK(sg_files_clean(ci.item) == SG_CLEAN_DONE && sg_files_get(ci.item, &gp) == 0 && gp.mark == SG_MARK_CLEAN &&
                  gp.size == jn - (2 + sizeof(xmp) - 1 + 2) - 8,
              "meta: cleaned: the clean copy in its place, marked clean, smaller by the details");
        CHECK(sg_files_chat_load(7, "msgM", 4096, &b, &bl) == 0 && bl == gp.size && b[0] == 0xFF && b[1] == 0xD8 &&
                  b[2] == 0xFF && b[3] == 0xDA,
              "meta: the chat's file is the clean one");
        sg_files_free(b, bl);
        sg_files_node_t gc;
        CHECK(sg_files_get(gcopy, &gc) == 0 && gc.mark == SG_MARK_CLEAN && gc.size == gp.size,
              "meta: a copy of it (the same stored file) clean too");
        CHECK(sg_files_clean(ci.item) == SG_CLEAN_NOTHING, "meta: cleaned again: nothing in it");
        sg_files_close();
        CHECK(sg_files_open() == 0 && sg_files_get(ci.item, &gp) == 0 && gp.mark == SG_MARK_CLEAN &&
                  sg_files_marked(SG_MARK_LOCATION, NULL, 0) == 0,
              "meta: the mark kept across a reopen");
        /* removed as they come */
        CHECK(sg_files_set_auto_clean(true) == 0 && sg_files_auto_clean(), "meta: remove metadata from received files: on");
        offer(7, "msgN", SG_XFTP_KIND_FILE, "again.jpg", jn);
        download(7, "msgN", "Gina", jp, jn, false);
        sg_files_mark_pending(16);
        CHECK(sg_files_chat_get(7, "msgN", &ci) == 0 && sg_files_get(ci.item, &gp) == 0 && gp.mark == SG_MARK_CLEAN &&
                  gp.size < jn && gp.area == SG_AREA_PHOTOS,
              "meta: a photo sent as a file: filed in Photos and cleaned as it came");
        sg_files_set_auto_clean(false);
        /* a broken one stays as it is */
        static uint8_t bad[64];
        memcpy(bad, jp, 40);
        offer(7, "msgO", SG_XFTP_KIND_IMAGE, "bad.jpg", 40);
        download(7, "msgO", "Gina", bad, 40, false);
        sg_files_mark_pending(16);
        uint64_t bsize = 0;
        CHECK(sg_files_chat_get(7, "msgO", &ci) == 0 && sg_files_get(ci.item, &gp) == 0 && gp.mark == SG_MARK_UNREADABLE &&
                  (bsize = gp.size) == 40 && sg_files_clean(ci.item) != SG_CLEAN_DONE && sg_files_get(ci.item, &gp) == 0 &&
                  gp.size == bsize,
              "meta: a broken picture: grey, not cleaned, left as it was");
    }

    /* own files: the index and every stored file */
    char own[64][13];
    int no = sg_files_own_files(own, 64);
    nf = dir_files(NULL, NULL);
    int found = 0;
    DIR *dd = opendir(SG_STORE_DIR);
    struct dirent *e;
    while (dd && (e = readdir(dd))) {
        for (int i = 0; i < no; i++) {
            if (strcmp(own[i], e->d_name) == 0) {
                found++;
                break;
            }
        }
    }
    if (dd) closedir(dd);
    CHECK(found == nf && no >= nf, "files: every file on the card is listed as the profile's own");

    /* the other profile: same directory, nothing of the first one */
    sg_files_close();
    profile(2);
    CHECK(sg_files_open() == 0 && sg_files_count_area(SG_AREA_PHOTOS) == 0 &&
              sg_files_chat_get(3, "msgB", &ci) == SG_FILES_ERR_NOT_FOUND,
          "files: the other profile sees an empty vault");
    sg_files_close();
    profile(1);

    /* a damaged index is not used */
    char bin[13], ip[300];
    sg_profile_file_name("files.bin", bin);
    snprintf(ip, sizeof(ip), "%s/%s", SG_STORE_DIR, bin);
    flip(ip, 100);
    CHECK(sg_files_open() == 0 && sg_files_count_area(SG_AREA_PHOTOS) == 0, "files: a damaged index is not used");
    sg_files_close();
    dir_clear();
}


/* ---------------------------------------------------------------------
 * Phone 18s: sending (sg_send.h)
 * ------------------------------------------------------------------- */

size_t tmc_now(void);
size_t tmc_peak(void);
void tmc_peak_reset(void);

typedef struct {
    uint8_t *b;
    size_t n, cap;
    bool keep;                  /* false: only counted (large files) */
} ram_t;

static int ram_write(void *ctx, const uint8_t *d, size_t n)
{
    ram_t *r = ctx;
    if (r->keep) {
        if (r->n + n > r->cap) {
            r->cap = (r->n + n) * 2;
            r->b = realloc(r->b, r->cap);
            if (!r->b) return -1;
        }
        memcpy(r->b + r->n, d, n);
    }
    r->n += n;
    return 0;
}

static uint8_t *read_file(const char *path, size_t *n)
{
    FILE *f = fopen(path, "rb");
    if (!f) return NULL;
    fseek(f, 0, SEEK_END);
    long l = ftell(f);
    fseek(f, 0, SEEK_SET);
    uint8_t *b = malloc(l > 0 ? (size_t)l : 1);
    if (b && fread(b, 1, (size_t)l, f) != (size_t)l) {
        free(b);
        b = NULL;
    }
    fclose(f);
    *n = (size_t)l;
    return b;
}

static uint32_t be32_(const uint8_t *p) { return (uint32_t)p[0] << 24 | p[1] << 16 | p[2] << 8 | p[3]; }

/* JPEG: from the first SOS to EOI (the entropy-coded scan data) */
static bool jpeg_scan(const uint8_t *b, size_t n, size_t *off, size_t *len)
{
    size_t i = 2;
    while (i + 4 <= n && b[i] == 0xFF) {
        uint8_t m = b[i + 1];
        if (m == 0xDA) {
            for (size_t k = n; k >= i + 2; k--) {
                if (b[k - 2] == 0xFF && b[k - 1] == 0xD9) {
                    *off = i;
                    *len = k - i;
                    return true;
                }
            }
            return false;
        }
        i += 2 + ((size_t)b[i + 2] << 8 | b[i + 3]);
    }
    return false;
}

/* PNG: every IDAT chunk's data, one after the other, into out */
static size_t png_idat(const uint8_t *b, size_t n, uint8_t *out, size_t cap)
{
    size_t i = 8, k = 0;
    while (i + 12 <= n) {
        uint32_t l = be32_(b + i);
        if (!memcmp(b + i + 4, "IDAT", 4) && k + l <= cap) {
            memcpy(out + k, b + i + 8, l);
            k += l;
        }
        i += 12 + l;
    }
    return k;
}

/* MP4: the top-level mdat box's data */
static bool mp4_mdat(const uint8_t *b, size_t n, size_t *off, size_t *len)
{
    size_t i = 0;
    while (i + 8 <= n) {
        uint64_t l = be32_(b + i);
        size_t h = 8;
        if (l == 1 && i + 16 <= n) {
            l = (uint64_t)be32_(b + i + 8) << 32 | be32_(b + i + 12);
            h = 16;
        }
        if (l < h || i + l > n) return false;
        if (!memcmp(b + i + 4, "mdat", 4)) {
            *off = i + h;
            *len = (size_t)l - h;
            return true;
        }
        i += (size_t)l;
    }
    return false;
}

/* MP3: the frames between the ID3v2 tag and an ID3v1 trailer */
static void mp3_frames(const uint8_t *b, size_t n, size_t *off, size_t *len)
{
    size_t s = 0;
    if (n >= 10 && !memcmp(b, "ID3", 3))
        s = 10 + ((size_t)(b[6] & 0x7F) << 21 | (size_t)(b[7] & 0x7F) << 14 | (size_t)(b[8] & 0x7F) << 7 | (b[9] & 0x7F));
    size_t e = n;
    if (n >= 128 && !memcmp(b + n - 128, "TAG", 3)) e = n - 128;
    *off = s;
    *len = e > s ? e - s : 0;
}

static bool mem_has(const uint8_t *h, size_t n, const char *s)
{
    size_t k = strlen(s);
    for (size_t i = 0; i + k <= n; i++) {
        if (!memcmp(h + i, s, k)) return true;
    }
    return false;
}

/* the raw files of the card: none holds s */
static bool card_has(const char *s)
{
    DIR *d = opendir(SG_STORE_DIR);
    struct dirent *e;
    bool found = false;
    while (!found && d && (e = readdir(d))) {
        if (e->d_name[0] == '.') continue;
        char p[300];
        snprintf(p, sizeof(p), "%s/%s", SG_STORE_DIR, e->d_name);
        size_t n = 0;
        uint8_t *b = read_file(p, &n);
        if (b) found = mem_has(b, n, s);
        free(b);
    }
    if (d) closedir(d);
    return found;
}

typedef struct {
    const char *file;
    sg_xftp_kind_t kind;
    int plan;                   /* sg_send_plan_t with strip on */
    const char *prefix;
    const char *ext;
    uint8_t cats;               /* categories found, at least */
} vec_t;

static int s_mid;

static int refuse_write(void *ctx, const uint8_t *d, size_t n)
{
    (void)d;
    (void)n;
    int *left = ctx;
    return (*left)-- > 0 ? 0 : -1;
}

/* a vector received in a chat of slot: its item, 0 on failure */
static uint32_t receive(int slot, const char *file, sg_xftp_kind_t kind, uint8_t **data, size_t *len, char *mid)
{
    char path[400];
    snprintf(path, sizeof(path), "%s/%s", SG_SEND_VECTORS, file);
    *data = read_file(path, len);
    if (!*data) return 0;
    snprintf(mid, 16, "send%d", ++s_mid);
    if (offer(slot, mid, kind, file, *len) || download(slot, mid, "Tess", *data, *len, false)) return 0;
    sg_files_chat_t ci;
    if (sg_files_chat_get(slot, mid, &ci) || ci.state != SG_FILES_CHAT_STORED) return 0;
    return ci.item;
}

static void test_send(void)
{
    char msg[320];   /* Phone 24d: names up to SG_FILES_NAME_MAX */
    profile(1);
    dir_clear();
    s_nnotes = 0;
    CHECK(sg_files_open() == SG_FILES_OK, "send: opened");

    /* 2.1: the rule, all six rows of the table */
    static const struct { bool g; uint8_t ov; bool want; } rows[] = {
        { true, SG_STRIP_INHERIT, true }, { true, SG_STRIP_ON, true },   { true, SG_STRIP_OFF, false },
        { false, SG_STRIP_INHERIT, false }, { false, SG_STRIP_ON, true }, { false, SG_STRIP_OFF, false },
    };
    int good = 0;
    for (int i = 0; i < 6; i++) good += sg_send_strip_effective(rows[i].g, rows[i].ov) == rows[i].want;
    CHECK(good == 6, "send: the rule, six rows (global x as in Settings / On / Off)");
    CHECK(sg_send_strip_effective(true, 7) && !sg_send_strip_effective(false, 7),
          "send: an unknown stored value counts as 'as in Settings'");

    /* the global value: on by default, stored in the profile's index, and
     * every contact on 'as in Settings' follows each change */
    CHECK(sg_send_strip_global(), "send: Remove metadata when sending is on by default");
    uint8_t contacts[3] = { SG_STRIP_INHERIT, SG_STRIP_ON, SG_STRIP_OFF };
    bool follow = true;
    for (int round = 0; round < 4; round++) {
        bool g = round % 2 == 1 ? true : false;
        follow &= sg_send_set_strip_global(g) == SG_FILES_OK;
        sg_files_close();
        follow &= sg_files_open() == SG_FILES_OK && sg_send_strip_global() == g;
        follow &= sg_send_strip_effective(sg_send_strip_global(), contacts[0]) == g;
        follow &= sg_send_strip_effective(sg_send_strip_global(), contacts[1]) == true;
        follow &= sg_send_strip_effective(sg_send_strip_global(), contacts[2]) == false;
    }
    CHECK(follow, "send: the global switch changed 4 times (kept over a reopen): INHERIT follows, On and Off stay");
    sg_send_set_strip_global(true);
    profile(2);
    sg_files_close();
    CHECK(sg_files_open() == SG_FILES_OK && sg_send_strip_global(), "send: another profile keeps its own default");
    sg_files_close();
    profile(1);
    sg_files_open();

    /* 2.3: names */
    char nm[80];
    sg_send_clash_reset();
    struct { sg_ftype_t t; sg_xftp_kind_t k; const char *orig; const char *want; } nv[] = {
        { SG_FT_JPEG, SG_XFTP_KIND_IMAGE, "Urlaub Foto.JPG", "IMG_20261211_001200.jpg" },
        { SG_FT_PNG, SG_XFTP_KIND_FILE, "x.png", "IMG_20261211_001200.png" },
        { SG_FT_WEBP, SG_XFTP_KIND_FILE, "a", "IMG_20261211_001200.webp" },
        { SG_FT_GIF, SG_XFTP_KIND_FILE, "a.gif", "IMG_20261211_001200.gif" },
        { SG_FT_HEIF, SG_XFTP_KIND_FILE, "a.HEIC", "IMG_20261211_001200.heic" },
        { SG_FT_MP4, SG_XFTP_KIND_VIDEO, "clip.MOV", "VID_20261211_001200.mov" },
        { SG_FT_MP4, SG_XFTP_KIND_VIDEO, "clip.avi", "VID_20261211_001200.mp4" },
        { SG_FT_MKV, SG_XFTP_KIND_FILE, "a.webm", "VID_20261211_001200.webm" },
        { SG_FT_MP3, SG_XFTP_KIND_FILE, "song.mp3", "AUD_20261211_001200.mp3" },
        { SG_FT_M4A, SG_XFTP_KIND_FILE, "a.m4a", "AUD_20261211_001200.m4a" },
        { SG_FT_OGG, SG_XFTP_KIND_FILE, "a.opus", "AUD_20261211_001200.opus" },
        { SG_FT_OGG, SG_XFTP_KIND_FILE, "a.bin", "AUD_20261211_001200.ogg" },
        { SG_FT_FLAC, SG_XFTP_KIND_FILE, "a", "AUD_20261211_001200.flac" },
        { SG_FT_WAV, SG_XFTP_KIND_FILE, "a", "AUD_20261211_001200.wav" },
        { SG_FT_AAC, SG_XFTP_KIND_FILE, "a", "AUD_20261211_001200.aac" },
        { SG_FT_M4A, SG_XFTP_KIND_VOICE, "voice.m4a", "AUD_20261211_001200.m4a" },
        { SG_FT_PDF, SG_XFTP_KIND_FILE, "Vertrag Müller.pdf", "DOC_20261211_001200.pdf" },
        { SG_FT_DOCX, SG_XFTP_KIND_FILE, "a.docx", "DOC_20261211_001200.docx" },
        { SG_FT_XLSX, SG_XFTP_KIND_FILE, "a", "DOC_20261211_001200.xlsx" },
        { SG_FT_PPTX, SG_XFTP_KIND_FILE, "a", "DOC_20261211_001200.pptx" },
        { SG_FT_ODF, SG_XFTP_KIND_FILE, "a.ods", "DOC_20261211_001200.ods" },
        { SG_FT_ODF, SG_XFTP_KIND_FILE, "a.zip", "DOC_20261211_001200.odt" },
        { SG_FT_RTF, SG_XFTP_KIND_FILE, "a", "DOC_20261211_001200.rtf" },
        { SG_FT_TEXT, SG_XFTP_KIND_FILE, "notes.TXT", "DOC_20261211_001200.txt" },
        { SG_FT_TEXT, SG_XFTP_KIND_FILE, "data.csv", "DOC_20261211_001200.csv" },
        { SG_FT_EPUB, SG_XFTP_KIND_FILE, "a", "DOC_20261211_001200.epub" },
        { SG_FT_ZIP, SG_XFTP_KIND_FILE, "a.zip", "DOC_20261211_001200.zip" },
        { SG_FT_OTHER, SG_XFTP_KIND_FILE, "data.Bin7", "DOC_20261211_001200.bin7" },
        { SG_FT_OTHER, SG_XFTP_KIND_FILE, "data.toolong", "DOC_20261211_001200" },
        { SG_FT_OTHER, SG_XFTP_KIND_FILE, "data.a-b", "DOC_20261211_001200" },
        { SG_FT_OTHER, SG_XFTP_KIND_FILE, "noext", "DOC_20261211_001200" },
        { SG_FT_OTHER, SG_XFTP_KIND_FILE, ".hidden", "DOC_20261211_001200" },
        { SG_FT_OTHER, SG_XFTP_KIND_FILE, NULL, "DOC_20261211_001200" },
    };
    int nn = (int)(sizeof(nv) / sizeof(nv[0])), ok = 0;
    for (int i = 0; i < nn; i++) {
        int k = sg_send_name(nm, sizeof(nm), nv[i].t, nv[i].k, nv[i].orig, 1796947920, 0);
        if (k > 0 && strcmp(nm, nv[i].want) == 0) ok++;
        else printf("     name %d: '%s', want '%s'\n", i, nm, nv[i].want);
    }
    snprintf(msg, sizeof(msg), "send: %d names, every prefix (IMG, VID, AUD, DOC) and extension", nn);
    CHECK(ok == nn, msg);

    /* UTC, never local time: the same with a far time zone set */
    putenv((char *)"TZ=UTC-14");
    tzset();
    sg_send_name(nm, sizeof(nm), SG_FT_JPEG, SG_XFTP_KIND_IMAGE, "a.jpg", 1796947920, 0);
    bool utc1 = strcmp(nm, "IMG_20261211_001200.jpg") == 0;
    sg_send_name(nm, sizeof(nm), SG_FT_JPEG, SG_XFTP_KIND_IMAGE, "a.jpg", 951868799, 0);
    bool utc2 = strcmp(nm, "IMG_20000229_235959.jpg") == 0;
    sg_send_name(nm, sizeof(nm), SG_FT_JPEG, SG_XFTP_KIND_IMAGE, "a.jpg", 0, 0);
    bool utc3 = strcmp(nm, "IMG_19700101_000000.jpg") == 0;
    sg_send_name(nm, sizeof(nm), SG_FT_JPEG, SG_XFTP_KIND_IMAGE, "a.jpg", 4102403696LL, 0);
    bool utc4 = strcmp(nm, "IMG_20991231_123456.jpg") == 0;
    putenv((char *)"TZ=");
    tzset();
    CHECK(utc1 && utc2 && utc3 && utc4, "send: the time in UTC with TZ=UTC-14 (2026, a leap day, 1970, 2099)");

    /* two files in the same second: _1, _2 */
    sg_send_clash_reset();
    int c0 = sg_send_clash(1796947920), c1 = sg_send_clash(1796947920), c2 = sg_send_clash(1796947920),
        c3 = sg_send_clash(1796947921);
    sg_send_name(nm, sizeof(nm), SG_FT_JPEG, SG_XFTP_KIND_IMAGE, "a.jpg", 1796947920, c2);
    CHECK(c0 == 0 && c1 == 1 && c2 == 2 && c3 == 0 && strcmp(nm, "IMG_20261211_001200_2.jpg") == 0,
          "send: the same second: _1, _2 before the extension; the next second starts again");
    CHECK(sg_send_name(nm, 10, SG_FT_JPEG, SG_XFTP_KIND_IMAGE, "a.jpg", 1796947920, 0) == -1 && nm[0] == '\0',
          "send: a name that does not fit is refused");

    /* 2.2: the files, cleaned on their way out: content identical */
    static const vec_t vecs[] = {
        { "photo_gps.jpg", SG_XFTP_KIND_IMAGE, SG_SEND_CLEAN, "IMG_", ".jpg",
          SG_SEND_CAT_LOCATION | SG_SEND_CAT_CAMERA | SG_SEND_CAT_TIME | SG_SEND_CAT_SOFTWARE | SG_SEND_CAT_AUTHOR },
        { "photo_text.png", SG_XFTP_KIND_IMAGE, SG_SEND_CLEAN, "IMG_", ".png", SG_SEND_CAT_AUTHOR | SG_SEND_CAT_SOFTWARE },
        { "video_loc.mov", SG_XFTP_KIND_VIDEO, SG_SEND_CLEAN, "VID_", ".mov", SG_SEND_CAT_LOCATION | SG_SEND_CAT_CAMERA },
        { "video_fast.mp4", SG_XFTP_KIND_VIDEO, SG_SEND_CLEAN, "VID_", ".mp4", SG_SEND_CAT_LOCATION },
        { "audio_tags.mp3", SG_XFTP_KIND_FILE, SG_SEND_CLEAN, "AUD_", ".mp3", SG_SEND_CAT_AUTHOR },
        { "doc_author.docx", SG_XFTP_KIND_FILE, SG_SEND_CLEAN, "DOC_", ".docx", SG_SEND_CAT_AUTHOR | SG_SEND_CAT_TIME },
        { "doc_author.pdf", SG_XFTP_KIND_FILE, SG_SEND_WARN, "DOC_", ".pdf", 0 },
        { "note.txt", SG_XFTP_KIND_FILE, SG_SEND_RENAME, "DOC_", ".txt", 0 },
    };
    static const char *const secret[] = { "TestMake", "TestModel", "Test Artist", "Test Author", "Test Editor",
                                          "TestSoft", "Test Company", "51.61", "+51.6100", "2026:12:08",
                                          "Test Song", "Test title", NULL };
    for (size_t v = 0; v < sizeof(vecs) / sizeof(vecs[0]); v++) {
        const vec_t *x = &vecs[v];
        uint8_t *orig = NULL;
        size_t olen = 0;
        char mid[16];
        uint32_t item = receive(4, x->file, x->kind, &orig, &olen, mid);
        snprintf(msg, sizeof(msg), "send %s: received and filed", x->file);
        CHECK(item != 0, msg);
        if (!item) {
            free(orig);
            continue;
        }
        long before_bytes = 0, after_bytes = 0;
        int before_files = dir_files(&before_bytes, NULL);
        sg_send_info_t si;
        int rc = sg_files_send_prepare(item, true, 1796947920 + (int64_t)v, &si);
        snprintf(msg, sizeof(msg), "send %s: plan %d, name %s, categories 0x%02x", x->file, si.plan, si.name,
                 si.categories);
        CHECK(rc == 0 && (int)si.plan == x->plan && !strncmp(si.name, x->prefix, 4) &&
                  strstr(si.name, x->ext) && (si.categories & x->cats) == x->cats,
              msg);
        ram_t out = { .keep = true };
        sg_meta_out_t o = { ram_write, &out };
        uint64_t sent = 0;
        rc = sg_files_send_stream(&si, &o, &sent);
        int after_files = dir_files(&after_bytes, NULL);
        snprintf(msg, sizeof(msg), "send %s: streamed %lu -> %lu bytes, nothing written to the card", x->file,
                 (unsigned long)olen, (unsigned long)out.n);
        CHECK(rc == 0 && sent == out.n && out.n > 0 && after_files == before_files && after_bytes == before_bytes,
              msg);
        if (x->plan == SG_SEND_CLEAN) {
            bool gone = true;
            for (int k = 0; secret[k]; k++) gone &= !mem_has(out.b, out.n, secret[k]);
            sg_meta_t *m = calloc(1, sizeof(*m));
            sg_meta_src_t src;
            sg_meta_mem_t mm;
            sg_meta_src_mem(&src, &mm, out.b, out.n);
            sg_meta_read((sg_ftype_t)si.ftype, &src, m);
            int left = 0;
            for (int i = 0; i < m->n; i++) left += m->items[i].field != SG_MF_ORIENTATION;
            snprintf(msg, sizeof(msg), "send %s: no details left, none of the test values in the bytes", x->file);
            CHECK(gone && left == 0 && m->mark == SG_MARK_CLEAN, msg);
            if (si.ftype == SG_FT_JPEG) {
                CHECK(m->orientation == 6, "send photo_gps.jpg: the orientation kept (6)");
            }
            free(m);
            /* the content, byte for byte */
            bool same = false;
            const char *what = "";
            size_t a0, al, b0, bl;
            if (si.ftype == SG_FT_JPEG) {
                what = "the entropy-coded scan data";
                same = jpeg_scan(orig, olen, &a0, &al) && jpeg_scan(out.b, out.n, &b0, &bl) && al == bl &&
                       !memcmp(orig + a0, out.b + b0, al) && al > 1000;
            } else if (si.ftype == SG_FT_PNG) {
                what = "IDAT";
                uint8_t *i1 = malloc(olen), *i2 = malloc(out.n);
                size_t l1 = png_idat(orig, olen, i1, olen), l2 = png_idat(out.b, out.n, i2, out.n);
                same = l1 == l2 && l1 > 100 && !memcmp(i1, i2, l1);
                free(i1);
                free(i2);
            } else if (si.ftype == SG_FT_MP4) {
                what = "mdat";
                same = mp4_mdat(orig, olen, &a0, &al) && mp4_mdat(out.b, out.n, &b0, &bl) && al == bl && a0 == b0 &&
                       !memcmp(orig + a0, out.b + b0, al) && al > 1000;
            } else if (si.ftype == SG_FT_MP3) {
                what = "the audio frames";
                mp3_frames(orig, olen, &a0, &al);
                mp3_frames(out.b, out.n, &b0, &bl);
                same = al == bl && al > 1000 && !memcmp(orig + a0, out.b + b0, al);
            } else {
                what = "the content hash";
                uint8_t h1[32], h2[32];
                sg_meta_src_t s1, s2;
                sg_meta_mem_t m1, m2;
                sg_meta_src_mem(&s1, &m1, orig, olen);
                sg_meta_src_mem(&s2, &m2, out.b, out.n);
                same = !sg_meta_content_hash((sg_ftype_t)si.ftype, &s1, h1) &&
                       !sg_meta_content_hash((sg_ftype_t)si.ftype, &s2, h2) && !memcmp(h1, h2, 32);
            }
            snprintf(msg, sizeof(msg), "send %s: %s identical", x->file, what);
            CHECK(same, msg);
        } else {
            snprintf(msg, sizeof(msg), "send %s: the original's bytes", x->file);
            CHECK(out.n == olen && !memcmp(out.b, orig, olen), msg);
        }
        /* the vault's original is not changed by sending */
        uint8_t *vb = NULL;
        size_t vl = 0;
        snprintf(msg, sizeof(msg), "send %s: the vault's original unchanged", x->file);
        CHECK(sg_files_load(item, 64u << 20, &vb, &vl) == 0 && vl == olen && !memcmp(vb, orig, olen), msg);
        sg_files_free(vb, vl);
        /* Phone 24d: the original's mark as the reader sees it, with strip
         * on and off (the chat keeps it for what goes as it is) */
        uint8_t want_mark;
        {
            sg_meta_t *m0 = calloc(1, sizeof(*m0));
            sg_meta_src_t s0;
            sg_meta_mem_t mm0;
            sg_meta_src_mem(&s0, &mm0, orig, olen);
            sg_meta_read((sg_ftype_t)si.ftype, &s0, m0);
            want_mark = si.ftype == SG_FT_TEXT ? SG_MARK_CLEAN : m0->mark;
            free(m0);
        }
        snprintf(msg, sizeof(msg), "send %s: the original's mark %d with strip on", x->file, si.mark);
        CHECK(si.mark == want_mark && si.mark != SG_MARK_UNCHECKED, msg);
        /* strip off: the original under its own name */
        rc = sg_files_send_prepare(item, false, 1796947920, &si);
        snprintf(msg, sizeof(msg), "send %s: off: the original's mark %d, no categories", x->file, si.mark);
        CHECK(rc == 0 && si.mark == want_mark && si.categories == 0 && !si.readable, msg);
        out.n = 0;
        rc |= sg_files_send_stream(&si, &o, &sent);
        snprintf(msg, sizeof(msg), "send %s: off: the original under its name", x->file);
        CHECK(rc == 0 && si.plan == SG_SEND_ORIGINAL && strcmp(si.name, x->file) == 0 && out.n == olen &&
                  !memcmp(out.b, orig, olen),
              msg);
        /* forwarding the same file from the chat: the same plan */
        sg_send_info_t sc;
        rc = sg_files_chat_send_prepare(4, mid, true, 1796947920, &sc);
        snprintf(msg, sizeof(msg), "send %s: forwarded from the chat: plan %d", x->file, sc.plan);
        CHECK(rc == 0 && (int)sc.plan == x->plan, msg);
        free(out.b);
        free(orig);
    }

    /* no plaintext on the card: the store holds none of the test values */
    bool clear = true;
    for (int k = 0; secret[k]; k++) clear &= !card_has(secret[k]);
    clear &= !card_has("The body text stays") && !card_has("A plain note") && !card_has("JFIF") &&
             !card_has("IHDR") && !card_has("ftyp");
    CHECK(clear, "send: no clear byte of any sent file on the card (values, JFIF, IHDR, ftyp, text)");

    /* a sink that refuses after 3 writes: an error, nothing on the card */
    {
        uint8_t *d = NULL;
        size_t l = 0;
        char mid[16];
        uint32_t item = receive(4, "video_loc.mov", SG_XFTP_KIND_VIDEO, &d, &l, mid);
        long b0 = 0, b1 = 0;
        int nf = dir_files(&b0, NULL);
        sg_send_info_t si;
        int left = 3;
        sg_meta_out_t o = { refuse_write, &left };
        int rc = sg_files_send_prepare(item, true, 1796947920, &si);
        int rc2 = sg_files_send_stream(&si, &o, NULL);
        CHECK(item && rc == 0 && rc2 != 0 && dir_files(&b1, NULL) == nf && b1 == b0,
              "send: a sink that refuses ends the stream with an error, nothing written");
        free(d);
    }
    /* large files (SG_SEND_BIG: a folder with big.mov and big.jpg): the
     * heap the send path holds at its peak, and the time */
    const char *big = getenv("SG_SEND_BIG");
    for (int k = 0; big && k < 2; k++) {
        const char *name = k ? "big.jpg" : "big.mov";
        char path[400];
        snprintf(path, sizeof(path), "%s/%s", big, name);
        size_t l = 0;
        uint8_t *d = read_file(path, &l);
        if (!d) continue;
        char mid[16];
        snprintf(mid, sizeof(mid), "big%d", k);
        sg_xftp_kind_t kind = k ? SG_XFTP_KIND_IMAGE : SG_XFTP_KIND_VIDEO;
        uint32_t item = 0;
        sg_files_chat_t ci;
        if (!offer(4, mid, kind, name, l) && !download(4, mid, "Tess", d, l, false) && !sg_files_chat_get(4, mid, &ci))
            item = ci.item;
        free(d);
        size_t base = tmc_now();
        tmc_peak_reset();
        clock_t t0 = clock();
        sg_send_info_t si;
        int rc = sg_files_send_prepare(item, true, 1796947920, &si);
        size_t peak_prep = tmc_peak() - base;
        clock_t t1 = clock();
        tmc_peak_reset();
        ram_t out = { .keep = false };
        sg_meta_out_t o = { ram_write, &out };
        uint64_t sent = 0;
        rc |= sg_files_send_stream(&si, &o, &sent);
        clock_t t2 = clock();
        size_t peak = tmc_peak() - base;
        printf("MEMORY: %s %lu bytes -> %lu sent, plan %d, categories 0x%02x; heap peak prepare %lu, stream %lu bytes; "
               "time prepare %ld ms, stream %ld ms (host)\n",
               name, (unsigned long)l, (unsigned long)sent, si.plan, si.categories, (unsigned long)peak_prep,
               (unsigned long)peak, (long)((t1 - t0) * 1000 / CLOCKS_PER_SEC), (long)((t2 - t1) * 1000 / CLOCKS_PER_SEC));
        snprintf(msg, sizeof(msg), "send %s: cleaned as a stream, heap peak under 1 MB", name);
        CHECK(rc == 0 && si.plan == SG_SEND_CLEAN && sent > l / 2 && peak < (1u << 20) && peak_prep < (1u << 20), msg);
    }
    sg_files_close();
    dir_clear();
}

/* Phone 19u: the index's arrays grow with it (32 entries at first, then
 * doubling): many folders, a folder tree copied while the array grows under
 * the copy, all of it read back after a reopen */
static void test_grow(void)
{
    profile(1);
    dir_clear();
    s_nnotes = 0;
    bool ok = sg_files_open() == SG_FILES_OK;
    uint32_t top = 0, sub = 0;
    ok = ok && sg_files_folder_new(SG_AREA_FILES, 0, "Top", &top) == 0;
    char nm[24];
    int made = 0;
    for (int i = 0; ok && i < 40; i++) {
        snprintf(nm, sizeof(nm), "c%02d", i);
        if (sg_files_folder_new(SG_AREA_FILES, top, nm, &sub) == 0) made++;
    }
    for (int i = 0; ok && i < 209; i++) {
        snprintf(nm, sizeof(nm), "f%03d", i);
        if (sg_files_folder_new(SG_AREA_FILES, 0, nm, NULL) == 0) made++;
    }
    CHECK(ok && made == 249, "grow: 250 folders made as the arrays grew");
    static sg_files_node_t kids[320];
    uint32_t copy = 0;
    CHECK(sg_files_copy(top, 0, &copy) == 0 && copy && sg_files_list(SG_AREA_FILES, copy, kids, 320) == 40,
          "grow: a folder of 40 copied while the array grew past 256 nodes");
    sg_files_close();
    CHECK(sg_files_open() == SG_FILES_OK, "grow: reopened");
    sg_files_node_t n;
    CHECK(sg_files_list(SG_AREA_FILES, top, kids, 320) == 40 && sg_files_list(SG_AREA_FILES, copy, kids, 320) == 40 &&
          sg_files_get(copy, &n) == 0 && n.folder && strcmp(n.name, "Top") == 0 &&
          sg_files_list(SG_AREA_FILES, 0, kids, 320) == 211, "grow: every folder read back");
    CHECK(sg_files_delete(copy) == 0 && sg_files_list(SG_AREA_FILES, top, kids, 320) == 40 &&
          sg_files_list(SG_AREA_FILES, 0, kids, 320) == 210, "grow: the copy deleted, the original kept");
    sg_files_close();
}

/* Phone 24d: long names as the chat gives them (xftp_rx keeps them with
 * sg_name_fit), into the vault and back after a reopen; the vault's name is
 * the chat's */
static void test_names(void)
{
    char msg[200];
    profile(0);
    dir_clear();
    s_nnotes = 0;
    CHECK(sg_files_open() == SG_FILES_OK, "names: opened");
    char n100[128];
    memset(n100, 'n', 96);
    memcpy(n100 + 96, ".pdf", 5);
    char nlong[400] = "Quartalsbericht_Gesamtorganisation_";
    while (strlen(nlong) < 300) strcat(nlong, "Fassung_final_");
    strcat(nlong, "2026.pdf");
    const char *numl = "\xC3\x9C" "bersicht_Gr\xC3\xB6\xC3\x9F" "en_\xC3\xA4nderung.docx";
    const char *names[] = { n100, nlong, numl };
    static const uint8_t body[] = "%PDF-1.4 a small test file\n";
    for (int i = 0; i < 3; i++) {
        char mid[16], want[SG_FILES_NAME_MAX];
        snprintf(mid, sizeof(mid), "name%d", i);
        sg_name_fit(want, sizeof(want), names[i], true);
        sg_xftp_rx_info_t info = { 0 };
        info.contact = 3;
        info.kind = SG_XFTP_KIND_FILE;
        info.size = sizeof(body) - 1;
        info.duration = -1;
        sg_name_fit(info.name, sizeof(info.name), names[i], true);
        int rc = sg_files_chat_offer(3, mid, &info, DESCR, sizeof(DESCR) - 1, NULL, 0);
        rc |= download(3, mid, "Tess", body, sizeof(body) - 1, false);
        sg_files_chat_t ci;
        sg_files_node_t nd;
        rc |= sg_files_chat_get(3, mid, &ci);
        rc |= sg_files_get(ci.item, &nd);
        snprintf(msg, sizeof(msg), "names %d: %u bytes in, %u kept, vault = chat", i, (unsigned)strlen(names[i]),
                 (unsigned)strlen(want));
        CHECK(rc == 0 && strcmp(ci.name, want) == 0 && strcmp(nd.name, want) == 0 &&
                  (strlen(names[i]) < SG_FILES_NAME_MAX ? strcmp(want, names[i]) == 0
                                                        : strstr(want, "\xE2\x80\xA6") && strstr(want, "026.pdf")),
              msg);
    }
    sg_files_close();
    CHECK(sg_files_open() == SG_FILES_OK, "names: reopened");
    int same = 0;
    for (int i = 0; i < 3; i++) {
        char mid[16], want[SG_FILES_NAME_MAX];
        snprintf(mid, sizeof(mid), "name%d", i);
        sg_name_fit(want, sizeof(want), names[i], true);
        sg_files_chat_t ci;
        sg_files_node_t nd;
        same += sg_files_chat_get(3, mid, &ci) == 0 && sg_files_get(ci.item, &nd) == 0 && strcmp(nd.name, want) == 0 &&
                strcmp(ci.name, want) == 0;
    }
    CHECK(same == 3, "names: all three back after a reopen, the same in the vault and the chat");
    /* the index itself holds at most 63 bytes of a name (an older firmware
     * reads it); the long ones are in files.nam */
    char nam[13], np[300], bin[13], bp[300], keep[300];
    sg_profile_file_name("files.nam", nam);
    sg_profile_file_name("files.bin", bin);
    snprintf(np, sizeof(np), "%s/%s", SG_STORE_DIR, nam);
    snprintf(bp, sizeof(bp), "%s/%s", SG_STORE_DIR, bin);
    snprintf(keep, sizeof(keep), "%s/keep.nam", SG_STORE_DIR);
    struct stat nst;
    CHECK(stat(np, &nst) == 0, "names: the long names have their own file");
    {
        /* the index as an older firmware sees it: no files.nam */
        sg_files_close();
        rename(np, keep);
        int good = sg_files_open() == SG_FILES_OK;
        for (int i = 0; i < 3 && good; i++) {
            char mid[16], s64[64];
            snprintf(mid, sizeof(mid), "name%d", i);
            char want[SG_FILES_NAME_MAX];
            sg_name_fit(want, sizeof(want), names[i], true);
            sg_name_fit(s64, sizeof(s64), want, false);
            sg_files_chat_t c;
            sg_files_node_t nd;
            good = sg_files_chat_get(3, mid, &c) == 0 && sg_files_get(c.item, &nd) == 0 && strlen(nd.name) <= 63 &&
                   strcmp(nd.name, s64) == 0 && strcmp(c.name, s64) == 0 &&
                   strcmp(nd.name + strlen(nd.name) - 4, names[i] + strlen(names[i]) - 4) == 0;
        }
        CHECK(good, "names: without files.nam the index opens, 63 bytes of each name, extension kept");
        sg_files_close();
        rename(keep, np);
        CHECK(sg_files_open() == SG_FILES_OK, "names: reopened with files.nam");
    }
    /* a name the user gives: the same rule (a long one keeps its extension) */
    sg_files_chat_t ci;
    sg_files_chat_get(3, "name0", &ci);
    char re[300];
    memset(re, 'r', 260);
    memcpy(re + 260, ".pdf", 5);
    sg_files_node_t nd;
    CHECK(sg_files_rename(ci.item, re) == 0 && sg_files_get(ci.item, &nd) == 0 && strlen(nd.name) < SG_FILES_NAME_MAX &&
              strstr(nd.name, "rrr.pdf") && strstr(nd.name, "\xE2\x80\xA6"),
          "names: a rename longer than the limit keeps the extension");
    /* a long name an older firmware does not know of: renamed there (its
     * index saved without files.nam), the old long name is not taken */
    {
        sg_files_chat_t c1;
        sg_files_chat_get(3, "name1", &c1);
        sg_files_close();
        rename(np, keep);                       /* files.nam as it was */
        sg_files_open();
        CHECK(sg_files_rename(c1.item, "Kurz.pdf") == 0, "names: renamed while files.nam is away");
        sg_files_close();
        remove(np);                             /* what this save wrote */
        rename(keep, np);                       /* the stale files.nam back */
        sg_files_node_t n1;
        CHECK(sg_files_open() == SG_FILES_OK && sg_files_get(c1.item, &n1) == 0 && strcmp(n1.name, "Kurz.pdf") == 0,
              "names: a stale long name is not taken");
    }
    char ownf[64][13];
    int no = sg_files_own_files(ownf, 64), has = 0;
    for (int i = 0; i < no; i++) has += strcmp(ownf[i], nam) == 0;
    CHECK(has == 1, "names: files.nam is one of the profile's own files");
    sg_files_close();
}

/* ---------------------------------------------------------------------
 * Phone 24e: recovery of lost files (the ledger)
 * ------------------------------------------------------------------- */

uint64_t sg_files_test_blob(uint32_t item);
int sg_files_test_lose(int n);
int sg_files_test_damage(void);

/* the ids the open profile's ledger lists (-1: none or not readable) */
static int led_ids(uint64_t *ids, int cap)
{
    char n83[13], p[300];
    sg_profile_file_name("files.led", n83);
    snprintf(p, sizeof(p), "%s/%s", SG_STORE_DIR, n83);
    long fl = fsize(p);
    if (fl < 44) return -1;
    uint8_t *raw = malloc((size_t)fl), *pt = malloc((size_t)fl);
    FILE *f = fopen(p, "rb");
    fread(raw, 1, (size_t)fl, f);
    fclose(f);
    size_t sl = (size_t)raw[0] | ((size_t)raw[1] << 8) | ((size_t)raw[2] << 16) | ((size_t)raw[3] << 24);
    int n = -1;
    if (sl >= 40 && sl <= (size_t)fl - 4 && sg_profile_file_open(n83, raw + 4, sl, pt) == 0 &&
        memcmp(pt, "SGL1", 4) == 0) {
        size_t pl = sl - 40, pos = 8;
        uint32_t count = pt[4] | (pt[5] << 8) | (pt[6] << 16) | ((uint32_t)pt[7] << 24);
        n = 0;
        for (uint32_t i = 0; i < count && pos + 31 <= pl; i++) {
            uint64_t id = 0;
            for (int k = 7; k >= 0; k--) id = (id << 8) | pt[pos + (size_t)k];
            if (n < cap) ids[n] = id;
            n++;
            pos += 8 + 8 + 1 + 1 + 4 + 8;
            pos += 1 + pt[pos];
        }
    }
    free(raw);
    free(pt);
    return n;
}

/* a ledger sealed for the open profile listing these ids (a forged one) */
static void led_write(const uint64_t *ids, int n, const char *name)
{
    uint8_t pt[4096];
    size_t pos = 0;
    memcpy(pt, "SGL1", 4);
    pos = 4;
    for (int k = 0; k < 4; k++) pt[pos++] = (uint8_t)((uint32_t)n >> (8 * k));
    for (int i = 0; i < n; i++) {
        for (int k = 0; k < 8; k++) pt[pos++] = (uint8_t)(ids[i] >> (8 * k));
        for (int k = 0; k < 8; k++) pt[pos++] = 0;         /* size */
        pt[pos++] = SG_XFTP_KIND_FILE;
        pt[pos++] = 0;                                     /* type */
        for (int k = 0; k < 4; k++) pt[pos++] = 0xff;      /* duration -1 */
        for (int k = 0; k < 8; k++) pt[pos++] = 0;         /* added */
        size_t nl = strlen(name);
        pt[pos++] = (uint8_t)nl;
        memcpy(pt + pos, name, nl);
        pos += nl;
    }
    char n83[13], p[300];
    sg_profile_file_name("files.led", n83);
    snprintf(p, sizeof(p), "%s/%s", SG_STORE_DIR, n83);
    static uint8_t out[8192];
    size_t sl = pos + 40;
    for (int k = 0; k < 4; k++) out[k] = (uint8_t)(sl >> (8 * k));
    sg_profile_file_seal(n83, pt, pos, out + 4);
    FILE *f = fopen(p, "wb");
    fwrite(out, 1, 4 + sl, f);
    fclose(f);
}

static void file_hash(uint64_t id, uint8_t h[32])
{
    char p[300];
    blob_path(id, p, sizeof(p));
    long fl = fsize(p);
    uint8_t *b = malloc(fl > 0 ? (size_t)fl : 1);
    FILE *f = fopen(p, "rb");
    size_t got = f ? fread(b, 1, fl > 0 ? (size_t)fl : 0, f) : 0;
    if (f) fclose(f);
    crypto_hash_sha256(h, b, got);
    free(b);
}

/* a received file of slot (auto copy on): its item; ttl > 0: a disappearing message's */
static uint32_t rcv(int slot, const char *mid, const char *name, const uint8_t *d, size_t len, int ttl)
{
    sg_xftp_rx_info_t info = { 0 };
    info.contact = slot;
    info.kind = SG_XFTP_KIND_FILE;
    info.size = len;
    info.duration = -1;
    info.ttl = ttl;
    snprintf(info.name, sizeof(info.name), "%s", name);
    if (sg_files_chat_offer(slot, mid, &info, DESCR, sizeof(DESCR) - 1, NULL, 0) != 0) return 0;
    if (download(slot, mid, "Rita", d, len, false) != 0) return 0;
    sg_files_chat_t ci;
    return sg_files_chat_get(slot, mid, &ci) == 0 ? ci.item : 0;
}

/* the items of the area's "Recovered" folder (by flag) into v */
static int recovered_in(sg_area_t area, sg_files_node_t *v, int cap)
{
    sg_files_node_t top[32];
    int nt = sg_files_list(area, 0, top, 32);
    for (int i = 0; i < nt && i < 32; i++) {
        if (top[i].folder && (top[i].flags & SG_FILES_FOLDER_RECOVERED)) return sg_files_list(area, top[i].id, v, cap);
    }
    return 0;
}

static int all_items(void)
{
    int n = 0;
    for (int a = 0; a < SG_AREA_COUNT; a++) n += a == SG_AREA_NOTES ? 0 : sg_files_count_area((sg_area_t)a);
    return n;
}

static void prog(const sg_files_recover_t *p, void *ctx)
{
    int *calls = ctx;
    (*calls)++;
    (void)p;
}

static int s_stop_after;
static bool stop_after(void *ctx)
{
    (void)ctx;
    return s_stop_after-- <= 0;
}

static bool close_inside(void *ctx)
{
    int *n = ctx;
    if (++*n == 2) sg_files_close();       /* a lock while the second file is opened */
    return false;
}

static void test_recover(void)
{
    char msg[160];
    profile(1);
    dir_clear();
    s_nnotes = 0;
    CHECK(sg_files_open() == SG_FILES_OK && sg_files_recover_due(), "recover: a new index: due (no ledger yet)");
    sg_files_recover_t st;
    CHECK(sg_files_recover("Recovered", NULL, NULL, NULL, &st) == SG_FILES_OK && st.total == 0 &&
              !sg_files_recover_due() && dir_files(NULL, NULL) == 0,
          "recover: nothing to find, nothing written (an unused profile leaves nothing)");
    /* five files: a PDF twice by name, a JPEG, a long name, a disappearing one */
    static uint8_t pdf1[9000], pdf2[5000], jpg[30000], lng[2000], tmd[3000];
    randombytes_buf(pdf1, sizeof(pdf1));
    randombytes_buf(pdf2, sizeof(pdf2));
    randombytes_buf(jpg, sizeof(jpg));
    randombytes_buf(lng, sizeof(lng));
    randombytes_buf(tmd, sizeof(tmd));
    memcpy(pdf1, "%PDF-1.4\n", 9);
    memcpy(pdf2, "%PDF-1.5\n", 9);
    static const uint8_t jh[] = { 0xff, 0xd8, 0xff, 0xe0, 0, 16, 'J', 'F', 'I', 'F', 0 };
    memcpy(jpg, jh, sizeof(jh));
    char lname[200] = "Projektdokumentation_Gesamtfassung_mit_allen_Anh";
    strcat(lname, "\xC3\xA4ngen_und_Tabellen_der_Abteilungen_2026.txt");      /* > 63 bytes */
    uint32_t i1 = rcv(3, "r1", "Bericht.pdf", pdf1, sizeof(pdf1), 0);
    uint32_t i2 = rcv(3, "r2", "Bericht.pdf", pdf2, sizeof(pdf2), 0);
    uint32_t i3 = rcv(4, "r3", "Foto.jpg", jpg, sizeof(jpg), 0);
    uint32_t i4 = rcv(4, "r4", lname, lng, sizeof(lng), 0);
    uint32_t i5 = rcv(4, "r5", "Weg.txt", tmd, sizeof(tmd), 300);
    uint32_t cp = 0;
    CHECK(i1 && i2 && i3 && i4 && i5 && sg_files_copy(i3, 0, &cp) == 0,
          "recover: five files received, one copied in the vault");
    CHECK(sg_files_recover("Recovered", NULL, NULL, NULL, &st) == SG_FILES_OK && st.total == 0 && !sg_files_recover_due(),
          "recover: a run with nothing lost ends, no longer due");
    uint64_t lid[16];
    int nl = led_ids(lid, 16);
    uint64_t b1 = sg_files_test_blob(i1), b2 = sg_files_test_blob(i2), b3 = sg_files_test_blob(i3),
             b4 = sg_files_test_blob(i4), b5 = sg_files_test_blob(i5);
    int listed = 0, timed = 0;
    for (int i = 0; i < nl && i < 16; i++) {
        listed += lid[i] == b1 || lid[i] == b2 || lid[i] == b3 || lid[i] == b4;
        timed += lid[i] == b5;
    }
    CHECK(nl == 4 && listed == 4 && timed == 0,
          "recover: the ledger lists the four stored files once each (a copy shares one), not the disappearing one");
    sg_files_close();
    CHECK(sg_files_open() == 0 && !sg_files_recover_due(), "recover: not due after a reopen (the flag is stored)");

    /* the index damaged as an older firmware finds it, and files.nam gone too */
    int before = dir_files(NULL, NULL);
    char nam[13], np[300];
    sg_profile_file_name("files.nam", nam);
    snprintf(np, sizeof(np), "%s/%s", SG_STORE_DIR, nam);
    remove(np);
    CHECK(sg_files_test_damage() == SG_FILES_OK && sg_files_recover_due() && all_items() == 0,
          "recover: a damaged index is started anew: due, the vault empty");
    uint8_t h1[32], h1b[32];
    file_hash(b1, h1);
    int calls = 0;
    int rc = sg_files_recover("Recovered", NULL, prog, &calls, &st);
    snprintf(msg, sizeof(msg), "recover: rc %d, %d of %d back, %d checked, %d progress calls", rc, st.recovered, st.total,
             st.checked, calls);
    CHECK(rc == SG_FILES_OK && st.total == 4 && st.recovered == 4 && st.checked == 4 && calls == 5 &&
              !sg_files_recover_due(),
          msg);
    file_hash(b1, h1b);
    CHECK(!memcmp(h1, h1b, 32), "recover: a stored file is opened, never changed");
    sg_files_node_t v[8];
    int nd = recovered_in(SG_AREA_DOCUMENTS, v, 8);
    int pdfs = 0;
    for (int i = 0; i < nd; i++) pdfs += strcmp(v[i].name, "Bericht.pdf") == 0 || strcmp(v[i].name, "Bericht (2).pdf") == 0;
    CHECK(nd == 2 && pdfs == 2 && strcmp(v[0].name, v[1].name) != 0,
          "recover: two of the same name in Recovered: \"Bericht.pdf\" and \"Bericht (2).pdf\"");
    int np2 = recovered_in(SG_AREA_PHOTOS, v, 8);
    CHECK(np2 == 1 && strcmp(v[0].name, "Foto.jpg") == 0 && v[0].ftype == SG_FT_JPEG && v[0].mark == SG_MARK_UNCHECKED,
          "recover: the picture in Photos > Recovered, typed by its bytes, its mark read next");
    uint8_t *b = NULL;
    size_t bl = 0;
    CHECK(sg_files_load(v[0].id, sizeof(jpg), &b, &bl) == 0 && bl == sizeof(jpg) && !memcmp(b, jpg, bl),
          "recover: its content as received");
    sg_files_free(b, bl);
    int nf = recovered_in(SG_AREA_DOCUMENTS, v, 8) + recovered_in(SG_AREA_FILES, v, 8);
    int whole = 0;
    for (int a = 0; a < SG_AREA_COUNT; a++) {
        int k = recovered_in((sg_area_t)a, v, 8);
        for (int i = 0; i < k; i++) whole += strcmp(v[i].name, lname) == 0;
    }
    CHECK(whole == 1 && strlen(lname) > 63, "recover: files.nam missing: the long name back whole (from the ledger)");
    (void)nf;
    CHECK(sg_files_mark_pending(16) > 0 && sg_files_mark_pending(16) == 0, "recover: the usual metadata check reads them");
    CHECK(all_items() == 4, "recover: four items back (the disappearing message's file not)");
    CHECK(dir_files(NULL, NULL) == before, "recover: nothing deleted (the same files on the card, files.nam written again)");
    CHECK(sg_files_recover("Recovered", NULL, NULL, NULL, &st) == SG_FILES_OK && st.total == 0 && all_items() == 4,
          "recover: a second run finds nothing more");
    sg_files_close();
    CHECK(sg_files_open() == 0 && !sg_files_recover_due() && all_items() == 4, "recover: kept across a reopen");
    {
        char ownf[64][13], l83[13];
        sg_profile_file_name("files.led", l83);
        int no = sg_files_own_files(ownf, 64), has = 0;
        for (int i = 0; i < no; i++) has += strcmp(ownf[i], l83) == 0;
        CHECK(has == 1, "recover: the ledger is one of the profile's own files (an erase's cleanup keeps it)");
    }

    /* stopped after the first file, then a lock in the middle: what came
     * back stays, a later run goes on, nothing twice */
    CHECK(sg_files_test_damage() == 0 && sg_files_recover_due(), "recover: damaged again");
    s_stop_after = 3;           /* asked before the first file and twice in it, then yes */
    rc = sg_files_recover("Recovered", stop_after, NULL, NULL, &st);
    CHECK(rc == SG_FILES_ERR_CANCELLED && st.recovered == 1 && sg_files_recover_due() && all_items() == 1,
          "recover: stopped after one file: it stays, still due");
    int n2 = 0;
    rc = sg_files_recover("Recovered", close_inside, NULL, &n2, &st);
    CHECK(rc == SG_FILES_ERR_CLOSED && !sg_files_ready(), "recover: a lock in the middle ends the run");
    CHECK(sg_files_open() == 0 && sg_files_recover_due() && all_items() >= 1, "recover: due again after the unlock");
    rc = sg_files_recover("Recovered", NULL, NULL, NULL, &st);
    CHECK(rc == 0 && all_items() == 4 && !sg_files_recover_due(), "recover: the later run brings the rest, none twice");
    /* the ledger gone too: nothing to find, nothing deleted */
    char led[13], lp[300];
    sg_profile_file_name("files.led", led);
    snprintf(lp, sizeof(lp), "%s/%s", SG_STORE_DIR, led);
    sg_files_close();
    remove(lp);
    sg_files_open();
    before = dir_files(NULL, NULL);
    CHECK(sg_files_test_damage() == 0 && sg_files_recover("Recovered", NULL, NULL, NULL, &st) == 0 && st.total == 0 &&
              dir_files(NULL, NULL) >= before,
          "recover: without a ledger nothing is found and nothing deleted");
    sg_files_close();

    /* two profiles: A's files are never added to B's vault and leave no trace */
    dir_clear();
    profile(2);                 /* "A" */
    sg_files_open();
    static uint8_t a1[7000], a2[4000];
    randombytes_buf(a1, sizeof(a1));
    randombytes_buf(a2, sizeof(a2));
    uint32_t ai1 = rcv(1, "a1", "Geheim_A.pdf", a1, sizeof(a1), 0), ai2 = rcv(1, "a2", "Privat_A.txt", a2, sizeof(a2), 0);
    uint64_t ab[2] = { sg_files_test_blob(ai1), sg_files_test_blob(ai2) };
    sg_files_recover("Recovered", NULL, NULL, NULL, &st);
    sg_files_close();
    uint8_t ha[2][32], ha2[2][32];
    profile(2);
    file_hash(ab[0], ha[0]);
    file_hash(ab[1], ha[1]);
    profile(1);                 /* "B" */
    sg_files_open();
    static uint8_t bb[6000];
    randombytes_buf(bb, sizeof(bb));
    uint32_t bi = rcv(2, "b1", "Lab_B.txt", bb, sizeof(bb), 0);
    uint64_t bid = sg_files_test_blob(bi);
    sg_files_recover("Recovered", NULL, NULL, NULL, &st);
    CHECK(sg_files_test_damage() == 0 && sg_files_recover("Recovered", NULL, NULL, NULL, &st) == 0 &&
              st.total == 1 && st.recovered == 1 && all_items() == 1,
          "two profiles: B's recovery looks at B's own lost file only");
    /* a forged ledger in B that lists A's two files next to B's own: under
     * B's keys their names are others (not found), and a copy of A's first
     * file put where B would look for it does not open */
    uint64_t forged[3] = { bid, ab[0], ab[1] };
    sg_files_close();
    led_write(forged, 3, "x.txt");
    char pa[300], pb[300];
    profile(2);
    blob_path(ab[0], pa, sizeof(pa));
    profile(1);
    blob_path(ab[0], pb, sizeof(pb));
    {
        FILE *fi = fopen(pa, "rb"), *fo = fopen(pb, "wb");
        int ch;
        while (fi && fo && (ch = fgetc(fi)) != EOF) fputc(ch, fo);
        if (fi) fclose(fi);
        if (fo) fclose(fo);
    }
    uint8_t hc[32], hc2[32];
    file_hash(ab[0], hc);
    sg_files_open();
    CHECK(sg_files_test_damage() == 0, "two profiles: B's index damaged");
    rc = sg_files_recover("Recovered", NULL, NULL, NULL, &st);
    sg_files_node_t bv[8];
    int nb = recovered_in(SG_AREA_FILES, bv, 8) + recovered_in(SG_AREA_DOCUMENTS, bv, 8);
    snprintf(msg, sizeof(msg), "two profiles: A's files listed in B's ledger do not open with B's keys (rc %d, %d of %d)",
             rc, st.recovered, st.total);
    CHECK(rc == 0 && st.total == 2 && st.recovered == 1 && all_items() == 1 && nb == 1, msg);
    file_hash(ab[0], hc2);
    CHECK(fsize(pb) > 0 && !memcmp(hc, hc2, 32), "two profiles: the file that did not open is left as it was");
    uint64_t after[8];
    int na = led_ids(after, 8), stale = 0;
    for (int i = 0; i < na && i < 8; i++) stale += after[i] == ab[0] || after[i] == ab[1];
    CHECK(na == 1 && after[0] == bid && stale == 0, "two profiles: B's ledger no longer lists them (no trace in B)");
    sg_files_close();
    profile(2);
    file_hash(ab[0], ha2[0]);
    file_hash(ab[1], ha2[1]);
    CHECK(!memcmp(ha, ha2, sizeof(ha)), "two profiles: A's stored files are byte for byte as they were");
    sg_files_open();
    uint8_t *ab0 = NULL;
    size_t abl = 0;
    CHECK(!sg_files_recover_due() && all_items() == 2 && sg_files_load(ai1, sizeof(a1), &ab0, &abl) == 0 &&
              abl == sizeof(a1) && !memcmp(ab0, a1, abl),
          "two profiles: A's vault opens as it was");
    sg_files_free(ab0, abl);
    sg_files_close();
    profile(1);
}

/* the area's "Recovered" folder (by flag) itself, 0 when none */
static int recovered_folder(sg_area_t area, sg_files_node_t *f)
{
    sg_files_node_t top[32];
    int nt = sg_files_list(area, 0, top, 32);
    for (int i = 0; i < nt && i < 32; i++) {
        if (top[i].folder && (top[i].flags & SG_FILES_FOLDER_RECOVERED)) {
            *f = top[i];
            return 1;
        }
    }
    return 0;
}

/* Phone 24f: "Recovered" is a system folder: found by its flag, shown in the
 * UI's language, the stored name kept for older firmware */
static void test_recovered_name(void)
{
    char msg[200];
    profile(1);
    dir_clear();
    s_nnotes = 0;
    sg_files_set_recovered_name(NULL);
    CHECK(sg_files_open() == SG_FILES_OK, "system folder: a new index");
    static uint8_t d1[4000], d2[3000];
    randombytes_buf(d1, sizeof(d1));
    randombytes_buf(d2, sizeof(d2));
    memcpy(d1, "%PDF-1.4\n", 9);
    memcpy(d2, "%PDF-1.4\n", 9);
    uint32_t i1 = rcv(3, "s1", "Plan.pdf", d1, sizeof(d1), 0);
    sg_files_recover_t st;
    CHECK(i1 && sg_files_recover("Recovered", NULL, NULL, NULL, &st) == 0, "system folder: one file, the ledger written");
    /* as Phone 24e made it: lost, recovered in English (the stored name) */
    CHECK(sg_files_test_damage() == 0 && sg_files_recover("Recovered", NULL, NULL, NULL, &st) == 0 && st.recovered == 1,
          "system folder: a damaged index, the file back in \"Recovered\" (as a 24e image made it)");
    sg_files_node_t f, g;
    CHECK(recovered_folder(SG_AREA_DOCUMENTS, &f) && strcmp(f.name, "Recovered") == 0 &&
              f.flags == SG_FILES_FOLDER_RECOVERED,
          "system folder: no language name set: the stored name shows");
    /* the language: German, then English, then German again */
    sg_files_set_recovered_name("Wiederhergestellt");
    char path[128];
    sg_files_node_t v[4];
    int nv = sg_files_list(SG_AREA_DOCUMENTS, f.id, v, 4);
    CHECK(recovered_folder(SG_AREA_DOCUMENTS, &g) && g.id == f.id && strcmp(g.name, "Wiederhergestellt") == 0 &&
              sg_files_get(f.id, &g) == 0 && strcmp(g.name, "Wiederhergestellt") == 0 && nv == 1 &&
              sg_files_folder_path(v[0].id, path, sizeof(path)) == 0 && strcmp(path, "Wiederhergestellt") == 0,
          "system folder: DE: list, get and an item's path show \"Wiederhergestellt\"");
    sg_files_node_t r[4];
    int nr = sg_files_recent(r, 4);
    CHECK(nr >= 1 && sg_files_folder_path(r[0].id, path, sizeof(path)) == 0 && strcmp(path, "Wiederhergestellt") == 0,
          "system folder: DE: the recent list's path too");
    sg_files_set_recovered_name("Recovered");
    CHECK(sg_files_get(f.id, &g) == 0 && strcmp(g.name, "Recovered") == 0, "system folder: EN again: \"Recovered\"");
    sg_files_set_recovered_name("Wiederhergestellt");
    /* the order among own folders follows the shown name */
    uint32_t za = 0, ab = 0;
    CHECK(sg_files_folder_new(SG_AREA_DOCUMENTS, 0, "Zahlen", &za) == 0 &&
              sg_files_folder_new(SG_AREA_DOCUMENTS, 0, "Archiv", &ab) == 0,
          "system folder: two own folders beside it");
    sg_files_node_t top[8];
    int nt = sg_files_list(SG_AREA_DOCUMENTS, 0, top, 8);
    snprintf(msg, sizeof(msg), "system folder: own folders by shown name: %.30s, %.30s, %.30s", nt > 0 ? top[0].name : "",
             nt > 1 ? top[1].name : "", nt > 2 ? top[2].name : "");
    CHECK(nt == 3 && top[0].id == ab && top[1].id == f.id && top[2].id == za, msg);
    /* stored: the name it was made with (what an older firmware shows) */
    sg_files_close();
    sg_files_set_recovered_name(NULL);
    CHECK(sg_files_open() == 0 && sg_files_get(f.id, &g) == 0 && strcmp(g.name, "Recovered") == 0 &&
              g.flags == SG_FILES_FOLDER_RECOVERED,
          "system folder: the index keeps the stored name and the flag (an older firmware shows \"Recovered\")");
    sg_files_set_recovered_name("Wiederhergestellt");
    sg_files_node_t pf, pf0;
    /* found by its flag, never by its name: a second loss in German goes
     * into the same folder, the name given to recover() unused */
    uint32_t i2 = rcv(3, "s2", "Liste.pdf", d2, sizeof(d2), 0);
    CHECK(i2 && sg_files_test_damage() == 0 &&
              sg_files_recover("Wiederhergestellt", NULL, NULL, NULL, &st) == 0 && st.recovered == 2,
          "system folder: a second loss, both files back");
    int folders = 0;
    nt = sg_files_list(SG_AREA_DOCUMENTS, 0, top, 8);
    for (int i = 0; i < nt; i++) folders += top[i].folder && (top[i].flags & SG_FILES_FOLDER_RECOVERED);
    nv = recovered_folder(SG_AREA_DOCUMENTS, &g) ? sg_files_list(SG_AREA_DOCUMENTS, g.id, v, 4) : -1;
    /* the damage started a new index: the folder is new too, made with the German name */
    sg_files_set_recovered_name(NULL);
    sg_files_node_t raw;
    CHECK(folders == 1 && nv == 2 && sg_files_get(g.id, &raw) == 0 && strcmp(raw.name, "Wiederhergestellt") == 0,
          "system folder: one folder for both, stored with the language's name when it was made");
    sg_files_set_recovered_name("Recovered");
    CHECK(sg_files_get(g.id, &raw) == 0 && strcmp(raw.name, "Recovered") == 0,
          "system folder: made in German, shown in English");
    /* a folder of the user's with the same name is not the system folder */
    uint32_t own = 0;
    static uint8_t d3[2500];
    randombytes_buf(d3, sizeof(d3));
    uint32_t i3 = rcv(3, "s3", "Daten.bin", d3, sizeof(d3), 0);
    CHECK(i3 && sg_files_folder_new(SG_AREA_FILES, 0, "Recovered", &own) == 0 && sg_files_get(own, &raw) == 0 &&
              !(raw.flags & SG_FILES_FOLDER_RECOVERED),
          "system folder: an own folder called \"Recovered\" in Files");
    CHECK(sg_files_test_lose(8) == 3 && sg_files_recover("Recovered", NULL, NULL, NULL, &st) == 0 && st.recovered == 3 &&
              sg_files_count_in(own) == 0,
          "system folder: three files lost from the index and back, none into the own \"Recovered\"");
    int sys = 0, owns = 0;
    nt = sg_files_list(SG_AREA_FILES, 0, top, 8);
    for (int i = 0; i < nt; i++) {
        sys += top[i].folder && (top[i].flags & SG_FILES_FOLDER_RECOVERED);
        owns += top[i].folder && !top[i].flags;
    }
    CHECK(sys == 1 && owns == 1 && recovered_folder(SG_AREA_FILES, &pf0) && pf0.id != own &&
              sg_files_count_in(pf0.id) == 1,
          "system folder: Files has its own system folder beside the user's");
    /* rename: the user's name shows from then on, still the folder recovery uses */
    CHECK(recovered_folder(SG_AREA_DOCUMENTS, &g) && sg_files_rename(g.id, "Gerettet") == 0 &&
              sg_files_get(g.id, &raw) == 0 && strcmp(raw.name, "Gerettet") == 0 &&
              raw.flags == (SG_FILES_FOLDER_RECOVERED | SG_FILES_FOLDER_NAMED),
          "system folder: renamed: its own name shows (flag NAMED)");
    sg_files_set_recovered_name("Wiederhergestellt");
    CHECK(sg_files_get(g.id, &raw) == 0 && strcmp(raw.name, "Gerettet") == 0, "system folder: renamed: no language name");
    sg_files_close();
    CHECK(sg_files_open() == 0 && sg_files_get(g.id, &raw) == 0 && strcmp(raw.name, "Gerettet") == 0 &&
              raw.flags == (SG_FILES_FOLDER_RECOVERED | SG_FILES_FOLDER_NAMED),
          "system folder: the renamed state kept across a reopen");
    /* Phone 24f (Sascha): found by its flag, not its place: a moved folder is
     * used where it is; a new one at the top only when there is none */
    uint32_t shelf = 0;
    CHECK(sg_files_folder_new(SG_AREA_DOCUMENTS, 0, "Ablage", &shelf) == 0 && sg_files_move(g.id, shelf) == 0 &&
              sg_files_get(g.id, &raw) == 0 && raw.parent == shelf,
          "system folder: moved into an own folder");
    int before_in = sg_files_count_in(g.id);
    int lost = sg_files_test_lose(8);
    CHECK(lost >= 2 && sg_files_recover("Recovered", NULL, NULL, NULL, &st) == 0 && st.recovered == lost,
          "system folder: files lost after the move and back");
    sg_files_node_t pf_files;
    int docs_sys = 0, top_sys = 0;
    nt = sg_files_list(SG_AREA_DOCUMENTS, 0, top, 8);
    for (int i = 0; i < nt; i++) top_sys += top[i].folder && (top[i].flags & SG_FILES_FOLDER_RECOVERED);
    sg_files_node_t sub[8];
    int ns = sg_files_list(SG_AREA_DOCUMENTS, shelf, sub, 8);
    for (int i = 0; i < ns; i++) docs_sys += sub[i].folder && (sub[i].flags & SG_FILES_FOLDER_RECOVERED);
    snprintf(msg, sizeof(msg), "system folder: the moved one gets the lost documents back (%d of %d), no new one at the top (%d)",
             before_in, sg_files_count_in(g.id), top_sys);
    CHECK(top_sys == 0 && docs_sys == 1 && before_in == 2 && sg_files_count_in(g.id) == 2 &&
              sg_files_count_area(SG_AREA_DOCUMENTS) == 2 &&
              recovered_folder(SG_AREA_FILES, &pf_files),
          msg);
    sg_files_close();
    CHECK(sg_files_open() == 0 && sg_files_get(g.id, &raw) == 0 && raw.parent == shelf,
          "system folder: still in the own folder after a reopen");
    /* deleted: the next recovery makes a new one at the top */
    CHECK(sg_files_delete(g.id) == 0 && sg_files_count_area(SG_AREA_DOCUMENTS) == 0,
          "system folder: deleted with what was in it");
    uint32_t i4 = rcv(3, "s4", "Neu.pdf", d1, sizeof(d1), 0);
    CHECK(i4 && sg_files_test_lose(8) >= 1 && sg_files_recover("Recovered", NULL, NULL, NULL, &st) == 0 &&
              recovered_folder(SG_AREA_DOCUMENTS, &raw) && raw.parent == 0 && raw.id != g.id,
          "system folder: none left: a new one at the top");
    /* a copy: an own folder with the name shown now */
    sg_files_set_recovered_name("Wiederhergestellt");
    uint32_t cp = 0;
    CHECK(recovered_folder(SG_AREA_FILES, &pf) && strcmp(pf.name, "Wiederhergestellt") == 0 &&
              sg_files_copy(pf.id, 0, &cp) == 0 && sg_files_get(cp, &raw) == 0 && raw.flags == 0,
          "system folder: a copy is an own folder");
    sg_files_set_recovered_name("Recovered");
    CHECK(sg_files_get(cp, &raw) == 0 && strcmp(raw.name, "Wiederhergestellt") == 0,
          "system folder: the copy keeps the name it showed when copied");
    sg_files_set_recovered_name(NULL);
    sg_files_close();
}

/* ---------------------------------------------------------------------
 * Phone 34: deleting
 * ------------------------------------------------------------------- */

static uint8_t s_kept[5 * 4096], s_half[5 * 4096];
static char s_kept_path[300];
static void keep_half(void)
{
    FILE *f = fopen(s_kept_path, "rb");
    size_t got = f ? fread(s_half, 1, sizeof(s_half), f) : 0;
    if (f) fclose(f);
    if (got != sizeof(s_half)) memset(s_half, 0, sizeof(s_half));
}

/* block n of a stored file (n >= 1) with the file's own key and the
 * header h, the chain moved on by mac (the message before; NULL: not) */
static bool block_opens(uint64_t id, const uint8_t h[24], const uint8_t *before, size_t before_len, const uint8_t *blk)
{
    uint8_t key[32], pt[4096];
    unsigned long long pl = 0;
    unsigned char tag = 0;
    crypto_secretstream_xchacha20poly1305_state st;
    sg_profile_store_key(id, key);
    if (crypto_secretstream_xchacha20poly1305_init_pull(&st, h, key) != 0) return false;
    if (before && crypto_secretstream_xchacha20poly1305_pull(&st, pt, &pl, &tag, before, before_len, NULL, 0) != 0) {
        /* as far as someone gets who has the rest: the counter by hand */
        st.nonce[0]++;
    }
    return crypto_secretstream_xchacha20poly1305_pull(&st, pt, &pl, &tag, blk, 4096, NULL, 0) == 0;
}

static void test_destroy(void)
{
    dir_clear();
    s_open = true;
    s_nnotes = 0;
    profile(9);
    static uint8_t d[4 * 4096];
    randombytes_buf(d, sizeof(d));

    /* the store: only block 0 is destroyed, and without it nothing opens */
    uint64_t id = 0;
    CHECK(put_blob(d, sizeof(d), &id, 1000) == 0, "delete: a file of five blocks");
    blob_path(id, s_kept_path, sizeof(s_kept_path));
    FILE *f = fopen(s_kept_path, "rb");
    CHECK(f && fsize(s_kept_path) == sizeof(s_kept) && fread(s_kept, 1, sizeof(s_kept), f) == sizeof(s_kept),
          "delete: its blocks kept");
    fclose(f);
    sg_store_test_destroyed = keep_half;
    CHECK(sg_store_delete(id) == 0 && fsize(s_kept_path) == -1, "delete: removed");
    sg_store_test_destroyed = NULL;
    int same0 = 0;
    for (int i = 0; i < 4096; i++) same0 += s_kept[i] == s_half[i];
    CHECK(same0 < 64 && memcmp(s_kept + 4096, s_half + 4096, sizeof(s_kept) - 4096) == 0,
          "delete: block 0 random before the file goes, the others as they were");
    f = fopen(s_kept_path, "wb");
    fwrite(s_half, 1, sizeof(s_half), f);
    fclose(f);
    uint8_t *b = NULL;
    size_t bl = 0;
    CHECK(sg_store_load(id, sizeof(d), &b, &bl) != 0 && !b, "delete: what is left does not open from the start");
    bool any = false;
    for (int n = 1; n < 5; n++) {
        const uint8_t *blk = s_half + n * 4096;
        any |= block_opens(id, s_half, NULL, 0, blk) || block_opens(id, s_half, s_half + 24, 4096 - 24, blk);
        if (n > 1) any |= block_opens(id, s_half, s_half + (n - 1) * 4096, 4096, blk);
    }
    CHECK(!any, "delete: nor any later block, with the file's own key");
    CHECK(block_opens(id, s_kept, s_kept + 24, 4096 - 24, s_kept + 4096),
          "delete: the same block opens with the old block 0 (the test can tell)");
    CHECK(sg_store_delete(id) == 0 && dir_files(NULL, NULL) == 0, "delete: the rest removed");
}

/* a power cut with block 0 of the s_cut_at-th file destroyed and the file
 * not yet removed: the card as it is then */
static int s_cut_at, s_destroyed;
static void cut_here(void)
{
    s_destroyed++;
    if (s_cut_at && --s_cut_at == 0) snapshot();
}

/* every item listed opens and is whole; how many, -1 when one does not */
static int items_whole(void)
{
    int n = 0;
    for (int a = 0; a < SG_AREA_COUNT; a++) {
        if (a == SG_AREA_NOTES) continue;
        sg_files_node_t v[64], w[64];
        int nt = sg_files_list((sg_area_t)a, 0, v, 64);
        for (int i = 0; i < nt && i < 64; i++) {
            int nk = v[i].folder ? sg_files_list((sg_area_t)a, v[i].id, w, 64) : 1;
            for (int k = 0; k < nk && k < 64; k++) {
                const sg_files_node_t *x = v[i].folder ? &w[k] : &v[i];
                uint8_t *b = NULL;
                size_t bl = 0;
                if (sg_files_load(x->id, 1024 * 1024, &b, &bl) != 0 || bl != x->size) return -1;
                sg_files_free(b, bl);
                n++;
            }
        }
    }
    return n;
}

static int reopen(void)
{
    sg_files_close();
    return sg_files_open();
}

/* N files of slot's contact, auto copy on: all in its folder of Files */
static uint32_t fill_folder(int slot, int n, const uint8_t *d, size_t len)
{
    uint32_t folder = 0;
    for (int i = 0; i < n; i++) {
        char mid[16], name[24];
        snprintf(mid, sizeof(mid), "d%d_%d", slot, i);
        snprintf(name, sizeof(name), "File %d.dat", i);
        uint32_t it = rcv(slot, mid, name, d, len, 0);
        sg_files_node_t nd;
        if (!it || sg_files_get(it, &nd) != 0) return 0;
        folder = nd.parent;
    }
    return folder;
}

static void chats_gone(int slot, int n)
{
    for (int i = 0; i < n; i++) {
        char mid[16];
        snprintf(mid, sizeof(mid), "d%d_%d", slot, i);
        sg_files_chat_remove(slot, mid);
    }
}

static void test_delete(void)
{
    char msg[160];
    static uint8_t d[4 * 4096];
    randombytes_buf(d, sizeof(d));

    /* a folder, a lock in the middle */
    enum { N = 12 };
    CHECK(sg_files_open() == 0, "delete: a new index");
    uint32_t fo = fill_folder(2, N, d, 5000);
    chats_gone(2, N);                       /* the vault holds the only reference now */
    int full = dir_files(NULL, NULL);
    CHECK(fo && items_whole() == N && sg_files_count_in(fo) == N, "delete: a folder of 12 files");
    s_stop_at = 5;
    int rc = sg_files_delete(fo);
    int left = sg_files_count_in(fo);
    snprintf(msg, sizeof(msg), "delete: a lock in the middle of the folder: %d of 12 left, each listed and whole", left);
    CHECK(rc == SG_FILES_ERR_CANCELLED && left > 0 && left < N && items_whole() == left, msg);
    CHECK(sg_files_delete(fo) == SG_FILES_ERR_CANCELLED && sg_files_count_in(fo) == left,
          "delete: and none starts while the lock runs");
    s_stop_at = -1;
    int gone_f = full - dir_files(NULL, NULL);
    CHECK(gone_f == N - left, "delete: each one that is not listed is off the card");
    CHECK(reopen() == 0 && sg_files_count_in(fo) == left && items_whole() == left &&
              dir_files(NULL, NULL) == full - (N - left),
          "delete: after the unlock the same ones, no file without an entry");
    CHECK(sg_files_delete(fo) == 0 && items_whole() == 0 && dir_files(NULL, NULL) == full - N,
          "delete: the rest goes the second time");

    /* a power cut at every file of a folder */
    bool ok_cut = true;
    for (int at = 1; at <= 6; at++) {
        uint32_t fc = fill_folder(3, 6, d, 5000);
        chats_gone(3, 6);
        s_cut_at = at;
        sg_store_test_destroyed = cut_here;
        ok_cut &= fc && sg_files_delete(fc) == 0;
        sg_store_test_destroyed = NULL;
        sg_files_close();
        restore();
        ok_cut &= sg_files_open() == 0 && items_whole() >= 0;
        int files_l = dir_files(NULL, NULL), items_l = items_whole();
        ok_cut &= reopen() == 0 && dir_files(NULL, NULL) == files_l && items_whole() == items_l;
        sg_files_node_t nd;
        if (sg_files_get(fc, &nd) == 0) ok_cut &= sg_files_delete(fc) == 0;
        ok_cut &= items_whole() == 0 && dir_files(NULL, NULL) == full - N;
        sg_files_contact_gone(3, "x");
    }
    CHECK(ok_cut, "delete: a power cut between destroyed and removed, at each of six files: the index opens, "
                  "nothing half, the folder can be deleted");

    /* one item, its chat's reference, the whole contact: the same cut */
    bool ok1 = true;
    for (int kind = 0; kind < 3; kind++) {
        uint32_t it = rcv(4, "one", "One.dat", d, 9000, 0);
        if (kind == 0) sg_files_chat_remove(4, "one");
        else sg_files_delete(it);
        int base = dir_files(NULL, NULL);
        s_cut_at = 1;
        sg_store_test_destroyed = cut_here;
        if (kind == 0) ok1 &= sg_files_delete(it) == 0;
        else if (kind == 1) ok1 &= sg_files_chat_remove(4, "one") == 0;
        else sg_files_contact_gone(4, "x");
        sg_store_test_destroyed = NULL;
        ok1 &= s_cut_at == 0 && dir_files(NULL, NULL) == base - 1;
        sg_files_close();
        restore();
        sg_files_chat_t ci;
        ok1 &= dir_files(NULL, NULL) >= base && reopen() == 0 && items_whole() == 0 && dir_files(NULL, NULL) == base - 1;
        ok1 &= sg_files_chat_get(4, "one", &ci) != 0 || ci.state == SG_FILES_CHAT_REMOVED;
        sg_files_contact_gone(4, "x");
    }
    CHECK(ok1, "delete: the cut for one item, a chat's file, a contact: gone after the next open, no file left");

    /* a lock while a contact goes: its files are finished at the next open,
     * also when that is locked again at once */
    fill_folder(5, 6, d, 5000);
    sg_files_node_t top[8];
    int nt = sg_files_list(SG_AREA_FILES, 0, top, 8);
    for (int i = 0; i < nt; i++) sg_files_delete(top[i].id);
    int base = dir_files(NULL, NULL);
    s_stop_at = 2;
    sg_files_contact_gone(5, "x");
    int mid_l = dir_files(NULL, NULL);
    s_stop_at = 3;                          /* the two gone already are asked for again */
    int r1 = reopen(), mid2 = dir_files(NULL, NULL);
    s_stop_at = -1;
    int r2 = reopen(), end_l = dir_files(NULL, NULL);
    snprintf(msg, sizeof(msg), "delete: a contact with six files, two locks: %d, %d, %d, %d files on the card", base,
             mid_l, mid2, end_l);
    CHECK(r1 == 0 && r2 == 0 && mid_l == base - 2 && mid2 == base - 3 && end_l == base - 6 && items_whole() == 0, msg);

    /* a copy keeps the file; a video's preview kept for the vault goes too */
    uint32_t fx = fill_folder(6, 3, d, 5000), side = 0, cp = 0;
    chats_gone(6, 3);
    sg_files_node_t kids[8];
    CHECK(sg_files_folder_new(SG_AREA_FILES, 0, "Side", &side) == 0 && sg_files_list(SG_AREA_FILES, fx, kids, 8) == 3 &&
              sg_files_copy(kids[0].id, side, &cp) == 0 && sg_files_delete(fx) == 0 && items_whole() == 1 &&
              sg_files_delete(side) == 0 && items_whole() == 0,
          "delete: a folder whose file has a copy elsewhere: the copy stays whole, then goes");
    uint32_t v1 = 0;
    offer(7, "vid", SG_XFTP_KIND_VIDEO, "Clip.mp4", 6000);
    download(7, "vid", "Vera", d, 6000, false);
    sg_files_chat_t ci;
    if (sg_files_chat_get(7, "vid", &ci) == 0) v1 = ci.item;
    sg_files_node_t vn;
    sg_files_chat_remove(7, "vid");
    int pre = dir_files(NULL, NULL);
    CHECK(v1 && sg_files_get(v1, &vn) == 0 && sg_files_delete(vn.parent) == 0 && dir_files(NULL, NULL) == pre - 2,
          "delete: a folder with a video: its file and the preview kept for it");

    /* a disappearing message, a lock on its way: asked again later */
    uint32_t t1 = rcv(8, "tim", "Timed.dat", d, 5000, 30);
    s_stop_at = 0;
    CHECK(t1 && sg_files_chat_expire(8, "tim") == SG_FILES_ERR_CANCELLED && items_whole() == 1 &&
              sg_files_chat_get(8, "tim", &ci) == 0 && ci.state == SG_FILES_CHAT_STORED,
          "delete: a disappearing message's file, a lock: all of it still there");
    s_stop_at = -1;
    CHECK(sg_files_chat_expire(8, "tim") == 0 && items_whole() == 0, "delete: and gone the next time");
    sg_files_close();
    dir_clear();
}

int main(void)
{
    if (sodium_init() < 0) return 1;
    mkdir(SG_STORE_DIR);
    test_store();
    test_files();
    test_grow();
    test_send();
    test_names();
    test_recover();
    test_recovered_name();
    test_destroy();
    test_delete();
    printf("%d ok, %d failed\n", s_ok, s_fail);
    return s_fail ? 1 : 0;
}
