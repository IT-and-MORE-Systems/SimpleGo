/**
 * SimpleGo - ui_files.c
 * Pictures, files and voice messages in the conversation (Phone 18)
 *
 *  ConvPicture   a received picture: the preview of the message at once,
 *                the ring with the cancel cross and "0.4 of 1.2 MB" while
 *                it loads, then the picture (300 x 200, cover)
 *  ConvFiles     a file or voice message: icon, name, type, size, time,
 *                the ring with the percentage while it loads; "In the
 *                vault: Area / Contact" once it is filed
 *  PictureViewer the picture full screen (480 x 800, fit), with the
 *                contact, the day and the caption
 *
 * What a file does comes from p4_files.h; the bubbles follow it: the
 * conversation calls ui_files_tick() ten times a second, which redraws a
 * bubble only when its file changed. Pictures are decoded on the file
 * service's task in the shared block; a bubble holds its picture while
 * it exists (the rows on screen), the viewer its own.
 *
 * Copyright (C) 2026 Sascha Dämgen, IT & MORE Systems
 * SPDX-License-Identifier: AGPL-3.0
 */
#include "ui_screens.h"
#include "ui_menu.h"
#include "ui_msg_menu.h"
#include "ui_spaces.h"
#include "ui_apps.h"
#include "widgets/ui_emoji.h"
#include "widgets/ui_bcache.h"
#include "ui_preview.h"
#include "p4_files.h"
#include "sg_files.h"
#include "sg_ftype.h"
#include "sg_outfile.h"
#include "p4_send.h"
#include "p4_board.h"
#include "ui_big.h"
#include "ui_bubbles.h"
#include "driver/ppa.h"
#include "esp_cache.h"
#include "ui_main.h"
#include <math.h>
#include <stdlib.h>

#include <string.h>
#include <stdio.h>
#include <ctype.h>
#include "sodium.h"
#include "esp_log.h"
#include "esp_timer.h"

#define PIC_W           P4_PIC_BUBBLE_W
#define PIC_H           P4_PIC_BUBBLE_H
#define FILE_W          300     /* Phone 24: the chip; the cell adds its 14 u each side */
#define RING_PIC        64
#define RING_FILE       52
#define ID_MAX          (SG_XFTP_MSGID_MAX + 1)

typedef struct fb fb_t;
struct fb {
    fb_t *next;                 /* the live bubbles */
    lv_obj_t *list, *b;
    int8_t slot;
    char id[ID_MAX];
    char contact[40];
    char caption[SG_INFO_CAPTION_MAX];
    ui_rich_cfg_t rich;         /* Phone 19j: the caption's secrets and links */
    int64_t ts;
    sg_info_kind_t rec_kind;    /* from the record (before the core knows it) */
    uint64_t rec_size;
    char rec_name[SG_INFO_NAME_MAX];
    char rec_sent;              /* Phone 24d: a sent file's send record (SG_INFO_SENT_*), NONE: not recorded */
    uint8_t rec_sent_mark;      /* the mark of the copy that went */
    /* what is drawn */
    p4_file_t f;
    bool known;
    int pic, prev;              /* picture handles: the file, the preview */
    p4_pic_state_t pic_st, prev_st;
    lv_obj_t *img, *arc, *chip, *pct, *sub;
    lv_obj_t *dl, *vl;          /* Phone 24c: the download state's line, the Vault path's line (a tap opens it) */
    sg_files_node_t vn;         /* the file's node in the Vault as of the last draw (one lookup per draw) */
    bool vok;                   /* vn is a stored file */
    bool vdirty;                /* the Vault's side changed since it was drawn */
    uint32_t vsig;              /* the Vault's side of it as drawn (mark, place), 0: not in the Vault */
    lv_obj_t *ringc, *plate;    /* a picture's own targets: cancel, Load */
    bool parked;                /* far out of view: its pictures given back */
    /* Phone 18f: a file the device sends */
    bool out;
    bool outjob;                /* Phone 24d: still being sent (the outgoing queue has it) */
    bool wasjob;                /* it was, in this bubble's life: its record comes with the next batch */
    bool onion;                 /* its file server only over Tor: the amber note */
    lv_obj_t *note;             /* that note, under the bubble */
    char status[24];            /* "sent", "delivered" (the chat line's) */
};

static fb_t *s_live;
static uint32_t s_gen;
static bool s_deferred;         /* a pressed bubble waits to be drawn again */

static void fb_draw(fb_t *f);

/* ======================================================================
 * small pieces
 * ====================================================================*/

static bool is_picture(const fb_t *f)
{
    return f->known ? f->f.kind == SG_XFTP_KIND_IMAGE : f->rec_kind == SG_INFO_KIND_PICTURE;
}

static bool is_voice(const fb_t *f)
{
    return f->known ? f->f.kind == SG_XFTP_KIND_VOICE : f->rec_kind == SG_INFO_KIND_VOICE;
}

/* "PDF" from "Contract.pdf"; the kind's word without an extension */
static void type_of(const char *name, char *out, size_t cap)
{
    const char *dot = strrchr(name, '.');
    if (!dot || !dot[1] || strlen(dot + 1) > 5) {
        snprintf(out, cap, "%s", ui_str(S_FILE_FILE));
        return;
    }
    size_t n = 0;
    for (const char *s = dot + 1; *s && n + 1 < cap; s++) out[n++] = (char)toupper((unsigned char)*s);
    out[n] = '\0';
}

void ui_file_type(const char *name, char *out, size_t cap)
{
    type_of(name ? name : "", out, cap);
}

static void duration_text(int32_t s, char *out, size_t cap)
{
    if (s < 0) s = 0;
    snprintf(out, cap, "%ld:%02ld", (long)(s / 60), (long)(s % 60));
}

static lv_obj_t *pill(lv_obj_t *parent, uint32_t bg, lv_opa_t opa)
{
    lv_obj_t *o = ui_box(parent);
    lv_obj_set_size(o, LV_SIZE_CONTENT, LV_SIZE_CONTENT);
    lv_obj_set_style_radius(o, UI_RADIUS_PILL, 0);
    lv_obj_set_style_bg_color(o, UI_COL(bg), 0);
    lv_obj_set_style_bg_opa(o, opa, 0);
    return o;
}

/* the gold Load plate (44 px) */
static lv_obj_t *load_plate(lv_obj_t *parent, const char *text)
{
    lv_obj_t *p = pill(parent, UI_C_ACC, LV_OPA_COVER);
    lv_obj_set_height(p, 44);
    lv_obj_set_style_pad_hor(p, 22, 0);
    lv_obj_t *l = ui_label(p, UI_F_LABEL, UI_C_ON_GOLD, 20, text);
    lv_obj_center(l);
    return p;
}

/* a ring: track and progress (0..1000) */
static lv_obj_t *ring(lv_obj_t *parent, int d, int w, uint32_t track, lv_opa_t track_opa, bool round)
{
    lv_obj_t *a = lv_arc_create(parent);
    lv_obj_remove_style_all(a);
    lv_obj_set_size(a, d, d);
    lv_arc_set_rotation(a, 270);
    lv_arc_set_bg_angles(a, 0, 360);
    lv_arc_set_range(a, 0, 1000);
    lv_arc_set_value(a, 0);
    lv_obj_set_style_arc_width(a, w, LV_PART_MAIN);
    lv_obj_set_style_arc_color(a, UI_COL(track), LV_PART_MAIN);
    lv_obj_set_style_arc_opa(a, track_opa, LV_PART_MAIN);
    lv_obj_set_style_arc_rounded(a, false, LV_PART_MAIN);
    lv_obj_set_style_arc_width(a, w, LV_PART_INDICATOR);
    lv_obj_set_style_arc_color(a, UI_COL(UI_C_ACC), LV_PART_INDICATOR);
    lv_obj_set_style_arc_rounded(a, round, LV_PART_INDICATOR);
    lv_obj_set_clickable(a, false);
    return a;
}

static int32_t permille(const p4_file_t *f)
{
    if (!f->size) return 0;
    uint64_t v = f->done * 1000 / f->size;
    return v > 1000 ? 1000 : (int32_t)v;
}

/* ======================================================================
 * Phone 24c: the file's info lines (type and size, metadata, Vault path,
 * download state), in the chip's detail style: Space Grotesk 11
 * ====================================================================*/

#define C_DETAIL        0x9C9CA3
#define C_MK_LOC        0xF2645A
#define C_MK_META       0xF2A23A
#define C_DL_FAIL       0xE8857B

static int32_t txt_w(const char *t, const lv_font_t *font)
{
    lv_point_t sz;
    lv_text_get_size(&sz, t, font, 0, 0, LV_COORD_MAX, LV_TEXT_FLAG_NONE);
    return sz.x;
}

static size_t u8_next(const char *s, size_t i)
{
    i++;
    while (s[i] && ((unsigned char)s[i] & 0xC0) == 0x80) i++;
    return i;
}

/* A text that fits maxw: a long one loses its middle ("Contract_fi…2024.pdf"),
 * its end (the extension) stays. */
static void fit_middle(const char *src, const lv_font_t *font, int32_t maxw, char *out, size_t cap)
{
    snprintf(out, cap, "%s", src);
    if (txt_w(out, font) <= maxw) return;
    size_t n = strlen(out);
    if (n + 4 > cap) return;
    /* the tail: the extension and three characters before it */
    size_t ts = n;
    const char *dot = strrchr(out, '.');
    size_t ext = (dot && n - (size_t)(dot - out) <= 6) ? n - (size_t)(dot - out) : 0;
    size_t keep = ext + 3;
    while (ts > 0 && keep > 0) {
        do ts--; while (ts > 0 && ((unsigned char)out[ts] & 0xC0) == 0x80);
        keep--;
    }
    size_t half = n / 2;
    while (half > 0 && ((unsigned char)out[half] & 0xC0) == 0x80) half--;
    if (ts < half) ts = half;
    char tail[48];
    for (;;) {
        snprintf(tail, sizeof(tail), "%s", out + ts);
        size_t he = 0;
        char buf[SG_FILES_NAME_MAX + 8];
        size_t last_ok = 0;
        bool any = false;
        while (he <= ts) {
            if (he + strlen(tail) + 4 >= sizeof(buf)) break;
            memcpy(buf, out, he);
            memcpy(buf + he, "\xE2\x80\xA6", 3);
            strcpy(buf + he + 3, tail);
            if (txt_w(buf, font) > maxw) break;
            last_ok = he;
            any = true;
            if (he == ts) break;
            he = u8_next(out, he);
        }
        if (any || ts >= n) {
            memcpy(buf, out, last_ok);
            memcpy(buf + last_ok, "\xE2\x80\xA6", 3);
            strcpy(buf + last_ok + 3, tail);
            snprintf(out, cap, "%s", buf);
            return;
        }
        ts = u8_next(out, ts);          /* not even the ellipsis and the tail: the tail shrinks */
    }
}

void ui_file_name_fit(const char *name, const lv_font_t *font, int32_t maxw, char *out, size_t cap)
{
    fit_middle(name ? name : "", font, maxw, out, cap);
}

static lv_obj_t *info_label(lv_obj_t *parent, const char *text, uint32_t color)
{
    lv_obj_t *l = ui_label(parent, &ui_font_sg_500_11, color, 0, text);
    lv_obj_set_width(l, lv_pct(100));
    lv_label_set_long_mode(l, LV_LABEL_LONG_MODE_CLIP);
    return l;
}

/* a stored file's Vault side: 0 not in the Vault, else a number that changes with its mark and place */
static uint32_t node_sig(const sg_files_node_t *n)
{
    return 1u + n->mark * 31u + n->area * 131u + n->parent * 2654435761u;
}

static uint32_t vault_sig(uint32_t item)
{
    sg_files_node_t n;
    if (!item || sg_files_get(item, &n) != SG_FILES_OK || n.folder) return 0;
    return node_sig(&n);
}

/* one look into the Vault per draw (its lock may be held by a task that reads the card) */
static void vault_fetch(fb_t *f)
{
    f->vok = f->f.item && sg_files_get(f->f.item, &f->vn) == SG_FILES_OK && !f->vn.folder;
    f->vsig = f->vok ? node_sig(&f->vn) : 0;
    f->vdirty = false;
}

/* a tap on the Vault line: the folder the file lies in */
static void vault_open(lv_event_t *e)
{
    fb_t *f = lv_event_get_user_data(e);
    if (!f || !f->f.item || ui_nav_busy()) return;
    sg_files_node_t n;
    if (sg_files_get(f->f.item, &n) != SG_FILES_OK) return;
    if (n.parent) ui_nav_push(&ui_pg_vault_folder, (intptr_t)n.parent, UI_TR_PUSH);
    else ui_nav_push(&ui_pg_vault_area, n.area, UI_TR_PUSH);
}

static void type_size_text(const fb_t *f, char *out, size_t cap)
{
    char ty[12], sz[16];
    /* a stored file's type is what its content says (as the picker names it), else the name's ending */
    const char *label = f->vok ? sg_ftype_label((sg_ftype_t)f->vn.ftype) : NULL;
    if (label) snprintf(ty, sizeof(ty), "%s", label);
    else type_of(f->known ? f->f.name : f->rec_name, ty, sizeof(ty));
    ui_size_text(f->known ? f->f.size : f->rec_size, sz, sizeof(sz));
    snprintf(out, cap, "%s \xC2\xB7 %s", ty, sz);
}

/* the metadata mark, the Vault path and the download state under a file's
 * type and size; avail: the width the lines may take */
static void info_lines(fb_t *f, lv_obj_t *col, int32_t avail)
{
    static const ui_str_t area[] = { S_AREA_PHOTOS, S_AREA_NOTES, S_AREA_FILES, S_AREA_VOICE, S_AREA_VIDEOS,
                                     S_AREA_DOCUMENTS, S_AREA_AUDIO };
    const sg_files_node_t n = f->vn;
    bool in_vault = f->vok;
    f->dl = f->vl = NULL;
    /* 2. the metadata status. Received: the Vault's own check (the mark it kept). Phone 24d, sent:
     * what the copy that went out holds, as the core recorded it when it went (its send record);
     * nothing while it is being sent, "Not recorded" for a file sent before the core kept it (rule 8:
     * never the Vault original's mark, the copy may have been cleaned) */
    int mark = -1;
    bool norec = false;
    if (f->out) {
        if (!f->outjob && f->rec_sent != SG_INFO_SENT_NONE) mark = f->rec_sent_mark;
        else if (!f->outjob && !f->wasjob) norec = true;
    } else if (in_vault && n.area != SG_AREA_NOTES) {
        mark = n.mark;
    }
    if (mark >= 0 || norec) {
        const char *txt = NULL;
        uint32_t col_hex = 0;
        switch (norec ? -2 : mark) {
        case -2: txt = ui_str(S_FI_M_NOREC); break;
        case SG_MARK_LOCATION: txt = ui_str(S_FI_M_LOC); col_hex = C_MK_LOC; break;
        case SG_MARK_META: txt = ui_str(S_FI_M_META); col_hex = C_MK_META; break;
        case SG_MARK_CLEAN: txt = ui_str(S_FI_M_NONE); break;
        case SG_MARK_UNREADABLE: txt = ui_str(S_FI_M_UNK); break;
        case SG_MARK_UNCHECKED: if (f->out) txt = ui_str(S_FI_M_UNK); break;   /* sent: its details could not be read */
        default: break;             /* received, not read yet: the line comes with its mark */
        }
        if (txt && col_hex) {
            lv_obj_t *p = ui_box(col);
            lv_obj_set_size(p, LV_SIZE_CONTENT, 18);
            lv_obj_set_style_pad_hor(p, 8, 0);
            lv_obj_set_style_radius(p, 9, 0);
            lv_obj_set_style_bg_color(p, UI_COL(col_hex), 0);
            lv_obj_set_style_bg_opa(p, 36, 0);
            lv_obj_t *l = ui_label(p, &ui_font_sg_500_11, col_hex, 0, txt);
            lv_obj_center(l);
        } else if (txt) {
            info_label(col, txt, C_DETAIL);
        }
    }
    /* 3. where it lies in the Vault */
    char line[256], fit[256];       /* "Vault › Area › " and a path of 96 bytes */
    if (in_vault) {
        char path[96] = "";
        sg_files_folder_path(f->f.item, path, sizeof(path));
        snprintf(line, sizeof(line), "%s \xE2\x80\xBA %s", ui_str(S_FI_VAULT), ui_str(area[n.area < 7 ? n.area : 2]));
        size_t l = strlen(line);
        if (path[0]) {
            /* "Folder / Sub" of the core, in the path's own separator */
            snprintf(line + l, sizeof(line) - l, " \xE2\x80\xBA ");
            l = strlen(line);
            for (const char *q = path; *q && l + 6 < sizeof(line);) {
                if (strncmp(q, " / ", 3) == 0) {
                    snprintf(line + l, sizeof(line) - l, " \xE2\x80\xBA ");
                    l = strlen(line);
                    q += 3;
                } else {
                    line[l++] = *q++;
                    line[l] = '\0';
                }
            }
        }
    } else {
        snprintf(line, sizeof(line), "%s", ui_str(S_FI_NOT_VAULT));
    }
    fit_middle(line, &ui_font_sg_500_11, avail, fit, sizeof(fit));
    /* Phone 37: nothing about the Vault while it is not active */
    if (ui_app_active(UI_APP_VAULT)) f->vl = info_label(col, fit, in_vault ? 0xB4A57A : C_DETAIL);
    if (in_vault && f->vl) {
        lv_obj_add_flag(f->vl, LV_OBJ_FLAG_CLICKABLE);
        lv_obj_set_style_pad_ver(f->vl, 4, 0);          /* a finger's height */
        lv_obj_add_event_cb(f->vl, vault_open, LV_EVENT_CLICKED, f);
        lv_obj_set_event_bubble(f->vl, true);            /* held: the bubble's menu */
    }
    /* 4. the download, while it applies (a file that arrives) */
    if (!f->out) {
        char t[64];
        t[0] = '\0';
        uint32_t c = C_DETAIL;
        switch (f->f.state) {
        case P4_FILE_WAITING:
        case P4_FILE_QUEUED:
            snprintf(t, sizeof(t), "%s", ui_str(S_FI_DL_WAIT));
            break;
        case P4_FILE_LOADING:
            snprintf(t, sizeof(t), ui_str(S_FI_DL_PCT), (int)(permille(&f->f) / 10));
            c = 0xEACB6B;
            break;
        case P4_FILE_FAILED:
            snprintf(t, sizeof(t), "%s", ui_str(S_FI_DL_FAIL));
            c = C_DL_FAIL;
            break;
        default:
            break;
        }
        if (t[0]) {
            f->dl = info_label(col, t, c);
            lv_label_set_long_mode(f->dl, LV_LABEL_LONG_MODE_WRAP);
        }
    }
}

static void status_line(lv_obj_t *parent, ui_str_t s)
{
    lv_obj_t *l = ui_label(parent, UI_F_SMALL, UI_C_TEXT_SECONDARY, 16, ui_str(s));
    /* on an own (gold) bubble: dark */
    if (lv_obj_get_style_bg_grad(parent, 0)) lv_obj_set_style_text_color(l, UI_COL(UI_C_ON_GOLD), 0);
    ui_meta(l);
    lv_obj_set_width(l, lv_pct(100));
    lv_label_set_long_mode(l, LV_LABEL_LONG_MODE_WRAP);
    lv_obj_set_style_pad_top(l, 6, 0);
    lv_obj_set_style_pad_hor(l, 4, 0);
}

/* ======================================================================
 * taps
 * ====================================================================*/

typedef struct {
    int8_t slot;
    char id[ID_MAX];
    uint32_t item;              /* a vault photo (slot -1) */
    char contact[SG_FILES_NAME_MAX];    /* the contact, or the photo's name */
    char caption[SG_INFO_CAPTION_MAX];
    int64_t ts;
    bool video;                 /* a vault video: its preview, not played yet */
} viewer_arg_t;

/* the picture the viewer shows (one viewer at a time; kept for a rebuild
 * of the page, wiped by the lock) */
static viewer_arg_t s_view;

static void open_viewer(fb_t *f)
{
    viewer_arg_t *a = &s_view;
    sodium_memzero(a, sizeof(*a));
    a->slot = f->slot;
    snprintf(a->id, sizeof(a->id), "%s", f->id);
    snprintf(a->contact, sizeof(a->contact), "%s", f->contact);
    snprintf(a->caption, sizeof(a->caption), "%s", f->caption);
    a->ts = f->ts;
    ui_nav_push(&ui_pg_viewer, 0, UI_TR_PUSH);
}

void ui_files_view_item(uint32_t item, int64_t ts)
{
    viewer_arg_t *a = &s_view;
    sodium_memzero(a, sizeof(*a));
    a->slot = -1;
    a->item = item;
    snprintf(a->id, sizeof(a->id), "-");
    sg_files_node_t n;
    if (sg_files_get(item, &n) == SG_FILES_OK) {
        snprintf(a->contact, sizeof(a->contact), "%s", n.name);
        a->video = n.kind == SG_XFTP_KIND_VIDEO;
    }
    a->ts = ts;
    ui_nav_push(&ui_pg_viewer, 0, UI_TR_PUSH);
}

/* ======================================================================
 * ConvFileSheet: held, an attachment offers the vault, another folder,
 * its details and "Delete from this chat" (the vault copy stays)
 * ====================================================================*/

static struct {
    int8_t slot;
    char id[ID_MAX];
    char contact[40];
    uint32_t item;
    int area;
} s_fs;

static void fs_show(void *u)
{
    (void)u;
    uint32_t item = s_fs.item;
    sg_files_node_t n;
    if (!item || sg_files_get(item, &n) != SG_FILES_OK) return;
    if (n.parent) ui_nav_push(&ui_pg_vault_folder, (intptr_t)n.parent, UI_TR_PUSH);
    else ui_nav_push(&ui_pg_vault_area, n.area, UI_TR_PUSH);
}

static void fs_save(void *u)
{
    (void)u;
    ui_vault_save_chat(s_fs.slot, s_fs.id, s_fs.area);
}

static void fs_space(void *u)
{
    (void)u;
    if (s_fs.item) ui_spaces_add_file_sheet(s_fs.item);
}

static void fs_details(void *u)
{
    (void)u;
    ui_vault_file_detail(s_fs.item, s_fs.slot, s_fs.id, s_fs.contact);
}

/* the history's part of "Delete from this chat" waits until the sheet is
 * down and the row has collapsed: it rewrites the chat's file on the card,
 * which would cost the motion frames */
#define RM_MAX 4
static struct {
    int8_t slot;
    char id[ID_MAX];
} s_rm[RM_MAX];
static int s_nrm;
static lv_timer_t *s_rm_t;

static void rm_flush(void)
{
    for (int i = 0; i < s_nrm; i++) {
        if (!smp_request_history_remove(s_rm[i].slot, s_rm[i].id)) ESP_LOGW("UI_FILES", "history removal not queued");
    }
    sodium_memzero(s_rm, sizeof(s_rm));
    s_nrm = 0;
}

static void rm_due(lv_timer_t *t)
{
    (void)t;
    s_rm_t = NULL;              /* a one-shot timer deletes itself */
    rm_flush();
}

static void rm_later(int slot, const char *id)
{
    if (s_nrm == RM_MAX) rm_flush();
    s_rm[s_nrm].slot = (int8_t)slot;
    snprintf(s_rm[s_nrm].id, sizeof(s_rm[s_nrm].id), "%s", id);
    s_nrm++;
    if (s_rm_t) lv_timer_delete(s_rm_t);
    s_rm_t = lv_timer_create(rm_due, 1200, NULL);
    lv_timer_set_repeat_count(s_rm_t, 1);
}

/* the attachment's reference goes on the worker: it writes the files'
 * index on the card, which on the LVGL task cost the sheet's frames */
typedef struct {
    int8_t slot;
    char id[ID_MAX];
    int rc;
} rm_job_t;

static void rm_run(void *arg)
{
    rm_job_t *j = arg;
    j->rc = p4_files_remove(j->slot, j->id);
}

static void rm_done(void *arg)
{
    rm_job_t *j = arg;
    if (j->rc != 0) ESP_LOGW("UI_FILES", "the attachment's reference: %d", j->rc);
    rm_later(j->slot, j->id);
    sodium_memzero(j, sizeof(*j));
    lv_free(j);
}

/* "Delete from this chat": the whole message leaves this chat on this
 * device (the history marks it removed, the attachment's reference goes,
 * the vault copy stays); its row collapses once the sheet is down */
static void fs_delete(void *u)
{
    (void)u;
    p4_file_t st;
    if (p4_files_get(s_fs.slot, s_fs.id, &st) && st.state == P4_FILE_LOADING) return;    /* not while it loads */
    rm_job_t *j = lv_malloc_zeroed(sizeof(*j));
    if (j) {
        j->slot = s_fs.slot;
        snprintf(j->id, sizeof(j->id), "%s", s_fs.id);
        if (!ui_work(rm_run, rm_done, j)) {
            rm_run(j);
            rm_done(j);
        }
    }
    for (fb_t *f = s_live; f; f = f->next) {
        if (f->slot == s_fs.slot && strcmp(f->id, s_fs.id) == 0 && f->b) {
            ui_conv_remove_row(ui_bub_group(f->b));
            break;
        }
    }
}

static void fb_held(lv_event_t *e)
{
    fb_t *f = lv_event_get_user_data(e);
    ui_page_t *p = ui_nav_top();
    if (!f || !p || p->def != &ui_pg_conv || ui_nav_busy()) return;
    if (f->b && !ui_bub_hold_ok(f->b)) return;      /* Phone 24b: one gesture, one thing */
    p4_file_t st;
    if (!p4_files_get(f->slot, f->id, &st) || st.state == P4_FILE_REMOVED) return;
    lv_indev_wait_release(lv_indev_active());
    sodium_memzero(&s_fs, sizeof(s_fs));
    s_fs.slot = f->slot;
    snprintf(s_fs.id, sizeof(s_fs.id), "%s", f->id);
    snprintf(s_fs.contact, sizeof(s_fs.contact), "%s", f->contact);
    s_fs.item = st.item;
    s_fs.area = sg_files_area_of(st.kind);
    /* the title: the name; "PDF · 1.2 MB · from Anna" */
    const char *name = st.kind == SG_XFTP_KIND_VOICE ? ui_str(S_FILE_VOICE) : st.name;
    char ty[12], sz[16], from[64], text[128];
    type_of(st.name, ty, sizeof(ty));
    ui_size_text(st.size, sz, sizeof(sz));
    snprintf(from, sizeof(from), ui_str(S_FS_FROM), f->contact);
    snprintf(text, sizeof(text), "%s · %s · %s", ty, sz, from);
    /* Phone 24b: the menu component (ui_menu.c) */
    lv_obj_t *s = ui_menu(p->root, name, text);
    /* Phone 24b: the eight reactions on top, as in the message menu */
    if (f->b) {
        ui_msg_menu_react_card(s, f->b);
        ui_menu_group(s);
    }
    bool stored = st.state == P4_FILE_STORED;
    char sub[96];
    /* Phone 37: without the Vault nothing leads into it */
    bool vault = ui_app_active(UI_APP_VAULT);
    if (st.item && vault) {
        sg_files_node_t n;
        char path[80] = "";
        int where = s_fs.area;          /* Phone 24c: the area it really lies in (the type's, not the kind's) */
        if (sg_files_get(st.item, &n) == SG_FILES_OK) {
            sg_files_folder_path(st.item, path, sizeof(path));
            where = n.area;
        }
        if (path[0]) snprintf(sub, sizeof(sub), "%s / %s", ui_vault_area_name(where), path);
        else snprintf(sub, sizeof(sub), "%s", ui_vault_area_name(where));
        ui_menu_item(s, &ui_img_lr_vault_44, ui_str(S_FS_SHOW), sub, UI_MENU_CHEVRON, fs_show, NULL);
    }
    if (stored && vault) {
        ui_menu_item(s, &ui_img_lr_folder_44, ui_str(S_FS_SAVE), ui_str(S_FS_SAVE_SUB), UI_MENU_CHEVRON, fs_save, NULL);
    }
    if (st.item && vault)
        ui_menu_item(s, &ui_img_lr_space_44, ui_str(S_FS_SPACE), ui_str(S_FS_SPACE_SUB), UI_MENU_CHEVRON, fs_space, NULL);
    ui_menu_item(s, &ui_img_lr_info_44, ui_str(S_FS_DETAILS), ui_str(S_FS_DETAILS_SUB), UI_MENU_CHEVRON, fs_details,
                 NULL);
    if (st.state != P4_FILE_LOADING) {
        ui_menu_group(s);
        ui_menu_item(s, &ui_img_lr_trash_danger_44, ui_str(S_FS_DELETE),
                     ui_str(st.item ? S_FS_DELETE_SUB : vault ? S_FS_DELETE_SUB_GONE : S_FS_DELETE_SUB_NOV), UI_MENU_DANGER_ROW, fs_delete, NULL);
    }
}

/* Load (a file, or a picture's Load plate): from a server not known, the
 * warning first */
static void fb_load(fb_t *f)
{
    if (f->f.state == P4_FILE_ASK || p4_files_load(f->slot, f->id, P4_LOAD_TAP) == 1)
        ui_files_warn(f->slot, f->id, f->contact);
}

/* a picture: its ring cancels, its Load plate loads; anywhere else the
 * viewer opens, loaded or not (it shows the preview with the ring until
 * the picture is there), a picture from a server not known after the
 * warning */
static void pic_tapped(fb_t *f, lv_obj_t *target)
{
    if (f->ringc && target == f->ringc) {
        p4_files_cancel(f->slot, f->id);
        return;
    }
    switch (f->f.state) {
    case P4_FILE_ASK:
        ui_files_warn(f->slot, f->id, f->contact);
        return;
    case P4_FILE_DECLINED:
    case P4_FILE_TAP:
    case P4_FILE_FAILED:
        if (p4_files_load(f->slot, f->id, P4_LOAD_TAP) == 1) {
            ui_files_warn(f->slot, f->id, f->contact);
            return;
        }
        if (f->plate && target == f->plate) return;
        break;
    default:
        break;
    }
    open_viewer(f);
}

/* Phone 18f: an own file: the ring cancels, a failed one is tried again,
 * a sent picture opens the viewer */
static void out_tapped(fb_t *f, lv_obj_t *target)
{
    if (f->ringc && target == f->ringc) {
        sg_outfile_cancel(f->slot, f->id);
        return;
    }
    if (f->f.state == P4_FILE_FAILED) {
        sg_outfile_retry(f->slot, f->id);
        p4_send_wake();
        return;
    }
    if (is_picture(f) && f->f.state == P4_FILE_STORED) open_viewer(f);
}

static void fb_tapped(lv_event_t *e)
{
    fb_t *f = lv_event_get_user_data(e);
    if (!f || ui_nav_busy()) return;
    if (f->vl && lv_event_get_target_obj(e) == f->vl) return;      /* its own handler opens the Vault */
    if (f->out) {
        out_tapped(f, lv_event_get_target_obj(e));
        return;
    }
    if (is_picture(f)) {
        pic_tapped(f, lv_event_get_target_obj(e));
        return;
    }
    switch (f->f.state) {
    case P4_FILE_ASK:
    case P4_FILE_DECLINED:
    case P4_FILE_TAP:
    case P4_FILE_FAILED:
        fb_load(f);
        break;
    default:
        break;
    }
}

/* ======================================================================
 * the bubble
 * ====================================================================*/

static void fb_release_pics(fb_t *f)
{
    if (f->pic) p4_files_pic_release(f->pic);
    if (f->prev) p4_files_pic_release(f->prev);
    f->pic = f->prev = 0;
    f->pic_st = f->prev_st = P4_PIC_WAIT;
}

static void fb_deleted(lv_event_t *e)
{
    fb_t *f = lv_event_get_user_data(e);
    if (!f) return;
    fb_release_pics(f);
    for (fb_t **pp = &s_live; *pp; pp = &(*pp)->next) {
        if (*pp == f) {
            *pp = f->next;
            break;
        }
    }
    sodium_memzero(f, sizeof(*f));
    lv_free(f);
}

/* the image the picture area shows now: the picture, else the preview */
static const lv_image_dsc_t *fb_image(fb_t *f)
{
    const lv_image_dsc_t *img = NULL;
    bool file = f->f.state == P4_FILE_STORED || f->f.state == P4_FILE_RAM;
    /* Phone 18f: a picture being sent is the vault's */
    if (f->out && !file && f->f.item && !f->pic) f->pic = p4_files_pic_item(f->f.item, P4_PIC_BUBBLE);
    if (file && !f->pic) f->pic = p4_files_pic_get(f->slot, f->id, P4_PIC_BUBBLE);
    if (f->pic) {
        f->pic_st = p4_files_pic_state(f->pic, &img);
        if (img) {
            /* the picture is there: the preview goes. Kept with a stale
             * state, it made the bubble look changed at every tick, so it
             * was built anew ten times a second and a finger on it lost
             * its press (Phone 18 addendum 3) */
            if (f->prev) p4_files_pic_release(f->prev);
            f->prev = 0;
            f->prev_st = P4_PIC_WAIT;
            return img;
        }
    }
    if (f->f.has_preview && !f->prev) f->prev = p4_files_pic_get(f->slot, f->id, P4_PIC_PREVIEW);
    if (f->prev) {
        f->prev_st = p4_files_pic_state(f->prev, &img);
        if (img) return img;
    }
    return NULL;
}

/* Phone 24c: a picture's info lines under it, as a file's chip has them */
static void picture_info(fb_t *f, lv_obj_t *b)
{
    lv_obj_t *col = ui_box(b);
    lv_obj_set_size(col, PIC_W, LV_SIZE_CONTENT);
    lv_obj_set_flex_flow(col, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_style_pad_row(col, 3, 0);
    lv_obj_set_style_pad_hor(col, 6, 0);
    lv_obj_set_style_pad_top(col, 8, 0);
    lv_obj_set_style_pad_bottom(col, 2, 0);
    lv_obj_set_event_bubble(col, true);
    char ts[40];
    type_size_text(f, ts, sizeof(ts));
    f->sub = info_label(col, ts, C_DETAIL);
    info_lines(f, col, PIC_W - 12);
}

static void picture_body(fb_t *f, lv_obj_t *b)
{
    lv_obj_t *box = ui_box(b);
    lv_obj_set_size(box, PIC_W, PIC_H);
    lv_obj_set_style_radius(box, 14, 0);
    lv_obj_set_style_clip_corner(box, true, 0);
    lv_obj_set_style_bg_color(box, UI_COL(UI_C_SURFACE), 0);
    lv_obj_set_style_bg_opa(box, LV_OPA_COVER, 0);
    lv_obj_set_clickable(box, true);
    lv_obj_set_event_bubble(box, true);     /* held: the bubble opens its sheet */
    lv_obj_add_event_cb(box, fb_tapped, LV_EVENT_CLICKED, f);
    f->img = lv_image_create(box);
    lv_obj_center(f->img);
    const lv_image_dsc_t *img = fb_image(f);
    if (img) lv_image_set_src(f->img, img);
    p4_file_state_t st = f->f.state;
    bool shown = st == P4_FILE_STORED || st == P4_FILE_RAM;
    if (shown && f->pic_st == P4_PIC_READY) return;
    if (f->out && st == P4_FILE_FAILED) return;         /* the line below says it; a tap tries again */
    /* the preview under a veil (ConvPicture: rgba(10,10,11,.15)) */
    lv_obj_t *veil = ui_box(box);
    lv_obj_set_size(veil, lv_pct(100), lv_pct(100));
    lv_obj_set_style_bg_color(veil, UI_COL(UI_C_ON_GOLD), 0);
    lv_obj_set_style_bg_opa(veil, 38, 0);
    lv_obj_set_clickable(veil, false);
    if (st == P4_FILE_LOADING || st == P4_FILE_QUEUED || st == P4_FILE_WAITING || (shown && f->pic_st == P4_PIC_WAIT)) {
        /* the ring: 64 px, rgba(10,10,11,.55), track rgba(255,243,196,.18) */
        lv_obj_t *c = pill(box, UI_C_ON_GOLD, 140);
        lv_obj_set_size(c, RING_PIC, RING_PIC);
        lv_obj_center(c);
        /* loading: the ring is the cancel target (the tap bubbles to the
         * box, which tells it apart) */
        bool cancel = st == P4_FILE_LOADING || st == P4_FILE_QUEUED;
        if (f->out && f->f.done >= f->f.size && st == P4_FILE_LOADING) cancel = false;  /* uploaded */
        lv_obj_set_clickable(c, cancel);
        lv_obj_set_event_bubble(c, true);
        if (cancel) f->ringc = c;
        f->arc = ring(c, 58, 4, UI_C_GOLD_LIGHT, 46, true);
        lv_obj_center(f->arc);
        lv_arc_set_value(f->arc, st == P4_FILE_LOADING ? permille(&f->f) : 0);
        if (cancel) {
            lv_obj_t *x = lv_image_create(c);
            lv_image_set_src(x, &ui_img_x_22);
            lv_obj_center(x);
        }
        if (st == P4_FILE_LOADING) {
            char a[16], s[16], t[48];
            ui_size_text(f->f.done, a, sizeof(a));
            ui_size_text(f->f.size, s, sizeof(s));
            snprintf(t, sizeof(t), ui_str(S_FILE_OF), a, s);
            lv_obj_t *ch = pill(box, UI_C_ON_GOLD, 153);
            lv_obj_set_style_pad_hor(ch, 9, 0);
            lv_obj_set_style_pad_ver(ch, 3, 0);
            f->chip = ui_label(ch, UI_F_META, UI_C_TEXT, 19, t);         /* 14 px (addendum 3) */
            lv_obj_align(ch, LV_ALIGN_BOTTOM_LEFT, 10, -10);
        }
    } else if (st == P4_FILE_ASK || st == P4_FILE_DECLINED || st == P4_FILE_TAP || st == P4_FILE_FAILED ||
               st == P4_FILE_NONE) {
        if (st != P4_FILE_NONE) {
            char sz[16], t[32];
            ui_size_text(f->f.size, sz, sizeof(sz));
            snprintf(t, sizeof(t), ui_str(S_FILE_LOAD_SIZE), sz);
            lv_obj_t *p = load_plate(box, st == P4_FILE_TAP ? t : ui_str(S_FILE_LOAD));
            lv_obj_center(p);
            lv_obj_set_clickable(p, true);
            lv_obj_set_event_bubble(p, true);
            f->plate = p;
        }
    }
}

static void file_body(fb_t *f, lv_obj_t *b)
{
    lv_obj_set_clickable(b, true);
    lv_obj_t *row = ui_box(b);
    lv_obj_set_size(row, lv_pct(100), LV_SIZE_CONTENT);
    lv_obj_set_flex_flow(row, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(row, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_set_style_pad_column(row, 12, 0);
    /* Phone 24b: a tap on the file's chip is the file's (load, retry); a tap
     * on the rest of the bubble opens the bubble's menu. A long press passes
     * on to the bubble (the file menu). */
    lv_obj_set_clickable(row, true);
    lv_obj_set_event_bubble(row, true);
    lv_obj_add_event_cb(row, fb_tapped, LV_EVENT_CLICKED, f);
    p4_file_state_t st = f->f.state;
    bool voice = is_voice(f);
    if (f->out && (st == P4_FILE_LOADING || st == P4_FILE_QUEUED)) {
        /* Phone 18f: the gold ring with the cancel cross (no cross once uploaded) */
        lv_obj_t *c = pill(row, UI_C_ON_GOLD, 140);
        lv_obj_set_size(c, RING_FILE, RING_FILE);
        f->arc = ring(c, RING_FILE, 4, UI_C_GOLD_LIGHT, 46, true);
        lv_obj_center(f->arc);
        lv_arc_set_value(f->arc, st == P4_FILE_LOADING ? permille(&f->f) : 0);
        if (!(st == P4_FILE_LOADING && f->f.done >= f->f.size)) {
            lv_obj_t *x = lv_image_create(c);
            lv_image_set_src(x, &ui_img_x_22);
            lv_obj_center(x);
            /* its own target: the row it sits in passes no events on */
            lv_obj_set_clickable(c, true);
            lv_obj_add_event_cb(c, fb_tapped, LV_EVENT_CLICKED, f);
            f->ringc = c;
        }
    } else if (st == P4_FILE_LOADING) {
        /* conic ring 52 (#2A2A2E), inner 44 (#1C1C1F) with "65%" */
        lv_obj_t *c = ui_box(row);
        lv_obj_set_size(c, RING_FILE, RING_FILE);
        f->arc = ring(c, RING_FILE, 4, 0x2A2A2E, LV_OPA_COVER, false);
        lv_obj_center(f->arc);
        lv_arc_set_value(f->arc, permille(&f->f));
        char t[8];
        snprintf(t, sizeof(t), "%d%%", (int)(permille(&f->f) / 10));
        f->pct = ui_label(c, UI_F_CAP, UI_C_ACC, 16, t);
        lv_obj_center(f->pct);
    } else if (voice) {
        lv_obj_t *tile = ui_box(row);
        lv_obj_set_size(tile, 36, 36);
        lv_obj_set_style_radius(tile, LV_RADIUS_CIRCLE, 0);
        lv_obj_set_style_bg_color(tile, UI_COL(UI_C_DISC), 0);
        lv_obj_set_style_bg_opa(tile, LV_OPA_COVER, 0);
        lv_obj_t *ic = lv_image_create(tile);
        lv_image_set_src(ic, &ui_img_mic_26);
        lv_obj_center(ic);
    } else {
        /* Phone 24: the file's ring of light, 36 u */
        ui_icon(row, &ui_img_lr_file_36, 36);
    }
    lv_obj_t *col = ui_box(row);
    lv_obj_set_flex_grow(col, 1);
    lv_obj_set_height(col, LV_SIZE_CONTENT);
    lv_obj_set_flex_flow(col, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_style_pad_row(col, 3, 0);
    const char *name = voice ? ui_str(S_FILE_VOICE) : (f->known ? f->f.name : f->rec_name);
    /* Phone 24c: the column's width: the chip less its padding, the ring or ring of light and the gap */
    bool big_ring = (f->out && (st == P4_FILE_LOADING || st == P4_FILE_QUEUED)) || st == P4_FILE_LOADING;
    int32_t avail = FILE_W - 20 - (big_ring ? RING_FILE : 36) - 12;
    char nm[SG_FILES_NAME_MAX + 8];
    fit_middle(name[0] ? name : ui_str(S_FILE_FILE), &ui_font_inter_600_14, avail, nm, sizeof(nm));
    lv_obj_t *t = ui_label(col, &ui_font_inter_600_14, UI_C_TEXT, 20, nm);
    lv_obj_set_width(t, lv_pct(100));
    lv_label_set_long_mode(t, LV_LABEL_LONG_MODE_CLIP);
    char sub[96], sz[16];
    uint64_t size = f->known ? f->f.size : f->rec_size;
    ui_size_text(size, sz, sizeof(sz));
    if (f->out && st == P4_FILE_LOADING) {
        char a[16];
        ui_size_text(f->f.done, a, sizeof(a));
        snprintf(sub, sizeof(sub), ui_str(S_OUT_SENDING), a, sz);
    } else if (voice && f->f.duration >= 0) {
        char d[12];
        duration_text(f->f.duration, d, sizeof(d));
        snprintf(sub, sizeof(sub), "%s \xC2\xB7 %s", d, sz);
    } else {
        /* Phone 24c: type and size; a download's state is its own line below */
        type_size_text(f, sub, sizeof(sub));
    }
    f->sub = info_label(col, sub, C_DETAIL);
    info_lines(f, col, avail);
    if (!f->out && (st == P4_FILE_ASK || st == P4_FILE_DECLINED || st == P4_FILE_TAP || st == P4_FILE_FAILED)) {
        lv_obj_t *p = load_plate(row, ui_str(S_FILE_LOAD));
        lv_obj_set_height(p, 36);
        lv_obj_set_style_pad_hor(p, 16, 0);
        lv_obj_set_clickable(p, false);
    }
}

static void caption_revealed(uint32_t key, uint32_t shown, void *user)
{
    fb_t *f = user;
    f->rich.revealed = shown;           /* kept when the bubble is drawn anew */
    if (f->rich.on_reveal) f->rich.on_reveal(key, shown, f->rich.user);
}

static void caption_link(const char *url, void *user)
{
    fb_t *f = user;
    if (f->rich.on_link) f->rich.on_link(url, f->rich.user);
}

/* Phone 19j: the caption with its formatting, as wide as the file above it */
static void caption_body(fb_t *f, lv_obj_t *b)
{
    lv_obj_update_layout(b);
    ui_rich_cfg_t rc = f->rich;
    rc.max_w = LV_CLAMP(120, lv_obj_get_content_width(b) - 8, FILE_W - 28);
    rc.cached = b;
    rc.on_reveal = caption_revealed;
    rc.on_link = caption_link;
    rc.user = f;
    bool failed = false;
    lv_obj_t *c = ui_rich_create(b, f->caption, &rc, &failed);
    if (c) {
        lv_obj_set_style_margin_top(c, 8, 0);
        lv_obj_set_style_margin_left(c, 4, 0);
        return;
    }
    /* never a secret as it was written */
    const char *text = failed && strchr(f->caption, '#') ? "\xE2\x80\xA6" : f->caption;
    char *disp = ui_emoji_display_dup(text);
    c = ui_label(b, ui_emoji_font(UI_F_BODY), UI_C_TEXT, 22, disp ? disp : text);
    if (disp) {
        memset(disp, 0, strlen(disp));
        lv_free(disp);
    }
    lv_obj_set_width(c, lv_pct(100));
    lv_label_set_long_mode(c, LV_LABEL_LONG_MODE_WRAP);
    lv_obj_set_style_pad_top(c, 8, 0);
    lv_obj_set_style_pad_hor(c, 4, 0);
}

/* the bubble's content, as the file is now */
/* Phone 19i: a finished picture or file is drawn from its finished
 * pictures (the cached snapshot); one still loading or decoding moves on its
 * own */
static bool fb_moving(const fb_t *f)
{
    return f->f.state == P4_FILE_LOADING || f->f.state == P4_FILE_QUEUED || f->f.state == P4_FILE_WAITING ||
           f->parked || (is_picture(f) && (f->pic_st == P4_PIC_WAIT || (f->prev && f->prev_st == P4_PIC_WAIT)));
}

static void fb_draw(fb_t *f)
{
    lv_obj_t *b = f->b;
    lv_obj_clean(b);
    f->img = f->arc = f->chip = f->pct = f->sub = f->dl = f->vl = NULL;
    f->ringc = f->plate = NULL;
    lv_obj_t *blk = ui_bub_block(b);
    f->dl = f->vl = NULL;
    vault_fetch(f);
    if (is_picture(f)) {
        picture_body(f, b);
        picture_info(f, b);
    } else {
        /* Phone 24: the file as a chip in the block: rgba(0,0,0,.28), radius 10 */
        lv_obj_t *pn = ui_box(b);
        lv_obj_set_size(pn, FILE_W, LV_SIZE_CONTENT);
        lv_obj_set_style_radius(pn, 10, 0);
        lv_obj_set_style_bg_color(pn, UI_COL(0x000000), 0);
        lv_obj_set_style_bg_opa(pn, 72, 0);
        lv_obj_set_style_pad_all(pn, 10, 0);
        lv_obj_set_flex_flow(pn, LV_FLEX_FLOW_COLUMN);
        file_body(f, pn);
        lv_obj_set_event_bubble(pn, true);          /* held: the bubble's */
    }
    if (f->caption[0]) caption_body(f, b);
    if (f->out) {
        if (f->f.state == P4_FILE_FAILED) status_line(b, S_OUT_FAILED);
        else if (f->f.state == P4_FILE_QUEUED) status_line(b, S_OUT_WAITING);
    } else switch (f->f.state) {
    case P4_FILE_NO_CARD: status_line(b, S_FILE_NO_CARD); break;
    case P4_FILE_GONE: status_line(b, S_FILE_GONE); break;
    case P4_FILE_REMOVED: status_line(b, S_FILE_REMOVED); break;
    default: break;
    }
    if (is_picture(f) && f->pic && f->pic_st == P4_PIC_TOO_LARGE) status_line(b, S_FILE_TOO_LARGE);
    f->note = NULL;
    if (f->out && f->onion) {
        /* Phone 18f: only when the core knows its server is reachable over
         * Tor only */
        char t[96];
        snprintf(t, sizeof(t), ui_str(S_OUT_ONION), f->contact);
        f->note = ui_label(b, &ui_font_inter_400_13, 0xF2A23A, 18, t);
        lv_obj_set_width(f->note, lv_pct(100));
        lv_label_set_long_mode(f->note, LV_LABEL_LONG_MODE_WRAP);
        lv_obj_set_style_pad_top(f->note, 6, 0);
    }
    /* Phone 24d: the content was built anew: a snapshot of the old one is
     * stale. Before, a picture the device sent (no preview: one step from
     * decoding to decoded, never held) kept the snapshot of its empty ring
     * after the delivery, since hold(false) on a block not held drops
     * nothing */
    ui_bcache_dirty(blk);
    ui_bcache_hold(blk, fb_moving(f));
}

/* Phone 18f: a file being sent, as the bubble draws it: waiting and the
 * upload as QUEUED and LOADING (done in the file's own bytes), the send
 * of its messages as LOADING at the end, a failure as FAILED */
static bool fb_read_out(fb_t *f, p4_file_t *out)
{
    sg_outfile_info_t oi;
    if (!sg_outfile_get(f->slot, f->id, &oi)) return false;
    memset(out, 0, sizeof(*out));
    out->kind = f->rec_kind == SG_INFO_KIND_PICTURE ? SG_XFTP_KIND_IMAGE
              : f->rec_kind == SG_INFO_KIND_VIDEO ? SG_XFTP_KIND_VIDEO
              : f->rec_kind == SG_INFO_KIND_VOICE ? SG_XFTP_KIND_VOICE : SG_XFTP_KIND_FILE;
    out->size = oi.size;
    out->duration = -1;
    out->item = oi.item;
    out->error = oi.error;
    snprintf(out->name, sizeof(out->name), "%s", oi.name);
    switch (oi.state) {
    case SG_OUT_UPLOADING:
        out->state = oi.total ? P4_FILE_LOADING : P4_FILE_QUEUED;
        out->done = oi.total ? (uint64_t)((double)oi.done * (double)oi.size / (double)oi.total) : 0;
        if (out->done > oi.size) out->done = oi.size;
        break;
    case SG_OUT_SENDING:
        out->state = P4_FILE_LOADING;
        out->done = oi.size;
        break;
    case SG_OUT_FAILED:
        out->state = P4_FILE_FAILED;
        break;
    default:
        out->state = P4_FILE_QUEUED;
        break;
    }
    f->onion = oi.onion_only;
    return true;
}

static bool fb_read(fb_t *f, p4_file_t *out)
{
    f->outjob = f->out && fb_read_out(f, out);
    f->wasjob |= f->outjob;
    if (f->outjob) return true;
    bool known = p4_files_get(f->slot, f->id, out);
    if (!known) {
        memset(out, 0, sizeof(*out));
        out->duration = -1;
    }
    return known;
}

static lv_obj_t *bubble_new(lv_obj_t *list, int slot, const char *contact, const char *msg_id, const char *record,
                            size_t len, int64_t ts, const ui_rich_cfg_t *caption, bool out, ui_bub_st_t st);

/* Phone 24b: the history line of the next bubble (its reactions, its message for the menus) */
static const history_message_t *s_next_h;

void ui_file_bubble_line(const history_message_t *h)
{
    s_next_h = h;
}

lv_obj_t *ui_file_bubble(lv_obj_t *list, int slot, const char *contact, const char *msg_id, const char *record,
                         size_t len, int64_t ts, const ui_rich_cfg_t *caption)
{
    return bubble_new(list, slot, contact, msg_id, record, len, ts, caption, false, UI_BUB_ST_NONE);
}

lv_obj_t *ui_file_bubble_out(lv_obj_t *list, int slot, const char *contact, const char *msg_id, const char *record,
                             size_t len, int64_t ts, ui_bub_st_t st)
{
    return bubble_new(list, slot, contact, msg_id, record, len, ts, NULL, true, st);
}

static lv_obj_t *bubble_new(lv_obj_t *list, int slot, const char *contact, const char *msg_id, const char *record,
                            size_t len, int64_t ts, const ui_rich_cfg_t *caption, bool out, ui_bub_st_t st)
{
    if (!list || !msg_id || strlen(msg_id) > SG_XFTP_MSGID_MAX) return NULL;
    fb_t *f = lv_malloc_zeroed(sizeof(*f));
    if (!f) return NULL;
    f->out = out;
    sg_info_t *info = lv_malloc_zeroed(sizeof(*info));
    if (info && sg_info_parse(record, len, info)) {
        f->rec_kind = info->kind;
        f->rec_size = info->size;
        snprintf(f->rec_name, sizeof(f->rec_name), "%s", info->name);
        f->rec_sent = info->sent_plan;
        f->rec_sent_mark = info->sent_mark;
        snprintf(f->caption, sizeof(f->caption), "%s", info->caption);
        ui_md_caption_cut(f->caption, sizeof(f->caption));
    }
    if (caption) f->rich = *caption;
    if (info) {
        sodium_memzero(info, sizeof(*info));
        lv_free(info);
    }
    f->list = list;
    f->slot = (int8_t)slot;
    snprintf(f->id, sizeof(f->id), "%s", msg_id);
    snprintf(f->contact, sizeof(f->contact), "%s", contact ? contact : "");
    f->ts = ts;
    f->known = fb_read(f, &f->f);
    if (!f->known) {
        f->f.size = f->rec_size;
        f->f.duration = -1;
    }

    /* Phone 24: a block of one message: the cell holds the picture or the
     * file's chip, the bar under it the time and the ticks */
    char me[40] = "";
    if (f->out) storage_get_display_name(me, sizeof(me));
    ui_bub_t *g = ui_bub_begin(list, f->out, f->out ? ui_str(S_YOU) : f->contact, f->out ? me : f->contact);
    if (!g) {
        lv_free(f);
        return NULL;
    }
    lv_obj_t *row = ui_bub_row(g);
    lv_obj_t *b = ui_bub_cell(g);
    bool pic = is_picture(f);
    if (pic) lv_obj_set_style_pad_all(b, 6, 0);
    int32_t cw = (pic ? PIC_W + 12 : FILE_W + 2 * UI_BUB_PAD_X);
    lv_obj_set_width(b, cw);
    ui_bub_cell_width(b, cw);
    lv_obj_add_event_cb(b, fb_held, LV_EVENT_LONG_PRESSED, f);
    f->b = b;
    lv_obj_add_event_cb(b, fb_deleted, LV_EVENT_DELETE, f);
    f->next = s_live;
    s_live = f;
    fb_draw(f);
    const history_message_t *h = s_next_h;
    s_next_h = NULL;
    if (h && strcmp(h->msg_id, msg_id) == 0) {
        ui_bub_react(g, h->reactions, h->own_reactions);
        ui_msg_menu_attach_file(b, slot, h);
    }
    ui_bub_end(g, ts, st);
    /* Phone 24d: the block's snapshot exists only now (fb_draw ran before
     * it): a bubble that still moves is held from the start */
    ui_bcache_hold(ui_bub_block(b), fb_moving(f));
    return row;
}

/* what changed since it was drawn: 0 nothing, 1 progress only, 2 all */
static int fb_changed(fb_t *f, const p4_file_t *n, bool known)
{
    if (known != f->known || n->state != f->f.state || n->item != f->f.item || n->has_preview != f->f.has_preview)
        return 2;
    if (f->out && n->size != f->f.size) return 2;
    if (f->vdirty) return 2;
    if (is_picture(f)) {
        const lv_image_dsc_t *img = NULL;
        p4_pic_state_t ps = f->pic ? p4_files_pic_state(f->pic, &img) : P4_PIC_WAIT;
        p4_pic_state_t vs = f->prev ? p4_files_pic_state(f->prev, &img) : P4_PIC_WAIT;
        if (ps != f->pic_st || vs != f->prev_st) return 2;
    }
    return n->done != f->f.done ? 1 : 0;
}

static void fb_progress(fb_t *f)
{
    ui_bcache_dirty(ui_bub_block(f->b));
    if (f->arc) lv_arc_set_value(f->arc, permille(&f->f));
    char a[16], s[16], t[48];
    ui_size_text(f->f.done, a, sizeof(a));
    ui_size_text(f->f.size, s, sizeof(s));
    if (f->chip) {
        snprintf(t, sizeof(t), ui_str(S_FILE_OF), a, s);
        lv_label_set_text(f->chip, t);
    }
    if (f->pct) {
        snprintf(t, sizeof(t), "%d%%", (int)(permille(&f->f) / 10));
        lv_label_set_text(f->pct, t);
    }
    if (f->sub && f->out && f->f.state == P4_FILE_LOADING) {
        snprintf(t, sizeof(t), ui_str(S_OUT_SENDING), a, s);
        lv_label_set_text(f->sub, t);
    }
    if (f->dl && !f->out && f->f.state == P4_FILE_LOADING) {
        snprintf(t, sizeof(t), ui_str(S_FI_DL_PCT), (int)(permille(&f->f) / 10));
        lv_label_set_text(f->dl, t);
    }
}

bool ui_files_removed(int slot, const char *msg_id)
{
    p4_file_t f;
    return msg_id && p4_files_get(slot, msg_id, &f) && f.state == P4_FILE_REMOVED;
}

/* Only the bubbles near the list's visible part hold their pictures: a
 * chat of twenty pictures held twenty of them (3.9 MB of PSRAM, in
 * pieces), and the viewer found no room for its own (addendum 3). One
 * far out of view gives them back; nearer again, it asks for them. */
#define PARK_MARGIN 400

static bool fb_near(const fb_t *f)
{
    lv_area_t a, l;
    lv_obj_get_coords(f->b, &a);
    lv_obj_get_coords(f->list, &l);
    return a.y2 >= l.y1 - PARK_MARGIN && a.y1 <= l.y2 + PARK_MARGIN;
}

static void fb_park(fb_t *f)
{
    ui_bcache_hold(ui_bub_block(f->b), true);         /* Phone 19i: its picture's place goes to another */
    if (f->img) lv_image_set_src(f->img, NULL);
    fb_release_pics(f);
    f->parked = true;
}

static bool fb_pressed(const fb_t *f)
{
    if (!f->b) return false;
    if (lv_obj_has_state(f->b, LV_STATE_PRESSED)) return true;
    for (uint32_t i = 0; i < lv_obj_get_child_count(f->b); i++)
        if (lv_obj_has_state(lv_obj_get_child(f->b, (int32_t)i), LV_STATE_PRESSED)) return true;
    return false;
}

bool ui_files_tick(lv_obj_t *list)
{
    uint32_t gen = p4_files_gen() + sg_outfile_gen() * 2654435761u;
    bool busy = false;
    for (fb_t *f = s_live; f; f = f->next) {
        if (f->list != list) continue;
        if (is_picture(f)) {
            bool near = fb_near(f);
            if (!near && !f->parked && (f->pic || f->prev)) {
                fb_park(f);
            } else if (near && f->parked) {
                f->parked = false;
                fb_draw(f);             /* asks for its pictures again */
            }
        }
        if (f->f.state == P4_FILE_LOADING || (f->pic && f->pic_st == P4_PIC_WAIT) ||
            (f->prev && f->prev_st == P4_PIC_WAIT))
            busy = true;
    }
    /* Phone 24c: once a second the bubbles in view look at their file's side of the Vault (its mark
     * comes some seconds after it is stored; the file may move or go) */
    static uint32_t s_vt;
    bool vchg = false;
    if (lv_tick_elaps(s_vt) >= 1000) {
        s_vt = lv_tick_get();
        for (fb_t *f = s_live; f; f = f->next) {
            if (f->list != list || f->parked || !f->f.item || f->vdirty || !fb_near(f)) continue;
            if (vault_sig(f->f.item) != f->vsig) f->vdirty = vchg = true;
        }
    }
    if (gen == s_gen && !busy && !s_deferred && !vchg) return false;
    s_gen = gen;
    s_deferred = false;
    bool grew = false;
    for (fb_t *f = s_live; f; f = f->next) {
        if (f->list != list) continue;
        p4_file_t n;
        bool known = fb_read(f, &n);
        if (!known) {
            n.size = f->rec_size;
            n.duration = -1;
        }
        if (f->parked) continue;
        int ch = fb_changed(f, &n, known);
        if (!ch) continue;
        /* never under a finger: building the bubble anew would delete the
         * pressed object and LVGL would drop the press (no click) */
        if (ch == 2 && fb_pressed(f)) {
            s_deferred = true;
            continue;
        }
        f->f = n;
        f->known = known;
        if (ch == 1) {
            fb_progress(f);
        } else {
            fb_draw(f);
            grew = true;
        }
    }
    return grew;
}

/* ======================================================================
 * PictureViewer
 * ====================================================================*/

typedef struct {
    viewer_arg_t *a;
    int pic, prev;              /* the picture at the viewer's size; the preview */
    lv_obj_t *img, *pv, *wait, *ringc, *arc;   /* pv: the preview, scaled */
    lv_timer_t *t;
    uint32_t t0;
    int16_t spin;
    bool ready, full, small;    /* small: the preview is shown */
    bool built;                 /* the push waits for it now (ui_nav_ready counts) */
    bool in;                    /* the push is over: the picture may take the block */
    /* zoom (addendum 3): the picture iw x ih as decoded, drawn at z (1: the
     * whole picture fitted) with its top-left at px, py; dy pulls it down
     * at 1x (a swipe down closes) */
    lv_obj_t *gest;
    lv_timer_t *zt;
    int16_t iw, ih;
    float z, zmax, px, py, dy;
    float rx, ry;               /* the drag's raw position (before the edges' give) */
    bool down, pinch, moved, anim, rebase;
    int16_t lx, ly, sx, sy;     /* the finger: last point, where it went down */
    uint32_t t_down, t_click;
    int16_t cx, cy;             /* the last tap (a double tap) */
    float pz0, pd0, pmx, pmy, ppx, ppy, mx, my;
    float az0, apx0, apy0, ady0, az1, apx1, apy1, ady1;
    uint32_t at0;
    uint32_t f0, ft0;           /* frames at the gesture's start */
    bool counting;
    const char *phase;          /* what is measured: the pinch, the drag, the spring */
    const lv_image_dsc_t *src; /* the picture as decoded */
    int hd;                     /* the sharper one (P4_PIC_VIEWER_HD), asked once zoomed */
    const lv_image_dsc_t *hsrc;
    uint32_t t_still;           /* when the last gesture ended */
    lv_draw_buf_t *vb;          /* zoomed: the screen, composed by the PPA */
    float zq_drawn, px_drawn, py_drawn;
    uint32_t n_comp, comp_us, comp_max, f_last, t_last, gap_max;  /* the gesture's frames */
    uint32_t t_first, f_first, f_drawn;
    lv_obj_t *vmark, *vlater;   /* a video: the play mark, "Video playback comes later" */
    float fx, fy;               /* the point that stays put while the scale changes */
} viewer_ctx_t;

/* ---- zoom: pinch, drag, double tap, swipe down (addendum 3) ---- */

#define Z_DOUBLE        2.5f
#define Z_MAX           4.0f
#define Z_GIVE_IN       0.4f    /* below 1x: how much of the pinch shows */
#define Z_GIVE_OUT      0.3f    /* past the maximum */
#define EDGE_GIVE       0.35f   /* a drag past the picture's edge */
#define CLOSE_DY        120     /* a swipe down at 1x this far closes */
#define TAP_SLOP        12

static void z_bounds(const viewer_ctx_t *c, float z, float *x0, float *x1, float *y0, float *y1)
{
    float w = c->iw * z, h = c->ih * z;
    if (w <= UI_W) *x0 = *x1 = (UI_W - w) / 2;
    else {
        *x0 = UI_W - w;
        *x1 = 0;
    }
    if (h <= UI_H) *y0 = *y1 = (UI_H - h) / 2;
    else {
        *y0 = UI_H - h;
        *y1 = 0;
    }
}

static float z_give(float v, float lo, float hi, float k)
{
    if (v < lo) return lo - (lo - v) * k;
    if (v > hi) return hi + (v - hi) * k;
    return v;
}

/* LVGL scales images on the CPU (its PPA unit takes unscaled ones only):
 * zoomed, the PPA scales the visible part of the picture into a screen
 * sized buffer, which LVGL draws unscaled. The PPA scales in steps of
 * 1/16. At 1x the picture itself is drawn. */
static ppa_client_handle_t s_vz_ppa, s_vz_fill;

/* black where the picture is not: the PPA too (the CPU never writes the
 * buffer, so no cache line of it needs writing out) */
static void z_black(viewer_ctx_t *c, int32_t x, int32_t y, int32_t w, int32_t h)
{
    if (w <= 0 || h <= 0) return;
    ppa_fill_oper_config_t f = {
        .out = { .buffer = c->vb->data, .buffer_size = c->vb->data_size, .pic_w = UI_W, .pic_h = UI_H,
                 .block_offset_x = (uint32_t)x, .block_offset_y = (uint32_t)y,
                 .fill_cm = PPA_FILL_COLOR_MODE_RGB888 },
        .fill_block_w = (uint32_t)w,
        .fill_block_h = (uint32_t)h,
        .mode = PPA_TRANS_MODE_BLOCKING,
    };
    ppa_do_fill(s_vz_fill, &f);
}

static float z_quant(float z)
{
    float q = floorf(z * 16 + 0.5f) / 16;
    return q < 1.0f / 16 ? 1.0f / 16 : q;
}

static bool z_compose(viewer_ctx_t *c, float zq, int32_t px, int32_t py)
{
    /* the sharper picture when it is there: the same geometry, scaled from
     * its own size */
    const lv_image_dsc_t *src = c->hsrc ? c->hsrc : c->src;
    int32_t sw = (int32_t)src->header.w, sh = (int32_t)src->header.h;
    if (c->hsrc) zq = z_quant(zq * c->iw / sw);
    if (!s_vz_ppa) {
        ppa_client_config_t cc = { .oper_type = PPA_OPERATION_SRM, .max_pending_trans_num = 1 };
        if (ppa_register_client(&cc, &s_vz_ppa) != ESP_OK) return false;
        cc.oper_type = PPA_OPERATION_FILL;
        if (ppa_register_client(&cc, &s_vz_fill) != ESP_OK) return false;
    }
    if (!c->vb) {
        /* the heap's, not the shared block's: the sharper picture is
         * decoded and kept in the block while zoomed */
        c->vb = lv_draw_buf_create(UI_W, UI_H, LV_COLOR_FORMAT_RGB888, 0);
        if (!c->vb) return false;
        /* from here only the PPA writes it */
        esp_cache_msync(c->vb->data, c->vb->data_size, ESP_CACHE_MSYNC_FLAG_DIR_C2M | ESP_CACHE_MSYNC_FLAG_INVALIDATE);
    }
    /* the part of the picture on the screen, and where it goes */
    int32_t w = (int32_t)lroundf(sw * zq), h = (int32_t)lroundf(sh * zq);
    int32_t ox0 = px < 0 ? 0 : px, oy0 = py < 0 ? 0 : py;
    int32_t ox1 = px + w > UI_W ? UI_W : px + w, oy1 = py + h > UI_H ? UI_H : py + h;
    if (ox1 <= ox0 || oy1 <= oy0) return false;
    int32_t sx0 = (int32_t)floorf((ox0 - px) / zq), sy0 = (int32_t)floorf((oy0 - py) / zq);
    int32_t sx1 = (int32_t)ceilf((ox1 - px) / zq), sy1 = (int32_t)ceilf((oy1 - py) / zq);
    if (sx1 > sw) sx1 = sw;
    if (sy1 > sh) sy1 = sh;
    /* the block the PPA writes stays inside the screen */
    while (sx1 > sx0 && ox0 + (int32_t)lroundf((sx1 - sx0) * zq) > UI_W) sx1--;
    while (sy1 > sy0 && oy0 + (int32_t)lroundf((sy1 - sy0) * zq) > UI_H) sy1--;
    if (sx1 <= sx0 || sy1 <= sy0) return false;
    int32_t bw = (int32_t)lroundf((sx1 - sx0) * zq), bh = (int32_t)lroundf((sy1 - sy0) * zq);
    uint8_t *d = c->vb->data;
    z_black(c, 0, 0, UI_W, oy0);
    z_black(c, 0, oy0 + bh, UI_W, UI_H - oy0 - bh);
    z_black(c, 0, oy0, ox0, bh);
    z_black(c, ox0 + bw, oy0, UI_W - ox0 - bw, bh);
    ppa_srm_oper_config_t sc = {
        .in = {
            .buffer = src->data,
            .pic_w = (uint32_t)sw,
            .pic_h = (uint32_t)sh,
            .block_w = (uint32_t)(sx1 - sx0),
            .block_h = (uint32_t)(sy1 - sy0),
            .block_offset_x = (uint32_t)sx0,
            .block_offset_y = (uint32_t)sy0,
            .srm_cm = PPA_SRM_COLOR_MODE_RGB888,
        },
        .out = {
            .buffer = d,
            .buffer_size = c->vb->data_size,
            .pic_w = UI_W,
            .pic_h = UI_H,
            .block_offset_x = (uint32_t)ox0,
            .block_offset_y = (uint32_t)oy0,
            .srm_cm = PPA_SRM_COLOR_MODE_RGB888,
        },
        .rotation_angle = PPA_SRM_ROTATION_ANGLE_0,
        .scale_x = zq,
        .scale_y = zq,
        .mode = PPA_TRANS_MODE_BLOCKING,
    };
    /* the PPA rounds the scaled block its own way: one source pixel less
     * on the side it overshoots */
    for (int k = 0; k < 3; k++) {
        esp_err_t err = ppa_do_scale_rotate_mirror(s_vz_ppa, &sc);
        if (err == ESP_OK) return true;
        if (sc.in.block_w > 1) sc.in.block_w--;
        if (sc.in.block_h > 1) sc.in.block_h--;
    }
    return false;
}

static void z_apply(viewer_ctx_t *c)
{
    /* the scale the PPA really draws (1/16 steps of the source's size), and
     * the place for it: the point that stays put (the fingers' middle, the
     * double tap's point) stays where the continuous scale has it. Placed
     * for the continuous scale instead, the picture jumped by up to 7 px
     * at every step (Sascha: it trembled while zooming). */
    float zq = z_quant(c->z);
    if (c->hsrc && c->hsrc->header.w) {
        float k = (float)c->iw / (float)c->hsrc->header.w;
        zq = z_quant(c->z * k) / k;
    }
    float r = c->z > 0 ? zq / c->z : 1;
    int32_t px = (int32_t)lroundf(c->fx - (c->fx - c->px) * r);
    int32_t py = (int32_t)lroundf(c->fy - (c->fy - c->py) * r + c->dy);
    if (zq == 1.0f || !c->src) {
        /* the picture itself */
        if (lv_image_get_src(c->img) != c->src) {
            lv_image_set_src(c->img, c->src);
            lv_obj_set_size(c->img, c->iw, c->ih);
        }
        /* centred, a swipe down pulls it (its place from the top left:
         * created centred, a position would be taken from the centre) */
        lv_obj_set_align(c->img, LV_ALIGN_TOP_LEFT);
        lv_obj_set_pos(c->img, (UI_W - c->iw) / 2, (UI_H - c->ih) / 2 + (int32_t)lroundf(c->dy));
        c->zq_drawn = 1;
        return;
    }
    if (zq == c->zq_drawn && px == (int32_t)c->px_drawn && py == (int32_t)c->py_drawn) return;
    /* one composition a frame: the last one is on the panel first */
    if (c->n_comp && ui_fps_frames() == c->f_drawn) return;
    int64_t t0 = esp_timer_get_time();
    if (!z_compose(c, zq, px, py)) return;
    uint32_t us = (uint32_t)(esp_timer_get_time() - t0);
    c->n_comp++;
    c->comp_us += us;
    if (us > c->comp_max) c->comp_max = us;
    if (c->t_last && lv_tick_elaps(c->t_last) > c->gap_max) c->gap_max = lv_tick_elaps(c->t_last);
    c->t_last = lv_tick_get();
    c->f_drawn = c->f_last = ui_fps_frames();
    if (!c->t_first) {
        c->t_first = c->t_last;
        c->f_first = c->f_last;
    }
    c->zq_drawn = zq;
    c->px_drawn = (float)px;
    c->py_drawn = (float)py;
    if (lv_image_get_src(c->img) != (const void *)c->vb) {
        lv_image_set_src(c->img, c->vb);
        lv_obj_set_size(c->img, UI_W, UI_H);
        lv_obj_set_align(c->img, LV_ALIGN_TOP_LEFT);
        lv_obj_set_pos(c->img, 0, 0);
    }
    lv_obj_invalidate(c->img);
}

static void z_count(viewer_ctx_t *c, bool on);

/* a new phase of the gesture is measured on its own */
static void z_phase(viewer_ctx_t *c, const char *what)
{
    z_count(c, false);
    c->phase = what;
    z_count(c, true);
}

static void z_count(viewer_ctx_t *c, bool on)
{
    if (on && !c->counting) {
        c->counting = true;
        c->f0 = ui_fps_frames();
        c->ft0 = lv_tick_get();
        c->n_comp = c->comp_us = c->comp_max = c->gap_max = 0;
        c->t_last = c->t_first = 0;
    } else if (!on && c->counting) {
        c->counting = false;
        /* while it moved: from the first change to the last one shown */
        uint32_t ms = c->t_first ? c->t_last - c->t_first : 0, n = c->t_first ? c->f_last - c->f_first : 0;
        if (ms >= 100)
            ESP_LOGI("UI_FILES", "viewer zoom, %s: %lu frames in %lu ms of motion (%lu fps), %lu composed by the "
                     "PPA (%lu us each, longest %lu us), longest gap between changes %lu ms; at %.2fx",
                     c->phase ? c->phase : "?", (unsigned long)n, (unsigned long)ms, (unsigned long)(n * 1000 / ms),
                     (unsigned long)c->n_comp,
                     (unsigned long)(c->n_comp ? c->comp_us / c->n_comp : 0), (unsigned long)c->comp_max,
                     (unsigned long)c->gap_max, (double)c->z);
    }
}

/* to zoom z1 around the screen point (ax, ay), within the edges, on the
 * board spring */
static void z_settle(viewer_ctx_t *c, float z1, float ax, float ay, float dy1)
{
    bool moves = true;
    if (z1 < 1) z1 = 1;
    if (z1 > c->zmax) z1 = c->zmax;
    float kx = (ax - c->px) / c->z, ky = (ay - c->py) / c->z;
    float x = ax - kx * z1, y = ay - ky * z1, x0, x1, y0, y1;
    c->fx = ax;             /* the spring scales about this point */
    c->fy = ay;
    z_bounds(c, z1, &x0, &x1, &y0, &y1);
    x = x < x0 ? x0 : x > x1 ? x1 : x;
    y = y < y0 ? y0 : y > y1 ? y1 : y;
    moves = fabsf(z1 - c->z) > 0.001f || fabsf(x - c->px) > 0.5f || fabsf(y - c->py) > 0.5f ||
            fabsf(dy1 - c->dy) > 0.5f;
    if (!moves) {
        /* already where it belongs */
        c->anim = false;
        if (!c->down) z_count(c, false);
        return;
    }
    c->az0 = c->z;
    c->apx0 = c->px;
    c->apy0 = c->py;
    c->ady0 = c->dy;
    c->az1 = z1;
    c->apx1 = x;
    c->apy1 = y;
    c->ady1 = dy1;
    c->at0 = lv_tick_get();
    c->anim = true;
    z_phase(c, "spring");
}

static void z_settle_here(viewer_ctx_t *c)
{
    z_settle(c, c->z, c->pinch ? c->mx : UI_W / 2, c->pinch ? c->my : UI_H / 2, 0);
}

static void z_tick(lv_timer_t *t)
{
    ui_page_t *p = lv_timer_get_user_data(t);
    viewer_ctx_t *c = p->ctx;
    if (!c->full || c->vmark || ui_nav_top() != p) return;
    int16_t x[2], y[2];
    int n = p4_board_touch_points(x, y, 2);
    if (n == 2) {
        float mx = (x[0] + x[1]) / 2.0f, my = (y[0] + y[1]) / 2.0f;
        float d = sqrtf((float)(x[0] - x[1]) * (x[0] - x[1]) + (float)(y[0] - y[1]) * (y[0] - y[1]));
        if (d < 1) d = 1;
        if (!c->pinch) {
            /* the pinch starts: what lies under the fingers stays there */
            c->pinch = true;
            c->anim = false;
            c->pz0 = c->z;
            c->pd0 = d;
            c->pmx = mx;
            c->pmy = my;
            c->ppx = c->px;
            c->ppy = c->py;
            c->dy = 0;
            z_phase(c, "pinch");
        }
        float zr = c->pz0 * d / c->pd0;
        float z = zr < 1 ? 1 - (1 - zr) * Z_GIVE_IN : zr > c->zmax ? c->zmax + (zr - c->zmax) * Z_GIVE_OUT : zr;
        float kx = (c->pmx - c->ppx) / c->pz0, ky = (c->pmy - c->ppy) / c->pz0;
        c->z = z;
        c->px = mx - kx * z;
        c->py = my - ky * z;
        c->mx = mx;
        c->my = my;
        c->fx = mx;
        c->fy = my;
        z_apply(c);
        return;
    }
    if (c->pinch) {
        /* a finger left: back within the limits, a finger still down drags on */
        z_settle_here(c);
        c->pinch = false;
        c->rebase = true;
        c->rx = c->anim ? c->apx1 : c->px;
        c->ry = c->anim ? c->apy1 : c->py;
    }
    if (c->anim) {
        uint32_t ms = lv_tick_elaps(c->at0), total = ui_spring_ms(UI_SPRING_STAGE);
        float k = ui_spring_at(UI_SPRING_STAGE, (int32_t)ms) / 1024.0f;
        if (ms >= total) k = 1;
        c->z = c->az0 + (c->az1 - c->az0) * k;
        c->px = c->apx0 + (c->apx1 - c->apx0) * k;
        c->py = c->apy0 + (c->apy1 - c->apy0) * k;
        c->dy = c->ady0 + (c->ady1 - c->ady0) * k;
        z_apply(c);
        if (ms >= total) {
            c->anim = false;
            c->t_still = lv_tick_get();
            if (!c->down) z_count(c, false);
        }
    }
    /* zoomed and still: the sharper picture is asked for; back at 1x it
     * goes (its memory back) */
    bool still = !c->down && !c->pinch && !c->anim;
    if (still && c->z >= 1.25f && !c->hd && lv_tick_elaps(c->t_still) > 250 && c->a)
        c->hd = c->a->item ? p4_files_pic_item(c->a->item, P4_PIC_VIEWER_HD)
                           : p4_files_pic_get(c->a->slot, c->a->id, P4_PIC_VIEWER_HD);
    if (c->hsrc && p4_files_pic_state(c->hd, NULL) != P4_PIC_READY) {
        /* the block was needed elsewhere: back to the picture of its own */
        c->hsrc = NULL;
        c->zq_drawn = 0;
        ESP_LOGI("UI_FILES", "viewer: the sharper picture went (the block was needed)");
    }
    if (c->hd && !c->hsrc) {
        const lv_image_dsc_t *h = NULL;
        p4_pic_state_t hs = p4_files_pic_state(c->hd, &h);
        if (hs == P4_PIC_READY && h) {
            esp_cache_msync((void *)h->data, h->data_size, ESP_CACHE_MSYNC_FLAG_DIR_C2M | ESP_CACHE_MSYNC_FLAG_UNALIGNED);
            c->hsrc = h;
            c->zq_drawn = 0;            /* drawn again from it */
            ESP_LOGI("UI_FILES", "viewer: the sharper picture %ux%u", (unsigned)h->header.w, (unsigned)h->header.h);
        }
    }
    if (still && c->z <= 1.001f && c->hd) {
        c->hsrc = NULL;
        c->zq_drawn = 0;
        p4_files_pic_release(c->hd);
        c->hd = 0;
    }
    /* what a skipped frame left undrawn (one composition a frame) */
    z_apply(c);
}

static void z_press(lv_event_t *e)
{
    ui_page_t *p = lv_event_get_user_data(e);
    viewer_ctx_t *c = p->ctx;
    if (!c->full || c->vmark) return;      /* a video's preview: no zoom */
    lv_event_code_t code = lv_event_get_code(e);
    lv_point_t pt;
    lv_indev_get_point(lv_indev_active(), &pt);
    if (code == LV_EVENT_PRESSED) {
        c->down = true;
        c->moved = false;
        c->anim = false;
        c->sx = c->lx = (int16_t)pt.x;
        c->sy = c->ly = (int16_t)pt.y;
        c->rx = c->px;
        c->ry = c->py;
        c->t_down = lv_tick_get();
        return;
    }
    if (code == LV_EVENT_PRESSING) {
        if (c->pinch) return;
        if (c->rebase) {
            c->rebase = false;
            c->lx = (int16_t)pt.x;
            c->ly = (int16_t)pt.y;
            return;
        }
        int dx = pt.x - c->lx, dyy = pt.y - c->ly;
        c->lx = (int16_t)pt.x;
        c->ly = (int16_t)pt.y;
        if (abs(pt.x - c->sx) > TAP_SLOP || abs(pt.y - c->sy) > TAP_SLOP) {
            if (!c->moved) z_phase(c, "drag");
            c->moved = true;
        }
        if (!c->moved) return;
        if (c->z <= 1.01f) {
            /* at 1x: down pulls the picture towards closing */
            c->dy += dyy;
            if (c->dy < 0) c->dy *= EDGE_GIVE;
        } else {
            float x0, x1, y0, y1;
            z_bounds(c, c->z, &x0, &x1, &y0, &y1);
            c->rx += dx;
            c->ry += dyy;
            c->px = z_give(c->rx, x0, x1, EDGE_GIVE);
            c->py = z_give(c->ry, y0, y1, EDGE_GIVE);
        }
        z_apply(c);
        return;
    }
    if (code == LV_EVENT_RELEASED || code == LV_EVENT_PRESS_LOST) {
        c->down = false;
        c->t_still = lv_tick_get();
        if (c->pinch) return;
        if (!c->moved && lv_tick_elaps(c->t_down) < 300) {
            /* a tap; two close together: 1x and 2.5x at the tapped point */
            if (lv_tick_elaps(c->t_click) < 320 && abs(pt.x - c->cx) < 40 && abs(pt.y - c->cy) < 40) {
                c->t_click = 0;
                float z1 = c->z > 1.05f ? 1.0f : (Z_DOUBLE < c->zmax ? Z_DOUBLE : c->zmax);
                z_settle(c, z1, pt.x, pt.y, 0);
            } else {
                c->t_click = lv_tick_get();
                c->cx = (int16_t)pt.x;
                c->cy = (int16_t)pt.y;
            }
            return;
        }
        if (c->z <= 1.01f && c->dy > CLOSE_DY) {
            z_count(c, false);
            ui_nav_pop();
            return;
        }
        z_settle(c, c->z, UI_W / 2, UI_H / 2, 0);
    }
}

/* the picture is there: zoom may begin */
static void z_start(ui_page_t *p, const lv_image_dsc_t *img)
{
    viewer_ctx_t *c = p->ctx;
    c->src = img;
    c->iw = (int16_t)img->header.w;
    c->ih = (int16_t)img->header.h;
    /* the PPA reads the picture from memory: what the decoder wrote, out
     * of the cache */
    esp_cache_msync((void *)img->data, img->data_size, ESP_CACHE_MSYNC_FLAG_DIR_C2M | ESP_CACHE_MSYNC_FLAG_UNALIGNED);
    c->z = 1;
    c->px = (UI_W - c->iw) / 2.0f;
    c->py = (UI_H - c->ih) / 2.0f;
    c->dy = 0;
    c->fx = UI_W / 2.0f;
    c->fy = UI_H / 2.0f;
    uint16_t sw = 0, sh = 0;
    float zm = 1;
    if (p4_files_pic_source(c->pic, &sw, &sh) && c->iw > 0) zm = (float)sw / c->iw;
    c->zmax = zm < 1 ? 1 : zm > Z_MAX ? Z_MAX : zm;
    lv_obj_set_size(c->img, c->iw, c->ih);
    lv_image_set_inner_align(c->img, LV_IMAGE_ALIGN_TOP_LEFT);
    c->zq_drawn = 1;
    z_apply(c);
    if (!c->zt) c->zt = lv_timer_create(z_tick, 8, p);
    p4_board_touch_keep(true);                  /* two fingers are the pinch */
}

/* a video (addendum 3): its preview, fitted into the screen (scaled up by
 * the PPA once, in 1/16 steps), the play mark over it and the line that
 * playback comes later */
static void video_show(viewer_ctx_t *c, const lv_image_dsc_t *img)
{
    c->src = img;
    c->iw = (int16_t)img->header.w;
    c->ih = (int16_t)img->header.h;
    esp_cache_msync((void *)img->data, img->data_size, ESP_CACHE_MSYNC_FLAG_DIR_C2M | ESP_CACHE_MSYNC_FLAG_UNALIGNED);
    float z = fminf((float)UI_W / c->iw, (float)UI_H / c->ih);
    z = floorf(z * 16) / 16;
    int32_t w = c->iw, h = c->ih;
    if (z > 1) {
        w = (int32_t)lroundf(c->iw * z);
        h = (int32_t)lroundf(c->ih * z);
    }
    if (z > 1 && z_compose(c, z, (UI_W - w) / 2, (UI_H - h) / 2)) {
        lv_image_set_src(c->img, c->vb);
        lv_obj_set_size(c->img, UI_W, UI_H);
        lv_obj_set_pos(c->img, 0, 0);
    } else {
        w = c->iw;
        h = c->ih;
        lv_image_set_src(c->img, img);
    }
    lv_obj_invalidate(c->img);
    ESP_LOGI("UI_FILES", "viewer: a video's preview %dx%d shown %ldx%ld at %ld,%ld", c->iw, c->ih, (long)w, (long)h,
             (long)(UI_W - w) / 2, (long)(UI_H - h) / 2);
    lv_obj_set_hidden(c->vmark, false);
    lv_obj_set_hidden(c->vlater, false);
}

static void viewer_info(lv_event_t *e)
{
    (void)e;
    if (!ui_nav_busy() && s_view.item) ui_vault_file_detail(s_view.item, -1, NULL, NULL);
}

static void viewer_back(lv_event_t *e)
{
    (void)e;
    ui_nav_pop();
}

static void viewer_ring(viewer_ctx_t *c, bool on)
{
    lv_obj_set_hidden(c->ringc, !on);
}

static void viewer_note(viewer_ctx_t *c, ui_str_t s)
{
    viewer_ring(c, false);
    lv_label_set_text(c->wait, ui_str(s));
    lv_obj_set_hidden(c->wait, false);
}

/* The viewer opens at once: the preview large (scaled to the screen) with
 * the ring, the download's share while it loads and a turning arc while it
 * is decoded; then the picture swaps in. A vault photo is there already. */
static void viewer_poll(lv_timer_t *t)
{
    ui_page_t *p = lv_timer_get_user_data(t);
    viewer_ctx_t *c = p->ctx;
    if (!c->a) {
        lv_timer_pause(t);
        if (!c->ready) {
            c->ready = true;
            ui_nav_ready(p);
        }
        return;
    }
    /* the file: there, loading, or not to be had */
    p4_file_t f;
    memset(&f, 0, sizeof(f));
    bool there = c->a->item != 0;
    if (!there && p4_files_get(c->a->slot, c->a->id, &f)) there = f.state == P4_FILE_STORED || f.state == P4_FILE_RAM;
    /* the picture after the push: its decode takes the shared block, which
     * the page change needs for its pictures */
    if (there && !c->pic && c->in)
        c->pic = c->a->item ? p4_files_pic_item(c->a->item, P4_PIC_VIEWER)
                            : p4_files_pic_get(c->a->slot, c->a->id, P4_PIC_VIEWER);
    const lv_image_dsc_t *img = NULL;
    p4_pic_state_t st = c->pic ? p4_files_pic_state(c->pic, &img) : P4_PIC_WAIT;
    if (st == P4_PIC_READY && img) {
        /* the picture over the preview, which goes */
        if (c->vmark) {
            video_show(c, img);
        } else {
            lv_image_set_src(c->img, img);
            z_start(p, img);
        }
        if (!c->vmark) {
            /* where it really is on the screen */
            lv_obj_update_layout(c->img);
            lv_area_t ia;
            lv_obj_get_coords(c->img, &ia);
            ESP_LOGI("UI_FILES", "viewer: the picture %ux%u at %ld,%ld on the screen", (unsigned)img->header.w,
                     (unsigned)img->header.h, (long)ia.x1, (long)ia.y1);
        }
        lv_image_set_src(c->pv, NULL);
        lv_obj_set_hidden(c->pv, true);
        if (c->prev) p4_files_pic_release(c->prev);
        c->prev = 0;
        c->full = true;
        c->small = false;
        viewer_ring(c, false);
        lv_obj_set_hidden(c->wait, true);
        lv_timer_pause(t);
    } else {
        /* the preview, large, until the picture is there */
        if (!c->prev && !c->a->item && f.has_preview) c->prev = p4_files_pic_get(c->a->slot, c->a->id, P4_PIC_VIEWPREV);
        const lv_image_dsc_t *pv = NULL;
        if (!c->small && c->prev && p4_files_pic_state(c->prev, &pv) == P4_PIC_READY && pv) {
            lv_image_set_src(c->pv, pv);
            ESP_LOGI("UI_FILES", "viewer: the preview %ux%u at %d,%d", (unsigned)pv->header.w,
                     (unsigned)pv->header.h, (int)(UI_W - (int)pv->header.w) / 2, (int)(UI_H - (int)pv->header.h) / 2);
            c->small = true;
        }
        if (st == P4_PIC_TOO_LARGE || st == P4_PIC_BAD) {
            viewer_note(c, S_FILE_TOO_LARGE);
            lv_timer_pause(t);
        } else if (!there && c->a->slot >= 0 &&
                   (f.state == P4_FILE_FAILED || f.state == P4_FILE_DECLINED || f.state == P4_FILE_ASK ||
                    f.state == P4_FILE_TAP)) {
            viewer_note(c, S_FILE_FAILED);
        } else if (!there && (f.state == P4_FILE_GONE || f.state == P4_FILE_REMOVED || f.state == P4_FILE_NO_CARD)) {
            viewer_note(c, f.state == P4_FILE_NO_CARD ? S_FILE_NO_CARD : S_FILE_GONE);
            lv_timer_pause(t);
        } else {
            lv_obj_set_hidden(c->wait, true);
            viewer_ring(c, true);
            if (f.state == P4_FILE_LOADING && f.size) {
                uint64_t v = f.done * 1000 / f.size;
                lv_arc_set_rotation(c->arc, 270);
                lv_arc_set_bg_angles(c->arc, 0, 360);
                lv_arc_set_angles(c->arc, 0, (lv_value_precise_t)(v > 1000 ? 360 : v * 360 / 1000));
            } else {
                /* queued or decoding: a quarter that turns */
                c->spin = (int16_t)((c->spin + 12) % 360);
                lv_arc_set_rotation(c->arc, c->spin);
                lv_arc_set_angles(c->arc, 0, 90);
            }
        }
    }
    /* the page change waits for the preview, not longer than a moment */
    if (!c->ready && c->built && (c->full || c->small || lv_tick_elaps(c->t0) > 150)) {
        c->ready = true;
        ui_nav_ready(p);
    }
}

static void viewer_build(ui_page_t *p)
{
    viewer_ctx_t *c = p->ctx;
    c->a = s_view.id[0] ? &s_view : NULL;
    lv_obj_set_style_bg_color(p->root, lv_color_black(), 0);
    lv_obj_set_style_bg_opa(p->root, LV_OPA_COVER, 0);
    /* two images, both whole and fitted into the screen by the decoder,
     * centred, never scaled here: the preview (the message's own small
     * picture, P4_PIC_VIEWPREV) until the picture is there, then the
     * picture above it in the same rectangle (addendum 3: the bubble's
     * 300 x 200 crop of the preview, scaled up, had shown another part
     * of the picture at another size) */
    c->pv = lv_image_create(p->root);
    lv_obj_set_size(c->pv, UI_W, UI_H);
    lv_obj_center(c->pv);
    lv_obj_set_clickable(c->pv, false);
    lv_image_set_inner_align(c->pv, LV_IMAGE_ALIGN_CENTER);
    c->img = lv_image_create(p->root);
    lv_obj_set_size(c->img, UI_W, UI_H);
    lv_obj_center(c->img);
    lv_obj_set_clickable(c->img, false);
    lv_image_set_inner_align(c->img, LV_IMAGE_ALIGN_CENTER);
    /* the gestures: one finger through LVGL, the second one from the panel
     * (p4_board_touch_points) */
    c->gest = ui_box(p->root);
    lv_obj_set_size(c->gest, UI_W, UI_H);
    lv_obj_set_clickable(c->gest, true);
    /* a drag moves the picture, never the page (no scroll chain, no
     * gesture passed up) */
    lv_obj_set_scrollable(c->gest, false);
    lv_obj_set_scroll_chain(c->gest, false);
    lv_obj_set_gesture_bubble(c->gest, false);
    lv_obj_add_event_cb(c->gest, z_press, LV_EVENT_PRESSED, p);
    lv_obj_add_event_cb(c->gest, z_press, LV_EVENT_PRESSING, p);
    lv_obj_add_event_cb(c->gest, z_press, LV_EVENT_RELEASED, p);
    lv_obj_add_event_cb(c->gest, z_press, LV_EVENT_PRESS_LOST, p);
    /* the ring as on the bubble: 64 px, rgba(10,10,11,.55) */
    c->ringc = pill(p->root, UI_C_ON_GOLD, 140);
    lv_obj_set_size(c->ringc, RING_PIC, RING_PIC);
    lv_obj_center(c->ringc);
    lv_obj_set_clickable(c->ringc, false);
    c->arc = ring(c->ringc, 58, 4, UI_C_GOLD_LIGHT, 46, true);
    lv_obj_center(c->arc);
    lv_obj_set_hidden(c->ringc, true);
    if (c->a && c->a->video) {
        /* a video: the play mark (64 px, as the ring) and the honest line */
        c->vmark = pill(p->root, UI_C_ON_GOLD, 140);
        lv_obj_set_size(c->vmark, RING_PIC, RING_PIC);
        lv_obj_center(c->vmark);
        lv_obj_set_clickable(c->vmark, false);
        lv_obj_t *pl = lv_image_create(c->vmark);
        lv_image_set_src(pl, &ui_img_play_32);
        lv_obj_align(pl, LV_ALIGN_CENTER, 2, 0);
        lv_obj_set_hidden(c->vmark, true);
        c->vlater = ui_label_center(p->root, UI_F_BODY, UI_C_TEXT, 22, UI_W - 48, ui_str(S_VIDEO_LATER));
        lv_obj_set_style_bg_color(c->vlater, lv_color_black(), 0);
        lv_obj_set_style_bg_opa(c->vlater, 160, 0);
        lv_obj_set_style_radius(c->vlater, 12, 0);
        lv_obj_set_style_pad_ver(c->vlater, 8, 0);
        lv_obj_align(c->vlater, LV_ALIGN_BOTTOM_MID, 0, -40);
        lv_obj_set_hidden(c->vlater, true);
    }
    c->wait = ui_label_center(p->root, UI_F_BODY, UI_C_TEXT_SECONDARY, 22, UI_W - 48, ui_str(S_FILE_TOO_LARGE));
    lv_obj_align(c->wait, LV_ALIGN_CENTER, 0, RING_PIC);
    lv_obj_set_hidden(c->wait, true);
    /* the header: Back, the contact, the day and time */
    lv_obj_t *back = ui_back_button(p->root, viewer_back, NULL);
    lv_obj_align(back, LV_ALIGN_TOP_LEFT, 6, 14);
    if (c->a && c->a->item) {
        /* addendum 4: a vault picture's page (its details, removing them).
         * Phone 18s: the Leuchtring "i" (ring 40 px, the glyph 2.4 px
         * #FFF3C4) in a 48 x 48 touch area at the bar's right end, its
         * centre at the back arrow's height (y 44: Back is 60 px at 14) */
        lv_obj_t *info = ui_box(p->root);
        lv_obj_set_size(info, 48, 48);
        lv_obj_align(info, LV_ALIGN_TOP_RIGHT, -16, 14 + 30 - 24);
        lv_obj_set_clickable(info, true);
        ui_overflow(info, 16);
        ui_icon(info, &ui_img_lr_info_40, 40);
        lv_obj_center(lv_obj_get_child(info, 0));
        lv_obj_set_style_opa(info, LV_OPA_60, LV_STATE_PRESSED);
        ui_a11y_name(info, ui_str(S_VIEWER_INFO));
        lv_obj_add_event_cb(info, viewer_info, LV_EVENT_CLICKED, NULL);
    }
    lv_obj_t *hd = ui_box(p->root);
    lv_obj_set_size(hd, UI_W - 2 * 76, LV_SIZE_CONTENT);
    lv_obj_align(hd, LV_ALIGN_TOP_MID, 0, 24);
    lv_obj_set_flex_flow(hd, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_flex_align(hd, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_set_style_pad_row(hd, 2, 0);
    lv_obj_set_clickable(hd, false);
    if (c->a) {
        lv_obj_t *n = ui_label(hd, UI_F_HEAD, UI_C_TEXT, 22, c->a->contact);
        lv_label_set_long_mode(n, LV_LABEL_LONG_MODE_DOTS);
        lv_obj_set_style_max_width(n, UI_W - 2 * 76, 0);
        char d[40] = "", tm[8] = "", line[56];
        if (c->a->ts > 0) {
            ui_time_day(c->a->ts, d, sizeof(d));
            ui_time_clock(c->a->ts, tm, sizeof(tm));
        }
        snprintf(line, sizeof(line), "%s, %s", d, tm);
        ui_label(hd, UI_F_CAPTION, UI_C_TEXT_SECONDARY, 16, line);
        if (c->a->caption[0]) {
            /* Phone 19j: without its markup, a secret as a word */
            char plain[SG_INFO_CAPTION_MAX + 16];
            if (!ui_md_plain(c->a->caption, strlen(c->a->caption), ui_str(S_SECRET), plain, sizeof(plain)))
                snprintf(plain, sizeof(plain), "%s", c->a->caption);
            lv_obj_t *cap = ui_label_center(p->root, ui_emoji_font(UI_F_BODY), UI_C_TEXT, 22, UI_W - 48,
                                            plain);
            memset(plain, 0, sizeof(plain));
            lv_obj_align(cap, LV_ALIGN_BOTTOM_MID, 0, -28);
        }
    }
    c->t0 = lv_tick_get();
    c->t = lv_timer_create(viewer_poll, 30, p);
    viewer_poll(c->t);
    c->built = true;
}

static void viewer_shown(ui_page_t *p)
{
    viewer_ctx_t *c = p->ctx;
    c->in = true;
    if (c->t) {
        lv_timer_resume(c->t);
        viewer_poll(c->t);
    }
}

static void viewer_destroy(ui_page_t *p)
{
    viewer_ctx_t *c = p->ctx;
    if (c->t) lv_timer_delete(c->t);
    c->t = NULL;
    if (c->zt) lv_timer_delete(c->zt);
    c->zt = NULL;
    p4_board_touch_keep(false);
    z_count(c, false);
    lv_image_set_src(c->img, NULL);
    if (c->vb) lv_draw_buf_destroy(c->vb);
    c->vb = NULL;
    c->src = NULL;
    c->hsrc = NULL;
    if (c->hd) p4_files_pic_release(c->hd);
    c->hd = 0;
    lv_image_set_src(c->pv, NULL);
    if (c->pic) p4_files_pic_release(c->pic);
    if (c->prev) p4_files_pic_release(c->prev);
    c->pic = c->prev = 0;
    c->a = NULL;
}

void ui_files_wipe(void)
{
    /* the lock (the core is stopping): a removal not handed over yet is
     * dropped; its attachment stays marked removed, so its row stays gone */
    if (s_rm_t) lv_timer_delete(s_rm_t);
    s_rm_t = NULL;
    sodium_memzero(s_rm, sizeof(s_rm));
    s_nrm = 0;
    sodium_memzero(&s_view, sizeof(s_view));
    sodium_memzero(&s_fs, sizeof(s_fs));
}

const ui_page_def_t ui_pg_viewer = {
    .name = "picture",
    .build = viewer_build,
    .destroy = viewer_destroy,
    .shown = viewer_shown,
    .ctx_size = sizeof(viewer_ctx_t),
    .wait_ready = true,
};
