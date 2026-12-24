/* Host test (Phone 05, Phone 06): SMP command encoding by version, against
 * the byte layouts of simplexmq protocol/simplex-messaging.md (v7.1.0 for
 * SMP 15 to 23; v7.0.1 for the queue URI) and Agent/Protocol.hs
 * (SMPQueueInfo, PrivHeader).
 *
 * Build: see build.sh. Prints one line per case and PASS or FAIL. */
#include "smp_cmd.h"

#include <stdio.h>
#include <string.h>

static int g_fail;

static void check(bool ok, const char *name) {
    printf("%-58s %s\n", name, ok ? "ok" : "FAILED");
    if (!ok) g_fail++;
}

static const uint8_t ED_HDR[12] = {0x30,0x2a,0x30,0x05,0x06,0x03,0x2b,0x65,0x70,0x03,0x21,0x00};
static const uint8_t X_HDR[12]  = {0x30,0x2a,0x30,0x05,0x06,0x03,0x2b,0x65,0x6e,0x03,0x21,0x00};

static uint8_t AUTH[32], DH[32], SID[32], CORR[24], QID[24], KH[32];

/* expected NEW body up to and including the second key */
static size_t new_prefix(uint8_t *e, const uint8_t *corr, uint8_t corr_len) {
    size_t n = 0;
    e[n++] = corr_len; memcpy(e + n, corr, corr_len); n += corr_len;
    e[n++] = 0;
    memcpy(e + n, "NEW ", 4); n += 4;
    e[n++] = 44; memcpy(e + n, ED_HDR, 12); n += 12; memcpy(e + n, AUTH, 32); n += 32;
    e[n++] = 44; memcpy(e + n, X_HDR, 12); n += 12; memcpy(e + n, DH, 32); n += 32;
    return n;
}

static int ids(uint8_t *b, uint8_t rl, uint8_t sl, uint8_t dl, const char *tail) {
    int n = 0;
    memcpy(b, "IDS ", 4); n = 4;
    b[n++] = rl; memcpy(b + n, QID, rl); n += rl;
    b[n++] = sl; memcpy(b + n, QID, sl); n += sl;
    b[n++] = dl; memcpy(b + n, X_HDR, 12); memcpy(b + n + 12, DH, 32); n += dl;
    if (tail) { memcpy(b + n, tail, strlen(tail)); n += (int)strlen(tail); }
    return n;
}

static void test_skey_send(void) {
    uint8_t out[256], exp[256];
    size_t n = 0;
    exp[n++] = 24; memcpy(exp + n, CORR, 24); n += 24;
    exp[n++] = 24; memcpy(exp + n, QID, 24); n += 24;
    memcpy(exp + n, "SKEY ", 5); n += 5;
    exp[n++] = 44; memcpy(exp + n, ED_HDR, 12); n += 12; memcpy(exp + n, AUTH, 32); n += 32;
    int r = smp_cmd_skey_body(out, sizeof(out), CORR, QID, 24, AUTH);
    check(r == (int)n && memcmp(out, exp, n) == 0, "SKEY: corrId(24) sndId \"SKEY \" len Ed25519-SPKI");

    n = 0;
    exp[n++] = 24; memcpy(exp + n, CORR, 24); n += 24;
    exp[n++] = 24; memcpy(exp + n, QID, 24); n += 24;
    memcpy(exp + n, "SEND T ", 7); n += 7;
    r = smp_cmd_send_head(out, sizeof(out), CORR, QID, 24, true);
    check(r == (int)n && memcmp(out, exp, n) == 0, "SEND head: corrId sndId \"SEND T \"");

    /* authorised transmission: [64][sig][body], signed bytes [32][sid][body] */
    uint8_t body[60], sig[64], auth[128], tr[160];
    memset(body, 0xab, sizeof(body));
    memset(sig, 0x5c, sizeof(sig));
    r = smp_cmd_authorized(auth, sizeof(auth), SID, body, sizeof(body));
    check(r == 33 + 60 && auth[0] == 32 && memcmp(auth + 1, SID, 32) == 0 &&
          memcmp(auth + 33, body, 60) == 0, "signed bytes: [0x20][sessionId][body]");
    r = smp_cmd_transmission(tr, sizeof(tr), sig, 64, body, sizeof(body));
    check(r == 1 + 64 + 60 && tr[0] == 64 && memcmp(tr + 1, sig, 64) == 0 &&
          memcmp(tr + 65, body, 60) == 0, "authorised transmission: [64][sig][body], no sessionId");
    r = smp_cmd_transmission(tr, sizeof(tr), NULL, 0, body, sizeof(body));
    check(r == 61 && tr[0] == 0 && memcmp(tr + 1, body, 60) == 0, "unauthorised transmission: [0][body]");
    r = smp_cmd_transmission(tr, 100, sig, 64, body, sizeof(body));
    check(r == -1, "transmission larger than the buffer: refused");
}

static void test_priv_header(void) {
    uint8_t out[64];
    int r = smp_cmd_priv_header_empty(out, sizeof(out));
    check(r == 1 && out[0] == '_', "PHEmpty: '_'");
    check(smp_cmd_priv_header_empty(out, 0) == -1, "PHEmpty: no room");
}

static void test_queue_info(void) {
    uint8_t out[256], exp[256];
    const char *host = "smp.example.org";
    size_t n = 0;
    exp[n++] = 0; exp[n++] = 4;
    exp[n++] = 1; exp[n++] = (uint8_t)strlen(host); memcpy(exp + n, host, strlen(host)); n += strlen(host);
    exp[n++] = 4; memcpy(exp + n, "5223", 4); n += 4;
    exp[n++] = 32; memcpy(exp + n, KH, 32); n += 32;
    exp[n++] = 24; memcpy(exp + n, QID, 24); n += 24;
    exp[n++] = 44; memcpy(exp + n, X_HDR, 12); n += 12; memcpy(exp + n, DH, 32); n += 32;
    int r = smp_cmd_queue_info(out, sizeof(out), host, NULL, 5223, KH, QID, 24, DH, false);
    check(r == (int)n && memcmp(out, exp, n) == 0, "queue info v4 without mode (peer hands over its key)");
    exp[n++] = 'M';
    r = smp_cmd_queue_info(out, sizeof(out), host, NULL, 5223, KH, QID, 24, DH, true);
    check(r == (int)n && memcmp(out, exp, n) == 0, "queue info v4 ... 'M' (peer secures with SKEY)");

    /* Phone 34: the relay's onion host as the second one */
    const char *onion = "abcdefghijklmnopabcdefghijklmnopabcdefghijklmnopabcdefgh.onion";
    size_t hl = strlen(host), ol = strlen(onion);
    r = smp_cmd_queue_info(out, sizeof(out), host, onion, 5223, KH, QID, 24, DH, true);
    check(r == (int)(n + 1 + ol) && out[2] == 2 && out[3] == hl && memcmp(out + 4, host, hl) == 0 &&
          out[4 + hl] == ol && memcmp(out + 5 + hl, onion, ol) == 0 &&
          memcmp(out + 5 + hl + ol, exp + 4 + hl, n - 4 - hl) == 0,
          "queue info with two hosts: the public one first, the rest unchanged");
    smp_queue_info_t qi;
    size_t used = 0;
    check(smp_cmd_parse_queue_info(out, (size_t)r, &qi, &used) == 0 && used == (size_t)r &&
          strcmp(qi.hosts.clear, host) == 0 && strcmp(qi.hosts.onion, onion) == 0,
          "queue info with two hosts: read back");
    r = smp_cmd_queue_info(out, sizeof(out), host, "", 5223, KH, QID, 24, DH, true);
    check(r == (int)n && memcmp(out, exp, n) == 0, "queue info: an empty onion host is one host");
}

static void test_uri(void) {
    struct { const char *u; bool want; const char *name; } c[] = {
        { "smp://hash@relay:5233/QID#/?v=1-4&dh=MCowBQYDK2VuAyEA&q=m",     true,  "URI q=m: sender can secure" },
        { "smp://hash@relay:5233/QID#/?v=1-4&dh=MCowBQYDK2VuAyEA&k=s",     false, "URI k=s alone (old sndSecure link): no" },
        { "smp://hash@relay:5233/QID#/?v=1-4&q=m&dh=MCow&e2e=v=2-3&x3dh=a,b", true, "URI q=m before dh, e2e after" },
        { "smp://hash@relay:5233/QID#/?v=1-4&dh=MCowBQYDK2VuAyEA&q=c",     false, "URI q=c (contact queue): no" },
        { "smp://hash@relay:5233/QID#/?v=1-4&dh=MCowBQYDK2VuAyEA",         false, "URI without mode: no" },
        { "smp://hash@relay:5233/QID#/?v=1-4&dh=MCowq=m",                  false, "URI 'q=m' inside a value: no" },
        { "smp://hash@relay:5233/QID#/?v=1-4&dh=MCow&q=mx",                false, "URI q=mx: no" },
        { "smp://hash@relay:5233/q=m#/?v=1-4&dh=MCow",                     false, "URI 'q=m' in the path: no" },
        { "smp://a@r:1/Q#/?v=1-4&dh=x;smp://b@r:1/Q#/?v=1-4&q=m",          false, "URI: mode of a second queue does not count" },
        { "simplex:/invitation#/?smp=smp://a@r:1/Q#/?q=m",                 false, "not a queue URI: no" },
    };
    for (size_t i = 0; i < sizeof(c) / sizeof(c[0]); i++)
        check(smp_uri_sender_can_secure(c[i].u, strlen(c[i].u)) == c[i].want, c[i].name);
}

static void test_retry(void) {
    uint32_t seq[] = { 5000, 10000, 20000, 40000, 80000, 160000, 300000, 300000 };
    uint32_t p = 0;
    bool ok = true;
    for (size_t i = 0; i < sizeof(seq) / sizeof(seq[0]); i++) {
        p = smp_retry_next_ms(p, false);
        if (p != seq[i]) ok = false;
    }
    check(ok, "retry: 5 s, doubling, at most 5 min");
    check(smp_retry_next_ms(0, true) == 300000 && smp_retry_next_ms(10000, true) == 300000,
          "retry after a version refusal: 5 min at once");
}

/* SMP 15..23 (simplexmq protocol/simplex-messaging.md at v7.1.0:
 * "create", "queueIds", transmission, handshake; Protocol.hs encoders). */
static void test_new_v15(void) {
    uint8_t out[256], exp[256];
    size_t n = new_prefix(exp, CORR, 24);
    memcpy(exp + n, "0S1M0", 5); n += 5;
    int r = smp_cmd_new_body(out, sizeof(out), CORR, AUTH, DH, 15, true);
    check(r == (int)n && memcmp(out, exp, n) == 0, "NEW v15 mode M: ... '0' 'S' '1' 'M' '0'");
    r = smp_cmd_new_body(out, sizeof(out), CORR, AUTH, DH, 16, true);
    check(r == (int)n && memcmp(out, exp, n) == 0, "NEW v16 mode M: same as v15");
    exp[n++] = '0';
    r = smp_cmd_new_body(out, sizeof(out), CORR, AUTH, DH, 17, true);
    check(r == (int)n && memcmp(out, exp, n) == 0, "NEW v17 mode M: ... '1' 'M' '0' ntfCreds '0'");
    r = smp_cmd_new_body(out, sizeof(out), CORR, AUTH, DH, 23, true);
    check(r == (int)n && r == 126 && memcmp(out, exp, n) == 0, "NEW v23 mode M: as v17 (126 bytes)");

    n = new_prefix(exp, CORR, 24);
    memcpy(exp + n, "0S0", 3); n += 3;
    r = smp_cmd_new_body(out, sizeof(out), CORR, AUTH, DH, 15, false);
    check(r == (int)n && memcmp(out, exp, n) == 0, "NEW v15 no mode: ... '0' 'S' '0'");
    exp[n++] = '0';
    r = smp_cmd_new_body(out, sizeof(out), CORR, AUTH, DH, 18, false);
    check(r == (int)n && memcmp(out, exp, n) == 0, "NEW v18 no mode: ... '0' 'S' '0' '0'");
    r = smp_cmd_new_body(out, 125, CORR, AUTH, DH, 23, true);
    check(r == -1, "NEW v23 into 125 bytes: refused");
}

static void test_ids_v15(void) {
    uint8_t b[200];
    smp_ids_t o;
    int n = ids(b, 24, 24, 44, "1M0");
    check(smp_cmd_parse_ids(b, n, 15, &o) == 0 && o.snd_secure && o.queue_mode == 'M' &&
          !o.has_link_id, "IDS v15 ... '1' 'M' '0': mode M, no link");
    n = ids(b, 24, 24, 44, "1C1\x03" "abc");
    check(smp_cmd_parse_ids(b, n, 15, &o) == 0 && !o.snd_secure && o.queue_mode == 'C' &&
          o.has_link_id, "IDS v15 ... '1' 'C' linkId: mode C");
    n = ids(b, 24, 24, 44, "00");
    check(smp_cmd_parse_ids(b, n, 15, &o) == 0 && !o.snd_secure && o.queue_mode == 0,
          "IDS v15 ... '0' '0': no mode");
    n = ids(b, 24, 24, 44, "1M0");
    check(smp_cmd_parse_ids(b, n, 16, &o) == -1, "IDS v16 without serviceId: refused");
    n = ids(b, 24, 24, 44, "1M00");
    check(smp_cmd_parse_ids(b, n, 16, &o) == 0 && o.snd_secure && !o.has_service_id,
          "IDS v16 ... serviceId '0'");
    check(smp_cmd_parse_ids(b, n, 17, &o) == -1, "IDS v17 without serverNtfCreds: refused");
    n = ids(b, 24, 24, 44, "1M000");
    check(smp_cmd_parse_ids(b, n, 17, &o) == 0 && o.snd_secure && !o.has_ntf_creds,
          "IDS v17 ... serverNtfCreds '0'");
    check(smp_cmd_parse_ids(b, n, 23, &o) == 0 && o.snd_secure, "IDS v23: as v17");
    /* serverNtfCreds present: notifierId(24) srvNtfDh(44 SPKI) */
    n = ids(b, 24, 24, 44, "1M001");
    b[n++] = 24; memcpy(b + n, QID, 24); n += 24;
    b[n++] = 44; memcpy(b + n, X_HDR, 12); memcpy(b + n + 12, DH, 32); n += 44;
    check(smp_cmd_parse_ids(b, n, 17, &o) == 0 && o.has_ntf_creds, "IDS v17 with serverNtfCreds");
    check(smp_cmd_parse_ids(b, n - 1, 17, &o) == -1, "IDS v17 cut inside srvNtfDh: refused");
    n = ids(b, 24, 24, 44, "1X00");
    check(smp_cmd_parse_ids(b, n, 16, &o) == -1, "IDS v16 with queue mode 'X': refused");
    n = ids(b, 24, 24, 44, "1M1\x05" "ab");
    check(smp_cmd_parse_ids(b, n, 15, &o) == -1, "IDS v15 linkId longer than the rest: refused");
    n = ids(b, 24, 24, 44, "T");
    check(smp_cmd_parse_ids(b, n, 15, &o) == -1, "IDS v15 with the v9 'T': refused");
    n = ids(b, 24, 24, 44, "1M000xyz");
    check(smp_cmd_parse_ids(b, n, 17, &o) == 0 && o.snd_secure, "IDS v17 with trailing bytes: ignored");
}

/* Short links (protocol/simplex-messaging.md v7.1: "create" with
 * queueReqMessaging link data, "queueIds" linkId, LKEY, LGET, LNK). */
static void test_short_links(void) {
    static uint8_t out[17000], exp[17000], fixed[2048], user[13824];
    for (size_t i = 0; i < sizeof(fixed); i++) fixed[i] = (uint8_t)i;
    for (size_t i = 0; i < sizeof(user); i++) user[i] = (uint8_t)(i * 7);
    smp_new_link_t ld = { QID, 24, fixed, sizeof(fixed), user, sizeof(user) };
    size_t n = new_prefix(exp, CORR, 24);
    memcpy(exp + n, "0S1M1", 5); n += 5;
    exp[n++] = 24; memcpy(exp + n, QID, 24); n += 24;
    exp[n++] = 0x08; exp[n++] = 0x00; memcpy(exp + n, fixed, sizeof(fixed)); n += sizeof(fixed);
    exp[n++] = 0x36; exp[n++] = 0x00; memcpy(exp + n, user, sizeof(user)); n += sizeof(user);
    exp[n++] = '0';
    int r = smp_cmd_new_body_link(out, sizeof(out), CORR, AUTH, DH, 17, true, &ld);
    check(r == (int)n && memcmp(out, exp, n) == 0,
          "NEW v17 with link data: '1' 'M' '1' sndId Large Large '0'");
    check(r <= 16384 - 2 - 66 - 2, "NEW with link data fits one transport block");
    check(smp_cmd_new_body_link(out, sizeof(out), CORR, AUTH, DH, 17, false, &ld) == -1,
          "NEW link data without sender-secure mode: refused");
    check(smp_cmd_new_body_link(out, (size_t)r - 1, CORR, AUTH, DH, 17, true, &ld) == -1,
          "NEW with link data, one byte short: refused");
    r = smp_cmd_new_body_link(out, sizeof(out), CORR, AUTH, DH, 17, true, NULL);
    check(r == 126, "NEW without link data: as smp_cmd_new_body");

    uint8_t b[200];
    smp_ids_t o;
    int m = ids(b, 24, 24, 44, "1M1\x18");
    memcpy(b + m, CORR, 24); m += 24;
    memcpy(b + m, "000", 3); m += 3;
    check(smp_cmd_parse_ids(b, m, 17, &o) == 0 && o.snd_secure && o.has_link_id &&
          o.link_id_len == 24 && memcmp(o.link_id, CORR, 24) == 0, "IDS v17 with linkId: copied");

    n = 0;
    exp[n++] = 24; memcpy(exp + n, CORR, 24); n += 24;
    exp[n++] = 24; memcpy(exp + n, QID, 24); n += 24;
    memcpy(exp + n, "LKEY ", 5); n += 5;
    exp[n++] = 44; memcpy(exp + n, ED_HDR, 12); n += 12; memcpy(exp + n, AUTH, 32); n += 32;
    r = smp_cmd_lkey_body(out, sizeof(out), CORR, QID, 24, AUTH);
    check(r == (int)n && memcmp(out, exp, n) == 0, "LKEY: corrId linkId \"LKEY \" Ed25519-SPKI");
    n = 0;
    exp[n++] = 24; memcpy(exp + n, CORR, 24); n += 24;
    exp[n++] = 24; memcpy(exp + n, QID, 24); n += 24;
    memcpy(exp + n, "LGET", 4); n += 4;
    r = smp_cmd_lget_body(out, sizeof(out), CORR, QID, 24);
    check(r == (int)n && memcmp(out, exp, n) == 0, "LGET: corrId linkId \"LGET\"");
    check(smp_cmd_lget_body(out, sizeof(out), CORR, QID, 0) == -1, "LGET without link id: refused");

    /* LNK senderId Large Large */
    n = 0;
    memcpy(exp, "LNK ", 4); n = 4;
    exp[n++] = 24; memcpy(exp + n, QID, 24); n += 24;
    exp[n++] = 0x08; exp[n++] = 0x00; memcpy(exp + n, fixed, sizeof(fixed)); n += sizeof(fixed);
    exp[n++] = 0x36; exp[n++] = 0x00; memcpy(exp + n, user, sizeof(user)); n += sizeof(user);
    smp_lnk_t l;
    check(smp_cmd_resp_kind(exp, (int)n) == SMP_RESP_LNK, "LNK response kind");
    check(smp_cmd_parse_lnk(exp, (int)n, &l) == 0 && l.snd_id_len == 24 &&
          memcmp(l.snd_id, QID, 24) == 0 && l.enc_fixed_len == 2048 && l.enc_user_len == 13824 &&
          memcmp(l.enc_fixed, fixed, 2048) == 0 && memcmp(l.enc_user, user, 13824) == 0,
          "LNK: sender id and both parts");
    check(smp_cmd_parse_lnk(exp, (int)n - 1, &l) == -1, "LNK cut in the user data: refused");
    check(smp_cmd_parse_lnk(exp, 4 + 25 + 1, &l) == -1, "LNK cut in a length: refused");
    exp[4] = 0;
    check(smp_cmd_parse_lnk(exp, (int)n, &l) == -1, "LNK with an empty sender id: refused");
}

static void test_hello(void) {
    uint8_t out[64];
    int r = smp_cmd_client_hello(out, sizeof(out), 15, KH);
    check(r == 36 && out[0] == 0 && out[1] == 15 && out[2] == 32 && memcmp(out + 3, KH, 32) == 0 &&
          out[35] == 'F', "client hello v15: ver keyHash proxyServer 'F'");
    r = smp_cmd_client_hello(out, sizeof(out), 23, KH);
    check(r == 37 && out[0] == 0 && out[1] == 23 && out[35] == 'F' && out[36] == '0',
          "client hello v23: ... 'F' clientService '0'");
    r = smp_cmd_client_hello(out, 36, 16, KH);
    check(r == -1, "client hello v16 into 36 bytes: refused");
}

static void test_wire(void) {
    uint8_t body[60], sig[64], tr[200], w[200];
    memset(body, 0xab, sizeof(body));
    memset(sig, 0x5c, sizeof(sig));
    int tn = smp_cmd_transmission(tr, sizeof(tr), sig, 64, body, sizeof(body));
    int r = smp_cmd_wire_transmission(w, sizeof(w), tr, (size_t)tn, 16);
    check(r == tn + 1 && w[0] == 64 && memcmp(w + 1, sig, 64) == 0 && w[65] == '0' &&
          memcmp(w + 66, body, 60) == 0, "wire v16, signed: [64][sig] '0' [body]");
    r = smp_cmd_wire_transmission(w, sizeof(w), tr, (size_t)tn, 15);
    check(r == tn && memcmp(w, tr, (size_t)tn) == 0, "wire v15, signed: unchanged");
    tn = smp_cmd_transmission(tr, sizeof(tr), NULL, 0, body, sizeof(body));
    r = smp_cmd_wire_transmission(w, sizeof(w), tr, (size_t)tn, 23);
    check(r == tn && memcmp(w, tr, (size_t)tn) == 0, "wire v23, unsigned: [0][body], no service byte");
    tr[0] = 200;
    r = smp_cmd_wire_transmission(w, sizeof(w), tr, 61, 23);
    check(r == -1, "wire: authorization longer than the transmission: refused");
    tn = smp_cmd_transmission(tr, sizeof(tr), sig, 64, body, sizeof(body));
    r = smp_cmd_wire_transmission(w, (size_t)tn, tr, (size_t)tn, 23);
    check(r == -1, "wire v23 into the unsigned size: refused");
    check(smp_cmd_send_fits(16048) && !smp_cmd_send_fits(16049), "SEND body limit 16048");
}

static void test_responses(void) {
    struct { const char *c; int len; smp_resp_kind_t k; bool ok; const char *name; } c[] = {
        { "OK", 2, SMP_RESP_OK, true, "OK" },
        { "SOK 0", 5, SMP_RESP_SOK, true, "SOK 0 (reply to SUB, v16+)" },
        { "SOK 1\x03" "abc", 9, SMP_RESP_SOK, true, "SOK with serviceId" },
        { "SOK", 3, SMP_RESP_UNKNOWN, false, "SOK without field: not OK" },
        { "OKX", 3, SMP_RESP_UNKNOWN, false, "OKX: not OK" },
        { "DELD", 4, SMP_RESP_DELD, false, "DELD" },
        { "END", 3, SMP_RESP_END, false, "END" },
        { "ERR AUTH", 8, SMP_RESP_ERR, false, "ERR AUTH" },
        { "MSG \x18", 5, SMP_RESP_MSG, false, "MSG" },
        { "PONG", 4, SMP_RESP_PONG, false, "PONG" },
        { "IDS \x18", 5, SMP_RESP_IDS, false, "IDS" },
    };
    for (size_t i = 0; i < sizeof(c) / sizeof(c[0]); i++) {
        const uint8_t *b = (const uint8_t *)c[i].c;
        char name[80];
        snprintf(name, sizeof(name), "response kind: %s", c[i].name);
        check(smp_cmd_resp_kind(b, c[i].len) == c[i].k && smp_cmd_is_ok(b, c[i].len) == c[i].ok, name);
    }

    smp_err_t e;
    const char *a = "ERR AUTH";
    check(smp_cmd_parse_err((const uint8_t *)a, 8, &e) == 0 && e.kind == SMP_ERR_AUTH &&
          strcmp(e.code, "AUTH") == 0, "ERR AUTH: auth");
    const char *b1 = "ERR BLOCKED reason=spam";
    check(smp_cmd_parse_err((const uint8_t *)b1, (int)strlen(b1), &e) == 0 && e.kind == SMP_ERR_BLOCKED &&
          e.blocked_spam && !e.has_ttl, "ERR BLOCKED reason=spam");
    const char *b2 = "ERR BLOCKED reason=content,notice={\"ttl\":86400}";
    check(smp_cmd_parse_err((const uint8_t *)b2, (int)strlen(b2), &e) == 0 && e.kind == SMP_ERR_BLOCKED &&
          !e.blocked_spam && e.has_ttl && e.ttl_s == 86400, "ERR BLOCKED with notice ttl (v18)");
    const char *b3 = "ERR BLOCKED reason=content,notice={}";
    check(smp_cmd_parse_err((const uint8_t *)b3, (int)strlen(b3), &e) == 0 && e.kind == SMP_ERR_BLOCKED &&
          !e.has_ttl, "ERR BLOCKED with notice without ttl");
    const char *p1 = "ERR PROXY BROKER TIMEOUT";
    check(smp_cmd_parse_err((const uint8_t *)p1, (int)strlen(p1), &e) == 0 && e.kind == SMP_ERR_PROXY,
          "ERR PROXY ...: proxy");
    const char *q1 = "ERR QUOTA";
    check(smp_cmd_parse_err((const uint8_t *)q1, 9, &e) == 0 && e.kind == SMP_ERR_QUOTA, "ERR QUOTA");
    const char *o1 = "ERR CMD SYNTAX";
    check(smp_cmd_parse_err((const uint8_t *)o1, 14, &e) == 0 && e.kind == SMP_ERR_OTHER &&
          strcmp(e.code, "CMD SYNTAX") == 0, "ERR CMD SYNTAX: other, text kept");
    const char *o2 = "ERR AUTHX";
    check(smp_cmd_parse_err((const uint8_t *)o2, 9, &e) == 0 && e.kind == SMP_ERR_OTHER, "ERR AUTHX: not AUTH");
    check(smp_cmd_parse_err((const uint8_t *)"OK", 2, &e) == -1, "OK is not an ERR");
}

static void test_agent_version(void) {
    struct { const char *u; int want; const char *name; } c[] = {
        { "simplex:/invitation#/?v=2-8&smp=smp://k@h/q#/?v=1-4&dh=x&q=m", 8, "link 2-8: agent 8" },
        { "simplex:/invitation#/?v=2-7&smp=smp://k@h/q#/?v=1-4", 7, "link 2-7: agent 7" },
        { "simplex:/invitation#/?v=6-9&smp=smp://k@h/q", 8, "link 6-9: agent 8" },
        { "simplex:/invitation#/?v=8&smp=smp://k@h/q", 8, "link v=8: agent 8" },
        { "simplex:/invitation#/?v=2-5&smp=smp://k@h/q#/?v=6-8", -1, "link 2-5: none (queue v= not read)" },
        { "simplex:/invitation#/?v=9-10&smp=smp://k@h/q", -1, "link 9-10: none" },
        { "simplex:/invitation#/?smp=smp://k@h/q#/?v=1-8", -1, "no link range: none" },
        { "simplex:/invitation#/?v=8-2&smp=x", -1, "reversed range: none" },
        { "simplex:/invitation#/?v=x&smp=x", -1, "not a number: none" },
    };
    for (size_t i = 0; i < sizeof(c) / sizeof(c[0]); i++) {
        uint16_t v = 0;
        int r = smp_link_agent_version(c[i].u, strlen(c[i].u), 6, 8, &v);
        check(c[i].want < 0 ? r == -1 : (r == 0 && v == c[i].want), c[i].name);
    }
}

/* SMPQueueInfo of the peer (AgentConnInfoReply 'D'): our encoder's output,
 * several hosts with an onion one first, empty port, sndSecure 'T', and
 * malformed inputs. */
static void test_parse_queue_info(void) {
    uint8_t b[256];
    smp_queue_info_t qi;
    size_t used = 0;
    for (int i = 0; i < 24; i++) QID[i] = (uint8_t)(0x40 + i);
    for (int i = 0; i < 32; i++) { DH[i] = (uint8_t)(0x90 + i); KH[i] = (uint8_t)(0x10 + i); }

    int n = smp_cmd_queue_info(b, sizeof(b), "smp7.simplex.im", NULL, 5223, KH, QID, 24, DH, true);
    memcpy(b + n, "{\"v\":1}", 7);
    check(n > 0 && smp_cmd_parse_queue_info(b, (size_t)n + 7, &qi, &used) == 0 &&
          used == (size_t)n && qi.client_version == 4 &&
          strcmp(qi.host, "smp7.simplex.im") == 0 && qi.port == 5223 &&
          memcmp(qi.key_hash, KH, 32) == 0 && qi.snd_id_len == 24 &&
          memcmp(qi.snd_id, QID, 24) == 0 && memcmp(qi.dh_public, DH, 32) == 0 &&
          qi.mode == 'M', "queue info: round trip, mode M, connInfo follows");

    n = smp_cmd_queue_info(b, sizeof(b), "relay.example", NULL, 443, KH, QID, 24, DH, false);
    memcpy(b + n, "X\x28\xb5", 3);
    check(smp_cmd_parse_queue_info(b, (size_t)n + 3, &qi, &used) == 0 && used == (size_t)n &&
          qi.port == 443 && qi.mode == 0, "queue info: no mode before compressed connInfo");

    /* hand-built: version 3, onion host first, empty port, sndSecure 'T' */
    size_t k = 0;
    const char *onion = "abcdefghijklmnop.onion", *dns = "smp.example.org";
    b[k++] = 0; b[k++] = 3; b[k++] = 2;
    b[k++] = (uint8_t)strlen(onion); memcpy(b + k, onion, strlen(onion)); k += strlen(onion);
    b[k++] = (uint8_t)strlen(dns); memcpy(b + k, dns, strlen(dns)); k += strlen(dns);
    b[k++] = 0;
    b[k++] = 32; memcpy(b + k, KH, 32); k += 32;
    b[k++] = 24; memcpy(b + k, QID, 24); k += 24;
    b[k++] = 44; memcpy(b + k, X_HDR, 12); k += 12; memcpy(b + k, DH, 32); k += 32;
    b[k++] = 'T';
    check(smp_cmd_parse_queue_info(b, k, &qi, &used) == 0 && used == k &&
          strcmp(qi.host, dns) == 0 && qi.port == 5223 && qi.mode == 'M',
          "queue info: onion host skipped, default port, sndSecure");

    uint8_t c[256];
    memcpy(c, b, k);
    c[k - 1 - 32 - 12 + 1] ^= 1;   /* inside the SPKI header */
    check(smp_cmd_parse_queue_info(c, k, &qi, NULL) == -1, "queue info: bad DH key header refused");
    memcpy(c, b, k);
    c[1] = 1;
    check(smp_cmd_parse_queue_info(c, k, &qi, NULL) == -1, "queue info: legacy version 1 refused");
    check(smp_cmd_parse_queue_info(b, k - 20, &qi, NULL) == -1, "queue info: truncated refused");

    /* only onion hosts */
    k = 0;
    b[k++] = 0; b[k++] = 4; b[k++] = 1;
    b[k++] = (uint8_t)strlen(onion); memcpy(b + k, onion, strlen(onion)); k += strlen(onion);
    b[k++] = 0;
    b[k++] = 32; memcpy(b + k, KH, 32); k += 32;
    b[k++] = 24; memcpy(b + k, QID, 24); k += 24;
    b[k++] = 44; memcpy(b + k, X_HDR, 12); k += 12; memcpy(b + k, DH, 32); k += 32;
    check(smp_cmd_parse_queue_info(b, k, &qi, NULL) == -1, "queue info: onion-only server refused");

    /* port with a letter, key hash of the wrong length */
    n = smp_cmd_queue_info(b, sizeof(b), "relay.example", NULL, 443, KH, QID, 24, DH, true);
    memcpy(c, b, (size_t)n);
    c[2 + 1 + 1 + 13 + 1] = 'x';
    check(smp_cmd_parse_queue_info(c, (size_t)n, &qi, NULL) == -1, "queue info: bad port refused");
    memcpy(c, b, (size_t)n);
    c[2 + 1 + 1 + 13 + 1 + 3] = 31;
    check(smp_cmd_parse_queue_info(c, (size_t)n, &qi, NULL) == -1, "queue info: key hash length refused");
}

/* Phone 18t: one host choice for every relay address (smp_host_choose):
 * TOR_STRICT dials the onion host when the address lists one, DIRECT the
 * other host and never an onion one; the same through every parser that
 * reads an address (queue info, queue URI with "srv="). */
static size_t qi_hosts(uint8_t *b, const char *h1, const char *h2) {
    size_t k = 0;
    b[k++] = 0; b[k++] = 4; b[k++] = h2 ? 2 : 1;
    b[k++] = (uint8_t)strlen(h1); memcpy(b + k, h1, strlen(h1)); k += strlen(h1);
    if (h2) { b[k++] = (uint8_t)strlen(h2); memcpy(b + k, h2, strlen(h2)); k += strlen(h2); }
    b[k++] = 0;
    b[k++] = 32; memcpy(b + k, KH, 32); k += 32;
    b[k++] = 24; memcpy(b + k, QID, 24); k += 24;
    b[k++] = 44; memcpy(b + k, X_HDR, 12); k += 12; memcpy(b + k, DH, 32); k += 32;
    b[k++] = 'M';
    return k;
}

static void test_host_choice(void) {
    const char *dns = "smp.example.org";
    const char *onion = "abcdefghijklmnopqrstuvwxyzabcdefghijklmnopqrstuvwxyz2345.onion";
    const char *ONION = "ABCDEFGHIJKLMNOPQRSTUVWXYZABCDEFGHIJKLMNOPQRSTUVWXYZ2345.ONION";

    check(smp_host_is_onion(onion, strlen(onion)) && smp_host_is_onion(ONION, strlen(ONION)) &&
          !smp_host_is_onion(dns, strlen(dns)) && !smp_host_is_onion("onion", 5) &&
          !smp_host_is_onion("x.onion.example", 15), "hosts: onion names, case ignored");

    /* the helper itself */
    check(smp_host_choose(dns, onion, true) == onion, "hosts: both, TOR_STRICT -> onion");
    check(smp_host_choose(dns, onion, false) == dns, "hosts: both, DIRECT -> DNS");
    check(smp_host_choose(dns, NULL, true) == dns && smp_host_choose(dns, "", false) == dns,
          "hosts: DNS only -> DNS in both modes");
    check(smp_host_choose(NULL, onion, true) == onion && smp_host_choose("", onion, false) == NULL,
          "hosts: onion only -> onion, none in DIRECT");
    check(smp_host_choose(onion, NULL, true) == onion && smp_host_choose(onion, NULL, false) == NULL,
          "hosts: an old record holding an onion host");
    check(smp_host_choose(NULL, NULL, true) == NULL && smp_host_choose(dns, dns, true) == dns,
          "hosts: none; a non-onion in the onion slot ignored");

    smp_hosts_t h;
    memset(&h, 0, sizeof(h));
    smp_hosts_add_list(&h, "a.example,b.onion,c.example,d.onion", 35);
    check(strcmp(h.clear, "a.example") == 0 && strcmp(h.onion, "b.onion") == 0,
          "hosts: a list keeps the first of each kind");
    memset(&h, 0, sizeof(h));
    char longh[80];
    memset(longh, 'x', 70); memcpy(longh + 70, ".onion", 7);
    smp_hosts_add(&h, longh, strlen(longh));
    smp_hosts_add(&h, "", 0);
    check(!h.clear[0] && !h.onion[0], "hosts: too long and empty hosts skipped");

    /* queue info (a confirmation's reply queue, QADD): both orders */
    uint8_t b[300];
    smp_queue_info_t qi;
    for (int mode = 0; mode < 2; mode++) {
        smp_set_onion_allowed(mode == 1);
        const char *want = mode ? onion : dns;
        size_t k = qi_hosts(b, dns, onion);
        bool ok1 = smp_cmd_parse_queue_info(b, k, &qi, NULL) == 0 && strcmp(qi.host, want) == 0 &&
                   strcmp(qi.hosts.clear, dns) == 0 && strcmp(qi.hosts.onion, onion) == 0;
        k = qi_hosts(b, onion, dns);
        bool ok2 = smp_cmd_parse_queue_info(b, k, &qi, NULL) == 0 && strcmp(qi.host, want) == 0;
        k = qi_hosts(b, dns, NULL);
        bool ok3 = smp_cmd_parse_queue_info(b, k, &qi, NULL) == 0 && strcmp(qi.host, dns) == 0;
        k = qi_hosts(b, onion, NULL);
        bool ok4 = mode ? (smp_cmd_parse_queue_info(b, k, &qi, NULL) == 0 && strcmp(qi.host, onion) == 0)
                        : smp_cmd_parse_queue_info(b, k, &qi, NULL) == -1;
        check(ok1 && ok2, mode ? "queue info, TOR_STRICT: both hosts -> onion (either order)"
                               : "queue info, DIRECT: both hosts -> DNS (either order)");
        check(ok3, mode ? "queue info, TOR_STRICT: DNS only -> DNS" : "queue info, DIRECT: DNS only -> DNS");
        check(ok4, mode ? "queue info, TOR_STRICT: onion only -> onion"
                        : "queue info, DIRECT: onion only refused");
    }

    /* queue URI of a contact request ('I'): the onion host in "srv=" */
    char uri[400];
    int port = 0;
    snprintf(uri, sizeof(uri), "smp://a2V5aGFzaA@%s/cXVldWU#/?v=1-4&dh=MCow&srv=%s&q=m", dns, onion);
    bool u1 = smp_uri_server(uri, strlen(uri), &h, &port) == 0 && port == 5223 &&
              strcmp(h.clear, dns) == 0 && strcmp(h.onion, onion) == 0;
    smp_set_onion_allowed(true);
    bool u2 = u1 && smp_hosts_use(&h) == h.onion;
    smp_set_onion_allowed(false);
    bool u3 = u1 && smp_hosts_use(&h) == h.clear;
    check(u1, "queue URI: authority host and srv= onion host");
    check(u2 && u3, "queue URI: TOR_STRICT -> onion, DIRECT -> DNS");
    snprintf(uri, sizeof(uri), "smp://a2V5aGFzaA@%s,%s:5224/cXVldWU#/?v=1-4", dns, onion);
    check(smp_uri_server(uri, strlen(uri), &h, &port) == 0 && port == 5224 &&
          strcmp(h.clear, dns) == 0 && strcmp(h.onion, onion) == 0,
          "queue URI: both hosts in the authority, port after them");
    snprintf(uri, sizeof(uri), "smp://a2V5aGFzaA@%s/cXVldWU#/?v=1-4&dh=MCow", dns);
    check(smp_uri_server(uri, strlen(uri), &h, &port) == 0 && !h.onion[0] &&
          smp_hosts_use(&h) == h.clear, "queue URI: DNS only -> DNS");
    snprintf(uri, sizeof(uri), "smp://a2V5aGFzaA@%s/cXVldWU#/?v=1-4&e2e=v%%3D2&smp=smp://k@x/y#/?srv=%s",
             dns, onion);
    check(smp_uri_server(uri, strlen(uri), &h, &port) == 0 && !h.onion[0],
          "queue URI: a nested link's srv= is not this queue's");
    check(smp_uri_server("smp://nohost/x", 14, &h, &port) == -1 &&
          smp_uri_server("smp://k@h:/x", 12, &h, &port) == -1 &&
          smp_uri_server("smp://k@h:99999/x", 17, &h, &port) == -1,
          "queue URI: no authority or a bad port refused");
}

int main(void) {
    for (int i = 0; i < 32; i++) { AUTH[i] = (uint8_t)(0xA0 + i); DH[i] = (uint8_t)(0x10 + i);
                                   SID[i] = (uint8_t)(0x70 + i); KH[i] = (uint8_t)(0xC0 + i); }
    for (int i = 0; i < 24; i++) { CORR[i] = (uint8_t)(0x30 + i); QID[i] = (uint8_t)(0x50 + i); }
    test_skey_send();
    test_priv_header();
    test_queue_info();
    test_uri();
    test_retry();
    test_new_v15();
    test_ids_v15();
    test_short_links();
    test_parse_queue_info();
    test_hello();
    test_wire();
    test_responses();
    test_agent_version();
    test_host_choice();
    printf("%s (%d failed)\n", g_fail ? "FAIL" : "PASS", g_fail);
    return g_fail ? 1 : 0;
}
