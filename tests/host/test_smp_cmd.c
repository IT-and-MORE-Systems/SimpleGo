/* Host test (Phone 05): SMP command encoding by version, against the byte
 * layouts of simplexmq protocol/simplex-messaging.md (v6.0.0 for SMP 9:
 * "create", "queueIds", "sndSecure"; v7.0.1 for the transmission and the
 * queue URI) and Agent/Protocol.hs (SMPQueueInfo, PrivHeader).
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

static void test_new(void) {
    uint8_t out[256], exp[256];
    const uint8_t c1 = 'C';

    size_t n = new_prefix(exp, &c1, 1);
    exp[n++] = 'S';
    int r = smp_cmd_new_body(out, sizeof(out), &c1, 1, AUTH, DH, 7, true);
    check(r == (int)n && memcmp(out, exp, n) == 0, "NEW v7: ... rcvDh 'S' (sndSecure ignored)");
    r = smp_cmd_new_body(out, sizeof(out), &c1, 1, AUTH, DH, 8, true);
    check(r == (int)n && memcmp(out, exp, n) == 0, "NEW v8: same as v7");

    n = new_prefix(exp, &c1, 1);
    memcpy(exp + n, "0ST", 3); n += 3;
    r = smp_cmd_new_body(out, sizeof(out), &c1, 1, AUTH, DH, 9, true);
    check(r == (int)n && r == 100 && memcmp(out, exp, n) == 0, "NEW v9 mode M: ... '0' 'S' 'T' (100 bytes)");

    n = new_prefix(exp, CORR, 24);
    memcpy(exp + n, "0SF", 3); n += 3;
    r = smp_cmd_new_body(out, sizeof(out), CORR, 24, AUTH, DH, 9, false);
    check(r == (int)n && memcmp(out, exp, n) == 0, "NEW v9 not securable, 24-byte corrId: ... '0' 'S' 'F'");

    r = smp_cmd_new_body(out, 99, &c1, 1, AUTH, DH, 9, true);
    check(r == -1, "NEW v9 into 99 bytes: refused");
    r = smp_cmd_new_body(out, sizeof(out), CORR, 25, AUTH, DH, 9, true);
    check(r == -1, "NEW with 25-byte corrId: refused");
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

static void test_ids(void) {
    uint8_t b[128];
    smp_ids_t o;
    int n = ids(b, 24, 24, 44, NULL);
    check(smp_cmd_parse_ids(b, n, 7, &o) == 0 && o.rcv_id_len == 24 && o.snd_id_len == 24 &&
          memcmp(o.srv_dh_public, DH, 32) == 0 && !o.snd_secure, "IDS v7: rcvId sndId srvDh");
    check(smp_cmd_parse_ids(b, n, 9, &o) == -1, "IDS v9 without sndSecure: refused");
    n = ids(b, 24, 24, 44, "T");
    check(smp_cmd_parse_ids(b, n, 9, &o) == 0 && o.snd_secure, "IDS v9 ... 'T': sender can secure");
    check(smp_cmd_parse_ids(b, n, 7, &o) == 0 && !o.snd_secure, "IDS v7 with a trailing byte: ignored");
    n = ids(b, 16, 24, 44, "F");
    check(smp_cmd_parse_ids(b, n, 9, &o) == 0 && !o.snd_secure && o.rcv_id_len == 16, "IDS v9 ... 'F', 16-byte rcvId");
    n = ids(b, 24, 24, 44, "X");
    check(smp_cmd_parse_ids(b, n, 9, &o) == -1, "IDS v9 with sndSecure 'X': refused");
    n = ids(b, 24, 24, 44, "T");
    check(smp_cmd_parse_ids(b, n - 2, 9, &o) == -1, "IDS cut inside srvDh: refused");
    check(smp_cmd_parse_ids(b, 20, 9, &o) == -1, "IDS cut inside rcvId: refused");
    n = ids(b, 0, 24, 44, "T");
    check(smp_cmd_parse_ids(b, n, 9, &o) == -1, "IDS with empty rcvId: refused");
    n = ids(b, 25, 24, 44, "T");
    check(smp_cmd_parse_ids(b, n, 9, &o) == -1, "IDS with 25-byte rcvId: refused");
    n = ids(b, 24, 24, 43, "T");
    check(smp_cmd_parse_ids(b, n, 9, &o) == -1, "IDS with 43-byte srvDh: refused");
    memcpy(b, "ERR AUTH", 8);
    check(smp_cmd_parse_ids(b, 8, 9, &o) == -1, "ERR AUTH is not IDS");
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
    r = smp_cmd_send_head(out, sizeof(out), CORR, 24, QID, 24, true);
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
    int r = smp_cmd_priv_header(out, sizeof(out), NULL);
    check(r == 1 && out[0] == '_', "PHEmpty: '_'");
    r = smp_cmd_priv_header(out, sizeof(out), AUTH);
    check(r == 46 && out[0] == 'K' && out[1] == 44 && memcmp(out + 2, ED_HDR, 12) == 0 &&
          memcmp(out + 14, AUTH, 32) == 0, "PHConfirmation: 'K' 44 Ed25519-SPKI");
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
    int r = smp_cmd_queue_info(out, sizeof(out), host, 5223, KH, QID, 24, DH, false);
    check(r == (int)n && memcmp(out, exp, n) == 0, "queue info v4 without mode (peer hands over its key)");
    exp[n++] = 'M';
    r = smp_cmd_queue_info(out, sizeof(out), host, 5223, KH, QID, 24, DH, true);
    check(r == (int)n && memcmp(out, exp, n) == 0, "queue info v4 ... 'M' (peer secures with SKEY)");
}

static void test_uri(void) {
    struct { const char *u; bool want; const char *name; } c[] = {
        { "smp://hash@relay:5233/QID#/?v=1-4&dh=MCowBQYDK2VuAyEA&q=m&k=s", true,  "URI q=m&k=s: sender can secure" },
        { "smp://hash@relay:5233/QID#/?v=1-4&dh=MCowBQYDK2VuAyEA&k=s",     true,  "URI k=s (SMP 9 link): sender can secure" },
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

int main(void) {
    for (int i = 0; i < 32; i++) { AUTH[i] = (uint8_t)(0xA0 + i); DH[i] = (uint8_t)(0x10 + i);
                                   SID[i] = (uint8_t)(0x70 + i); KH[i] = (uint8_t)(0xC0 + i); }
    for (int i = 0; i < 24; i++) { CORR[i] = (uint8_t)(0x30 + i); QID[i] = (uint8_t)(0x50 + i); }
    test_new();
    test_ids();
    test_skey_send();
    test_priv_header();
    test_queue_info();
    test_uri();
    test_retry();
    printf("%s (%d failed)\n", g_fail ? "FAIL" : "PASS", g_fail);
    return g_fail ? 1 : 0;
}
