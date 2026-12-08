/**
 * SimpleGo - ui_accent.h
 * The accent colour of the P4 UI (Phone 17): gold or one of eight others,
 * chosen per profile (setup step 2b, Settings > Appearance).
 *
 * Every colour of the gold family is derived from the accent's base:
 *   top      base mixed with white, 0.30
 *   bottom   base mixed with black, 0.14
 *   light    base mixed with white, 0.78
 *   surface  base mixed with #0A0A0B, 0.83
 *   border   base mixed with #0A0A0B, 0.74
 *   selected base mixed with #0A0A0B, 0.90 (a chosen row)
 * Gold keeps its approved values (#EACB6B, #B8952A, #FFF3C4, #2A2416, and
 * the tokens' route line and selected row).
 *
 * The pre-rendered images drawn in gold (ui_img_accent[]) are recoloured
 * into PSRAM by a linear map that takes gold to the base, gold's light
 * tint to the accent's, and white to white (so every grey stays). Before
 * an unlock (the calculator, the boot) everything is gold.
 *
 * SPDX-License-Identifier: AGPL-3.0
 */
#ifndef UI_ACCENT_H
#define UI_ACCENT_H

#include <stdbool.h>
#include <stdint.h>

#define UI_ACCENT_COUNT 9
#define UI_ACCENT_GOLD  0

typedef struct {
    uint32_t base, top, bottom, light, surface, border, selected;
} ui_accent_t;

/** The colours in use (gold until a profile's accent is applied) */
extern ui_accent_t g_ui_acc;

#define UI_C_ACC            (g_ui_acc.base)
#define UI_C_ACC_TOP        (g_ui_acc.top)
#define UI_C_ACC_BOTTOM     (g_ui_acc.bottom)
#define UI_C_ACC_LIGHT      (g_ui_acc.light)
#define UI_C_ACC_SURFACE    (g_ui_acc.surface)
#define UI_C_ACC_BORDER     (g_ui_acc.border)
#define UI_C_ACC_SELECTED   (g_ui_acc.selected)

/** The colours of accent i (0 .. UI_ACCENT_COUNT-1) */
void ui_accent_colours(int i, ui_accent_t *out);

/** The accent in use */
int ui_accent(void);

/** Recolour the images for accent i on the worker task; ready (LVGL task)
 *  follows with the new images made but not in use yet: the caller puts
 *  them in place with ui_accent_commit (inside ui_nav_fade's change) and
 *  rebuilds what shows. false: no memory (nothing changed, ready not
 *  called). LVGL task. */
bool ui_accent_prepare(int i, void (*ready)(void *user), void *user);

/** The prepared accent in use: its colours and images */
void ui_accent_commit(void);

/** The same, at once on the calling task (the unlock: the pages are not
 *  built yet). LVGL task. */
void ui_accent_apply_now(int i);

/** Gold at once: colours and images (the lock, before the calculator is
 *  drawn). The recoloured copies stay until ui_accent_release. */
void ui_accent_gold(void);

/** Free the recoloured copies (after the pages are gone) */
void ui_accent_release(void);

#endif /* UI_ACCENT_H */
