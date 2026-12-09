/**
 * SimpleGo - sg_vault.c
 * The vault's notes (sg_vault.h)
 *
 * Index: record "vlt_idx" of the open profile, a count and the note ids.
 * Note file: logical name "note_XXXXXXXX.bin" (the id), keyed 8.3 name in
 * SG_PROFILE_DATA_DIR, content sealed under the profile's file key:
 *   version (1) | edited (int64 LE) | title length (u16 LE) | title |
 *   text length (u16 LE) | text
 * A new note's id goes into the index before its file is written, so the
 * cleanup after an erase (sg_profile.c) never takes it for a stranger's.
 *
 * Copyright (C) 2026 Sascha Dämgen, IT & MORE Systems
 * SPDX-License-Identifier: AGPL-3.0
 */
#include "sg_vault.h"
#include "sg_files.h"
#include "sg_profile.h"
#include "sg_profile_keys.h"
#include "smp_storage.h"
#include "core_platform.h"
#include "sg_entropy.h"

#include <string.h>
#include <stdio.h>
#include <stdlib.h>
#include <time.h>
#include <sys/stat.h>
#include "esp_log.h"
#include "nvs.h"
#include "sodium.h"

static const char *TAG = "SG_VAULT";

#define IDX_REC     "vlt_idx"
#define NOTE_VER    1

typedef struct {
    uint16_t count;
    uint32_t id[SG_VAULT_MAX_NOTES];
} vault_idx_t;

bool sg_vault_available(void)
{
    return sg_profile_is_open() && smp_storage_sd_available();
}

static bool idx_load(vault_idx_t *x)
{
    memset(x, 0, sizeof(*x));
    size_t len = 0;
    esp_err_t err = smp_storage_load_blob(IDX_REC, x, sizeof(*x), &len);
    if (err == ESP_ERR_NVS_NOT_FOUND) return true;
    if (err != ESP_OK || len < sizeof(uint16_t) || x->count > SG_VAULT_MAX_NOTES) {
        memset(x, 0, sizeof(*x));
        return err == ESP_ERR_NVS_NOT_FOUND;
    }
    return true;
}

static bool idx_save(const vault_idx_t *x)
{
    size_t len = offsetof(vault_idx_t, id) + (size_t)x->count * sizeof(uint32_t);
    if (x->count == 0) {
        smp_storage_delete(IDX_REC);
        return true;
    }
    return smp_storage_save_blob_sync(IDX_REC, x, len) == ESP_OK;
}

static bool note_path(uint32_t id, char *path, size_t cap, char n83[13])
{
    char logical[24];
    snprintf(logical, sizeof(logical), "note_%08lx.bin", (unsigned long)id);
    if (!sg_profile_file_name(logical, n83)) return false;
    snprintf(path, cap, "%s/%s", SG_PROFILE_DATA_DIR, n83);
    return true;
}

int sg_vault_own_files(char (*out)[13], int cap)
{
    vault_idx_t *x = malloc(sizeof(*x));
    if (!x) return 0;
    int n = 0;
    if (idx_load(x)) {
        for (int i = 0; i < x->count && n < cap; i++) {
            char path[64];
            if (note_path(x->id[i], path, sizeof(path), out[n])) n++;
        }
    }
    free(x);
    return n;
}

/* The whole sealed file into a new buffer, opened; returns the plaintext
 * length or -1 */
static int note_load(uint32_t id, uint8_t **pt_out)
{
    char path[64], n83[13];
    *pt_out = NULL;
    if (!note_path(id, path, sizeof(path), n83)) return -1;
    if (!sg_platform_storage_lock(3000)) return -1;
    FILE *f = fopen(path, "rb");
    uint8_t *raw = NULL;
    long size = -1;
    if (f) {
        fseek(f, 0, SEEK_END);
        size = ftell(f);
        fseek(f, 0, SEEK_SET);
        if (size > SG_SEAL_OVERHEAD && size < 16384) {
            raw = malloc((size_t)size);
            if (raw && fread(raw, 1, (size_t)size, f) != (size_t)size) {
                free(raw);
                raw = NULL;
            }
        }
        fclose(f);
    }
    sg_platform_storage_unlock();
    if (!raw) return -1;
    size_t pt_len = (size_t)size - SG_SEAL_OVERHEAD;
    uint8_t *pt = malloc(pt_len + 1);
    int rc = -1;
    if (pt && sg_profile_file_open(n83, raw, (size_t)size, pt) == 0) {
        pt[pt_len] = 0;
        *pt_out = pt;
        rc = (int)pt_len;
    } else if (pt) {
        free(pt);
    }
    free(raw);
    return rc;
}

/* Parse a note's plaintext: pointers into pt */
static bool note_parse(const uint8_t *pt, int len, int64_t *edited, const char **title, size_t *title_len,
                       const char **text, size_t *text_len)
{
    if (len < 1 + 8 + 2 + 2 || pt[0] != NOTE_VER) return false;
    int64_t t = 0;
    for (int i = 7; i >= 0; i--) t = (t << 8) | pt[1 + i];
    size_t p = 9;
    size_t tl = (size_t)pt[p] | ((size_t)pt[p + 1] << 8);
    p += 2;
    if (p + tl + 2 > (size_t)len) return false;
    const char *ti = (const char *)&pt[p];
    p += tl;
    size_t xl = (size_t)pt[p] | ((size_t)pt[p + 1] << 8);
    p += 2;
    if (p + xl > (size_t)len) return false;
    *edited = t;
    *title = ti;
    *title_len = tl;
    *text = (const char *)&pt[p];
    *text_len = xl;
    return true;
}

static void copy_str(char *dst, size_t cap, const char *src, size_t len)
{
    if (!cap) return;
    if (len > cap - 1) {
        len = cap - 1;
        while (len > 0 && ((uint8_t)src[len] & 0xC0) == 0x80) len--;   /* whole characters */
    }
    memcpy(dst, src, len);
    dst[len] = '\0';
}

int sg_vault_read(uint32_t id, char *title, size_t title_cap, char *text, size_t text_cap, int64_t *edited)
{
    if (!sg_vault_available()) return -1;
    uint8_t *pt = NULL;
    int len = note_load(id, &pt);
    if (len < 0) return -1;
    const char *ti, *tx;
    size_t tl, xl;
    int64_t t;
    int rc = -1;
    if (note_parse(pt, len, &t, &ti, &tl, &tx, &xl)) {
        if (title) copy_str(title, title_cap, ti, tl);
        if (text) copy_str(text, text_cap, tx, xl);
        if (edited) *edited = t;
        rc = 0;
    }
    sodium_memzero(pt, (size_t)len);
    free(pt);
    return rc;
}

static int cmp_edited(const void *a, const void *b)
{
    const sg_note_info_t *x = a, *y = b;
    return (x->edited < y->edited) - (x->edited > y->edited);
}

int sg_vault_list(sg_note_info_t *out, int cap)
{
    if (!sg_vault_available()) return -1;
    vault_idx_t *x = malloc(sizeof(*x));
    if (!x) return -1;
    int n = 0;
    if (idx_load(x)) {
        for (int i = 0; i < x->count && n < cap; i++) {
            uint8_t *pt = NULL;
            int len = note_load(x->id[i], &pt);
            if (len < 0) continue;
            const char *ti, *tx;
            size_t tl, xl;
            int64_t t;
            if (note_parse(pt, len, &t, &ti, &tl, &tx, &xl)) {
                sg_note_info_t *o = &out[n++];
                o->id = x->id[i];
                o->edited = t;
                copy_str(o->title, sizeof(o->title), ti, tl);
                /* the preview: the first line of the text */
                size_t line = 0;
                while (line < xl && tx[line] != '\n') line++;
                copy_str(o->preview, sizeof(o->preview), tx, line);
            }
            sodium_memzero(pt, (size_t)len);
            free(pt);
        }
    }
    free(x);
    qsort(out, (size_t)n, sizeof(*out), cmp_edited);
    return n;
}

static int note_store(uint32_t id, const char *title, const char *text)
{
    size_t tl = strnlen(title, SG_NOTE_TITLE_MAX - 1);
    size_t xl = strnlen(text, SG_NOTE_TEXT_MAX - 1);
    size_t len = 1 + 8 + 2 + tl + 2 + xl;
    uint8_t *pt = malloc(len);
    uint8_t *sealed = malloc(len + SG_SEAL_OVERHEAD);
    char path[64], n83[13];
    int rc = -1;
    if (pt && sealed && note_path(id, path, sizeof(path), n83)) {
        int64_t now = (int64_t)time(NULL);
        size_t p = 0;
        pt[p++] = NOTE_VER;
        for (int i = 0; i < 8; i++) pt[p++] = (uint8_t)(now >> (8 * i));
        pt[p++] = (uint8_t)tl;
        pt[p++] = (uint8_t)(tl >> 8);
        memcpy(&pt[p], title, tl);
        p += tl;
        pt[p++] = (uint8_t)xl;
        pt[p++] = (uint8_t)(xl >> 8);
        memcpy(&pt[p], text, xl);
        if (sg_profile_file_seal(n83, pt, len, sealed) == 0 && sg_platform_storage_lock(3000)) {
            mkdir(SG_PROFILE_DATA_DIR, 0755);
            FILE *f = fopen(path, "wb");
            if (f) {
                if (fwrite(sealed, 1, len + SG_SEAL_OVERHEAD, f) == len + SG_SEAL_OVERHEAD) rc = 0;
                fclose(f);
            }
            sg_platform_storage_unlock();
        }
    }
    if (pt) {
        sodium_memzero(pt, len);
        free(pt);
    }
    free(sealed);
    return rc;
}

int sg_vault_write(uint32_t *id, const char *title, const char *text)
{
    if (!id || !title || !text || !sg_vault_available()) return -1;
    vault_idx_t *x = malloc(sizeof(*x));
    if (!x) return -1;
    int rc = -1;
    if (idx_load(x)) {
        if (*id == 0) {
            if (x->count >= SG_VAULT_MAX_NOTES) goto out;
            uint32_t nid = 0;
            bool unique;
            do {
                if (sg_entropy_fill(&nid, sizeof(nid)) != SG_ENTROPY_OK) goto out;
                unique = nid != 0;
                for (int i = 0; unique && i < x->count; i++) unique = x->id[i] != nid;
            } while (!unique);
            x->id[x->count++] = nid;
            if (!idx_save(x)) goto out;
            *id = nid;
        }
        rc = note_store(*id, title, text);
        if (rc == 0) ESP_LOGI(TAG, "note saved");
#if CONFIG_SIMPLEGO_FILES
        /* its item in the vault's Notes (a new note at the top) */
        if (rc == 0) sg_files_note_put(*id, title, (int64_t)time(NULL), 0);
#endif
    }
out:
    free(x);
    return rc;
}

int sg_vault_delete(uint32_t id)
{
    if (!sg_vault_available()) return -1;
    vault_idx_t *x = malloc(sizeof(*x));
    if (!x) return -1;
    int rc = -1;
    if (idx_load(x)) {
        char path[64], n83[13];
        if (note_path(id, path, sizeof(path), n83) && sg_platform_storage_lock(3000)) {
            struct stat st;
            if (stat(path, &st) == 0) {
                FILE *f = fopen(path, "r+b");
                if (f) {
                    uint8_t junk[256];
                    for (off_t o = 0; o < st.st_size; o += sizeof(junk)) {
                        randombytes_buf(junk, sizeof(junk));
                        size_t w = (size_t)(st.st_size - o) < sizeof(junk) ? (size_t)(st.st_size - o) : sizeof(junk);
                        fwrite(junk, 1, w, f);
                    }
                    fclose(f);
                }
                remove(path);
            }
            sg_platform_storage_unlock();
        }
        int j = 0;
        for (int i = 0; i < x->count; i++) {
            if (x->id[i] != id) x->id[j++] = x->id[i];
        }
        x->count = (uint16_t)j;
        rc = idx_save(x) ? 0 : -1;
        if (rc == 0) ESP_LOGI(TAG, "note deleted");
#if CONFIG_SIMPLEGO_FILES
        if (rc == 0) sg_files_note_gone(id);
#endif
    }
    free(x);
    return rc;
}
