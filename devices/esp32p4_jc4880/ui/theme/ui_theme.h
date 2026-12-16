/**
 * SimpleGo - ui_theme.h
 * Building blocks of the SimpleGo design system for the P4 UI: colours,
 * fonts and the recurring elements of the approved artboards (continue
 * plate, step dots, top bar, segment control, card rows, initials).
 *
 * Values come from ui_tokens.h (generated from tokens.json); sizes not
 * named there are the artboards' own (the .dc.html files of the design
 * package), noted where they are used.
 *
 * Copyright (C) 2026 Sascha Dämgen, IT & MORE Systems
 * SPDX-License-Identifier: AGPL-3.0
 */
#ifndef UI_THEME_H
#define UI_THEME_H

#include <stdbool.h>
#include "lvgl.h"
#include "ui_tokens.h"
#include "ui_fonts.h"
#include "ui_images.h"
#include "ui_accent.h"

#define UI_W            480
#define UI_H            800
#define UI_TOPBAR_H     88      /* .top */
#define UI_DOCK_H       92      /* GO dock (template release 1, section 3: 92 u, was 104) */
#define UI_DOCK_CY      46      /* the Dock's centre line: GO, chevrons, handles (MASTER-VORGABE ui.dock) */
#define UI_KB_H         300     /* keyboard panel */
#define UI_KB_CHAT_H    248     /* a conversation's keyboard (Phone 17) */

#define UI_COL(c)       lv_color_hex(c)

/* Fonts by role (the artboards' family, weight and size) */
#define UI_F_DISPLAY    (&ui_font_sg_600_30)    /* .h */
#define UI_F_DISPLAY_S  (&ui_font_sg_600_26)    /* password title, menu name */
#define UI_F_SCREEN     (&ui_font_sg_600_24)    /* Chats, Search */
#define UI_F_TITLE      (&ui_font_sg_600_22)    /* .top h1 */
#define UI_F_MONO       (&ui_font_sg_600_15)    /* the short link */
#define UI_F_BODY       (&ui_font_inter_400_16) /* .t, bubbles */
#define UI_F_BODY_S     (&ui_font_inter_400_15) /* previews, link text */
#define UI_F_SUB        (&ui_font_inter_400_14) /* .rt span */
#define UI_F_META       (&ui_font_inter_500_14) /* the vault's secondary lines (addendum 3) */
#define UI_F_SMALL      (&ui_font_inter_400_13) /* times, hint, encryption line */
#define UI_F_CAPTION    (&ui_font_inter_400_12) /* status line, bubble meta */
#define UI_F_ROW        (&ui_font_inter_600_16) /* .rt b */
#define UI_F_HEAD       (&ui_font_inter_600_17) /* names, plate */
#define UI_F_LABEL      (&ui_font_inter_600_15) /* segments, special keys */
#define UI_F_LABEL_S    (&ui_font_inter_600_14) /* "Your profile" */
#define UI_F_CAP        (&ui_font_inter_600_13) /* .cap, unread badge */
#define UI_F_TILE       (&ui_font_inter_500_15) /* menu tiles */
#define UI_F_KEY        (&ui_font_inter_500_21) /* letter keys */

/** A plain container: transparent, no border, no padding, no scrolling */
lv_obj_t *ui_box(lv_obj_t *parent);

/** A label; lh is the CSS line height in px (0: the font's own) */
lv_obj_t *ui_label(lv_obj_t *parent, const lv_font_t *font, uint32_t color, int lh, const char *text);

/** One line, cut with dots at the label's width */
void ui_label_one_line(lv_obj_t *l);

/** Phone 18 addendum 3: a secondary line of the vault (type, size, date,
 *  folder): Inter 14 px, weight 500, UI_C_META */
void ui_meta(lv_obj_t *l);

/** The name of a control that shows no text (an icon button), as a screen
 *  reader would read it; the test console's find reads it too. text: a
 *  string of ui_str (the page is built again when the language changes).
 *  Kept while the object lives. */
void ui_a11y_name(lv_obj_t *obj, const char *text);
const char *ui_a11y_name_of(const lv_obj_t *obj);
/* Phone 18: balanced lines (CSS text-wrap: balance): the label as narrow
 * as it can be without taking more lines than at max_w; its width. */
int32_t ui_label_balance(lv_obj_t *l, int32_t max_w);

/** A centred multi-line label of width w (the text carries its breaks) */
lv_obj_t *ui_label_center(lv_obj_t *parent, const lv_font_t *font, uint32_t color, int lh, int w,
                          const char *text);

/** Children of obj may draw up to px outside it (glows, shadows) */
void ui_overflow(lv_obj_t *obj, int px);
/** A vertical scroll container: clickable (or no scroll starts on its
 *  plain content), elastic ends, momentum, no scrollbar */
void ui_scroll_ver(lv_obj_t *o);

/** A pre-rendered image centred in a box x box area; the image (glow
 *  included) may be larger than the box and spills over it. */
lv_obj_t *ui_icon(lv_obj_t *parent, const lv_image_dsc_t *img, int box);

/** The background glow of the setup screens (A8 image, drawn in gold) */
lv_obj_t *ui_setup_glow(lv_obj_t *parent, bool short_box);

/** The continue plate: 58 px gold pill, 24 px margins, 32 px from the
 *  bottom, with the gold glow shadow. */
lv_obj_t *ui_plate(lv_obj_t *parent, const char *text, lv_event_cb_t cb, void *user);
/** PushReference: the setup plates' arrow after the label */
void ui_plate_arrow(lv_obj_t *plate);
void ui_plate_set_enabled(lv_obj_t *plate, bool on);
void ui_plate_set_text(lv_obj_t *plate, const char *text);

/** The outlined plate ("New link"): 2 px route-line border, gold text */
lv_obj_t *ui_plate_outline(lv_obj_t *parent, const char *text, lv_event_cb_t cb, void *user);

/** Step dots, 110 px from the bottom: n dots, dot active (0-based) */
lv_obj_t *ui_step_dots(lv_obj_t *parent, int n, int active);

/** The 88 px top bar with a back button and a centred title */
lv_obj_t *ui_topbar(lv_obj_t *parent, const char *title, lv_event_cb_t back_cb, void *user);

/** Back (Phone 17b, variant D): the glowing chevron in the accent, 36 px
 *  glyph, its 60 x 60 picture the tap area; half bright while pressed */
lv_obj_t *ui_back_button(lv_obj_t *parent, lv_event_cb_t cb, void *user);

/** Segment control (pill, 4 px padding, 44 px segments). cb gets
 *  LV_EVENT_VALUE_CHANGED with the index from ui_segment_get. */
lv_obj_t *ui_segment(lv_obj_t *parent, const char *const *labels, int n, int sel, lv_event_cb_t cb, void *user);
int ui_segment_get(lv_obj_t *seg);
void ui_segment_set(lv_obj_t *seg, int sel);

/* the switch (Settings .sw): 52 x 32, on in the accent; not clickable
 * itself, its row takes the tap */
lv_obj_t *ui_switch(lv_obj_t *parent, bool on);
void ui_switch_set(lv_obj_t *sw, bool on);

/** Card (radius 22, surface) holding rows */
lv_obj_t *ui_card(lv_obj_t *parent);

/** A card row: Leuchtring icon (44 px), title, subtitle, chevron. The
 *  subtitle label is returned through sub (may be NULL). */
lv_obj_t *ui_card_row(lv_obj_t *card, const lv_image_dsc_t *icon, const char *title, const char *subtitle,
                      bool chevron, lv_obj_t **sub);

/** Section caption (.cap): 13 px, 600, letter spacing 1.6 */
lv_obj_t *ui_cap(lv_obj_t *parent, const char *text);

/** Initial circle: disc colour, gold letter, the given font and size */
lv_obj_t *ui_initial(lv_obj_t *parent, const char *name, int size, const lv_font_t *font);

/** The first character of name, upper case (UTF-8), "?" if none */
void ui_initial_of(const char *name, char *out, size_t cap);

/** A 1 px separator line of width w */
lv_obj_t *ui_hline(lv_obj_t *parent, int w);
/** Template release 1: a soft line (1 u, #26262A fading out at both ends) */
lv_obj_t *ui_soft_line(lv_obj_t *parent, int32_t x, int32_t y, int32_t w);

/** A pressed-state darkening shared by tappable rows */
void ui_style_pressable(lv_obj_t *obj, uint32_t pressed_bg);

/** Toast: a short line over the page for 2.5 s */
void ui_toast(const char *text);
/** The toast gone at once (the lock) */
void ui_toast_clear(void);

/** The nine accent swatches in three columns (Setup2bColour: px 64, row
 *  gap 22; SettingsAppearance: px 56, row gap 18), sel ringed with a
 *  check. A tap calls cb (user as its user data); ui_accent_grid_index
 *  gives the swatch's accent. */
lv_obj_t *ui_accent_grid(lv_obj_t *parent, int px, int row_gap, int sel, lv_event_cb_t cb, void *user);
int ui_accent_grid_index(lv_event_t *e);
void ui_accent_grid_set(lv_obj_t *grid, int sel);

/** An accent's name in the current language */
const char *ui_accent_name(int i);

#endif /* UI_THEME_H */
