/**
 * SimpleGo - ui_emoji.h
 * Emoji as Fluent images (Phone 17): the emoji partition, the display
 * text, the image cache, the fonts that draw emoji, Recent.
 *
 * The partition (tools/gen_emoji_partition.py) holds every emoji of
 * Microsoft's Fluent Emoji 3D set: the default skin tone at 34 px (the
 * palette), the skin-tone variants at 20 px. The images the UI draws in
 * text (20 px) and on the palette's tabs (26 px) are derived from the
 * 34 px ones on the LVGL task, never while something moves: when a text
 * is put on screen (ui_emoji_display) and, for the most used ones
 * (Recent and the palette's first page), ahead of time while nothing
 * moves.
 *
 * The display text: every emoji sequence (skin tones, ZWJ sequences,
 * flags, keycaps, tags, the variation selector) becomes one code point of
 * the private use plane 15, U+F0000 + its index in the partition; one
 * that is not in the set becomes UI_EMOJI_PH (a neutral square of the
 * same size). The fonts of ui_emoji_font draw those code points as
 * images. ui_emoji_expand turns a display text back into what is sent.
 *
 * Everything here runs on the LVGL task (the draw threads only read the
 * cache).
 *
 * SPDX-License-Identifier: AGPL-3.0
 */
#ifndef UI_EMOJI_H
#define UI_EMOJI_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include "lvgl.h"
#include "sdkconfig.h"

#define UI_EMOJI_PUA        0xF0000u    /* emoji i: U+F0000 + i */
#define UI_EMOJI_PH         0xFFFFDu    /* not in the set */
#define UI_EMOJI_NONE       0xFFFFu     /* no emoji (an index) */

#define UI_EMOJI_PX_TEXT    20          /* in messages, the field, the chat list */
#define UI_EMOJI_PX_TAB     26          /* the palette's tabs */
#define UI_EMOJI_PX_PAL     34          /* the palette */

#define UI_EMOJI_SECTIONS   8           /* the palette's sections (tabs 1..8; 17c: Flags) */
#define UI_EMOJI_RECENT_N   16          /* Recent: the last used, per profile */

/** Map and check the partition (once; the check of its hash runs on the
 *  worker). Without a valid partition every emoji is the placeholder. */
void ui_emoji_init(void);

/** A profile is open: its Recent is loaded, the most used images are
 *  derived ahead of time while nothing moves */
void ui_emoji_profile_open(void);

/** The profile closes (the lock): Recent stored and wiped from memory, the
 *  images derived for texts freed (the first block zeroed, kept) */
void ui_emoji_profile_close(void);

/** Phone 19u: the first block of the texts' images, at boot right after
 *  the frame buffers (any task, before the first emoji is drawn) */
void ui_emoji_reserve(void);

/** base with the emoji of the display text: a copy of base whose fallback
 *  draws U+F0000.. and UI_EMOJI_PH (20 px). NULL base: NULL. */
const lv_font_t *ui_emoji_font(const lv_font_t *base);

/** in (UTF-8 as received or stored) as display text into out (cap bytes,
 *  always terminated); its 20 px images are derived now. Returns the
 *  display text's length. out needs at most 2 * strlen(in) + 1. */
size_t ui_emoji_display(const char *in, char *out, size_t cap);

/** The same into a new lv_malloc'd string (NULL: no memory) */
char *ui_emoji_display_dup(const char *in);

/** true: the display text of in differs from in (it has emoji) */
bool ui_emoji_any(const char *in);

/** A display text as it is sent: every emoji its fully qualified sequence,
 *  UI_EMOJI_PH dropped. Writes at most cap - 1 bytes (never a sequence in
 *  part) and terminates; returns the full length (as strlen). */
size_t ui_emoji_expand(const char *disp, char *out, size_t cap);

/** The UTF-8 of emoji idx's display code point (4 bytes + NUL) */
void ui_emoji_utf8(uint16_t idx, char out[5]);

/** The number of emoji in the set (0: no partition) */
int ui_emoji_count(void);

/** The image of emoji idx at px (UI_EMOJI_PX_*), derived now if it is
 *  not there yet; the placeholder if it cannot be. Never NULL. */
const lv_image_dsc_t *ui_emoji_img(uint16_t idx, int px);

/** The same without deriving: NULL if it is not there yet */
const lv_image_dsc_t *ui_emoji_img_ready(uint16_t idx, int px);

/** The placeholder at px */
const lv_image_dsc_t *ui_emoji_placeholder(int px);

/** Section s (0 .. UI_EMOJI_SECTIONS-1) of the palette: its emoji */
const uint16_t *ui_emoji_section(int s, int *n);

/** The icon of the palette's tab t (0 Recent, 1 .. UI_EMOJI_SECTIONS the
 *  sections; ConvMainEmoji), or UI_EMOJI_NONE */
uint16_t ui_emoji_tab_icon(int t);

/** The index of a sequence (code points, any variation selectors), or
 *  UI_EMOJI_NONE */
uint16_t ui_emoji_find(const uint32_t *cp, int n);

/** Recent (newest first): fills out, returns the count */
int ui_emoji_recent(uint16_t out[UI_EMOJI_RECENT_N]);

/** idx was picked: to the front of Recent (stored by ui_emoji_recent_flush) */
void ui_emoji_recent_push(uint16_t idx);

/** Store Recent if it changed (the palette closes) */
void ui_emoji_recent_flush(void);

/** An object to invalidate when images are derived ahead of time (the
 *  open palette; NULL: none) */
void ui_emoji_watch(lv_obj_t *obj);

/** Phone 17b: the palette's image of emoji idx in section sec (0 Recent,
 *  1 .. UI_EMOJI_SECTIONS), derived now if it is not there (LVGL task) */
const lv_image_dsc_t *ui_emoji_pal_img(uint16_t idx, int sec);

/** The palette shows section sec: Recent, sec and its neighbours keep
 *  their images (made ahead of time), the others are zeroed and freed */
void ui_emoji_pal_view(int sec);

/** The palette is hidden or gone: every palette and tab image zeroed and
 *  freed, now or once nothing moves */
void ui_emoji_pal_release(bool now);

#if CONFIG_SIMPLEGO_TEST_SERIAL_BY_DEVICE
void ui_emoji_report(void);
#endif

#endif /* UI_EMOJI_H */
