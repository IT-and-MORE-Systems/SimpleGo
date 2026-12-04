/* Host test (Phone 02b, step 4.1): a message whose body fails the AEAD
 * check must not change the ratchet's PQ state and must not write it to
 * NVS; an authentic message must commit and save it.
 *
 * Build: see build.sh. The ratchet source is included (RATCHET_SRC) so the
 * test can use its static KDFs to build an authentic control message. Device services
 * (X448, sntrup761 task, NVS) are deterministic stubs here: the test is
 * about when state is committed, not about the primitives. */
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
static void setup(void) {
    srand(7);
    memset(&ratchet_state, 0, sizeof(ratchet_state));
    for (int i = 0; i < 32; i++) {
        ratchet_state.root_key[i] = (uint8_t)(i + 1);
        ratchet_state.chain_key_recv[i] = (uint8_t)(i + 2);
    }
    for (int i = 0; i < 56; i++) {
        ratchet_state.dh_self.private_key[i] = (uint8_t)(i * 3);
        ratchet_state.dh_self.public_key[i] = (uint8_t)(i * 5);
        ratchet_state.dh_peer[i] = 0x77;
    }
    for (int i = 0; i < 112; i++) ratchet_state.assoc_data[i] = (uint8_t)i;
    ratchet_state.initialized = true;
    /* PQ on, proposal sent earlier */
    ratchet_state.pq.pq_active = 1;
    ratchet_state.pq.pq_kem_state = 1;
    ratchet_state.pq.own_kem_valid = 1;
    memset(ratchet_state.pq.own_kem_pk, 0x55, SNTRUP761_PUBLICKEYBYTES);
    memset(ratchet_state.pq.own_kem_sk, 0x66, SNTRUP761_SECRETKEYBYTES);
    (void)smp_settings_get_pq_enabled();   /* first read creates the setting */
    g_storage_saves = g_pq_saves = 0;
}

/* Peer header carrying Proposed(peer_kem_pk): pq_recv_process() takes the
 * "accept" branch, which changes the PQ state. */
static void set_header(const uint8_t *peer_pub) {
    static parsed_msg_header_t h;
    memset(&h, 0, sizeof(h));
    h.version = 3;
    memcpy(h.dh_public, peer_pub, 56);
    h.kem_tag = PQ_KEM_PROPOSED;
    memset(h.kem_pk, 0x99, SNTRUP761_PUBLICKEYBYTES);
    h.kem_pk_valid = true;
    ratchet_set_recv_pq(&h);
}

/* Body the receiver will accept: same derivation as ratchet_decrypt_body
 * for an ADVANCE step where the KEM secret is deferred (Proposed). */
static void make_authentic(const uint8_t *peer_pub, const uint8_t *hdr, size_t hdr_len,
                           uint8_t *body, size_t body_len, uint8_t *tag) {
    uint8_t dh[56], rk[32], ck[32], nhk[32], nck[32], mk[32], iv[16], hiv[16];
    x448_dh(peer_pub, ratchet_state.dh_self.private_key, dh);
    kdf_root(ratchet_state.root_key, dh, NULL, 0, rk, ck, nhk);
    kdf_chain(ck, nck, mk, iv, hiv);
    uint8_t *pt = calloc(1, body_len);
    pt[0] = 0; pt[1] = 5; memcpy(pt + 2, "hello", 5);
    uint8_t aad[112 + 124];
    memcpy(aad, ratchet_state.assoc_data, 112);
    memcpy(aad + 112, hdr, hdr_len);
    aes_gcm_encrypt(mk, iv, GCM_IV_LEN, aad, 112 + hdr_len, pt, body_len, body, tag);
    free(pt);
}

int main(void) {
    int fail = 0;
    uint8_t peer_pub[56], hdr[124], body[256], tag[16], out[256];
    size_t out_len = 0;
    for (int i = 0; i < 56; i++) peer_pub[i] = (uint8_t)(0xa0 + i);
    for (int i = 0; i < 124; i++) hdr[i] = (uint8_t)(i * 7);

    /* 1. Tampered body */
    setup();
    make_authentic(peer_pub, hdr, sizeof(hdr), body, sizeof(body), tag);
    body[10] ^= 0x01;
    pq_kem_state_t *before = malloc(sizeof(pq_kem_state_t));
    memcpy(before, &ratchet_state.pq, sizeof(pq_kem_state_t));
    ratchet_state_t *whole = malloc(sizeof(ratchet_state_t));
    memcpy(whole, &ratchet_state, sizeof(ratchet_state_t));
    set_header(peer_pub);
    int rc = ratchet_decrypt_body(RATCHET_MODE_ADVANCE, peer_pub, 0, 0, hdr, sizeof(hdr),
                                  tag, body, sizeof(body), out, &out_len);
    int pq_same = memcmp(before, &ratchet_state.pq, sizeof(pq_kem_state_t)) == 0;
    int all_same = memcmp(whole, &ratchet_state, sizeof(ratchet_state_t)) == 0;
    printf("tampered:  rc=%d  PQ state %s  ratchet state %s  NVS writes %d (PQ %d)\n",
           rc, pq_same ? "unchanged" : "CHANGED", all_same ? "unchanged" : "CHANGED",
           g_storage_saves, g_pq_saves);
    if (rc == 0 || !pq_same || !all_same || g_storage_saves != 0) fail = 1;

    /* 2. Authentic body (control): the PQ step is committed and saved */
    setup();
    make_authentic(peer_pub, hdr, sizeof(hdr), body, sizeof(body), tag);
    memcpy(before, &ratchet_state.pq, sizeof(pq_kem_state_t));
    set_header(peer_pub);
    rc = ratchet_decrypt_body(RATCHET_MODE_ADVANCE, peer_pub, 0, 0, hdr, sizeof(hdr),
                              tag, body, sizeof(body), out, &out_len);
    pq_same = memcmp(before, &ratchet_state.pq, sizeof(pq_kem_state_t)) == 0;
    printf("authentic: rc=%d  text \"%.*s\"  PQ state %s (kem_state %d, peer key %s)  NVS writes %d (PQ %d)\n",
           rc, (int)out_len, out, pq_same ? "unchanged" : "committed",
           ratchet_state.pq.pq_kem_state, ratchet_state.pq.peer_kem_valid ? "stored" : "none",
           g_storage_saves, g_pq_saves);
    if (rc != 0 || out_len != 5 || pq_same || ratchet_state.pq.pq_kem_state != 2 || g_pq_saves == 0) fail = 1;

    printf("%s\n", fail ? "FAIL" : "PASS");
    return fail;
}
