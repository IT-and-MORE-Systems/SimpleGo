/**
 * SimpleGo - ui_emoji.c
 * Emoji as Fluent images (Phone 17); see ui_emoji.h. The partition's
 * format is described in tools/gen_emoji_partition.py.
 *
 * SPDX-License-Identifier: AGPL-3.0
 */
#include "ui_emoji.h"
#include "ui_main.h"
#include "ui_nav.h"
#include "screens/ui_screens.h"
#include "simplego_core.h"

#include <string.h>
#include "esp_cache.h"
#include "esp_heap_caps.h"
#include "p4_broker.h"
#include "esp_log.h"
#include "esp_partition.h"
#include "esp_timer.h"
#include "miniz.h"                      /* the ROM's tinfl */
#include "sodium.h"

static const char *TAG = "UI_EMOJI";

/* ======================================================================
 * the partition
 * ====================================================================*/

#define PART_SUBTYPE    0x42
#define HDR_SIZE        64
#define FMT_VERSION     2               /* Phone 17c: the flags have their own section */
#define SEQ_MAX         16              /* code points of one sequence */
#define PX_SRC_MAX      34

typedef struct __attribute__((packed)) {
    char magic[4];
    uint16_t version;
    uint8_t sections, r0;
    uint32_t n, n_cps, off_keys, off_cps, off_pal, off_data, total;
    uint8_t px_default, px_tone;
    uint16_t r1;
    uint8_t digest[16];
} part_hdr_t;

typedef struct __attribute__((packed)) {
    uint32_t cp_off;
    uint8_t cp_len, flags, px, r0;
    uint32_t data_off;
    uint16_t zlen, r1;
} part_key_t;

_Static_assert(sizeof(part_key_t) == 16, "key");

static const uint8_t *s_base;           /* the mapped partition */
static const part_key_t *s_keys;
static const uint32_t *s_cps;
static const uint8_t *s_data;
static uint32_t s_n;
static const uint16_t *s_sec[UI_EMOJI_SECTIONS];
static uint16_t s_sec_n[UI_EMOJI_SECTIONS];
static bool s_mapped;                   /* mapped and its bounds checked */
static bool s_ok;                       /* and its hash */

/* ======================================================================
 * the images
 * ====================================================================*/

enum { SZ_TEXT, SZ_TAB, SZ_PAL, SZ_N };
static const uint8_t s_px[SZ_N] = { UI_EMOJI_PX_TEXT, UI_EMOJI_PX_TAB, UI_EMOJI_PX_PAL };

/* per size the derived images (PSRAM, n pointers each); written on the
 * LVGL task between frames, read by the draw threads */
static lv_image_dsc_t **s_img[SZ_N];
static size_t s_img_bytes[SZ_N];
static int s_img_count[SZ_N];
static lv_image_dsc_t s_ph[SZ_N];       /* the placeholders */
static uint8_t s_src[PX_SRC_MAX * PX_SRC_MAX * 3];      /* one decoded image */

static int sz_of(int px)
{
    return px <= UI_EMOJI_PX_TEXT ? SZ_TEXT : px <= UI_EMOJI_PX_TAB ? SZ_TAB : SZ_PAL;
}

static size_t round64(size_t n)
{
    return (n + 63) & ~(size_t)63;
}

/* The derived images of a size lie in a few large blocks (ARENA_CHUNK
 * each, PSRAM), taken in turn and only ever freed together (the images
 * for texts at the lock). One heap block per image made thousands: every
 * walk of the heap went through them, and the lock's clearing of the
 * free RAM walks it once per 64 KB with the interrupts off (17 s and
 * passes of 25 ms instead of 0.3 s). */
#define ARENA_CHUNK     (256 * 1024)
#define ARENA_MAX       48

typedef struct {
    uint8_t *chunk[ARENA_MAX];
    int n;
    size_t used;                /* of the last chunk */
    uint8_t *kept;              /* Phone 19u: the first chunk, taken at boot, zeroed but kept by a wipe */
} arena_t;

static arena_t s_arena[SZ_N];

/* Phone 17b: the palette's images (34 px) lie in one arena per section
 * (0 Recent, 1 .. UI_EMOJI_SECTIONS) and live only while a palette shows,
 * and there only for Recent, the section in view and its two neighbours.
 * Kept until a restart (Phone 17), they held 5.6 MB of PSRAM after the
 * palette's first use, and their order told the Recent of the profile
 * opened first. The tabs' images (26 px) go with them. */
#define PAL_SECS        (1 + UI_EMOJI_SECTIONS)
static arena_t s_pal_arena[PAL_SECS];
static int s_pal_view = -1;             /* the section in view, -1: no palette shows */
static bool s_pal_release;              /* hidden: wiped at the next calm look */

/* n bytes (a multiple of 64), 64-aligned; NULL: no memory */
static void *arena_get(arena_t *a, size_t n)
{
    if (n > ARENA_CHUNK) return NULL;
    if (!a->n || a->used + n > ARENA_CHUNK) {
        if (a->n == ARENA_MAX) return NULL;
        uint8_t *c = !a->n && a->kept ? a->kept : heap_caps_aligned_alloc(64, ARENA_CHUNK, MALLOC_CAP_SPIRAM);
        if (!c) return NULL;
        a->chunk[a->n++] = c;
        a->used = 0;
    }
    void *p = a->chunk[a->n - 1] + a->used;
    a->used += n;
    return p;
}

/* every image of the arena zeroed and freed */
static void arena_wipe(arena_t *a)
{
    for (int i = 0; i < a->n; i++) {
        memset(a->chunk[i], 0, i == a->n - 1 ? a->used : ARENA_CHUNK);
        if (a->chunk[i] != a->kept) heap_caps_free(a->chunk[i]);
        a->chunk[i] = NULL;
    }
    a->n = 0;
    a->used = 0;
}

/* a new image of px (its pixels follow its descriptor, 64-aligned), in
 * arena a (NULL: a heap block of its own) */
static lv_image_dsc_t *img_new(int px, arena_t *a)
{
    size_t data = (size_t)px * px * 3;
    size_t n = 64 + round64(data);
    uint8_t *m = a ? arena_get(a, n) : heap_caps_aligned_alloc(64, n, MALLOC_CAP_SPIRAM);
    if (!m) return NULL;
    lv_image_dsc_t *d = (lv_image_dsc_t *)m;
    memset(d, 0, sizeof(*d));
    d->header.magic = LV_IMAGE_HEADER_MAGIC;
    d->header.cf = LV_COLOR_FORMAT_RGB565A8;
    d->header.w = (uint32_t)px;
    d->header.h = (uint32_t)px;
    d->header.stride = (uint32_t)px * 2;
    d->data_size = (uint32_t)data;
    d->data = m + 64;
    return d;
}

/* src (RGB565A8, s x s) to dst (d x d): premultiplied area averaging */
static void downscale(const uint8_t *src, int s, uint8_t *dst, int d)
{
    /* in units where a source pixel is d wide and a target pixel s */
    uint8_t from[PX_SRC_MAX], cnt[PX_SRC_MAX];
    uint16_t w[PX_SRC_MAX][4];
    for (int i = 0; i < d; i++) {
        int lo = i * s, hi = (i + 1) * s;
        int a = lo / d, k = 0;
        from[i] = (uint8_t)a;
        for (int j = a; j < s && j * d < hi && k < 4; j++, k++) {
            int l = j * d > lo ? j * d : lo;
            int h = (j + 1) * d < hi ? (j + 1) * d : hi;
            w[i][k] = (uint16_t)(h - l);
        }
        cnt[i] = (uint8_t)k;
    }
    const uint16_t *col = (const uint16_t *)src;
    const uint8_t *alpha = src + (size_t)s * s * 2;
    uint16_t *ocol = (uint16_t *)dst;
    uint8_t *oalpha = dst + (size_t)d * d * 2;
    uint32_t area = (uint32_t)s * s;
    for (int y = 0; y < d; y++) {
        for (int x = 0; x < d; x++) {
            uint32_t sa = 0, sr = 0, sg = 0, sb = 0;
            for (int ky = 0; ky < cnt[y]; ky++) {
                int sy = from[y] + ky;
                for (int kx = 0; kx < cnt[x]; kx++) {
                    int sx = from[x] + kx;
                    uint32_t wt = (uint32_t)w[y][ky] * w[x][kx];
                    uint32_t a = alpha[sy * s + sx];
                    if (!a) continue;
                    uint16_t c = col[sy * s + sx];
                    uint32_t r = ((c >> 11) & 31) * 255 / 31;
                    uint32_t g = ((c >> 5) & 63) * 255 / 63;
                    uint32_t b = (c & 31) * 255 / 31;
                    uint32_t wa = wt * a;
                    sa += wa;
                    sr += wa * r;
                    sg += wa * g;
                    sb += wa * b;
                }
            }
            uint32_t oa = (sa + area / 2) / area;
            uint16_t oc = 0;
            if (oa) {
                uint32_t r = sr / sa, g = sg / sa, b = sb / sa;
                if (r > 255) r = 255;
                if (g > 255) g = 255;
                if (b > 255) b = 255;
                oc = (uint16_t)(((r * 31 + 127) / 255) << 11 | ((g * 63 + 127) / 255) << 5 | ((b * 31 + 127) / 255));
            } else {
                oa = 0;
            }
            ocol[y * d + x] = oc;
            oalpha[y * d + x] = (uint8_t)(oa > 255 ? 255 : oa);
        }
    }
}

/* emoji idx decoded into s_src; its size, 0 if it cannot be */
static int decode(uint16_t idx)
{
    if (!s_ok || idx >= s_n) return 0;
    const part_key_t *k = &s_keys[idx];
    int px = k->px;
    size_t n = (size_t)px * px * 3;
    if (px <= 0 || px > PX_SRC_MAX) return 0;
    /* the decompressor (11 KB) is never on a task's stack */
    static tinfl_decompressor *inf;
    if (!inf) inf = heap_caps_malloc(sizeof(*inf), MALLOC_CAP_SPIRAM);
    if (!inf) return 0;
    tinfl_init(inf);
    size_t in = k->zlen, out = n;
    tinfl_status st = tinfl_decompress(inf, s_data + k->data_off, &in, s_src, s_src, &out,
                                       TINFL_FLAG_USING_NON_WRAPPING_OUTPUT_BUF);
    return st == TINFL_STATUS_DONE && out == n ? px : 0;
}

/* derive emoji idx at size sz now (LVGL task); a palette image goes into
 * the arena of section sec */
static const lv_image_dsc_t *derive_in(uint16_t idx, int sz, int sec)
{
    if (!s_img[sz] || idx >= s_n) return NULL;
    if (s_img[sz][idx]) return s_img[sz][idx];
    int src = decode(idx);
    if (!src) return NULL;
    int px = s_px[sz];
    if (src < px) {
        /* a skin-tone variant (20 px only): drawn at its own size */
        if (sz != SZ_TEXT && s_img[SZ_TEXT]) return derive_in(idx, SZ_TEXT, 0);
        px = src;
    }
    if (sec < 0 || sec >= PAL_SECS) sec = 0;
    lv_image_dsc_t *d = img_new(px, sz == SZ_PAL ? &s_pal_arena[sec] : &s_arena[sz]);
    if (!d) return NULL;
    uint8_t *out = (uint8_t *)d->data;
    if (src == px) memcpy(out, s_src, d->data_size);
    else downscale(s_src, src, out, px);
    esp_cache_msync((void *)d, 64 + round64(d->data_size),
                    ESP_CACHE_MSYNC_FLAG_DIR_C2M | ESP_CACHE_MSYNC_FLAG_UNALIGNED);
    __atomic_store_n(&s_img[sz][idx], d, __ATOMIC_RELEASE);
    s_img_bytes[sz] += 64 + round64(d->data_size);
    s_img_count[sz]++;
    return d;
}

static const lv_image_dsc_t *derive(uint16_t idx, int sz)
{
    return derive_in(idx, sz, 0);
}

static bool in_arena(const arena_t *a, const void *p)
{
    for (int i = 0; i < a->n; i++) {
        if ((const uint8_t *)p >= a->chunk[i] && (const uint8_t *)p < a->chunk[i] + ARENA_CHUNK) return true;
    }
    return false;
}

/* the palette images of section sec: unlisted, zeroed and freed (LVGL
 * task, between frames: no draw uses them) */
static void pal_wipe(int sec)
{
    arena_t *a = &s_pal_arena[sec];
    if (!a->n || !s_img[SZ_PAL]) return;
    for (uint32_t i = 0; i < s_n; i++) {
        lv_image_dsc_t *d = s_img[SZ_PAL][i];
        if (d && in_arena(a, d)) {
            __atomic_store_n(&s_img[SZ_PAL][i], NULL, __ATOMIC_RELEASE);
            s_img_bytes[SZ_PAL] -= 64 + round64(d->data_size);
            s_img_count[SZ_PAL]--;
        }
    }
    arena_wipe(a);
}

/* every palette and tab image gone */
static void pal_wipe_all(void)
{
    for (int s = 0; s < PAL_SECS; s++) pal_wipe(s);
    if (s_img[SZ_TAB]) {
        memset(s_img[SZ_TAB], 0, s_n * sizeof(lv_image_dsc_t *));
        arena_wipe(&s_arena[SZ_TAB]);
        s_img_bytes[SZ_TAB] = 0;
        s_img_count[SZ_TAB] = 0;
    }
    s_pal_view = -1;
    s_pal_release = false;
}

/* a neutral rounded square, a quarter white (on every background) */
static void ph_make(int sz)
{
    int px = s_px[sz];
    lv_image_dsc_t *d = img_new(px, NULL);
    if (!d) return;
    uint8_t *alpha = (uint8_t *)d->data + px * px * 2;
    memset((void *)d->data, 0xFF, (size_t)px * px * 2);
    float in = px * 0.1f, r = px * 0.2f;
    float x0 = in, x1 = px - in;
    for (int y = 0; y < px; y++) {
        for (int x = 0; x < px; x++) {
            int cov = 0;
            for (int sy = 0; sy < 4; sy++) {
                for (int sx = 0; sx < 4; sx++) {
                    float fx = x + (sx + 0.5f) / 4, fy = y + (sy + 0.5f) / 4;
                    if (fx < x0 || fx > x1 || fy < x0 || fy > x1) continue;
                    float cx = fx < x0 + r ? x0 + r : fx > x1 - r ? x1 - r : fx;
                    float cy = fy < x0 + r ? x0 + r : fy > x1 - r ? x1 - r : fy;
                    float dx = fx - cx, dy = fy - cy;
                    if (dx * dx + dy * dy <= r * r) cov++;
                }
            }
            alpha[y * px + x] = (uint8_t)(cov * 64 / 16);
        }
    }
    esp_cache_msync((void *)d, 64 + round64(d->data_size),
                    ESP_CACHE_MSYNC_FLAG_DIR_C2M | ESP_CACHE_MSYNC_FLAG_UNALIGNED);
    s_ph[sz] = *d;
}

const lv_image_dsc_t *ui_emoji_placeholder(int px)
{
    return &s_ph[sz_of(px)];
}

const lv_image_dsc_t *ui_emoji_img_ready(uint16_t idx, int px)
{
    int sz = sz_of(px);
    if (!s_img[sz] || idx >= s_n) return NULL;
    lv_image_dsc_t *d = __atomic_load_n(&s_img[sz][idx], __ATOMIC_ACQUIRE);
    if (!d && sz != SZ_TEXT && s_img[SZ_TEXT] && s_keys[idx].px < s_px[sz])
        d = __atomic_load_n(&s_img[SZ_TEXT][idx], __ATOMIC_ACQUIRE);
    return d;
}

const lv_image_dsc_t *ui_emoji_img(uint16_t idx, int px)
{
    const lv_image_dsc_t *d = ui_emoji_img_ready(idx, px);
    if (!d) d = derive(idx, sz_of(px));
    return d ? d : ui_emoji_placeholder(px);
}

int ui_emoji_count(void)
{
    return s_ok ? (int)s_n : 0;
}

const uint16_t *ui_emoji_section(int s, int *n)
{
    if (s < 0 || s >= UI_EMOJI_SECTIONS || !s_ok) {
        if (n) *n = 0;
        return NULL;
    }
    if (n) *n = s_sec_n[s];
    return s_sec[s];
}

/* ======================================================================
 * mapping and checking
 * ====================================================================*/

static bool in_range(uint32_t off, uint64_t len, uint32_t lo, uint32_t hi)
{
    return off >= lo && (uint64_t)off + len <= hi;
}

static bool check(const part_hdr_t *h, size_t size)
{
    if (memcmp(h->magic, "SGEM", 4) || h->version != FMT_VERSION || h->sections != UI_EMOJI_SECTIONS) return false;
    if (h->total > size || h->total < HDR_SIZE || h->n == 0 || h->n >= 0xF000) return false;
    if (h->px_default != UI_EMOJI_PX_PAL || h->px_tone != UI_EMOJI_PX_TEXT) return false;
    if (!(HDR_SIZE <= h->off_keys && h->off_keys <= h->off_cps && h->off_cps <= h->off_pal &&
          h->off_pal <= h->off_data && h->off_data <= h->total)) return false;
    if ((h->off_keys | h->off_cps | h->off_pal) & 3) return false;
    if (!in_range(h->off_keys, (uint64_t)h->n * sizeof(part_key_t), h->off_keys, h->off_cps)) return false;
    if (!in_range(h->off_cps, (uint64_t)h->n_cps * 4, h->off_cps, h->off_pal)) return false;
    const uint8_t *b = (const uint8_t *)h;
    const part_key_t *keys = (const part_key_t *)(b + h->off_keys);
    uint32_t dlen = h->total - h->off_data;
    for (uint32_t i = 0; i < h->n; i++) {
        const part_key_t *k = &keys[i];
        if (k->cp_len == 0 || k->cp_len > SEQ_MAX || (uint64_t)k->cp_off + k->cp_len > h->n_cps) return false;
        if (k->px != h->px_default && k->px != h->px_tone) return false;
        if (k->zlen == 0 || (uint64_t)k->data_off + k->zlen > dlen) return false;
    }
    const uint16_t *pal = (const uint16_t *)(b + h->off_pal);
    uint64_t need = UI_EMOJI_SECTIONS * 2;
    if (!in_range(h->off_pal, need, h->off_pal, h->off_data)) return false;
    for (int s = 0; s < UI_EMOJI_SECTIONS; s++) need += (uint64_t)pal[s] * 2;
    if (!in_range(h->off_pal, need, h->off_pal, h->off_data)) return false;
    const uint16_t *ix = pal + UI_EMOJI_SECTIONS;
    for (uint64_t i = 0; i < (need - UI_EMOJI_SECTIONS * 2) / 2; i++) {
        if (ix[i] >= h->n) return false;
    }
    return true;
}

static bool s_hash_ok;

static void verify_run(void *arg)
{
    (void)arg;
    const part_hdr_t *h = (const part_hdr_t *)s_base;
    uint8_t d[crypto_hash_sha256_BYTES];
    crypto_hash_sha256(d, s_base + HDR_SIZE, h->total - HDR_SIZE);
    s_hash_ok = sodium_memcmp(d, h->digest, sizeof(h->digest)) == 0;
}

static void warm_restart(void);

static void verify_done(void *arg)
{
    (void)arg;
    if (!s_hash_ok) {
        ESP_LOGE(TAG, "emoji partition: hash wrong, emoji shown as placeholders");
        return;
    }
    s_ok = true;
    ESP_LOGI(TAG, "emoji partition: %u emoji", (unsigned)s_n);
    warm_restart();
}

/* ---- Phone 19w: the texts' emoji as a holder of the memory broker ----
 * Transparent: a text's emoji image is looked up whenever a glyph is drawn
 * and made again from the partition if it is not there (the same pixels),
 * so the texts' images and their blocks may go between two frames, shown
 * or not. The block kept since the boot goes with them. */
static size_t text_held(void)
{
    const arena_t *a = &s_arena[SZ_TEXT];
    size_t n = (size_t)a->n * ARENA_CHUNK;
    if (a->kept && !(a->n && a->chunk[0] == a->kept)) n += ARENA_CHUNK;
    return n;
}

static size_t text_release(void)
{
    arena_t *a = &s_arena[SZ_TEXT];
    size_t n = text_held();
    if (!n) return 0;
    if (s_img[SZ_TEXT]) memset(s_img[SZ_TEXT], 0, s_n * sizeof(lv_image_dsc_t *));
    arena_wipe(a);                      /* zeroed; the kept block stays until here */
    if (a->kept) {
        heap_caps_free(a->kept);        /* zero already (wiped, or never used) */
        a->kept = NULL;
    }
    s_img_bytes[SZ_TEXT] = 0;
    s_img_count[SZ_TEXT] = 0;
    return n;
}

static const p4_holder_t s_text_holder = {
    .what = "emoji in texts",
    .held = text_held,
    .release = text_release,
    .order = 30,
};

/* Phone 19u: the texts' first chunk at boot, right after the frame
 * buffers: taken later (the first emoji of a chat) it sat in the middle of
 * the free PSRAM and split its largest block. Zeroed at every lock, never
 * freed. */
void ui_emoji_reserve(void)
{
    arena_t *a = &s_arena[SZ_TEXT];
    static bool added;
    if (!added) {
        p4_broker_add(&s_text_holder);  /* Phone 19w */
        added = true;
    }
    if (a->kept) return;
    a->kept = heap_caps_aligned_calloc(64, 1, ARENA_CHUNK, MALLOC_CAP_SPIRAM);
}

void ui_emoji_init(void)
{
    static bool done;
    if (done) return;
    done = true;
    for (int sz = 0; sz < SZ_N; sz++) ph_make(sz);
    const esp_partition_t *p = esp_partition_find_first(ESP_PARTITION_TYPE_DATA, PART_SUBTYPE, "emoji");
    if (!p) {
        ESP_LOGE(TAG, "no emoji partition");
        return;
    }
    const void *m = NULL;
    esp_partition_mmap_handle_t mh;
    if (esp_partition_mmap(p, 0, p->size, ESP_PARTITION_MMAP_DATA, &m, &mh) != ESP_OK) {
        ESP_LOGE(TAG, "emoji partition not mapped");
        return;
    }
    const part_hdr_t *h = m;
    if (!check(h, p->size)) {
        ESP_LOGE(TAG, "emoji partition not valid (flash it: 17-tools/flash-emoji.ps1)");
        esp_partition_munmap(mh);
        return;
    }
    s_base = m;
    s_n = h->n;
    s_keys = (const part_key_t *)(s_base + h->off_keys);
    s_cps = (const uint32_t *)(s_base + h->off_cps);
    s_data = s_base + h->off_data;
    const uint16_t *pal = (const uint16_t *)(s_base + h->off_pal);
    const uint16_t *ix = pal + UI_EMOJI_SECTIONS;
    for (int s = 0; s < UI_EMOJI_SECTIONS; s++) {
        s_sec_n[s] = pal[s];
        s_sec[s] = ix;
        ix += pal[s];
    }
    for (int sz = 0; sz < SZ_N; sz++) {
        s_img[sz] = heap_caps_calloc(s_n, sizeof(lv_image_dsc_t *), MALLOC_CAP_SPIRAM);
        if (!s_img[sz]) {
            ESP_LOGE(TAG, "no memory for the emoji images");
            return;
        }
    }
    s_mapped = true;
    if (!ui_work(verify_run, verify_done, NULL)) ESP_LOGE(TAG, "emoji partition not checked (worker)");
}

/* ======================================================================
 * sequences
 * ====================================================================*/

static bool is_vs(uint32_t c)   { return c == 0xFE0E || c == 0xFE0F; }
static bool is_tone(uint32_t c) { return c >= 0x1F3FB && c <= 0x1F3FF; }
static bool is_ri(uint32_t c)   { return c >= 0x1F1E6 && c <= 0x1F1FF; }
static bool is_tag(uint32_t c)  { return c >= 0xE0020 && c <= 0xE007F; }
static bool is_hi(uint32_t c)   { return c >= 0x1F000 && c <= 0x1FAFF; }
static bool is_lo(uint32_t c)   { return (c >= 0x2000 && c <= 0x33FF) || c == 0xA9 || c == 0xAE; }
static bool is_key(uint32_t c)  { return c == '#' || c == '*' || (c >= '0' && c <= '9'); }

/* the normalised query (no variation selectors) against key k */
static int cmp_key(const uint32_t *q, int qn, const part_key_t *k)
{
    const uint32_t *c = s_cps + k->cp_off;
    int i = 0, j = 0;
    for (;;) {
        while (j < k->cp_len && is_vs(c[j])) j++;
        if (i == qn || j == k->cp_len) return (i < qn) - (j < k->cp_len);
        if (q[i] != c[j]) return q[i] < c[j] ? -1 : 1;
        i++;
        j++;
    }
}

uint16_t ui_emoji_find(const uint32_t *cp, int n)
{
    if (!s_mapped || n <= 0) return UI_EMOJI_NONE;
    uint32_t q[SEQ_MAX];
    int qn = 0;
    for (int i = 0; i < n; i++) {
        if (is_vs(cp[i])) continue;
        if (qn == SEQ_MAX) return UI_EMOJI_NONE;
        q[qn++] = cp[i];
    }
    if (!qn) return UI_EMOJI_NONE;
    int lo = 0, hi = (int)s_n - 1;
    while (lo <= hi) {
        int mid = (lo + hi) / 2;
        int c = cmp_key(q, qn, &s_keys[mid]);
        if (!c) return (uint16_t)mid;
        if (c > 0) lo = mid + 1;
        else hi = mid - 1;
    }
    return UI_EMOJI_NONE;
}

static uint32_t u8_next(const char *s, size_t *len)
{
    const uint8_t *p = (const uint8_t *)s;
    uint32_t c = p[0];
    if (c < 0x80) { *len = c ? 1 : 0; return c; }
    int n = c >= 0xF0 ? 3 : c >= 0xE0 ? 2 : c >= 0xC0 ? 1 : -1;
    if (n < 0 || c >= 0xF8) { *len = 1; return 0xFFFD; }
    c &= 0x3F >> n;
    for (int i = 1; i <= n; i++) {
        if ((p[i] & 0xC0) != 0x80) { *len = (size_t)i; return 0xFFFD; }
        c = (c << 6) | (p[i] & 0x3F);
    }
    *len = (size_t)n + 1;
    return c;
}

static int u8_put(uint32_t c, char *o)
{
    if (c < 0x80) { o[0] = (char)c; return 1; }
    if (c < 0x800) { o[0] = (char)(0xC0 | c >> 6); o[1] = (char)(0x80 | (c & 0x3F)); return 2; }
    if (c < 0x10000) {
        o[0] = (char)(0xE0 | c >> 12); o[1] = (char)(0x80 | ((c >> 6) & 0x3F));
        o[2] = (char)(0x80 | (c & 0x3F));
        return 3;
    }
    o[0] = (char)(0xF0 | c >> 18); o[1] = (char)(0x80 | ((c >> 12) & 0x3F));
    o[2] = (char)(0x80 | ((c >> 6) & 0x3F)); o[3] = (char)(0x80 | (c & 0x3F));
    return 4;
}

void ui_emoji_utf8(uint16_t idx, char out[5])
{
    int n = u8_put(UI_EMOJI_PUA + idx, out);
    out[n] = '\0';
}

typedef struct {
    char *o;
    size_t cap, len;
} wr_t;

static void wr(wr_t *w, const char *b, size_t n)
{
    if (w->o && w->len + n < w->cap) memcpy(w->o + w->len, b, n);
    else if (w->o && w->len < w->cap) w->cap = w->len + 1;      /* full: nothing more, never in part */
    w->len += n;
}

static void wr_cp(wr_t *w, uint32_t c)
{
    char b[4];
    wr(w, b, (size_t)u8_put(c, b));
}

/* in as display text; *changed: it differs from in */
static size_t conv(const char *in, char *out, size_t cap, bool prep, bool *changed)
{
    wr_t w = { out, cap, 0 };
    bool ch = false;
    const char *p = in;
    while (*p) {
        size_t l1 = 0;
        uint32_t c = u8_next(p, &l1);
        size_t l2 = 0, l3 = 0;
        uint32_t n1 = u8_next(p + l1, &l2);
        uint32_t n2 = l2 ? u8_next(p + l1 + l2, &l3) : 0;
        bool start = false;
        if (c >= 0xF0000) {
            /* the private planes: never shown as one of the set's images */
            wr_cp(&w, UI_EMOJI_PH);
            ch = true;
            p += l1;
            continue;
        }
        if (is_hi(c)) start = true;
        else if (is_key(c)) start = n1 == 0x20E3 || (n1 == 0xFE0F && n2 == 0x20E3);
        else if (is_lo(c)) {
            if (n1 == 0xFE0F || is_tone(n1) || n1 == 0x200D) start = true;
            else if (c >= 0x231A && c <= 0x2BFF && n1 != 0xFE0E && ui_emoji_find(&c, 1) != UI_EMOJI_NONE) start = true;
        } else if (is_vs(c) || c == 0x200D || c == 0x20E3 || is_tag(c)) {
            /* stray joiners and selectors: not drawn */
            ch = true;
            p += l1;
            continue;
        }
        if (!start) {
            wr(&w, p, l1);
            p += l1;
            continue;
        }
        /* the sequence */
        uint32_t seq[SEQ_MAX];
        int n = 0;
        bool over = false, fe0e = false, zwj = false;
        const char *q = p;
        seq[n++] = c;
        q += l1;
        if (is_ri(c) && is_ri(n1)) {
            seq[n++] = n1;
            q += l2;
        }
        for (;;) {
            size_t a = 0, b = 0;
            uint32_t x = u8_next(q, &a);
            if (!a) break;
            if (is_vs(x) || is_tone(x) || x == 0x20E3 || is_tag(x)) {
                if (x == 0xFE0E) fe0e = true;
                if (n < SEQ_MAX) seq[n++] = x;
                else over = true;
                q += a;
                continue;
            }
            if (x == 0x200D) {
                uint32_t y = u8_next(q + a, &b);
                if (b && (is_hi(y) || is_lo(y))) {
                    if (n + 2 <= SEQ_MAX) {
                        seq[n++] = x;
                        seq[n++] = y;
                    } else {
                        over = true;
                    }
                    zwj = true;
                    q += a + b;
                    continue;
                }
            }
            break;
        }
        if (fe0e && !zwj && !is_hi(c)) {
            /* the text presentation: the character itself */
            wr(&w, p, l1);
            ch = true;
            p = q;
            continue;
        }
        uint16_t idx = over ? UI_EMOJI_NONE : ui_emoji_find(seq, n);
        if (idx != UI_EMOJI_NONE) {
            if (prep) ui_emoji_img(idx, UI_EMOJI_PX_TEXT);
            wr_cp(&w, UI_EMOJI_PUA + idx);
        } else {
            wr_cp(&w, UI_EMOJI_PH);
        }
        ch = true;
        p = q;
    }
    if (out && cap) out[w.len < w.cap ? w.len : w.cap - 1] = '\0';
    if (changed) *changed = ch;
    return w.len;
}

size_t ui_emoji_display(const char *in, char *out, size_t cap)
{
    if (!in) in = "";
    return conv(in, out, cap, true, NULL);
}

char *ui_emoji_display_dup(const char *in)
{
    if (!in) in = "";
    size_t n = conv(in, NULL, 0, false, NULL);
    char *o = lv_malloc(n + 1);
    if (o) conv(in, o, n + 1, true, NULL);
    return o;
}

bool ui_emoji_any(const char *in)
{
    bool ch = false;
    if (in) conv(in, NULL, 0, false, &ch);
    return ch;
}

size_t ui_emoji_expand(const char *disp, char *out, size_t cap)
{
    wr_t w = { out, cap, 0 };
    const char *p = disp ? disp : "";
    while (*p) {
        size_t l = 0;
        uint32_t c = u8_next(p, &l);
        if (c >= UI_EMOJI_PUA && c < UI_EMOJI_PUA + s_n && s_mapped) {
            const part_key_t *k = &s_keys[c - UI_EMOJI_PUA];
            char b[SEQ_MAX * 4];
            size_t n = 0;
            for (int i = 0; i < k->cp_len; i++) n += (size_t)u8_put(s_cps[k->cp_off + i], b + n);
            wr(&w, b, n);
        } else if (c >= 0xF0000) {
            /* the placeholder (and anything else of the private planes) */
        } else {
            wr(&w, p, l);
        }
        p += l;
    }
    if (out && cap) out[w.len < w.cap ? w.len : w.cap - 1] = '\0';
    return w.len;
}

/* ======================================================================
 * the fonts
 * ====================================================================*/

#define FONTS_MAX 16

typedef struct {
    const lv_font_t *base;
    lv_font_t font;             /* base, its fallback the emoji */
    lv_font_t emoji;
    int16_t ofs_y;
} efont_t;

static efont_t s_fonts[FONTS_MAX];

static bool ef_dsc(const lv_font_t *f, lv_font_glyph_dsc_t *d, uint32_t u, uint32_t next)
{
    (void)next;
    if (u < UI_EMOJI_PUA || (u >= UI_EMOJI_PUA + s_n && u != UI_EMOJI_PH)) return false;
    const efont_t *ef = f->user_data;
    const lv_image_dsc_t *img = NULL;
    if (u != UI_EMOJI_PH) img = ui_emoji_img_ready((uint16_t)(u - UI_EMOJI_PUA), UI_EMOJI_PX_TEXT);
    if (!img) img = &s_ph[SZ_TEXT];
    int px = UI_EMOJI_PX_TEXT;
    d->resolved_font = f;
    d->gid.src = img;
    d->format = LV_FONT_GLYPH_FORMAT_IMAGE;
    d->adv_w = (uint16_t)(px + 2);              /* a pixel of air each side */
    d->box_w = (uint16_t)img->header.w;
    d->box_h = (uint16_t)img->header.h;
    d->ofs_x = (int16_t)(1 + (px - (int)img->header.w) / 2);
    d->ofs_y = (int16_t)(ef->ofs_y + (px - (int)img->header.h) / 2);
    d->stride = 0;
    d->is_placeholder = 0;
    return true;
}

static const void *ef_bmp(lv_font_glyph_dsc_t *g, lv_draw_buf_t *b)
{
    (void)b;
    return g->gid.src;
}

const lv_font_t *ui_emoji_font(const lv_font_t *base)
{
    if (!base) return NULL;
    for (int i = 0; i < FONTS_MAX; i++) {
        if (s_fonts[i].base == base) return &s_fonts[i].font;
    }
    for (int i = 0; i < FONTS_MAX; i++) {
        efont_t *ef = &s_fonts[i];
        if (ef->base) continue;
        ef->base = base;
        ef->font = *base;
        int lh = base->line_height, bl = base->base_line;
        /* centred on the base font's line */
        ef->ofs_y = (int16_t)((lh - bl) - UI_EMOJI_PX_TEXT - (lh - UI_EMOJI_PX_TEXT) / 2);
        memset(&ef->emoji, 0, sizeof(ef->emoji));
        ef->emoji.get_glyph_dsc = ef_dsc;
        ef->emoji.get_glyph_bitmap = ef_bmp;
        ef->emoji.line_height = UI_EMOJI_PX_TEXT;
        ef->emoji.subpx = LV_FONT_SUBPX_NONE;
        ef->emoji.user_data = ef;
        ef->font.fallback = &ef->emoji;
        return &ef->font;
    }
    ESP_LOGW(TAG, "no room for another emoji font");
    return base;
}

/* ======================================================================
 * Recent (per profile)
 * ====================================================================*/

#define RECENT_KEY      "ui_emoji_recent"
#define RECENT_VERSION  1

typedef struct {
    uint8_t version, n;
    uint8_t set[4];             /* the partition's digest: indices of this set */
    uint16_t r0;
    uint16_t idx[UI_EMOJI_RECENT_N];
} recent_t;

static uint16_t s_recent[UI_EMOJI_RECENT_N];
static int s_recent_n;
static bool s_recent_loaded, s_recent_dirty;

/* the design's Recent (ConvEmoji) for a new profile */
static void recent_default(void)
{
    static const uint32_t d[][2] = {
        { 0x1F44D, 0 }, { 0x2764, 0xFE0F }, { 0x1F602, 0 }, { 0x1F64F, 0 },
        { 0x1F525, 0 }, { 0x1F60A, 0 }, { 0x1F389, 0 }, { 0x1F44C, 0 },
    };
    s_recent_n = 0;
    for (size_t i = 0; i < sizeof(d) / sizeof(d[0]); i++) {
        uint16_t x = ui_emoji_find(d[i], d[i][1] ? 2 : 1);
        if (x != UI_EMOJI_NONE) s_recent[s_recent_n++] = x;
    }
}

static void recent_load(void)
{
    s_recent_loaded = true;
    s_recent_dirty = false;
    recent_default();
    if (!s_mapped) return;
    recent_t r;
    size_t n = 0;
    const part_hdr_t *h = (const part_hdr_t *)s_base;
    if (smp_storage_load_blob(RECENT_KEY, &r, sizeof(r), &n) != ESP_OK || n != sizeof(r)) return;
    if (r.version != RECENT_VERSION || r.n > UI_EMOJI_RECENT_N || memcmp(r.set, h->digest, 4)) return;
    for (int i = 0; i < r.n; i++) {
        if (r.idx[i] >= s_n) return;
    }
    s_recent_n = r.n;
    memcpy(s_recent, r.idx, sizeof(uint16_t) * r.n);
}

int ui_emoji_recent(uint16_t out[UI_EMOJI_RECENT_N])
{
    if (!s_recent_loaded) recent_load();
    memcpy(out, s_recent, sizeof(uint16_t) * (size_t)s_recent_n);
    return s_recent_n;
}

void ui_emoji_recent_push(uint16_t idx)
{
    if (idx >= s_n) return;
    if (!s_recent_loaded) recent_load();
    int at = s_recent_n < UI_EMOJI_RECENT_N ? s_recent_n : UI_EMOJI_RECENT_N - 1;
    for (int i = 0; i < s_recent_n; i++) {
        if (s_recent[i] == idx) {
            at = i;
            break;
        }
    }
    if (at == 0 && s_recent_n && s_recent[0] == idx) return;
    memmove(&s_recent[1], &s_recent[0], sizeof(uint16_t) * (size_t)at);
    s_recent[0] = idx;
    if (at == s_recent_n) s_recent_n++;
    s_recent_dirty = true;
}

void ui_emoji_recent_flush(void)
{
    if (!s_recent_dirty || !s_mapped) return;
    recent_t r = { .version = RECENT_VERSION, .n = (uint8_t)s_recent_n };
    memcpy(r.set, ((const part_hdr_t *)s_base)->digest, 4);
    memcpy(r.idx, s_recent, sizeof(uint16_t) * (size_t)s_recent_n);
    if (smp_storage_save_blob(RECENT_KEY, &r, sizeof(r)) != ESP_OK) {
        ESP_LOGW(TAG, "Recent not stored");
        return;
    }
    s_recent_dirty = false;
}

/* ======================================================================
 * ahead of time, while nothing moves
 * ====================================================================*/

#define WARM_MS         30              /* a look every 30 ms */
#define WARM_BUDGET_US  3000            /* at most 3 ms of work per look */
#define WARM_PAGE       32              /* the palette's first page (ConvEmoji: 4 rows) */

static const uint32_t s_tab_cp[1 + UI_EMOJI_SECTIONS][2] = {
    { 0x1F558, 0 }, { 0x1F600, 0 }, { 0x1F44D, 0 }, { 0x2764, 0xFE0F },
    { 0x1F389, 0 }, { 0x1F436, 0 }, { 0x1F355, 0 }, { 0x26BD, 0xFE0F },
    { 0x1F3C1, 0 },
};

uint16_t ui_emoji_tab_icon(int t)
{
    if (t < 0 || t > UI_EMOJI_SECTIONS) return UI_EMOJI_NONE;
    return ui_emoji_find(s_tab_cp[t], s_tab_cp[t][1] ? 2 : 1);
}

static lv_timer_t *s_warm;
static uint32_t s_warm_frames;
static int s_phase, s_pos, s_pal_k;
static lv_obj_t *s_watch;

void ui_emoji_watch(lv_obj_t *obj)
{
    s_watch = obj;
}

/* the emoji of palette section sec (0 Recent) */
static const uint16_t *pal_items(int sec, int *n)
{
    *n = 0;
    if (sec == 0) {
        *n = s_recent_n;
        return s_recent;
    }
    if (sec < 1 || sec >= PAL_SECS) return NULL;
    return ui_emoji_section(sec - 1, n);
}

/* the next image to derive: Recent and the first page in text size first
 * (Sascha: a chat list slides in without a stutter); while a palette
 * shows, the section in view, the one after it, the one before it and
 * Recent at the palette's size */
static bool warm_next(uint16_t *idx, int *px, int *sec)
{
    *sec = 0;
    for (;;) {
        int n0 = 0;
        const uint16_t *s0 = ui_emoji_section(0, &n0);
        if (n0 > WARM_PAGE) n0 = WARM_PAGE;
        switch (s_phase) {
        case 0:
            if (!s_recent_loaded) recent_load();
            if (s_pos < s_recent_n) {
                *idx = s_recent[s_pos++];
                *px = UI_EMOJI_PX_TEXT;
                return true;
            }
            break;
        case 1:
            if (s_pos < n0) {
                *idx = s0[s_pos++];
                *px = UI_EMOJI_PX_TEXT;
                return true;
            }
            break;
        case 2:
            if (s_pal_view < 0) return false;
            while (s_pal_k < 4) {
                const int order[4] = { s_pal_view, s_pal_view + 1, s_pal_view - 1, 0 };
                int sc = order[s_pal_k];
                int n = 0;
                const uint16_t *list = pal_items(sc, &n);
                if (list && s_pos < n) {
                    *idx = list[s_pos++];
                    *px = UI_EMOJI_PX_PAL;
                    *sec = sc;
                    return true;
                }
                s_pal_k++;
                s_pos = 0;
            }
            return false;
        default:
            return false;
        }
        s_phase++;
        s_pos = 0;
    }
}

static bool pressed(void)
{
    for (lv_indev_t *i = lv_indev_get_next(NULL); i; i = lv_indev_get_next(i)) {
        if (lv_indev_get_state(i) == LV_INDEV_STATE_PRESSED) return true;
    }
    return false;
}

/* the time deriving took ahead of time, per size (the report) */
static int64_t s_warm_us[SZ_N];
static int s_warm_n[SZ_N];

static void warm_tick(lv_timer_t *t)
{
    /* a hidden palette's images go once nothing moves (a running
     * movement may still show them) */
    if (s_pal_release && !ui_nav_busy()) pal_wipe_all();
    uint32_t f = ui_fps_frames();
    bool idle = f == s_warm_frames && !ui_nav_busy() && !pressed();
    s_warm_frames = f;
    if (!idle || !s_ok) return;
    int64_t t0 = esp_timer_get_time();
    bool any = false;
    while (esp_timer_get_time() - t0 < WARM_BUDGET_US) {
        uint16_t idx;
        int px, sec;
        if (!warm_next(&idx, &px, &sec)) {
            lv_timer_pause(t);
            ESP_LOGI(TAG, "emoji images ready: %d + %d + %d, %u KB", s_img_count[SZ_TEXT], s_img_count[SZ_TAB],
                     s_img_count[SZ_PAL],
                     (unsigned)((s_img_bytes[SZ_TEXT] + s_img_bytes[SZ_TAB] + s_img_bytes[SZ_PAL]) / 1024));
            ESP_LOGI(TAG, "  derived ahead of time in %d / %d / %d us each (%d / %d / %d px)",
                     s_warm_n[SZ_TEXT] ? (int)(s_warm_us[SZ_TEXT] / s_warm_n[SZ_TEXT]) : 0,
                     s_warm_n[SZ_TAB] ? (int)(s_warm_us[SZ_TAB] / s_warm_n[SZ_TAB]) : 0,
                     s_warm_n[SZ_PAL] ? (int)(s_warm_us[SZ_PAL] / s_warm_n[SZ_PAL]) : 0,
                     UI_EMOJI_PX_TEXT, UI_EMOJI_PX_TAB, UI_EMOJI_PX_PAL);
            break;
        }
        if (ui_emoji_img_ready(idx, px)) continue;
        int sz = sz_of(px);
        int64_t td = esp_timer_get_time();
        if (derive_in(idx, sz, sec)) {
            any = true;
            s_warm_us[sz] += esp_timer_get_time() - td;
            s_warm_n[sz]++;
        }
    }
    if (any && s_watch) lv_obj_invalidate(s_watch);
}

static void warm_restart(void)
{
    memset(s_warm_us, 0, sizeof(s_warm_us));
    memset(s_warm_n, 0, sizeof(s_warm_n));
    s_phase = 0;
    s_pos = 0;
    s_pal_k = 0;
    if (!s_warm) s_warm = lv_timer_create(warm_tick, WARM_MS, NULL);
    else lv_timer_resume(s_warm);
}

void ui_emoji_profile_open(void)
{
    ui_emoji_init();
    s_recent_loaded = false;
    recent_load();
    if (s_ok) warm_restart();
}

void ui_emoji_profile_close(void)
{
    ui_emoji_recent_flush();
    memset(s_recent, 0, sizeof(s_recent));
    s_recent_n = 0;
    s_recent_loaded = false;
    s_recent_dirty = false;
    s_watch = NULL;
    if (s_warm) lv_timer_pause(s_warm);
    pal_wipe_all();
    /* the images derived for texts tell which emoji were used */
    if (s_img[SZ_TEXT]) {
        memset(s_img[SZ_TEXT], 0, s_n * sizeof(lv_image_dsc_t *));
        arena_wipe(&s_arena[SZ_TEXT]);
        s_img_bytes[SZ_TEXT] = 0;
        s_img_count[SZ_TEXT] = 0;
    }
}

#if CONFIG_SIMPLEGO_TEST_SERIAL_BY_DEVICE
/* Phone 19g: what the emoji images hold in PSRAM: images and pixel bytes
 * per size, the arena blocks behind them and the pointer tables */
void ui_emoji_report(void)
{
    size_t chunks = 0;
    for (int i = 0; i < SZ_N; i++) chunks += s_arena[i].n;
    for (int i = 0; i < PAL_SECS; i++) chunks += s_pal_arena[i].n;
    size_t tables = 0;
    for (int i = 0; i < SZ_N; i++) if (s_img[i]) tables += s_n * sizeof(lv_image_dsc_t *);
    ESP_LOGI(TAG, "report: text %d (%u KB), tabs %d (%u KB), palette %d (%u KB); "
             "blocks %u (%u KB), tables %u KB", s_img_count[SZ_TEXT], (unsigned)(s_img_bytes[SZ_TEXT] / 1024),
             s_img_count[SZ_TAB], (unsigned)(s_img_bytes[SZ_TAB] / 1024),
             s_img_count[SZ_PAL], (unsigned)(s_img_bytes[SZ_PAL] / 1024),
             (unsigned)chunks, (unsigned)(chunks * (ARENA_CHUNK / 1024)), (unsigned)(tables / 1024));
}
#endif

/* ---- the palette's images (Phone 17b) ---- */

const lv_image_dsc_t *ui_emoji_pal_img(uint16_t idx, int sec)
{
    const lv_image_dsc_t *d = ui_emoji_img_ready(idx, UI_EMOJI_PX_PAL);
    if (!d && s_ok) d = derive_in(idx, SZ_PAL, sec);
    return d ? d : ui_emoji_placeholder(UI_EMOJI_PX_PAL);
}

void ui_emoji_pal_view(int sec)
{
    if (sec < 0 || sec >= PAL_SECS) return;
    s_pal_release = false;
    if (sec == s_pal_view) return;
    s_pal_view = sec;
    for (int s = 1; s < PAL_SECS; s++) {
        if (s < sec - 1 || s > sec + 1) pal_wipe(s);
    }
    s_pal_k = 0;
    if (s_phase >= 2) {
        s_phase = 2;
        s_pos = 0;
    }
    if (!s_ok) return;
    if (!s_warm) s_warm = lv_timer_create(warm_tick, WARM_MS, NULL);
    else lv_timer_resume(s_warm);
}

void ui_emoji_pal_release(bool now)
{
    if (now) {
        pal_wipe_all();
        return;
    }
    s_pal_release = true;
    if (s_warm) lv_timer_resume(s_warm);
}
