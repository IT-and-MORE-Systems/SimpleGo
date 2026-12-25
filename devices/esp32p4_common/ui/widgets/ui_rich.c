/**
 * SimpleGo - ui_rich.c
 * Phone 19j: a message's SimpleX formatting, laid out once and drawn.
 *
 * The layout: every block of the parsed message becomes text fragments (a
 * run of one look on one line) and boxes (chips, code cards, the quote's
 * bar, rules, table shading and lines), in the coordinates of a canvas.
 * Canvas 0 is the object itself; a code block or a table wider than the
 * bubble gets a canvas of its own inside a sideways scroller. No label
 * objects: a formatted message costs a few objects, whatever it holds.
 *
 * Phone 24e: drawn as fewer draw tasks. Each fragment was a draw task of
 * its own; LVGL finds a new task's place by walking the layer's list and
 * checks each task against every older one before it runs, so a screen of
 * formatted text (some 100 fragments) cost more in the tasks than in the
 * letters. Fragments of one look that start at the same x on lines a
 * steady step apart (a paragraph's lines, a list item's) are drawn as one
 * label of up to GROUP_LINES lines, joined by line breaks, its line space
 * the step: LVGL places each line where the fragment was, and clips the
 * letters to the layer only, never to a task's area, so the pixels are
 * the same. A hidden secret is drawn on its own as before. The groups are
 * sorted by their top, so a frame looks only at the ones in view.
 *
 * Copyright (C) 2026 Sascha Dämgen, IT & MORE Systems
 * SPDX-License-Identifier: AGPL-3.0
 */
#include "ui_rich.h"

#include <stdio.h>
#include <string.h>

#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "lvgl_private.h"
#include "sdkconfig.h"

#include "sg_markdown.h"
#include "ui_bcache.h"
#include "ui_emoji.h"
#include "ui_theme.h"

#define SHOW_MAX        512     /* bytes of a message's text shown, as a plain bubble */
#define CANVAS_MAX      12
#define COL_MAX         16
#define LEVELS          7
#define CODE_PAD_X      8
#define CODE_PAD_Y      6
#define CELL_PAD_X      8
#define CELL_PAD_Y      3
#define CELL_MAX_W      420     /* a wider cell wraps */
#define INDENT          16      /* per list level */
#define BAR_H           8       /* under a scroller's content */
#define GROUP_LINES     8       /* Phone 24e: lines in one draw task at most */
#if CONFIG_SIMPLEGO_TEST_SERIAL_BY_DEVICE
static int s_group_lines = GROUP_LINES;     /* tests: "rich lines N" (the next object laid out) */
#undef GROUP_LINES
#define GROUP_LINES s_group_lines
#endif
#define GROUP_OPEN      8       /* groups that can still grow while the fragments are walked */

/* readable on the received bubble and on the dark chip of the accent one
 * (both #1C1C1F): 5.8:1 or more */
static const uint32_t s_tint[] = { 0, 0xFF6B6B, 0x5CD685, 0x6CB2FF, 0xF5D547, 0x4FD8E0, 0xF07BE0 };
#define CODE_BG_IN      0x0F0F11    /* code on the received bubble */
#define CODE_OPA_OWN    26          /* black over the accent bubble */

enum { F_BODY, F_ITALIC, F_BOLD, F_SMALL, F_MONO, F_H1, F_H2, F_H3, F_N };
/* Phone 24: the body is Inter 15 on 20 (the new bubbles) */
static const uint8_t s_lh[F_N] = { 20, 20, 20, 18, 20, 34, 29, 25 };

#define FR_STRIKE   0x01
#define FR_UNDER    0x02
#define FR_CODE     0x04        /* on a code chip */
#define FR_TINT     0x08        /* a colour on the accent bubble: on a dark chip */
#define FR_SECRET   0x10

typedef struct {
    uint32_t color;
    uint16_t link;              /* url index + 1 */
    uint8_t font, flags, secret, opa;
} look_t;

typedef struct {
    int16_t x, y, w;
    uint16_t len;
    uint32_t off;               /* in rich_t.text */
    uint32_t color;
    uint16_t link;
    uint8_t font, flags, secret, opa, canvas;
} frag_t;

typedef struct {
    int16_t x1, y1, x2, y2;
    uint32_t color;
    uint8_t opa, radius, canvas, full;  /* full: as wide as the object */
} box_t;

typedef struct { uint32_t off, len; } str_t;

/* Phone 24e: fragments of one look drawn as one label */
typedef struct {
    int16_t x, y, w, h;         /* in the canvas; h: to the last line's bottom */
    uint32_t off, len;          /* in rich_t.gtext */
    uint32_t color;
    int16_t space;              /* the label's line space: the step less the font's line height */
    uint8_t font, flags, opa, canvas;
} grp_t;

typedef struct rich rich_t;

typedef struct {
    rich_t *r;
    lv_obj_t *obj;
    int16_t y, w, h;            /* a scroller: its place, its content */
    uint8_t idx;
} canvas_t;

struct rich {
    ui_rich_cfg_t cfg;
    char *text;                 /* the display text and the addresses */
    size_t text_len, text_cap;
    frag_t *frag;
    uint32_t n_frag, cap_frag;
    box_t *box;
    uint32_t n_box, cap_box;
    str_t *url;
    uint16_t n_url, cap_url;
    const lv_font_t *font[F_N];
    canvas_t canvas[CANVAS_MAX];
    int n_canvas;
    bool cut;                   /* Phone 24d: less shown than the text */
    grp_t *grp;                 /* Phone 24e: sorted by y */
    uint32_t n_grp;
    char *gtext;
    size_t gtext_cap;
    uint32_t *secret;           /* the fragments of secrets (drawn one by one) */
    uint32_t n_secret;
    int16_t grp_hmax;           /* the tallest group */
};

/* a piece of a span without a place to break inside */
typedef struct {
    uint32_t off;
    uint16_t len, look;
    int16_t w, sp;              /* its width; of its trailing spaces */
    uint8_t brk, nl;            /* a line may end after it; a line ends here */
} atom_t;

/* the layout's working state, gone once the object stands */
typedef struct {
    rich_t *r;
    const sg_md_doc_t *d;
    str_t *span;                /* each span's display text */
    uint8_t *done, *secret;
    look_t *look;
    atom_t *atom, *line;
    uint32_t cap_atom;
    char *tmp;
    size_t tmp_cap;
    size_t shown;               /* bytes of the message's text taken */
    size_t show_max;            /* Phone 24d: the most shown (cfg.show_max, else SHOW_MAX) */
    int32_t used;               /* the widest right edge on canvas 0 */
    uint8_t canvas, opa;
    bool full, oom;
} lay_t;

/* ---- memory ---- */

static void *ps_alloc(size_t n)
{
    return heap_caps_calloc(1, n ? n : 1, MALLOC_CAP_SPIRAM);
}

static void zfree(void *p, size_t n)
{
    if (!p) return;
    memset(p, 0, n);
    heap_caps_free(p);
}

static bool grow(void **p, uint32_t *cap, uint32_t need, size_t item)
{
    if (need <= *cap) return true;
    uint32_t n = *cap ? *cap * 2 : 32;
    while (n < need) n *= 2;
    void *q = heap_caps_realloc(*p, n * item, MALLOC_CAP_SPIRAM);
    if (!q) return false;
    *p = q;
    *cap = n;
    return true;
}

static void rich_free(rich_t *r)
{
    if (!r) return;
    zfree(r->text, r->text_cap);
    zfree(r->frag, r->cap_frag * sizeof(frag_t));
    zfree(r->box, r->cap_box * sizeof(box_t));
    zfree(r->url, r->cap_url * sizeof(str_t));
    zfree(r->grp, r->n_grp * sizeof(grp_t));
    zfree(r->gtext, r->gtext_cap);
    zfree(r->secret, r->n_secret * sizeof(uint32_t));
    zfree(r, sizeof(*r));
}

/* ---- text ---- */

static void text_put(rich_t *r, const char *s, size_t n)
{
    if (r->text_len + n + 1 > r->text_cap) return;
    memcpy(r->text + r->text_len, s, n);
    r->text_len += n;
    r->text[r->text_len] = '\0';
}

/* span i as it is shown: emoji as images, tabs as spaces, cut where the
 * message's shown part ends */
static str_t span_text(lay_t *l, int i)
{
    if (l->done[i]) return l->span[i];
    l->done[i] = 1;
    rich_t *r = l->r;
    const sg_md_span_t *s = &l->d->span[i];
    str_t out = { (uint32_t)r->text_len, 0 };
    if (!l->full) {
        size_t n = s->len;
        bool cut = false;
        if (l->shown + n > l->show_max) {
            n = l->show_max - l->shown;
            while (n && ((uint8_t)l->d->text[s->off + n] & 0xC0) == 0x80) n--;
            cut = true;
        }
        l->shown += n;
        size_t t = 0;
        for (size_t k = 0; k < n && t + 5 < l->tmp_cap; k++) {
            char c = l->d->text[s->off + k];
            if (c == '\t') {
                memcpy(l->tmp + t, "    ", 4);
                t += 4;
            } else if (c != '\r') {
                l->tmp[t++] = c;
            }
        }
        l->tmp[t] = '\0';
        if (t && r->text_len + 2 * t + 1 <= r->text_cap)
            r->text_len += ui_emoji_display(l->tmp, r->text + r->text_len, r->text_cap - r->text_len);
        if (cut) {
            text_put(r, "\xE2\x80\xA6", 3);
            l->full = true;
        }
        out.len = (uint32_t)r->text_len - out.off;
    }
    l->span[i] = out;
    return out;
}

static int32_t width_of(const rich_t *r, int font, const char *s, uint32_t len)
{
    if (!len) return 0;
    lv_text_attributes_t a;
    lv_text_attributes_init(&a);
    return lv_text_get_width(s, len, r->font[font], &a);
}

static uint32_t char_len(const char *s)
{
    uint8_t c = (uint8_t)s[0];
    return c < 0x80 ? 1 : c < 0xE0 ? 2 : c < 0xF0 ? 3 : 4;
}

/* ---- fragments and boxes ---- */

static frag_t *frag_add(lay_t *l)
{
    rich_t *r = l->r;
    if (!grow((void **)&r->frag, &r->cap_frag, r->n_frag + 1, sizeof(frag_t))) {
        l->oom = true;
        return NULL;
    }
    frag_t *f = &r->frag[r->n_frag++];
    memset(f, 0, sizeof(*f));
    f->canvas = l->canvas;
    f->opa = l->opa;
    return f;
}

static int box_add(lay_t *l, int32_t x1, int32_t y1, int32_t x2, int32_t y2, uint32_t color, uint8_t opa,
                   uint8_t radius)
{
    rich_t *r = l->r;
    if (!grow((void **)&r->box, &r->cap_box, r->n_box + 1, sizeof(box_t))) {
        l->oom = true;
        return -1;
    }
    box_t *b = &r->box[r->n_box];
    memset(b, 0, sizeof(*b));
    b->x1 = (int16_t)x1;
    b->y1 = (int16_t)y1;
    b->x2 = (int16_t)x2;
    b->y2 = (int16_t)y2;
    b->color = color;
    b->opa = opa;
    b->radius = radius;
    b->canvas = l->canvas;
    return (int)r->n_box++;
}

/* ---- the looks ---- */

static bool grow_url(lay_t *l)
{
    rich_t *r = l->r;
    uint32_t cap = r->cap_url;
    if (!grow((void **)&r->url, &cap, r->n_url + 1u, sizeof(str_t))) return false;
    r->cap_url = (uint16_t)cap;
    return true;
}

static look_t look_of(lay_t *l, int i, int base)
{
    rich_t *r = l->r;
    const sg_md_span_t *s = &l->d->span[i];
    bool own = r->cfg.own;
    look_t k = { .color = r->cfg.fg, .font = (uint8_t)base, .opa = l->opa };
    switch (s->fmt) {
    case SG_MD_BOLD:
        if (base == F_BODY) k.font = F_BOLD;
        break;
    case SG_MD_ITALIC:
        if (base == F_BODY) k.font = F_ITALIC;
        break;
    case SG_MD_STRIKE:
        k.flags = FR_STRIKE;
        break;
    case SG_MD_CODE:
        if (base < F_H1) k.font = F_MONO;
        k.flags = FR_CODE;
        break;
    case SG_MD_SECRET:
        k.flags = FR_SECRET;
        k.secret = (uint8_t)(l->secret[i] + 1);
        break;
    case SG_MD_SMALL:
        if (base == F_BODY) k.font = F_SMALL;
        if (!own) k.color = UI_C_TEXT_SECONDARY;
        break;
    case SG_MD_COLOR:
        if (s->color >= 1 && s->color <= SG_MD_MAGENTA) {
            k.color = s_tint[s->color];
            if (own) k.flags = FR_TINT;
        }
        break;
    case SG_MD_LINK:
        if (!own) k.color = UI_C_ACC;
        k.flags = FR_UNDER;
        if (s->url_len && grow_url(l)) {
            str_t u = { (uint32_t)r->text_len, s->url_len };
            text_put(r, l->d->text + s->url_off, s->url_len);
            if (r->text_len - u.off == u.len) {
                r->url[r->n_url] = u;
                k.link = ++r->n_url;
            }
        }
        break;
    default:
        break;
    }
    return k;
}

static void atom_add(lay_t *l, int *n, uint32_t off, uint32_t len, int look, bool brk, bool nl)
{
    if ((uint32_t)*n >= l->cap_atom || (!len && !nl)) return;
    atom_t *a = &l->atom[(*n)++];
    const look_t *k = &l->look[look];
    a->off = off;
    a->len = (uint16_t)len;
    a->look = (uint16_t)look;
    a->brk = brk;
    a->nl = nl;
    a->w = (int16_t)LV_MIN(width_of(l->r, k->font, l->r->text + off, len), 30000);
    uint32_t t = len;
    while (t && l->r->text[off + t - 1] == ' ') t--;
    a->sp = (int16_t)(t == len ? 0 : width_of(l->r, k->font, l->r->text + off + t, len - t));
}

/* the atoms of a block's spans */
static int atoms(lay_t *l, const sg_md_block_t *b, int base)
{
    int n = 0;
    for (int i = 0; i < b->n; i++) {
        int si = b->first + i;
        str_t t = span_text(l, si);
        l->look[i] = look_of(l, si, base);
        if (!t.len) continue;
        int n0 = n;
        const char *s = l->r->text;
        uint32_t end = t.off + t.len, st = t.off;
        for (uint32_t p = t.off; p < end; p++) {
            char c = s[p];
            if (c == '\n') {
                atom_add(l, &n, st, p - st, i, true, false);
                atom_add(l, &n, p, 0, i, true, true);
                st = p + 1;
            } else if (strchr(" ,.;:-_)]}", c)) {
                uint32_t q = p + 1;
                while (q < end && s[q] == ' ') q++;
                atom_add(l, &n, st, q - st, i, true, false);
                st = q;
                p = q - 1;
            }
        }
        atom_add(l, &n, st, end - st, i, false, false);
        if (n > n0 && (l->look[i].flags & (FR_CODE | FR_TINT))) {   /* the chip's sides */
            l->atom[n0].w += 3;
            l->atom[n - 1].w += 3;
        }
    }
    return n;
}

/* ---- lines ---- */

/* one line of m atoms at (x0, y): its height added to y */
static int32_t emit(lay_t *l, const atom_t *a, int m, int base, int32_t x0, int32_t y, int32_t max_w,
                    int align)
{
    rich_t *r = l->r;
    int32_t asc = r->font[base]->line_height - r->font[base]->base_line, desc = r->font[base]->base_line;
    int32_t nominal = s_lh[base];
    for (int i = 0; i < m; i++) {
        const lv_font_t *f = r->font[l->look[a[i].look].font];
        asc = LV_MAX(asc, f->line_height - f->base_line);
        desc = LV_MAX(desc, f->base_line);
    }
    int32_t h = LV_MAX(asc + desc, nominal), top = y + (h - asc - desc) / 2;
    uint32_t f0 = r->n_frag, b0 = r->n_box;
    int32_t x = x0;
    for (int i = 0, j; i < m; i = j) {
        uint32_t len = a[i].len;
        for (j = i + 1; j < m && a[j].look == a[i].look && a[j].off == a[i].off + len; j++) len += a[j].len;
        const look_t *k = &l->look[a[i].look];
        if (j == m)
            while (len && r->text[a[i].off + len - 1] == ' ') len--;
        if (!len) continue;
        int32_t w = width_of(r, k->font, r->text + a[i].off, len);
        bool chip = k->flags & (FR_CODE | FR_TINT);
        if (chip) x += 3;
        const lv_font_t *font = r->font[k->font];
        int32_t fy = top + asc - (font->line_height - font->base_line);
        frag_t *f = frag_add(l);
        if (!f) break;
        f->x = (int16_t)x;
        f->y = (int16_t)fy;
        f->w = (int16_t)w;
        f->off = a[i].off;
        f->len = (uint16_t)len;
        f->color = k->color;
        f->font = k->font;
        f->flags = k->flags;
        f->secret = k->secret;
        f->opa = k->opa;
        f->link = k->link;
        if (k->flags & FR_CODE) {
            if (r->cfg.own)
                box_add(l, x - 3, fy, x + w + 2, fy + font->line_height - 1, 0x000000, CODE_OPA_OWN, 4);
            else
                box_add(l, x - 3, fy, x + w + 2, fy + font->line_height - 1, CODE_BG_IN, LV_OPA_COVER, 4);
        } else if (k->flags & FR_TINT) {
            box_add(l, x - 3, fy, x + w + 2, fy + font->line_height - 1, UI_C_RECEIVED_BUBBLE, LV_OPA_COVER, 4);
        }
        x += w + (chip ? 3 : 0);
    }
    int32_t line_w = x - x0;
    int32_t shift = align == SG_MD_ALIGN_CENTER ? (max_w - line_w) / 2 :
                    align == SG_MD_ALIGN_RIGHT ? max_w - line_w : 0;
    if (shift > 0) {
        for (uint32_t i = f0; i < r->n_frag; i++) r->frag[i].x = (int16_t)(r->frag[i].x + shift);
        for (uint32_t i = b0; i < r->n_box; i++) {
            r->box[i].x1 = (int16_t)(r->box[i].x1 + shift);
            r->box[i].x2 = (int16_t)(r->box[i].x2 + shift);
        }
    }
    if (!l->canvas) l->used = LV_MAX(l->used, x0 + line_w);
    return y + h;
}

/* n atoms broken into lines of max_w from x0; the y below them */
static int32_t flow(lay_t *l, int n, int base, int32_t x0, int32_t y, int32_t max_w, int align)
{
    atom_t *a = l->atom;
    for (int i = 0; i < n && !l->oom;) {
        int m = 0;
        int32_t x = 0;
        while (i < n) {
            if (a[i].nl) {
                i++;
                break;
            }
            int j = i;
            int32_t uw = 0;             /* up to the next place to break */
            while (j < n && !a[j].nl) {
                uw += a[j].w;
                if (a[j++].brk) break;
            }
            if (x + uw - a[j - 1].sp <= max_w) {
                while (i < j) l->line[m++] = a[i++];
                x += uw;
                continue;
            }
            if (x > 0) break;
            /* wider than the whole line: by characters */
            while (i < j) {
                if (x + a[i].w - a[i].sp <= max_w) {
                    x += a[i].w;
                    l->line[m++] = a[i++];
                    continue;
                }
                const look_t *k = &l->look[a[i].look];
                const char *s = l->r->text + a[i].off;
                uint32_t cut = 0;
                while (cut < a[i].len) {
                    uint32_t c = char_len(s + cut);
                    if (x + width_of(l->r, k->font, s, cut + c) > max_w && (cut || m)) break;
                    cut += c;
                }
                if (cut >= a[i].len) {
                    l->line[m++] = a[i++];
                } else if (cut) {
                    atom_t head = a[i];
                    head.len = (uint16_t)cut;
                    head.sp = 0;
                    l->line[m++] = head;
                    a[i].off += cut;
                    a[i].len = (uint16_t)(a[i].len - cut);
                    a[i].w = (int16_t)LV_MIN(width_of(l->r, k->font, l->r->text + a[i].off, a[i].len), 30000);
                }
                break;
            }
            break;
        }
        y = emit(l, l->line, m, base, x0, y, max_w, align);
    }
    return y;
}

/* a block's text from (x0, y); an empty one takes a line */
static int32_t para(lay_t *l, const sg_md_block_t *b, int base, int32_t x0, int32_t y, int32_t max_w)
{
    int n = atoms(l, b, base);
    if (!n) return y + s_lh[base];
    return flow(l, n, base, x0, y, max_w, SG_MD_ALIGN_LEFT);
}

/* ---- code and tables ---- */

/* a canvas of its own, scrolled sideways; -1: no more (drawn in place) */
static int scroller_new(lay_t *l, int32_t y, int32_t w)
{
    rich_t *r = l->r;
    if (r->n_canvas >= CANVAS_MAX) return -1;
    int i = r->n_canvas++;
    r->canvas[i].y = (int16_t)y;
    r->canvas[i].w = (int16_t)LV_MIN(w, 30000);
    return i;
}

static int32_t code_block(lay_t *l, const sg_md_block_t *b, int32_t y)
{
    rich_t *r = l->r;
    uint32_t off = (uint32_t)r->text_len, len = 0;
    for (int i = 0; i < b->n; i++) {
        str_t t = span_text(l, b->first + i);
        if (!i) off = t.off;
        len += t.len;               /* one plain span: kept in one piece */
    }
    int32_t cw = 0, lines = 0;
    for (uint32_t p = off, st = off; p <= off + len; p++) {
        if (p < off + len && r->text[p] != '\n') continue;
        if (p == off + len && p == st && lines) break;      /* the last break */
        cw = LV_MAX(cw, width_of(r, F_MONO, r->text + st, p - st));
        lines++;
        st = p + 1;
    }
    int32_t card = cw + 2 * CODE_PAD_X, h = lines * s_lh[F_MONO] + 2 * CODE_PAD_Y;
    int k = card > r->cfg.max_w ? scroller_new(l, y, card) : -1;
    int32_t y0 = y;
    if (k >= 0) {
        l->canvas = (uint8_t)k;
        y0 = 0;
    }
    int bx = r->cfg.own ? box_add(l, 0, y0, card - 1, y0 + h - 1, 0x000000, CODE_OPA_OWN, 8)
                        : box_add(l, 0, y0, card - 1, y0 + h - 1, CODE_BG_IN, LV_OPA_COVER, 8);
    int32_t ly = y0 + CODE_PAD_Y, done = 0;
    for (uint32_t p = off, st = off; p <= off + len && done < lines; p++) {
        if (p < off + len && r->text[p] != '\n') continue;
        if (p > st) {
            frag_t *f = frag_add(l);
            if (!f) break;
            f->x = CODE_PAD_X;
            f->y = (int16_t)(ly + (s_lh[F_MONO] - r->font[F_MONO]->line_height) / 2);
            f->w = (int16_t)LV_MIN(width_of(r, F_MONO, r->text + st, p - st), 30000);
            f->off = st;
            f->len = (uint16_t)(p - st);
            f->font = F_MONO;
            f->color = r->cfg.fg;
        }
        ly += s_lh[F_MONO];
        done++;
        st = p + 1;
    }
    if (k >= 0) {
        r->canvas[k].h = (int16_t)h;
        l->canvas = 0;
        return y + h + BAR_H;
    }
    if (bx >= 0) r->box[bx].full = 1;
    l->used = LV_MAX(l->used, card);
    return y + h;
}

/* the table's cells are the blocks from ci on */
static int32_t table(lay_t *l, const sg_md_block_t *t, int ci, int32_t y)
{
    rich_t *r = l->r;
    int cols = LV_MIN(t->cols, COL_MAX);
    int32_t col_w[COL_MAX], col_x[COL_MAX + 1];
    if (cols < 1) return y;
    for (int c = 0; c < cols; c++) col_w[c] = 2 * CELL_PAD_X + 8;
    int end = ci;
    for (; end < l->d->n_block && l->d->block[end].type == SG_MD_CELL; end++) {
        const sg_md_block_t *cell = &l->d->block[end];
        if (cell->level >= cols) continue;
        int n = atoms(l, cell, cell->rows ? F_BODY : F_BOLD);
        int32_t w = 0;
        for (int i = 0; i < n; i++) w += l->atom[i].w;
        col_w[cell->level] = LV_MAX(col_w[cell->level], LV_MIN(w + 2 * CELL_PAD_X + 1, CELL_MAX_W));
    }
    col_x[0] = 0;
    for (int c = 0; c < cols; c++) col_x[c + 1] = col_x[c] + 1 + col_w[c];
    int32_t tw = col_x[cols] + 1;
    int k = tw > r->cfg.max_w ? scroller_new(l, y, tw) : -1;
    int32_t y0 = y;
    if (k >= 0) {
        l->canvas = (uint8_t)k;
        y0 = 0;
    }
    int32_t ry = y0;
    box_add(l, 0, ry, tw - 1, ry, r->cfg.fg, 70, 0);
    ry += 1;
    int rows = 0;
    for (int i = ci; i < end && !l->oom;) {
        int row = l->d->block[i].rows;
        /* the header shaded, every other line a little */
        int shade = row == 0 ? box_add(l, 0, ry, tw - 1, ry, r->cfg.fg, 34, 0)
                             : (row % 2 == 0 ? box_add(l, 0, ry, tw - 1, ry, r->cfg.fg, 14, 0) : -1);
        int32_t rh = s_lh[F_BODY] + 2 * CELL_PAD_Y;
        bool last = false;
        for (; i < end && l->d->block[i].rows == row; i++) {
            const sg_md_block_t *cell = &l->d->block[i];
            int c = cell->level;
            if (c >= cols) continue;
            int base = row ? F_BODY : F_BOLD;
            int n = atoms(l, cell, base);
            int32_t ey = flow(l, n, base, col_x[c] + 1 + CELL_PAD_X, ry + CELL_PAD_Y,
                              col_w[c] - 2 * CELL_PAD_X, cell->align);
            rh = LV_MAX(rh, ey - ry + CELL_PAD_Y);
            if (l->full) last = true;
        }
        if (shade >= 0) r->box[shade].y2 = (int16_t)(ry + rh - 1);
        ry += rh;
        box_add(l, 0, ry, tw - 1, ry, r->cfg.fg, 70, 0);
        ry += 1;
        rows++;
        if (last) break;            /* the message's shown part ends here */
    }
    for (int c = 0; c <= cols; c++) {
        int32_t x = c < cols ? col_x[c] : tw - 1;
        box_add(l, x, y0, x, ry - 1, r->cfg.fg, 70, 0);
    }
    int32_t h = ry - y0;
    if (k >= 0) {
        r->canvas[k].h = (int16_t)h;
        l->canvas = 0;
        return y + h + BAR_H;
    }
    l->used = LV_MAX(l->used, tw);
    return y + h;
}

/* ---- the blocks ---- */

static const char BULLET[] = "\xE2\x80\xA2";

/* the lists' markers from block i on: the widest of each level */
static void marker_widths(const lay_t *l, int i, int32_t mw[LEVELS])
{
    memset(mw, 0, LEVELS * sizeof(mw[0]));
    for (; i < l->d->n_block && l->d->block[i].type == SG_MD_ITEM; i++) {
        const sg_md_block_t *b = &l->d->block[i];
        int lv = LV_MIN(b->level, LEVELS - 1);
        int32_t w = b->mark_len ? width_of(l->r, F_BODY, l->d->text + b->mark_off, b->mark_len)
                                : width_of(l->r, F_BODY, BULLET, 3);
        mw[lv] = LV_MAX(mw[lv], w);
    }
}

static int32_t blocks(lay_t *l)
{
    rich_t *r = l->r;
    int32_t y = 0, W = r->cfg.max_w, mw[LEVELS] = { 0 };
    int prev = -1;
    for (int i = 0; i < l->d->n_block && !l->full && !l->oom; i++) {
        const sg_md_block_t *b = &l->d->block[i];
        if (b->type == SG_MD_CELL) continue;
        if (prev >= 0) {
            bool wide = b->type == SG_MD_HEADING || b->type == SG_MD_CODEBLOCK || b->type == SG_MD_TABLE ||
                        prev == SG_MD_CODEBLOCK || prev == SG_MD_TABLE;
            y += b->empty_before ? 14 : wide ? 6 : 2;
        }
        l->opa = LV_OPA_COVER;
        switch (b->type) {
        case SG_MD_HEADING: {
            int f = b->level <= 1 ? F_H1 : b->level == 2 ? F_H2 : b->level == 3 ? F_H3 : F_BOLD;
            y = para(l, b, f, 0, y, W);
            break;
        }
        case SG_MD_ITEM: {
            if (prev != SG_MD_ITEM) marker_widths(l, i, mw);
            int lv = LV_MIN(b->level, LEVELS - 1);
            int32_t x = LV_MIN(lv * INDENT, W / 2);
            uint32_t off = (uint32_t)r->text_len;
            if (b->mark_len) text_put(r, l->d->text + b->mark_off, b->mark_len);
            else text_put(r, BULLET, 3);
            frag_t *f = frag_add(l);
            if (f) {
                f->off = off;
                f->len = (uint16_t)(r->text_len - off);
                f->w = (int16_t)width_of(r, F_BODY, r->text + off, f->len);
                f->x = (int16_t)(x + mw[lv] - f->w);
                f->y = (int16_t)(y + (s_lh[F_BODY] - r->font[F_BODY]->line_height) / 2);
                f->font = F_BODY;
                f->color = r->cfg.fg;
            }
            y = para(l, b, F_BODY, x + mw[lv] + 6, y, LV_MAX(W - x - mw[lv] - 6, 60));
            break;
        }
        case SG_MD_QUOTE: {
            int32_t y0 = y;
            if (!r->cfg.own) l->opa = 180;
            y = para(l, b, F_BODY, 11, y, W - 11);
            box_add(l, 0, y0 + 1, 2, y - 2, r->cfg.own ? r->cfg.fg : UI_C_ACC, LV_OPA_COVER, 1);
            break;
        }
        case SG_MD_CODEBLOCK:
            y = code_block(l, b, y);
            break;
        case SG_MD_TABLE:
            y = table(l, b, i + 1, y);
            break;
        case SG_MD_RULE: {
            int bx = box_add(l, 0, y + 7, 0, y + 8, r->cfg.fg, 80, 0);
            if (bx >= 0) r->box[bx].full = 1;
            l->used = LV_MAX(l->used, 160);
            y += 16;
            break;
        }
        default:
            y = para(l, b, F_BODY, 0, y, W);
            break;
        }
        prev = b->type;
    }
    return y;
}

/* ---- Phone 24e: the draw groups ---- */

static int cmp_grp(const void *a, const void *b)
{
    const grp_t *x = a, *y = b;
    if (x->canvas != y->canvas) return x->canvas - y->canvas;
    return x->y - y->y;
}

static bool same_look(const frag_t *a, const frag_t *b)
{
    return a->canvas == b->canvas && a->font == b->font && a->color == b->color && a->opa == b->opa &&
           a->flags == b->flags && a->x == b->x;
}

/* the fragments into groups (false: no memory; then each fragment is
 * drawn on its own as before) */
static bool groups_make(rich_t *r)
{
    uint32_t n = r->n_frag;
    if (!n) return true;
    /* per fragment: the next one of its group (or -1), the group's first */
    int32_t *next = ps_alloc(n * sizeof(int32_t));
    int32_t *head = ps_alloc(n * sizeof(int32_t));
    uint8_t *lines = ps_alloc(n);
    bool ok = next && head && lines;
    struct { int32_t first, last; int16_t step; } open[GROUP_OPEN];
    int n_open = 0, n_heads = 0, n_secret = 0;
    for (uint32_t i = 0; ok && i < n; i++) {
        const frag_t *f = &r->frag[i];
        next[i] = -1;
        if (f->flags & FR_SECRET) {
            n_secret++;
            continue;
        }
        int32_t lh = r->font[f->font]->line_height;
        bool plain = memchr(r->text + f->off, '\n', f->len) == NULL;
        int k = -1;
        for (int j = 0; plain && j < n_open && k < 0; j++) {
            const frag_t *g = &r->frag[open[j].last];
            if (!same_look(g, f) || lines[open[j].first] >= GROUP_LINES) continue;
            int32_t step = f->y - g->y;
            if (open[j].step ? step == open[j].step : (step >= lh && step <= 2 * lh)) k = j;
        }
        if (k >= 0) {
            if (!open[k].step) open[k].step = (int16_t)(f->y - r->frag[open[k].last].y);
            next[open[k].last] = (int32_t)i;
            open[k].last = (int32_t)i;
            lines[open[k].first]++;
            continue;
        }
        head[n_heads++] = (int32_t)i;
        lines[i] = 1;
        if (!plain) continue;               /* stays alone */
        if (n_open == GROUP_OPEN) {         /* the oldest stops growing */
            memmove(&open[0], &open[1], (GROUP_OPEN - 1) * sizeof(open[0]));
            n_open--;
        }
        open[n_open].first = open[n_open].last = (int32_t)i;
        open[n_open].step = 0;
        n_open++;
    }
    if (ok) {
        r->grp = ps_alloc((size_t)n_heads * sizeof(grp_t));
        r->gtext_cap = r->text_len + n + 1;
        r->gtext = ps_alloc(r->gtext_cap);
        r->secret = ps_alloc((size_t)(n_secret ? n_secret : 1) * sizeof(uint32_t));
        ok = r->grp && r->gtext && r->secret;
    }
    size_t at = 0;
    for (int h = 0; ok && h < n_heads; h++) {
        const frag_t *f = &r->frag[head[h]];
        grp_t *g = &r->grp[r->n_grp++];
        g->x = f->x;
        g->y = f->y;
        g->off = (uint32_t)at;
        g->color = f->color;
        g->font = f->font;
        g->flags = f->flags;
        g->opa = f->opa;
        g->canvas = f->canvas;
        int32_t lh = r->font[f->font]->line_height, w = 0, last_y = f->y, step = 0;
        for (int32_t i = head[h]; i >= 0; i = next[i]) {
            const frag_t *m = &r->frag[i];
            if (i != head[h]) {
                step = m->y - last_y;
                r->gtext[at++] = '\n';
            }
            memcpy(r->gtext + at, r->text + m->off, m->len);
            at += m->len;
            w = LV_MAX(w, m->w);
            last_y = m->y;
        }
        g->len = (uint32_t)at - g->off;
        g->w = (int16_t)w;
        g->h = (int16_t)(last_y - f->y + lh);
        g->space = (int16_t)(step ? step - lh : 0);
        r->grp_hmax = (int16_t)LV_MAX(r->grp_hmax, g->h);
    }
    if (ok) {
        r->gtext[at] = '\0';
        for (uint32_t i = 0; i < n; i++)
            if (r->frag[i].flags & FR_SECRET) r->secret[r->n_secret++] = i;
        qsort(r->grp, r->n_grp, sizeof(grp_t), cmp_grp);
    } else {
        zfree(r->grp, (size_t)n_heads * sizeof(grp_t));
        zfree(r->gtext, r->gtext_cap);
        zfree(r->secret, (size_t)(n_secret ? n_secret : 1) * sizeof(uint32_t));
        r->grp = NULL;
        r->gtext = NULL;
        r->secret = NULL;
        r->n_grp = r->n_secret = 0;
        r->gtext_cap = 0;
    }
    zfree(next, n * sizeof(int32_t));
    zfree(head, n * sizeof(int32_t));
    zfree(lines, n);
    return ok;
}

#if CONFIG_SIMPLEGO_TEST_SERIAL_BY_DEVICE
/* tests: the draw calls and tasks of every rich object, and the switch to
 * the old drawing (one task per fragment) for an A/B on one image */
static bool s_old_draw;
static uint32_t s_st_calls, s_st_labels, s_st_rects;
static int64_t s_st_us;
#define ST(x) (x)
void ui_rich_test(const char *what)
{
    int n = 0;
    if (strcmp(what, "old") == 0) s_old_draw = true;
    else if (strcmp(what, "new") == 0) s_old_draw = false;
    else if (sscanf(what, "lines %d", &n) == 1 && n >= 1 && n <= 255) s_group_lines = n;
    ESP_LOGI("UI_RICH", "rich: %s drawing; %lu draw calls, %lu labels, %lu rects, %lld us in the calls",
             s_old_draw ? "old" : "grouped", (unsigned long)s_st_calls, (unsigned long)s_st_labels,
             (unsigned long)s_st_rects, (long long)s_st_us);
    s_st_calls = s_st_labels = s_st_rects = 0;
    s_st_us = 0;
}
#else
#define ST(x) ((void)0)
static const bool s_old_draw = false;
#endif

/* ---- drawing and tapping ---- */

static bool hidden_secret(const rich_t *r, const frag_t *f)
{
    return (f->flags & FR_SECRET) && !(r->cfg.revealed & (1u << LV_MIN(f->secret - 1, 31)));
}

static void rect(lv_layer_t *layer, const lv_area_t *a, uint32_t color, uint8_t opa, int32_t radius)
{
    ST(s_st_rects++);
    lv_draw_rect_dsc_t d;
    lv_draw_rect_dsc_init(&d);
    d.base.layer = layer;
    d.bg_color = UI_COL(color);
    d.bg_opa = opa;
    d.radius = radius;
    lv_draw_rect(layer, &d, a);
}

/* one fragment as its own task (a secret's; all of them when there are
 * no groups) */
static void frag_draw(lv_layer_t *layer, const rich_t *r, const frag_t *f, const lv_area_t *co)
{
    lv_area_t hit;
    {
        const lv_font_t *font = r->font[f->font];
        lv_area_t a = { co->x1 + f->x, co->y1 + f->y, co->x1 + f->x + f->w - 1, co->y1 + f->y + font->line_height - 1 };
        lv_area_t wide = { a.x1 - 2, a.y1, a.x2 + 6, a.y2 };
        if (!lv_area_intersect(&hit, &wide, &layer->_clip_area)) return;
        if (hidden_secret(r, f)) {
            /* a dotted bar; the text is not drawn at all */
            rect(layer, &a, f->color, 46, 4);
            int32_t cy = (a.y1 + a.y2) / 2;
            for (int32_t x = a.x1 + 3; x + 2 <= a.x2 - 2; x += 7) {
                lv_area_t dot = { x, cy - 1, x + 2, cy + 1 };
                rect(layer, &dot, f->color, 190, 1);
            }
            return;
        }
        lv_draw_label_dsc_t d;
        lv_draw_label_dsc_init(&d);
        d.base.layer = layer;
        d.font = font;
        d.color = UI_COL(f->color);
        d.opa = f->opa;
        d.text = r->text + f->off;
        d.text_length = f->len;
        d.flag = LV_TEXT_FLAG_EXPAND;
        d.decor = (lv_text_decor_t)(((f->flags & FR_STRIKE) ? LV_TEXT_DECOR_STRIKETHROUGH : 0) |
                                    ((f->flags & FR_UNDER) ? LV_TEXT_DECOR_UNDERLINE : 0));
        lv_area_t la = { a.x1, a.y1, a.x2 + 4, a.y2 };
        ST(s_st_labels++);
        lv_draw_label(layer, &d, &la);
    }
}

/* Phone 24e: a group as one label, its lines where its fragments were */
static void grp_draw(lv_layer_t *layer, const rich_t *r, const grp_t *g, const lv_area_t *co, lv_obj_t *obj)
{
    const lv_font_t *font = r->font[g->font];
    lv_area_t a = { co->x1 + g->x, co->y1 + g->y, co->x1 + g->x + g->w - 1, co->y1 + g->y + g->h - 1 };
    lv_area_t wide = { a.x1 - 2, a.y1, a.x2 + 6, a.y2 }, hit;
    if (!lv_area_intersect(&hit, &wide, &layer->_clip_area)) return;
    lv_draw_label_dsc_t d;
    lv_draw_label_dsc_init(&d);
    d.base.layer = layer;
    d.base.obj = obj;               /* LVGL then takes text_size as the width (no measuring per draw) */
    d.font = font;
    d.color = UI_COL(g->color);
    d.opa = g->opa;
    d.text = r->gtext + g->off;
    d.text_length = g->len;
    d.line_space = g->space;
    d.text_size.x = g->w + 4;
    d.text_size.y = g->h;
    d.flag = LV_TEXT_FLAG_EXPAND;
    d.decor = (lv_text_decor_t)(((g->flags & FR_STRIKE) ? LV_TEXT_DECOR_STRIKETHROUGH : 0) |
                                ((g->flags & FR_UNDER) ? LV_TEXT_DECOR_UNDERLINE : 0));
    lv_area_t la = { a.x1, a.y1, a.x2 + 4, a.y2 };
    ST(s_st_labels++);
    lv_draw_label(layer, &d, &la);
}

static void draw_cb(lv_event_t *e)
{
    const canvas_t *cv = lv_event_get_user_data(e);
    const rich_t *r = cv->r;
    lv_layer_t *layer = lv_event_get_layer(e);
    lv_area_t co, hit;
    lv_obj_t *obj = lv_event_get_current_target(e);
    lv_obj_get_coords(obj, &co);
    if (!lv_area_intersect(&hit, &co, &layer->_clip_area)) return;
#if CONFIG_SIMPLEGO_TEST_SERIAL_BY_DEVICE
    int64_t t0 = esp_timer_get_time();
    s_st_calls++;
#endif
    for (uint32_t i = 0; i < r->n_box; i++) {
        const box_t *b = &r->box[i];
        if (b->canvas != cv->idx) continue;
        lv_area_t a = { co.x1 + b->x1, co.y1 + b->y1, co.x1 + b->x2, co.y1 + b->y2 };
        if (lv_area_intersect(&hit, &a, &layer->_clip_area)) rect(layer, &a, b->color, b->opa, b->radius);
    }
    if (!r->grp || s_old_draw) {
        for (uint32_t i = 0; i < r->n_frag; i++)
            if (r->frag[i].canvas == cv->idx) frag_draw(layer, r, &r->frag[i], &co);
    } else {
        /* the first group that can reach the clip's top (sorted by canvas, then y) */
        int32_t top = layer->_clip_area.y1 - co.y1 - r->grp_hmax, bottom = layer->_clip_area.y2 - co.y1;
        uint32_t lo = 0, hi = r->n_grp;
        while (lo < hi) {
            uint32_t mid = (lo + hi) / 2;
            const grp_t *g = &r->grp[mid];
            if (g->canvas < cv->idx || (g->canvas == cv->idx && g->y < top)) lo = mid + 1;
            else hi = mid;
        }
        for (uint32_t i = lo; i < r->n_grp && r->grp[i].canvas == cv->idx && r->grp[i].y <= bottom; i++)
            grp_draw(layer, r, &r->grp[i], &co, obj);
        for (uint32_t i = 0; i < r->n_secret; i++) {
            const frag_t *f = &r->frag[r->secret[i]];
            if (f->canvas == cv->idx) frag_draw(layer, r, f, &co);
        }
    }
#if CONFIG_SIMPLEGO_TEST_SERIAL_BY_DEVICE
    s_st_us += esp_timer_get_time() - t0;
#endif
}

/* the link or hidden secret of canvas cv at point p (a finger's slack) */
static const frag_t *tap_at(const canvas_t *cv, const lv_point_t *p)
{
    const rich_t *r = cv->r;
    lv_area_t co;
    lv_obj_get_coords(cv->obj, &co);
    int32_t x = p->x - co.x1, y = p->y - co.y1;
    const frag_t *best = NULL;
    int32_t bd = INT32_MAX;
    for (uint32_t i = 0; i < r->n_frag; i++) {
        const frag_t *f = &r->frag[i];
        if (f->canvas != cv->idx || !(f->link || hidden_secret(r, f))) continue;
        int32_t h = r->font[f->font]->line_height;
        if (x < f->x - 6 || x > f->x + f->w + 6 || y < f->y - 8 || y > f->y + h + 8) continue;
        int32_t d = LV_ABS(y - (f->y + h / 2));
        if (d < bd) {
            bd = d;
            best = f;
        }
    }
    return best;
}

static void hit_cb(lv_event_t *e)
{
    lv_hit_test_info_t *hi = lv_event_get_hit_test_info(e);
    hi->res = tap_at(lv_event_get_user_data(e), hi->point) != NULL;
}

static void click_cb(lv_event_t *e)
{
    const canvas_t *cv = lv_event_get_user_data(e);
    rich_t *r = cv->r;
    lv_indev_t *in = lv_indev_active();
    if (!in) return;
    lv_point_t p;
    lv_indev_get_point(in, &p);
    const frag_t *f = tap_at(cv, &p);
    if (!f) return;
    if (hidden_secret(r, f)) {
        r->cfg.revealed |= 1u << LV_MIN(f->secret - 1, 31);
        for (int i = 0; i < r->n_canvas; i++) lv_obj_invalidate(r->canvas[i].obj);
        if (r->cfg.cached) ui_bcache_dirty(r->cfg.cached);
        if (r->cfg.on_reveal) r->cfg.on_reveal(r->cfg.key, r->cfg.revealed, r->cfg.user);
        return;
    }
    if (f->link && r->cfg.on_link) {
        str_t u = r->url[f->link - 1];
        char *url = ps_alloc(u.len + 1);
        if (!url) return;
        memcpy(url, r->text + u.off, u.len);
        r->cfg.on_link(url, r->cfg.user);
        zfree(url, u.len + 1);
    }
}

static void scroll_cb(lv_event_t *e)
{
    rich_t *r = lv_event_get_user_data(e);
    /* while it moves LVGL draws the bubble itself; then a picture anew */
    if (r->cfg.cached) ui_bcache_hold(r->cfg.cached, lv_event_get_code(e) == LV_EVENT_SCROLL_BEGIN);
}

static void gone_cb(lv_event_t *e)
{
    rich_free(lv_event_get_user_data(e));
}

static void canvas_attach(rich_t *r, int i, lv_obj_t *o)
{
    canvas_t *cv = &r->canvas[i];
    cv->r = r;
    cv->obj = o;
    cv->idx = (uint8_t)i;
    lv_obj_add_event_cb(o, draw_cb, LV_EVENT_DRAW_MAIN, cv);
    for (uint32_t k = 0; k < r->n_frag; k++) {
        const frag_t *f = &r->frag[k];
        if (f->canvas != i || !(f->link || (f->flags & FR_SECRET))) continue;
        /* a tap elsewhere falls through to what lies below */
        lv_obj_set_clickable(o, true);
        lv_obj_set_adv_hittest(o, true);
        lv_obj_add_event_cb(o, hit_cb, LV_EVENT_HIT_TEST, cv);
        lv_obj_add_event_cb(o, click_cb, LV_EVENT_CLICKED, cv);
        break;
    }
}

static lv_obj_t *build(lv_obj_t *parent, rich_t *r, int32_t w, int32_t h)
{
    lv_obj_t *o = ui_box(parent);
    if (!o) return NULL;
    lv_obj_set_size(o, w, h);
    canvas_attach(r, 0, o);
    lv_obj_add_event_cb(o, gone_cb, LV_EVENT_DELETE, r);
    for (int i = 1; i < r->n_canvas; i++) {
        canvas_t *cv = &r->canvas[i];
        lv_obj_t *s = ui_box(o);
        lv_obj_set_pos(s, 0, cv->y);
        lv_obj_set_size(s, w, cv->h + BAR_H);
        lv_obj_set_scrollable(s, true);
        lv_obj_set_clickable(s, true);
        lv_obj_set_scroll_dir(s, LV_DIR_HOR);
        lv_obj_set_scroll_elastic(s, false);
        lv_obj_set_scrollbar_mode(s, LV_SCROLLBAR_MODE_AUTO);
        lv_obj_set_style_width(s, 3, LV_PART_SCROLLBAR);
        lv_obj_set_style_height(s, 3, LV_PART_SCROLLBAR);
        lv_obj_set_style_radius(s, 2, LV_PART_SCROLLBAR);
        lv_obj_set_style_bg_color(s, UI_COL(r->cfg.fg), LV_PART_SCROLLBAR);
        lv_obj_set_style_bg_opa(s, 110, LV_PART_SCROLLBAR);
        lv_obj_add_event_cb(s, scroll_cb, LV_EVENT_SCROLL_BEGIN, r);
        lv_obj_add_event_cb(s, scroll_cb, LV_EVENT_SCROLL_END, r);
        lv_obj_t *c = ui_box(s);
        lv_obj_set_size(c, cv->w, cv->h);
        canvas_attach(r, i, c);
    }
    return o;
}

/* ---- API ---- */

lv_obj_t *ui_rich_create(lv_obj_t *parent, const char *text, const ui_rich_cfg_t *cfg, bool *failed)
{
    if (failed) *failed = false;
    size_t len = text ? strnlen(text, SG_MD_MAX_SRC) : 0;
    if (!len) return NULL;
    size_t arena_n = sg_md_arena_size(len);
    void *arena = ps_alloc(arena_n);
    sg_md_doc_t doc;
    if (!arena || !sg_md_parse(text, len, arena, arena_n, &doc)) {
        zfree(arena, arena_n);
        if (failed) *failed = true;
        return NULL;
    }
    if (!doc.formatted) {
        zfree(arena, arena_n);
        return NULL;
    }

    lv_obj_t *o = NULL;
    rich_t *r = ps_alloc(sizeof(*r));
    lay_t l = { .r = r, .d = &doc, .opa = LV_OPA_COVER };
    size_t n_span = (size_t)doc.n_span + 1;
    int max_spans = 1;                  /* of one block */
    for (int i = 0; i < doc.n_block; i++) max_spans = LV_MAX(max_spans, doc.block[i].n);
    /* Phone 24d: a reader shows more than a bubble; its buffers follow
     * what it can show (never more than the text) */
    l.show_max = cfg->show_max ? cfg->show_max : SHOW_MAX;
    size_t sm = cfg->show_max ? LV_MIN(l.show_max, len) : SHOW_MAX;
    l.cap_atom = 2 * (uint32_t)sm + 2 * (uint32_t)max_spans + 16;    /* a break: two */
    l.tmp_cap = 4 * sm + 8;
    l.span = ps_alloc(n_span * sizeof(str_t));
    l.done = ps_alloc(n_span);
    l.secret = ps_alloc(n_span);
    l.look = ps_alloc((size_t)max_spans * sizeof(look_t));
    l.atom = ps_alloc(l.cap_atom * sizeof(atom_t));
    l.line = ps_alloc((l.cap_atom + 1) * sizeof(atom_t));
    l.tmp = ps_alloc(l.tmp_cap);
    if (r) {
        r->cfg = *cfg;
        r->text_cap = 4 * len + 8 * sm + 64;
        r->text = ps_alloc(r->text_cap);
    }
    if (r && r->text && l.span && l.done && l.secret && l.look && l.atom && l.line && l.tmp) {
        static const lv_font_t *const base[F_N] = {
            &ui_font_inter_400_15, &ui_font_inter_400i_15, &ui_font_inter_600_15, &ui_font_inter_400_13,
            &ui_font_mono_400_14, &ui_font_sg_600_26, &ui_font_sg_600_22, &ui_font_sg_600_19,
        };
        for (int i = 0; i < F_N; i++) r->font[i] = ui_emoji_font(base[i]);
        for (int i = 0, k = 0; i < doc.n_span; i++)
            if (doc.span[i].fmt == SG_MD_SECRET) l.secret[i] = (uint8_t)LV_MIN(k++, 31);
        r->n_canvas = 1;
        int32_t h = blocks(&l);
        if (!l.oom) {
            int32_t w = r->n_canvas > 1 ? cfg->max_w : LV_CLAMP(1, l.used, cfg->max_w);
            for (uint32_t i = 0; i < r->n_box; i++)
                if (r->box[i].full) r->box[i].x2 = (int16_t)LV_MAX(r->box[i].x2, w - 1);
            r->cut = l.full;
            groups_make(r);             /* Phone 24e: without memory each fragment is drawn on its own */
            o = build(parent, r, w, LV_MAX(h, 1));
        }
    }
    zfree(l.span, n_span * sizeof(str_t));
    zfree(l.done, n_span);
    zfree(l.secret, n_span);
    zfree(l.look, (size_t)max_spans * sizeof(look_t));
    zfree(l.atom, l.cap_atom * sizeof(atom_t));
    zfree(l.line, (l.cap_atom + 1) * sizeof(atom_t));
    zfree(l.tmp, l.tmp_cap);
    zfree(arena, arena_n);
    if (!o) {
        rich_free(r);
        if (failed) *failed = true;
    }
    return o;
}

bool ui_rich_cut(lv_obj_t *o)
{
    if (!o) return false;
    uint32_t n = lv_obj_get_event_count(o);
    for (uint32_t i = 0; i < n; i++) {
        lv_event_dsc_t *d = lv_obj_get_event_dsc(o, i);
        if (lv_event_dsc_get_cb(d) == gone_cb) return ((const rich_t *)lv_event_dsc_get_user_data(d))->cut;
    }
    return false;
}
