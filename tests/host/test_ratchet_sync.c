/* Host test (Phone 07): ratchet resync.
 *
 * 1. The AgentRatchetKey messages: parse, encode, info, EREADY, the role
 *    rule (smaller key hash receives).
 * 2. A resync end to end with the device's own ratchet code on both sides:
 *    one side set up as the receiving ratchet (ratchet_x3dh_receiver +
 *    ratchet_init_receiver, new here), the other as the sending ratchet
 *    (ratchet_x3dh_sender + ratchet_init_sender, as in the handshake that
 *    works with the apps). The receiver cannot send before the first
 *    message; then messages go both ways, AdvanceRatchet and SameRatchet.
 *
 * Build: see build.sh. The ratchet source is included (RATCHET_SRC) to use
 * its static AES-GCM. X448 is a stand-in with the one property the test
 * needs, DH(a, B) == DH(b, A) (public key = private key, DH = XOR); NVS and
 * the KEM task are stubs. */
#include RATCHET_SRC

#include <stdio.h>
#include <stdlib.h>

#include "smp_ratchet_sync.h"
#include "mbedtls/sha256.h"   /* independent reference for the key hash */

/* ---- stubs ---- */
bool x448_dh(const uint8_t *pub, const uint8_t *priv, uint8_t *out) {
    for (int i = 0; i < 56; i++) out[i] = (uint8_t)(pub[i] ^ priv[i] ^ 0x5a);
    return true;
}
bool x448_generate_keypair(x448_keypair_t *kp) {
    for (int i = 0; i < 56; i++) kp->private_key[i] = (uint8_t)rand();
    memcpy(kp->public_key, kp->private_key, 56);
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
    (void)k; (void)d; (void)n; return ESP_OK;
}
esp_err_t smp_storage_delete(const char *k) { (void)k; return ESP_OK; }

static int fails;
#define CHECK(c, name) do { if (c) printf("ok    %s\n", name); \
                            else { printf("FAIL  %s\n", name); fails++; } } while (0)

/* ---- 1. messages ---- */

static void fill(uint8_t *p, size_t n, uint8_t v) { for (size_t i = 0; i < n; i++) p[i] = (uint8_t)(v + i); }

static void test_messages(void)
{
    uint8_t k1[56], k2[56], h[32], env[RATCHET_SYNC_ENVELOPE_MAX];
    fill(k1, 56, 1); fill(k2, 56, 100); fill(h, 32, 200);
    size_t info_off = 0;
    int n = ratchet_key_encode(env, sizeof(env), 8, k1, k2, h, &info_off);
    CHECK(n == 3 + 2 + 2 * 69 + 1 + 35, "encode: length with answer");
    CHECK(env[0] == 0 && env[1] == 8 && env[2] == 'R' && env[3] == 0 && env[4] == 3,
          "encode: agent version 8, 'R', e2e version 3");
    CHECK(env[5] == 68 && env[5 + 69] == 68 && env[5 + 138] == '0', "encode: two 68-byte SPKI keys, no KEM");
    CHECK(info_off == 144 && env[info_off] == 'R' && env[info_off + 1] == '1' &&
          env[info_off + 2] == 32 && memcmp(&env[info_off + 3], h, 32) == 0,
          "encode: info 'R' Just hash");

    ratchet_key_msg_t m;
    CHECK(ratchet_key_parse(env + 3, (size_t)n - 3, &m) == 0 && m.e2e_version == 3 &&
          memcmp(m.k1, k1, 56) == 0 && memcmp(m.k2, k2, 56) == 0 && !m.has_kem &&
          m.has_answer && memcmp(m.answered_hash, h, 32) == 0, "parse: own encoding round trip");

    n = ratchet_key_encode(env, sizeof(env), 8, k1, k2, NULL, &info_off);
    CHECK(n == 146 && env[144] == 'R' && env[145] == '0', "encode: info 'R' Nothing");
    CHECK(ratchet_key_parse(env + 3, (size_t)n - 3, &m) == 0 && !m.has_answer, "parse: no answer");

    /* An app's key with a proposed KEM key: e2e v3, k1, k2, '1' 'P' Large(pk) */
    static uint8_t app[2 + 138 + 3 + 1158 + 2 + 2];
    size_t a = 0;
    app[a++] = 0; app[a++] = 3;
    memcpy(&app[a], env + 5, 138); a += 138;
    app[a++] = '1'; app[a++] = 'P'; app[a++] = 1158 >> 8; app[a++] = 1158 & 0xFF;
    memset(&app[a], 0x77, 1158); a += 1158;
    app[a++] = 'R'; app[a++] = '0';
    CHECK(ratchet_key_parse(app, a, &m) == 0 && m.has_kem && !m.has_answer &&
          memcmp(m.k2, k2, 56) == 0, "parse: app key with a proposed KEM key");
    CHECK(ratchet_key_parse(app, a - 3, &m) == -1, "parse: truncated KEM key refused");
    /* The same e2eParams as in the joining party's AgentConfirmation:
     * the encrypted ConnInfo follows them */
    {
        ratchet_e2e_params_t ep;
        size_t used = 0;
        CHECK(ratchet_e2e_params_parse(app, a, &ep, &used) == 0 && used == a - 2 &&
              ep.e2e_version == 3 && ep.has_kem && memcmp(ep.k1, k1, 56) == 0 &&
              memcmp(ep.k2, k2, 56) == 0, "e2e params: KEM proposal, bytes used");
        uint8_t v2[2 + 138 + 4];
        v2[0] = 0; v2[1] = 2;
        memcpy(&v2[2], env + 5, 138);
        memcpy(&v2[140], "\x00\x03xy", 4);
        CHECK(ratchet_e2e_params_parse(v2, sizeof(v2), &ep, &used) == 0 && used == 140 &&
              !ep.has_kem, "e2e params: version 2 has no KEM field");
        CHECK(ratchet_e2e_params_parse(app, 2 + 138, &ep, &used) == -1,
              "e2e params: version 3 without KEM field refused");
    }
    app[2 + 138 + 1] = 'X';
    CHECK(ratchet_key_parse(app, a, &m) == -1, "parse: unknown KEM tag refused");

    /* Malformed keys and info */
    n = ratchet_key_encode(env, sizeof(env), 8, k1, k2, NULL, &info_off);
    env[5] = 67;
    CHECK(ratchet_key_parse(env + 3, (size_t)n - 3, &m) == -1, "parse: wrong key length refused");
    env[5] = 68; env[7] ^= 0xff;
    CHECK(ratchet_key_parse(env + 3, (size_t)n - 3, &m) == -1, "parse: non-X448 key refused");
    env[7] ^= 0xff;
    CHECK(ratchet_key_parse(env + 3, 2 + 69, &m) == -1, "parse: missing second key refused");
    CHECK(ratchet_key_parse(env + 3, 2 + 138, &m) == -1, "parse: missing KEM field refused");
    env[info_off] = 'X';
    CHECK(ratchet_key_parse(env + 3, (size_t)n - 3, &m) == 0 && !m.has_answer,
          "parse: unreadable info is no answer");
    CHECK(ratchet_key_parse(env + 3, 2 + 138 + 1, &m) == 0 && !m.has_answer,
          "parse: empty info is no answer");

    uint8_t info[40];
    CHECK(ratchet_key_info(info, 1, NULL) == -1 && ratchet_key_info(info, 34, h) == -1,
          "info: small buffer refused");
    CHECK(ratchet_key_encode(env, 100, 8, k1, k2, h, &info_off) == -1, "encode: small buffer refused");

    uint8_t e[9];
    CHECK(ratchet_eready_encode(e, 0x0102030405060708ULL) == 9 && e[0] == 'E' && e[1] == 1 && e[8] == 8,
          "EREADY: 'E' + id big endian");

    uint8_t lo[32] = {0}, hi[32] = {0};
    hi[31] = 1;
    CHECK(ratchet_sync_we_receive(lo, hi) && !ratchet_sync_we_receive(hi, lo) &&
          ratchet_sync_we_receive(lo, lo), "role: smaller or equal hash receives");

    /* rkHash = sha256(k1 || k2): known answer for k1 = 0..55, k2 = 100..155 */
    uint8_t kh[32], both[112];
    memcpy(both, k1, 56); memcpy(both + 56, k2, 56);
    mbedtls_sha256(both, sizeof(both), h, 0);
    ratchet_key_hash(k1, k2, kh);
    CHECK(memcmp(kh, h, 32) == 0, "hash: sha256(k1 || k2)");
}

/* ---- 2. resync end to end ---- */

static ratchet_state_t *side_s, *side_r;

static void use(ratchet_state_t *st) { memcpy(&ratchet_state, st, sizeof(ratchet_state)); }
static void keep(ratchet_state_t *st) { memcpy(st, &ratchet_state, sizeof(ratchet_state)); }

static int send_on(ratchet_state_t *st, const char *text, uint8_t *out, size_t *out_len)
{
    use(st);
    /* ratchet_encrypt() pads (length prefix + '#'), decrypt unpads */
    int rc = ratchet_encrypt((const uint8_t *)text, strlen(text), out, out_len, 600);
    keep(st);
    return rc;
}

/* Header with HKr, then NHKr (as smp_agent.c), then the body */
static int recv_on(ratchet_state_t *st, const uint8_t *msg, size_t len, char *text, int *mode_out)
{
    use(st);
    const uint8_t *eh = msg + 2;
    size_t eh_len = ((size_t)msg[0] << 8) | msg[1];
    const uint8_t *iv = eh + 2, *tag = eh + 18;
    size_t body_len = ((size_t)eh[34] << 8) | eh[35];
    uint8_t hdr[MSG_HEADER_PQ_PADDED_LEN];
    int mode = -1;
    if (aes_gcm_decrypt(ratchet_state.header_key_recv, iv, 16, ratchet_state.assoc_data, 112,
                        eh + 36, body_len, tag, hdr) == 0) mode = RATCHET_MODE_SAME;
    else if (aes_gcm_decrypt(ratchet_state.next_header_key_recv, iv, 16, ratchet_state.assoc_data,
                             112, eh + 36, body_len, tag, hdr) == 0) mode = RATCHET_MODE_ADVANCE;
    if (mode < 0) return -100;
    static parsed_msg_header_t ph;
    if (pq_header_deserialize(hdr, body_len, &ph) != 0) return -101;
    ratchet_set_recv_pq(&ph);
    uint8_t out[1024];
    size_t ol = 0;
    int rc = ratchet_decrypt_body((ratchet_decrypt_mode_t)mode, ph.dh_public, ph.pn, ph.ns,
                                  eh, eh_len, eh + eh_len, eh + eh_len + 16,
                                  len - 2 - eh_len - 16, out, &ol);
    keep(st);
    if (rc != 0) return rc;
    memcpy(text, out, ol);
    text[ol] = 0;
    if (mode_out) *mode_out = mode;
    return 0;
}

static void test_resync(void)
{
    side_s = calloc(1, sizeof(*side_s));
    side_r = calloc(1, sizeof(*side_r));
    uint8_t *msg = malloc(4096);
    size_t ml = 0;
    char text[1024];
    int mode = -1;

    x448_keypair_t s1, s2, r1, r2, dhrs;
    x448_generate_keypair(&s1); x448_generate_keypair(&s2);
    x448_generate_keypair(&r1); x448_generate_keypair(&r2);
    x448_generate_keypair(&dhrs);

    /* An old, broken ratchet in the working state: reset must clear it */
    memset(&ratchet_state, 0xab, sizeof(ratchet_state));
    ratchet_state.pq.pq_user_disabled = 1;
    ratchet_reset();
    CHECK(!ratchet_state.initialized && ratchet_state.msg_num_send == 0 &&
          ratchet_state.pq.pq_active == 0 && ratchet_state.pq.pq_user_disabled == 1,
          "reset: old state cleared, the user's PQ choice kept");

    /* Sending side */
    CHECK(ratchet_x3dh_sender(r1.public_key, r2.public_key, &s1, &s2) &&
          ratchet_init_sender(r2.public_key, &dhrs), "sender: X3DH and send ratchet");
    keep(side_s);

    /* Receiving side */
    ratchet_reset();
    CHECK(ratchet_x3dh_receiver(s1.public_key, s2.public_key, &r1, &r2) &&
          ratchet_init_receiver(&r2), "receiver: X3DH and receive ratchet");
    CHECK(!ratchet_has_send_chain(), "receiver: no send chain before the first message");
    keep(side_r);
    CHECK(memcmp(side_s->assoc_data, side_r->assoc_data, 112) == 0, "both: same associated data");
    CHECK(send_on(side_r, "early", msg, &ml) != 0, "receiver: cannot send before the first message");

    CHECK(send_on(side_s, "EREADY", msg, &ml) == 0, "sender: first message encrypted");
    CHECK(recv_on(side_r, msg, ml, text, &mode) == 0 && strcmp(text, "EREADY") == 0 &&
          mode == RATCHET_MODE_ADVANCE, "receiver: first message decrypted (AdvanceRatchet)");
    use(side_r);
    CHECK(ratchet_has_send_chain(), "receiver: send chain after the first message");

    CHECK(send_on(side_r, "reply 1", msg, &ml) == 0 &&
          recv_on(side_s, msg, ml, text, &mode) == 0 && strcmp(text, "reply 1") == 0 &&
          mode == RATCHET_MODE_ADVANCE, "receiver -> sender: AdvanceRatchet");
    CHECK(send_on(side_r, "reply 2", msg, &ml) == 0 &&
          recv_on(side_s, msg, ml, text, &mode) == 0 && strcmp(text, "reply 2") == 0 &&
          mode == RATCHET_MODE_SAME, "receiver -> sender: SameRatchet");
    CHECK(send_on(side_s, "next", msg, &ml) == 0 &&
          recv_on(side_r, msg, ml, text, &mode) == 0 && strcmp(text, "next") == 0 &&
          mode == RATCHET_MODE_ADVANCE, "sender -> receiver: AdvanceRatchet");

    /* The old ratchet's keys do not open the new messages */
    ratchet_state_t *old = calloc(1, sizeof(*old));
    use(side_s);
    ratchet_reset();
    x448_keypair_t o1, o2, p1, p2;
    x448_generate_keypair(&o1); x448_generate_keypair(&o2);
    x448_generate_keypair(&p1); x448_generate_keypair(&p2);
    ratchet_x3dh_receiver(p1.public_key, p2.public_key, &o1, &o2);
    ratchet_init_receiver(&o2);
    keep(old);
    send_on(side_s, "secret", msg, &ml);
    CHECK(recv_on(old, msg, ml, text, NULL) != 0, "other keys: message not decrypted");

    free(old); free(msg); free(side_s); free(side_r);
}

int main(void)
{
    srand(11);
    (void)smp_settings_get_pq_enabled();
    test_messages();
    test_resync();
    printf("%s\n", fails ? "FAIL" : "PASS");
    return fails ? 1 : 0;
}
