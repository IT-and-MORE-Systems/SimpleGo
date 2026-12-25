/**
 * SimpleGo - test_profile.c
 * Phone 37: the key store with a calculation, a PIN or neither
 * (components/simplego_core/state/sg_profile.c, included here so that a
 * restart can clear its state), on a partition of two sectors in memory whose
 * power can be cut in the middle of any erase or write, and an NVS in memory.
 *
 * Copyright (C) 2026 Sascha Dämgen, IT & MORE Systems
 * SPDX-License-Identifier: AGPL-3.0
 */
#include <dirent.h>
#include <sys/stat.h>
#ifdef _WIN32
#include <direct.h>
#define mkdir(p, m) _mkdir(p)           /* the C library here has no mode */
#endif
#include "../../components/simplego_core/state/sg_profile.c"

static int s_ok, s_failed;
#define CHECK(c, ...) do { if (c) { s_ok++; printf("ok   "); } else { s_failed++; printf("FAIL "); } printf(__VA_ARGS__); printf("\n"); } while (0)

/* ---- time, randomness, memory ---- */
static int64_t s_now;
int64_t esp_timer_get_time(void) { return s_now; }
int sg_entropy_fill(void *b, size_t n) { randombytes_buf(b, n); return SG_ENTROPY_OK; }
sg_arena_user_t sg_mem_arena_holder(void) { return (sg_arena_user_t)0; }
const char *sg_mem_arena_user_name(sg_arena_user_t u) { (void)u; return "-"; }
bool sg_mem_arena_reclaim(sg_arena_user_t w, uint32_t ms) { (void)w; (void)ms; return true; }
size_t heap_caps_get_largest_free_block(uint32_t c) { (void)c; return 0; }
int sg_sha256(const uint8_t *in, size_t n, uint8_t out[32]) { return crypto_hash_sha256(out, in, n); }
int sg_hkdf_sha256(const uint8_t *salt, size_t sl, const uint8_t *ikm, size_t il, const uint8_t *info, size_t nl,
                   uint8_t *out, size_t ol)
{
    (void)salt; (void)sl;
    uint8_t prk[32], z[32] = { 0 }, t[128];
    crypto_auth_hmacsha256(prk, ikm, il, z);
    memcpy(t, info, nl);
    t[nl] = 1;
    crypto_auth_hmacsha256(out, t, nl + 1, prk);
    return ol == 32 ? 0 : -1;
}

/* ---- the partition ---- */
static uint8_t s_flash[2 * KS_SECTOR];
static const esp_partition_t s_ks_part = { sizeof(s_flash) };
static int s_ops, s_cut = -1;           /* the power goes in the middle of operation s_cut */
static bool s_dead;
const esp_partition_t *esp_partition_find_first(int t, int s, const char *l) { (void)t; (void)s; (void)l; return &s_ks_part; }
esp_err_t esp_partition_read(const esp_partition_t *p, size_t o, void *d, size_t n)
{
    (void)p;
    if (s_dead) return -1;
    memcpy(d, s_flash + o, n);
    return ESP_OK;
}
static size_t op(size_t n)
{
    if (s_dead) return 0;
    if (s_ops++ == s_cut) {
        s_dead = true;
        return n / 2;
    }
    return n;
}
esp_err_t esp_partition_write(const esp_partition_t *p, size_t o, const void *s, size_t n)
{
    (void)p;
    memcpy(s_flash + o, s, op(n));
    return s_dead ? -1 : ESP_OK;
}
esp_err_t esp_partition_erase_range(const esp_partition_t *p, size_t o, size_t n)
{
    (void)p;
    memset(s_flash + o, 0xff, op(n));
    return s_dead ? -1 : ESP_OK;
}

/* ---- NVS: device keys plain, records sealed as on the device ---- */
typedef struct { char k[17]; uint8_t v[256]; size_t n; } kv_t;
static kv_t s_nvs[64];
static kv_t *kv(const char *k, bool make)
{
    for (int i = 0; i < 64; i++) if (s_nvs[i].k[0] && strcmp(s_nvs[i].k, k) == 0) return &s_nvs[i];
    for (int i = 0; make && i < 64; i++) if (!s_nvs[i].k[0]) { snprintf(s_nvs[i].k, 17, "%s", k); return &s_nvs[i]; }
    return NULL;
}
static bool dev_key(const char *k) { return !strcmp(k, DEV_SECRET_KEY) || !strcmp(k, PIN_WRONG_KEY); }
esp_err_t smp_storage_rec_raw_set(const char *k, const void *v, size_t n)
{
    if (s_dead || n > 256) return -1;
    kv_t *e = kv(k, true);
    memcpy(e->v, v, n);
    e->n = n;
    return ESP_OK;
}
static int s_load_err;                  /* the NVS does not answer */
esp_err_t smp_storage_save_blob(const char *k, const void *v, size_t n)
{
    if (dev_key(k)) return smp_storage_rec_raw_set(k, v, n);
    char st[16];
    uint8_t b[256];
    if (!sg_profile_rec_name(k, st) || sg_profile_rec_seal(st, v, n, b) != 0) return -1;
    return smp_storage_rec_raw_set(st, b, n + SG_SEAL_OVERHEAD);
}
esp_err_t smp_storage_save_blob_sync(const char *k, const void *v, size_t n) { return smp_storage_save_blob(k, v, n); }
esp_err_t smp_storage_load_blob(const char *k, void *v, size_t cap, size_t *n)
{
    char st[16];
    if (s_load_err) return s_load_err;
    if (!dev_key(k) && !sg_profile_rec_name(k, st)) return -1;
    kv_t *e = kv(dev_key(k) ? k : st, false);
    if (!e) return ESP_ERR_NVS_NOT_FOUND;
    if (dev_key(k)) {
        if (e->n > cap) return -1;
        memcpy(v, e->v, e->n);
        *n = e->n;
        return ESP_OK;
    }
    if (e->n - SG_SEAL_OVERHEAD > cap || sg_profile_rec_open(st, e->v, e->n, v) != 0) return -1;
    *n = e->n - SG_SEAL_OVERHEAD;
    return ESP_OK;
}
bool smp_storage_exists(const char *k) { char st[16]; return sg_profile_rec_name(k, st) && kv(st, false); }
esp_err_t smp_storage_delete(const char *k)
{
    char st[16];
    kv_t *e = sg_profile_rec_name(k, st) ? kv(st, false) : NULL;
    if (e) memset(e, 0, sizeof(*e));
    return ESP_OK;
}
esp_err_t smp_storage_init(void) { return ESP_OK; }
bool smp_storage_sd_available(void) { return false; }
esp_err_t smp_storage_rec_raw_get(const char *s, uint8_t **o, size_t *l) { (void)s; (void)o; (void)l; return -1; }
esp_err_t smp_storage_rec_raw_erase(const char *s) { (void)s; return ESP_OK; }
int smp_storage_rec_list(char (**n)[16]) { *n = NULL; return 0; }
int smp_storage_plain_list(char (**n)[16]) { *n = NULL; return 0; }
esp_err_t smp_storage_plain_get(const char *k, uint8_t **o, size_t *l) { (void)k; (void)o; (void)l; return -1; }
esp_err_t smp_storage_plain_erase(const char *k) { (void)k; return ESP_OK; }
void storage_get_display_name(char *b, size_t n) { snprintf(b, n, "Lab"); }
bool storage_has_display_name(void) { return true; }
bool sg_platform_storage_lock(uint32_t t) { (void)t; return false; }
void sg_platform_storage_unlock(void) { }
int sg_vault_own_files(char (*o)[13], int c) { (void)o; (void)c; return 0; }

/* the device off and on: the RAM is gone, flash and NVS stay */
static sg_profile_boot_t restart(void)
{
    memset(&s_ks, 0, sizeof(s_ks));
    s_ks_valid = false;
    s_ks_seq = 0;
    s_ks_sector = -1;
    s_part = NULL;
    sg_profile_wipe();
    s_pin_wrong = -1;
    s_pin_wait_from = 0;
    s_dead = false;
    s_cut = -1;
    s_ops = 0;
    s_now += 1000000;
    return sg_profile_boot();
}

static uint8_t s_mine[32];              /* the first profile's master key */
static bool mine(void) { return s_open && memcmp(s_pmk, s_mine, 32) == 0; }

/* what opens after a restart: 'n' by itself, 'p' this PIN, 0 nothing */
static bool opens(const char *with)
{
    sg_profile_boot_t b = restart();
    if (!with) return b == SG_PROFILE_OPEN && mine();
    if (b != SG_PROFILE_LOCKED) return false;
    s_now += 301000000;                 /* past any wait */
    return sg_profile_unlock(with) == 1 && mine();
}

int main(void)
{
    if (sodium_init() < 0) return 2;

    /* ---- the waits ---- */
    static const uint32_t want[] = { 0, 0, 0, 0, 0, 30, 60, 120, 240, 300, 300, 300 };
    bool w = true;
    for (int i = 0; i < 12; i++) w = w && sg_pin_wait_s(i) == want[i];
    CHECK(w && sg_pin_wait_s(250) == 300, "waits: none for four wrong PINs, then 30 s, 1, 2, 4 and always 5 minutes");

    /* ---- the first start ---- */
    memset(s_flash, 0xff, sizeof(s_flash));
    CHECK(sg_profile_boot() == SG_PROFILE_OPEN && sg_profile_lock_kind() == SG_LOCK_KIND_NONE, "first start: open, no lock");
    memcpy(s_mine, s_pmk, 32);
    CHECK(opens(NULL), "restart: open by itself");
    CHECK(sizeof(ks_t) == 384 && sizeof(ks_frame_t) == 420 && s_ks.version == 1, "the store keeps its size and its version");

    /* ---- what a PIN is ---- */
    CHECK(sg_profile_pin_candidate("1234") && sg_profile_pin_candidate("123456789012") && !sg_profile_pin_candidate("123") &&
              !sg_profile_pin_candidate("1234567890123") && !sg_profile_pin_candidate("12a4") &&
              !sg_profile_pin_candidate("") && !sg_profile_pin_candidate(NULL) && !sg_profile_pin_candidate("123+123"),
          "a PIN: 4 to 12 digits and nothing else");

    /* ---- the PIN ---- */
    CHECK(sg_profile_pin_set("482913") == 0 && sg_profile_lock_kind() == SG_LOCK_KIND_PIN && mine(), "PIN set, the profile stays open");
    CHECK(s_ks.flags == KS_FLAG_PIN, "the header says PIN");
    CHECK(sg_profile_check("482913") == 1 && sg_profile_check("482914") == 0, "the open profile knows its PIN");
    CHECK(restart() == SG_PROFILE_LOCKED && !s_open, "restart: locked");
    CHECK(sg_profile_unlock("000000") == 0 && !s_open && sg_profile_unlock("482913+1") == 0, "a wrong PIN and a calculation open nothing");
    CHECK(sg_profile_unlock("482913") == 1 && mine(), "the PIN opens it");
    int hit;
    uint8_t k[32], f;
    CHECK(try_all(SG_LOCK_KIND_PIN, "482913", &hit, k, &f, NULL) == 0 && hit >= 0 &&
              try_all(SG_LOCK_KIND_CALC, "482913", &hit, k, &f, NULL) == 0 && hit < 0,
          "the same digits under the calculator's name open nothing");

    /* ---- a reset in the middle of setting, changing, switching off ---- */
    static const struct { const char *was, *to, *what; } M[] = {
        { NULL, "482913", "set" }, { "482913", "77001", "changed" }, { "482913", NULL, "switched off" } };
    for (int m = 0; m < 3; m++) {
        int neither = 0, old = 0, neu = 0, cut = 0;
        for (cut = 0; cut < 20; cut++) {
            /* the start state */
            restart();
            if (!s_open) { s_now += 301000000; if (sg_profile_unlock("482913") != 1) sg_profile_unlock("77001"); }
            if (M[m].was) sg_profile_pin_set(M[m].was);
            else if (sg_profile_lock_kind() == SG_LOCK_KIND_PIN) sg_profile_pin_off();
            s_ops = 0;
            s_cut = cut;
            if (M[m].to) sg_profile_pin_set(M[m].to);
            else sg_profile_pin_off();
            bool over = !s_dead;
            uint8_t fl[sizeof(s_flash)];
            memcpy(fl, s_flash, sizeof(fl));
            bool o = opens(M[m].was);
            memcpy(s_flash, fl, sizeof(fl));
            bool n = opens(M[m].to);
            neither += !o && !n;
            old += o;
            neu += n;
            if (over) break;
        }
        CHECK(neither == 0 && old > 0 && neu > 0 && cut >= 3 && cut < 20,
              "power cut at each of %d flash steps while the PIN is %s: the old lock opened %d times, the new one %d, neither %d",
              cut, M[m].what, old, neu, neither);
    }

    /* ---- wrong PINs ---- */
    restart();
    if (!s_open) sg_profile_unlock("482913");
    CHECK(sg_profile_pin_set("482913") == 0 && restart() == SG_PROFILE_LOCKED && sg_profile_pin_wait_ms() == 0, "no wait at first");
    bool zero = true;
    for (int i = 0; i < 5; i++) zero = zero && sg_profile_unlock("1111") == 0;
    CHECK(zero && sg_profile_pin_wait_ms() == 30000, "five wrong: 30 s");
    CHECK(sg_profile_unlock("482913") == SG_PROFILE_WAIT && !s_open, "the right one is not checked meanwhile");
    s_now += 29000000;
    CHECK(sg_profile_pin_wait_ms() == 1000 && restart() == SG_PROFILE_LOCKED && sg_profile_pin_wait_ms() == 30000,
          "a restart: the count is kept, the wait starts again");
    s_now += 30000000;
    CHECK(sg_profile_unlock("1111") == 0 && sg_profile_pin_wait_ms() == 60000, "the sixth: 1 minute");
    s_now += 60000000;
    CHECK(sg_profile_unlock("482913") == 1 && restart() == SG_PROFILE_LOCKED && sg_profile_pin_wait_ms() == 0,
          "the right one: open, the count is 0 again");
    s_load_err = -1;
    s_pin_wrong = -1;
    CHECK(sg_profile_pin_wait_ms() > 0, "a count that cannot be read waits");
    s_load_err = 0;
    s_pin_wrong = -1;
    CHECK(sg_profile_pin_wait_ms() == 0 && sg_profile_unlock("482913") == 1, "and is read again later");
    CHECK(sg_profile_check("1111") == 0 && s_pin_wrong == 1 && sg_profile_check("482913") == 1 && s_pin_wrong == 0,
          "the same count for the present PIN in the settings");

    /* ---- the calculator ends the PIN, and the other way round ---- */
    CHECK(sg_profile_calc_classify("123+123") == 0 && sg_profile_calc_set("123+123") == 0 &&
              sg_profile_lock_kind() == SG_LOCK_KIND_CALC && s_ks.flags == KS_FLAG_CALC, "Incognito activated: the PIN ends");
    CHECK(sg_profile_pin_set("482913") == -1 && sg_profile_pin_off() == -1, "no PIN beside the calculator");
    CHECK(opens("123+123"), "the calculation opens it");
    restart();
    CHECK(sg_profile_unlock("482913") == 0 && sg_profile_unlock("123123") == 0 && !s_open && s_pin_wrong <= 0,
          "the old PIN opens nothing in the calculator, nothing is counted");

    /* ---- a store of older firmware: the same bytes ---- */
    uint8_t x[32], in[15 + 32 + 16], kek[32];
    int e = -1;
    CHECK(crypto_pwhash(x, 32, "123+123", 7, s_ks.common_salt, 1, (size_t)9216 * 1024, crypto_pwhash_ALG_ARGON2ID13) == 0, "Argon2id");
    for (int i = 0; i < 4; i++) {
        memcpy(in, "simplego-kek-v1", 15);
        memcpy(in + 15, x, 32);
        memcpy(in + 47, s_ks.e[i].salt, 16);
        crypto_auth_hmacsha256(kek, in, sizeof(in), kv(DEV_SECRET_KEY, false)->v);
        if (entry_open(&s_ks.e[i], i, kek, k, &f) == 0) e = i;
    }
    CHECK(e >= 0 && memcmp(k, s_mine, 32) == 0, "a calculation's entry is what Phone 15 wrote");

    /* ---- the emergency profile outlives a PIN ---- */
    sg_profile_unlock("123+123");
    CHECK(!sg_profile_is_new() && sg_profile_emergency_set("55+66", false) == 0, "emergency calculation set");
    CHECK(sg_profile_calc_off(false) == 0 && opens(NULL) && sg_profile_pin_set("482913") == 0 && opens("482913"),
          "the calculator off, its profile kept, a PIN set");
    CHECK(sg_profile_calc_set("123+123") == 0 && restart() == SG_PROFILE_LOCKED && sg_profile_unlock("55+66") == 1 && !mine(),
          "the calculator again: the emergency calculation opens the second profile");
    CHECK(sg_profile_is_new(), "which has not been used");
    sg_profile_new_done();
    CHECK(!sg_profile_is_new() && opens("123+123"), "and is, from then on; the first profile is there");

    printf("%d ok, %d failed\n%s\n", s_ok, s_failed, s_failed ? "FAIL" : "PASS");
    return s_failed != 0;
}
