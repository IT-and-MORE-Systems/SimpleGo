/* Host test (Phone 19u): the ratchets' PSRAM slots are taken per contact
 * that has a ratchet, not all MAX_RATCHETS at once; switching contacts keeps
 * every state; wiping the active contact's slot frees it, and the next
 * switch writes nowhere outside a slot (before 19u it wrote slot 0xFF).
 *
 * Build: see build.sh (RATCHET_SRC as for test_pq_commit; the same stubs). */
#include RATCHET_SRC

#include <stdio.h>
#include <stdlib.h>

/* ---- stubs ---- */
static int g_storage_saves;
static int g_pq_saves;

bool x448_dh(const uint8_t *pub, const uint8_t *priv, uint8_t *out) {
    for (int i = 0; i < 56; i++) out[i] = (uint8_t)(pub[i] ^ priv[i] ^ 0x5a);
    return true;
}
bool x448_generate_keypair(x448_keypair_t *kp) {
    for (int i = 0; i < 56; i++) { kp->private_key[i] = (uint8_t)rand(); kp->public_key[i] = (uint8_t)rand(); }
    return true;
}
esp_err_t pq_crypto_keygen(uint8_t *pk, uint8_t *sk, uint32_t t) {
    (void)t; memset(pk, 0x11, SNTRUP761_PUBLICKEYBYTES); memset(sk, 0x22, SNTRUP761_SECRETKEYBYTES); return ESP_OK;
}
esp_err_t pq_crypto_enc(uint8_t *ct, uint8_t *ss, const uint8_t *pk, uint32_t t) {
    (void)pk; (void)t; memset(ct, 0x33, SNTRUP761_CIPHERTEXTBYTES); memset(ss, 0x44, SNTRUP761_BYTES); return ESP_OK;
}
esp_err_t pq_crypto_dec(uint8_t *ss, const uint8_t *ct, const uint8_t *sk, uint32_t t) {
    (void)ct; (void)sk; (void)t; memset(ss, 0x44, SNTRUP761_BYTES); return ESP_OK;
}
bool pq_crypto_get_precomputed(uint8_t *pk, uint8_t *sk) { (void)pk; (void)sk; return false; }
esp_err_t pq_crypto_precompute_keypair(void) { return ESP_OK; }
bool smp_storage_exists(const char *k) { (void)k; return false; }
esp_err_t smp_storage_load_blob(const char *k, void *b, size_t n, size_t *o) {
    (void)k; (void)b; (void)n; if (o) *o = 0; return ESP_FAIL;
}
esp_err_t smp_storage_save_blob_sync(const char *k, const void *d, size_t n) {
    (void)d; (void)n;
    g_storage_saves++;
    if (strncmp(k, "pq_", 3) == 0 || strstr(k, "_pq") || strstr(k, "kem")) g_pq_saves++;
    return ESP_OK;
}
esp_err_t smp_storage_delete(const char *k) { (void)k; return ESP_OK; }

/* ---- test ---- */
static int fails;
#define CHECK(c, what) do { if (c) printf("ok    %s\n", what); else { printf("FAIL  %s\n", what); fails++; } } while (0)

static int slots_used(void)
{
    int n = 0;
    for (int i = 0; i < MAX_RATCHETS; i++) n += ratchet_states[i] != NULL;
    return n;
}

static void working(uint8_t mark)
{
    memset(&ratchet_state, 0, sizeof(ratchet_state));
    ratchet_state.initialized = true;
    ratchet_state.root_key[0] = mark;
    ratchet_state.pq.pq_active = 1;
    ratchet_state.pq.pq_kem_state = mark;
}

int main(void)
{
    memset(&ratchet_state, 0, sizeof(ratchet_state));
    CHECK(ratchet_multi_init(), "init");
    CHECK(slots_used() == 0 && ratchet_spare, "no slot taken before a ratchet exists (one spare)");
    working(11);                        /* contact 0 */
    CHECK(ratchet_set_active(3), "switch 0 -> 3");
    CHECK(slots_used() == 1 && ratchet_states[0] && ratchet_states[0]->root_key[0] == 11, "contact 0 saved in its slot");
    CHECK(!ratchet_state.initialized && !ratchet_states[3], "contact 3 has no ratchet and no slot");
    working(33);                        /* contact 3 gets one */
    CHECK(ratchet_set_active(0), "switch 3 -> 0");
    CHECK(ratchet_state.initialized && ratchet_state.root_key[0] == 11, "contact 0 back");
    CHECK(slots_used() == 2 && ratchet_states[3]->root_key[0] == 33, "contact 3 saved");
    uint8_t act = 0, kem = 0;
    CHECK(ratchet_pq_of(3, &act, &kem) && kem == 33, "PQ fields of a saved contact");
    CHECK(!ratchet_pq_of(5, &act, &kem), "PQ fields of a contact without a ratchet: none");
    CHECK(ratchet_set_active(7) && ratchet_set_active(0), "a contact without a ratchet visited");
    CHECK(slots_used() == 2, "no slot for it");
    ratchet_wipe_slot(0);               /* the active contact deleted */
    CHECK(!ratchet_states[0] && active_ratchet_idx == 0xFF, "active slot wiped and given back");
    CHECK(ratchet_set_active(3), "switch after the wipe");
    CHECK(ratchet_state.root_key[0] == 33 && slots_used() == 1, "contact 3 intact, nothing saved for 0xFF");
    ratchet_wipe_slot(3);
    CHECK(!ratchet_state.initialized && slots_used() == 0, "last slot wiped");
    printf("%s\n", fails ? "FAIL" : "PASS");
    return fails != 0;
}
