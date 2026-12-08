/**
 * SimpleGo - ui_big.h
 * The large images of a page change in sg_mem's shared block (Phone 17b).
 *
 * The whole-page images of a transition (about 1.1 MB each), the reveal's
 * canvas, work page and glow maps are taken from the shared block that
 * Argon2id also uses (sg_mem.h), not from the heap: the heap keeps no holes
 * of their size, and every check of a calculation finds its 9 MB. While
 * the UI holds the block, the images lie in it side by side; each one is
 * zeroed when it is freed (a task of its own on the other core, in slices,
 * so no frame waits), so the block holds no page of a chat once the
 * images are gone. The UI hands the block back when someone asks for it
 * and no image is left; while someone waits, new images come from the
 * heap. Asked to clear it at once (Argon2id got no memory), the running
 * transition ends where it is.
 *
 * LVGL task only, except where noted.
 *
 * Copyright (C) 2026 Sascha Dämgen, IT & MORE Systems
 * SPDX-License-Identifier: AGPL-3.0
 */

#ifndef UI_BIG_H
#define UI_BIG_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include "lvgl.h"

/* Once, on the LVGL task. release: ends what holds images (the running
 * transition), when the block is needed at once. */
void ui_big_init(void (*release)(void));

/* A draw buffer: in the block if it is free for the UI, else the heap's
 * (lv_draw_buf_create). Freed with lv_draw_buf_destroy as always. */
lv_draw_buf_t *ui_big_buf(uint32_t w, uint32_t h, lv_color_format_t cf);

/* lv_snapshot_take into a ui_big_buf */
lv_draw_buf_t *ui_big_snap(lv_obj_t *obj, lv_color_format_t cf);

/* n zeroed bytes, 128-aligned: in the block or the heap */
void *ui_big_raw(size_t n);
void ui_big_raw_free(void *p);

/* p lies in the block (any task) */
bool ui_big_owns(const void *p);

typedef struct {
    uint32_t in_block;      /* images placed in the block since the start */
    uint32_t from_heap;     /* large images that went to the heap instead */
    size_t used, peak;      /* bytes of the block in use now, the most */
    uint32_t zeroed_kb;     /* zeroed after use since the start */
    uint32_t zero_ms;       /* the zeroing task's time for it */
    uint32_t handed_back;   /* times the block went back to someone else */
} ui_big_stats_t;

void ui_big_stats(ui_big_stats_t *out);

#endif /* UI_BIG_H */
