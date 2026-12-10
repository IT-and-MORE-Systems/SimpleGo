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
#include "sg_entropy.h"
#include "sg_profile_keys.h"

#include <dirent.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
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
    long bytes = 0;
    bool aligned = false;
    int nf = dir_files(&bytes, &aligned);
    CHECK(nf == 3 && aligned, "files: one stored file for chat and vault (index, preview, picture), all 4 KB blocks");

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

int main(void)
{
    if (sodium_init() < 0) return 1;
    mkdir(SG_STORE_DIR);
    test_store();
    test_files();
    printf("%d ok, %d failed\n", s_ok, s_fail);
    return s_fail ? 1 : 0;
}
