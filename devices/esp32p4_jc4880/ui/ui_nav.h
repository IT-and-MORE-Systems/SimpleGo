/**
 * SimpleGo - ui_nav.h
 * The page stack of the P4 UI and its transitions.
 *
 * A page is a full-screen object built by its definition. Pages under the
 * top stay alive (hidden), so going back is instant. Transitions run on
 * snapshots of both pages (lv_snapshot, RGB565 in PSRAM): moving two
 * images is what the P4 draws at full frame rate, the pages' own text
 * would not be.
 *
 *  UI_TR_PUSH    Apple-style push (design rule): 560 ms,
 *                cubic-bezier(.32,.72,0,1); the new page comes in from
 *                the right, the old one moves left by a third and darkens.
 *                Back is the exact reverse.
 *  UI_TR_SHEET   the GO menu: slides up over the page above the GO dock,
 *                the dock stays.
 *  UI_TR_REVEAL  search and link: the page opens out of the GO button.
 *
 * Copyright (C) 2026 Sascha Dämgen, IT & MORE Systems
 * SPDX-License-Identifier: AGPL-3.0
 */
#ifndef UI_NAV_H
#define UI_NAV_H

#include <stdbool.h>
#include <stdint.h>
#include "lvgl.h"
#include "simplego_core.h"

typedef enum {
    UI_TR_NONE = 0,
    UI_TR_PUSH,
    UI_TR_SHEET,
    UI_TR_REVEAL,
} ui_tr_t;

typedef struct ui_page ui_page_t;

typedef struct {
    const char *name;
    /** Create the content in p->root (p->ctx is zeroed, p->arg set). */
    void (*build)(ui_page_t *p);
    /** Before the content is deleted (also before a rebuild): stop timers,
     *  free what build allocated outside LVGL. Optional. */
    void (*destroy)(ui_page_t *p);
    /** The page is on top again (after its transition). Optional. */
    void (*shown)(ui_page_t *p);
    /** A core event, for every page in the stack (top first). Optional. */
    void (*event)(ui_page_t *p, const sg_event_t *e);
    /** Once a second while on top. Optional. */
    void (*tick)(ui_page_t *p);
    /** The hardware-less back gesture: true if the page handled it. */
    bool (*back)(ui_page_t *p);
    uint16_t ctx_size;
} ui_page_def_t;

struct ui_page {
    const ui_page_def_t *def;
    lv_obj_t *root;
    void *ctx;
    intptr_t arg;
    ui_tr_t came_by;            /* how it was opened: back is the reverse */
    bool dirty;                 /* rebuild before it is shown again */
};

void ui_nav_init(lv_obj_t *screen);

/** Open a page on top */
ui_page_t *ui_nav_push(const ui_page_def_t *def, intptr_t arg, ui_tr_t tr);

/** Close the top page (the reverse of how it opened) */
void ui_nav_pop(void);

/** Close pages down to the first page of def (pushed once if missing) */
void ui_nav_pop_to(const ui_page_def_t *def);

/** Replace the whole stack by one page */
void ui_nav_reset(const ui_page_def_t *def, intptr_t arg, ui_tr_t tr);

/** Replace the top page */
void ui_nav_replace(const ui_page_def_t *def, intptr_t arg, ui_tr_t tr);

ui_page_t *ui_nav_top(void);
ui_page_t *ui_nav_find(const ui_page_def_t *def);
bool ui_nav_busy(void);

/** Rebuild the top page now and every other page when it shows again
 *  (language change). */
void ui_nav_rebuild_all(void);

/** Rebuild one page now (its data changed) */
void ui_nav_rebuild(ui_page_t *p);

/** Hand a core event to the pages */
void ui_nav_event(const sg_event_t *e);

/** Back: the top page's back handler, else pop if it is not the root */
void ui_nav_back(void);

/** Frame rate of the last transition (frames, ms) */
void ui_nav_last_fps(uint32_t *frames, uint32_t *ms);

#endif /* UI_NAV_H */
