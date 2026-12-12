/**
 * SimpleGo - ui_accent.c
 * The accent colour: derived colours and the recoloured images (ui_accent.h).
 *
 * SPDX-License-Identifier: AGPL-3.0
 */
#include "ui_accent.h"

#include "lvgl.h"
#include "misc/cache/instance/lv_image_cache.h"    /* lv_image_cache_drop */
#include "ui_img_cache.h"
#include "ui_tokens.h"

/* the bases (briefing Phone 17, section 5); 0 is gold */
static const uint32_t BASE[UI_ACCENT_COUNT] = {
    0xD4AF37, 0xF0953A, 0xF2645A, 0xEE6A95, 0xA97CF0, 0x4D9BFF, 0x35C2CF, 0x4CC377, 0xB9BEC8,
};

static const ui_accent_t GOLD = {
    .base = 0xD4AF37, .top = 0xEACB6B, .bottom = 0xB8952A, .light = 0xFFF3C4,
    .surface = 0x2A2416, .border = UI_C_ROUTE_LINE, .selected = UI_C_ROW_SELECTED,
};

ui_accent_t g_ui_acc = {
    .base = 0xD4AF37, .top = 0xEACB6B, .bottom = 0xB8952A, .light = 0xFFF3C4,
    .surface = 0x2A2416, .border = UI_C_ROUTE_LINE, .selected = UI_C_ROW_SELECTED,
};

static int s_accent;                    /* in use */

/* a * (1 - t) + b * t per channel, t in thousandths */
static uint32_t mix(uint32_t a, uint32_t b, int t)
{
    uint32_t out = 0;
    for (int s = 0; s <= 16; s += 8) {
        int ca = (a >> s) & 0xFF, cb = (b >> s) & 0xFF;
        int c = (ca * (1000 - t) + cb * t + 500) / 1000;
        out |= (uint32_t)c << s;
    }
    return out;
}

void ui_accent_colours(int i, ui_accent_t *out)
{
    if (i <= 0 || i >= UI_ACCENT_COUNT) {
        *out = GOLD;
        return;
    }
    uint32_t b = BASE[i];
    out->base = b;
    out->top = mix(b, 0xFFFFFF, 300);
    out->bottom = mix(b, 0x000000, 140);
    out->light = mix(b, 0xFFFFFF, 780);
    out->surface = mix(b, 0x0A0A0B, 830);
    out->border = mix(b, 0x0A0A0B, 740);
    out->selected = mix(b, 0x0A0A0B, 900);
}

int ui_accent(void)
{
    return s_accent;
}

/* ---- the image map ---- */

/* M (Q12, rows r g b) with M gold = base, M light = light, M white = white:
 * M = [base light white] * inverse([gold goldlight white]) */
static void solve(const ui_accent_t *a, int32_t m[3][3])
{
    const double src[3][3] = {          /* columns: gold, gold light, white */
        { 0xD4, 0xFF, 0xFF }, { 0xAF, 0xF3, 0xFF }, { 0x37, 0xC4, 0xFF },
    };
    double dst[3][3];
    uint32_t cols[3] = { a->base, a->light, 0xFFFFFF };
    for (int c = 0; c < 3; c++) {
        dst[0][c] = (cols[c] >> 16) & 0xFF;
        dst[1][c] = (cols[c] >> 8) & 0xFF;
        dst[2][c] = cols[c] & 0xFF;
    }
    /* inverse of src (3 x 3, adjugate) */
    const double (*s)[3] = src;
    double det = s[0][0] * (s[1][1] * s[2][2] - s[1][2] * s[2][1])
               - s[0][1] * (s[1][0] * s[2][2] - s[1][2] * s[2][0])
               + s[0][2] * (s[1][0] * s[2][1] - s[1][1] * s[2][0]);
    double inv[3][3] = {
        { (s[1][1] * s[2][2] - s[1][2] * s[2][1]) / det, (s[0][2] * s[2][1] - s[0][1] * s[2][2]) / det,
          (s[0][1] * s[1][2] - s[0][2] * s[1][1]) / det },
        { (s[1][2] * s[2][0] - s[1][0] * s[2][2]) / det, (s[0][0] * s[2][2] - s[0][2] * s[2][0]) / det,
          (s[0][2] * s[1][0] - s[0][0] * s[1][2]) / det },
        { (s[1][0] * s[2][1] - s[1][1] * s[2][0]) / det, (s[0][1] * s[2][0] - s[0][0] * s[2][1]) / det,
          (s[0][0] * s[1][1] - s[0][1] * s[1][0]) / det },
    };
    for (int r = 0; r < 3; r++) {
        for (int c = 0; c < 3; c++) {
            double v = 0;
            for (int k = 0; k < 3; k++) v += dst[r][k] * inv[k][c];
            m[r][c] = (int32_t)(v * 4096.0 + (v < 0 ? -0.5 : 0.5));
        }
    }
}

static void use(int i)
{
    ui_accent_colours(i, &g_ui_acc);
    if (i == UI_ACCENT_GOLD) {
        ui_images_recolour(NULL);
    } else {
        int32_t m[3][3];
        solve(&g_ui_acc, m);
        ui_images_recolour((const int32_t (*)[3])m);
    }
    s_accent = i;
    /* nothing drawn from the old pixels stays cached */
    lv_image_cache_drop(NULL);
}

/* prepared, not in use yet */
static int s_pend_i = -1;

void ui_accent_commit(void)
{
    if (s_pend_i < 0) return;
    use(s_pend_i);
    s_pend_i = -1;
}

bool ui_accent_prepare(int i, void (*done)(void *user), void *user)
{
    if (i < 0 || i >= UI_ACCENT_COUNT) i = UI_ACCENT_GOLD;
    s_pend_i = i;                       /* the images take it as they are drawn */
    if (done) done(user);
    else ui_accent_commit();
    return true;
}

void ui_accent_apply_now(int i)
{
    if (i < 0 || i >= UI_ACCENT_COUNT) i = UI_ACCENT_GOLD;
    use(i);
}

void ui_accent_gold(void)
{
    s_pend_i = -1;
    g_ui_acc = GOLD;
    ui_images_recolour(NULL);
    s_accent = UI_ACCENT_GOLD;
}

void ui_accent_release(void)
{
    ui_accent_gold();
    ui_images_drop_all();
}
