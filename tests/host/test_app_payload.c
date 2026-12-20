/*
 * Host test, Phone 27: the core's limits and App payloads.
 *
 *  - a text's cost as sent (JSON escaping) and the cut of a quote to a
 *    budget, never inside a character;
 *  - every body the core builds for a text up to SG_TEXT_MAX (plain,
 *    forwarded, a reply with its quote shortened as smp_msg_act.c does)
 *    fits SG_CHAT_BODY_MAX, and SG_CHAT_BODY_MAX fits the post-quantum
 *    ratchet's message;
 *  - App payloads: the body's length formula, SG_APP_PAYLOAD_MAX is the
 *    largest that fits, base64 (RFC 4648 vectors, strictness, URL
 *    alphabet), App IDs, a round trip through the decoder (also as
 *    simplex-chat re-encodes it, keys sorted), malformed ones ignored,
 *    the receipt;
 *  - the routes (util/sg_app_route.c): only the App that registered an ID
 *    gets its payloads; taken, full, removed, malformed.
 *
 * Build: see build.sh. One line per case, then PASS or FAIL.
 *
 * SPDX-License-Identifier: AGPL-3.0
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "simplego_core.h"
#include "sg_app_payload.h"
#include "sg_app_route.h"
#include "smp_chat.h"

static int g_fail = 0;

#define CHECK(cond, name) do { \
    if (cond) { printf("ok   %s\n", name); } \
    else { printf("FAIL %s\n", name); g_fail++; } \
} while (0)

/* the routes' lock: one thread here */
void app_route_lock(void) {}
void app_route_unlock(void) {}
void app_route_yield(void) {}

/* ---- decoder capture ---- */

static chat_ev_type_t g_type;
static char g_app[64];
static uint8_t g_data[16384];
static int g_len;
static int g_events;

static void cb(const chat_event_t *e, void *ctx)
{
    (void)ctx;
    g_events++;
    g_type = e->type;
    g_app[0] = '\0';
    g_len = -1;
    if (e->type == CHAT_EV_APP) {
        snprintf(g_app, sizeof(g_app), "%s", e->app_id);
        g_len = smp_chat_b64_decode(e->app_data, e->app_data_len, g_data, sizeof(g_data));
    }
}

static int decode(const char *body)
{
    g_events = 0;
    g_type = 0;
    return smp_chat_decode((const uint8_t *)body, strlen(body), cb, NULL);
}

/* ---- routes ---- */

static int g_got[3], g_got_slot, g_got_len;
static uint8_t g_got_first;

static void on_pay(int slot, const uint8_t *data, size_t len, void *ctx)
{
    int i = (int)(intptr_t)ctx;
    g_got[i]++;
    g_got_slot = slot;
    g_got_len = (int)len;
    g_got_first = len ? data[0] : 0;
}

static void fill(uint8_t *d, size_t n, unsigned seed)
{
    unsigned x = seed * 2654435761u + 1;
    for (size_t i = 0; i < n; i++) {
        x = x * 1103515245u + 12345u;
        d[i] = (uint8_t)(x >> 16);
    }
}

/* the reply's quote as smp_msg_act.c shortens it */
static int reply_body(char *body, size_t cap, const char *id, const char *text, char *quote, const char *qid)
{
    chat_quote_t cq = { .msg_id = qid, .sent = true, .sent_at = 1766000000, .text = quote };
    int n = smp_chat_text_msg_json(body, cap, id, text, &cq, false);
    if (n >= 0) return n;
    int bare = smp_chat_text_msg_json(body, cap, id, text, NULL, false);
    size_t env = 160 + smp_chat_json_escaped_len(qid);
    size_t room = bare > 0 && (size_t)bare + env < SG_CHAT_BODY_MAX ? SG_CHAT_BODY_MAX - (size_t)bare - env : 0;
    if (smp_chat_json_escaped_len(quote) > room) quote[smp_chat_fit_escaped(quote, strlen(quote), room)] = '\0';
    return smp_chat_text_msg_json(body, cap, id, text, &cq, false);
}

int main(void)
{
    char *body = malloc(SG_CHAT_BODY_MAX + 1);
    char *big = malloc(40000);
    char *t = malloc(SG_TEXT_MAX + 64);
    uint8_t *data = malloc(SG_APP_PAYLOAD_RX_MAX + 16);
    if (!body || !big || !t || !data) return 2;

    /* ---- limits ---- */
    CHECK(smp_chat_json_escaped_len("abc") == 3, "cost: plain ASCII");
    CHECK(smp_chat_json_escaped_len("a\"b\\c\n") == 9, "cost: quote, backslash, newline take 2");
    CHECK(smp_chat_json_escaped_len("\x01") == 6, "cost: other control character takes 6");
    CHECK(smp_chat_json_escaped_len("\xC3\xA4\xE2\x82\xAC") == 5, "cost: UTF-8 counts its bytes");
    CHECK(smp_chat_json_escaped_len(NULL) == 0, "cost: NULL is 0");
    {
        char e[64];
        const char *s = "x\"y\n\xC3\xA4z";
        CHECK(smp_chat_json_escape(s, e, sizeof(e)) == (int)smp_chat_json_escaped_len(s), "cost equals what the escape writes");
        CHECK(smp_chat_fit_escaped("ab\xC3\xA4", 4, 3) == 2, "fit: never inside a character");
        CHECK(smp_chat_fit_escaped("a\"b", 3, 2) == 1, "fit: an escape that does not fit stays out");
        CHECK(smp_chat_fit_escaped("abc", 3, 100) == 3, "fit: all when it fits");
    }
    CHECK(SG_CHAT_BODY_MAX + 43 + 2 <= 13618, "SG_CHAT_BODY_MAX fits the PQ ratchet's padded message");
    CHECK(SG_TEXT_MAX < HISTORY_MAX_TEXT, "a whole text fits the history");

    const char *id16 = "AAAAAAAAAAAAAAAA";
    memset(t, 'a', SG_TEXT_MAX);
    t[SG_TEXT_MAX] = '\0';
    int n = smp_chat_text_msg_json(body, SG_CHAT_BODY_MAX + 1, id16, t, NULL, false);
    CHECK(n > 0 && n <= SG_CHAT_BODY_MAX, "text at SG_TEXT_MAX: body fits");
    n = smp_chat_text_msg_json(body, SG_CHAT_BODY_MAX + 1, id16, t, NULL, true);
    CHECK(n > 0 && n <= SG_CHAT_BODY_MAX, "forwarded text at SG_TEXT_MAX: body fits");
    {
        /* a reply at the limit quoting 2047 quotes: shortened to fit */
        char q[2048];
        memset(q, '"', 2047);
        q[2047] = '\0';
        n = reply_body(body, SG_CHAT_BODY_MAX + 1, id16, t, q, "BBBBBBBBBBBBBBBBBBBBBBBBBBBBBBB");
        CHECK(n > 0 && n <= SG_CHAT_BODY_MAX && strlen(q) < 2047 && strlen(q) > 100,
              "reply at the limit: its quote shortened, the body fits");
        /* the text itself is whole in the body */
        size_t run = 0, best = 0;
        for (int i = 0; i < n; i++) { run = body[i] == 'a' ? run + 1 : 0; if (run > best) best = run; }
        CHECK(best == SG_TEXT_MAX, "reply: all SG_TEXT_MAX bytes of the text are in the body");
    }
    /* the worst escaping: every byte a control character */
    memset(t, '\x01', SG_TEXT_MAX / 6);
    t[SG_TEXT_MAX / 6] = '\0';
    CHECK(smp_chat_json_escaped_len(t) <= SG_TEXT_MAX, "control characters: cost within the limit");
    n = smp_chat_text_msg_json(body, SG_CHAT_BODY_MAX + 1, id16, t, NULL, false);
    CHECK(n > 0 && n <= SG_CHAT_BODY_MAX, "control characters at the limit: body fits");
    /* one byte over: the cost says so (the core refuses on it) */
    memset(t, 'a', SG_TEXT_MAX + 1);
    t[SG_TEXT_MAX + 1] = '\0';
    CHECK(smp_chat_json_escaped_len(t) == SG_TEXT_MAX + 1, "one byte over: the cost shows it");
    {
        /* an edit at the limit */
        memset(t, 'b', SG_TEXT_MAX);
        t[SG_TEXT_MAX] = '\0';
        n = smp_chat_update_json(body, SG_CHAT_BODY_MAX + 1, id16, "CCCCCCCCCCCCCCCCCCCCCCCCCCCCCCC", t);
        CHECK(n > 0 && n <= SG_CHAT_BODY_MAX, "edit at SG_TEXT_MAX: body fits");
    }

    /* ---- base64 ---- */
    {
        static const char *in[] = { "", "f", "fo", "foo", "foob", "fooba", "foobar" };
        static const char *out[] = { "", "Zg==", "Zm8=", "Zm9v", "Zm9vYg==", "Zm9vYmE=", "Zm9vYmFy" };
        int ok = 1;
        for (int i = 0; i < 7; i++) {
            char e[16];
            uint8_t d[16];
            int el = smp_chat_b64_encode((const uint8_t *)in[i], strlen(in[i]), e, sizeof(e));
            int dl = smp_chat_b64_decode(out[i], strlen(out[i]), d, sizeof(d));
            if (el != (int)strlen(out[i]) || strcmp(e, out[i]) || dl != (int)strlen(in[i]) ||
                memcmp(d, in[i], (size_t)dl))
                ok = 0;
        }
        CHECK(ok, "base64: RFC 4648 vectors both ways");
        uint8_t d[16];
        CHECK(smp_chat_b64_decode("Zm9vYg", 6, d, sizeof(d)) == 4, "base64: no padding taken");
        CHECK(smp_chat_b64_decode("-_8=", 4, d, sizeof(d)) == 2 && d[0] == 0xFB && d[1] == 0xFF, "base64: URL alphabet taken");
        CHECK(smp_chat_b64_decode("Zm9v\n", 5, d, sizeof(d)) < 0, "base64: a newline refused");
        CHECK(smp_chat_b64_decode("Zm9", 3, d, 1) < 0, "base64: over the buffer refused");
        CHECK(smp_chat_b64_decode("Z", 1, d, sizeof(d)) < 0, "base64: one character refused");
        CHECK(smp_chat_b64_decode("Zh==", 4, d, sizeof(d)) < 0, "base64: bits after the end refused");
        CHECK(smp_chat_b64_decode("Zg=", 3, d, sizeof(d)) < 0, "base64: wrong padding refused");
        CHECK(smp_chat_b64_decode("Zm9v====", 8, d, sizeof(d)) < 0, "base64: too much padding refused");
        char e[4];
        CHECK(smp_chat_b64_encode((const uint8_t *)"foo", 3, e, sizeof(e)) < 0, "base64: no room for the NUL refused");
    }

    /* ---- App IDs ---- */
    CHECK(smp_chat_app_id_ok("simplego.track") && smp_chat_app_id_ok("a") && smp_chat_app_id_ok("x-y_z.9"),
          "App ID: catalog IDs taken");
    CHECK(!smp_chat_app_id_ok("") && !smp_chat_app_id_ok(NULL) && !smp_chat_app_id_ok("Track") &&
          !smp_chat_app_id_ok("a b") && !smp_chat_app_id_ok("a\"b") && !smp_chat_app_id_ok("\xC3\xA4"),
          "App ID: empty, upper case, space, quote, UTF-8 refused");
    {
        char id[64];
        memset(id, 'a', 48); id[48] = '\0';
        CHECK(smp_chat_app_id_ok(id), "App ID: 48 characters taken");
        memset(id, 'a', 49); id[49] = '\0';
        CHECK(!smp_chat_app_id_ok(id), "App ID: 49 characters refused");
    }

    /* ---- App payload bodies ---- */
    {
        char id48[49];
        memset(id48, 'z', 48); id48[48] = '\0';
        fill(data, SG_APP_PAYLOAD_MAX + 3, 7);
        size_t want = smp_chat_app_msg_len(48, SG_APP_PAYLOAD_MAX);
        n = smp_chat_app_msg_json(big, 40000, id16, id48, data, SG_APP_PAYLOAD_MAX);
        CHECK(n > 0 && (size_t)n == want, "payload body: length formula is exact");
        CHECK(want <= SG_CHAT_BODY_MAX, "SG_APP_PAYLOAD_MAX with a 48-character ID fits SG_CHAT_BODY_MAX");
        CHECK(smp_chat_app_msg_len(48, SG_APP_PAYLOAD_MAX + 1) > SG_CHAT_BODY_MAX,
              "one byte more does not fit: SG_APP_PAYLOAD_MAX is the largest");
        printf("     body at SG_APP_PAYLOAD_MAX (%d bytes, 48-character ID): %lu of %d bytes\n",
               SG_APP_PAYLOAD_MAX, (unsigned long)want, SG_CHAT_BODY_MAX);
        CHECK(decode(big) == 1 && g_type == CHAT_EV_APP && strcmp(g_app, id48) == 0 &&
              g_len == SG_APP_PAYLOAD_MAX && memcmp(g_data, data, SG_APP_PAYLOAD_MAX) == 0,
              "payload round trip at the maximum: same bytes, same ID");
        CHECK(strstr(big, "\"type\":\"simplego.app\"") && strstr(big, "\"text\":\"SimpleGo app data\""),
              "payload body: the content type and the text SimpleX apps show");
        n = smp_chat_app_msg_json(big, 40000, id16, "track", data, 0);
        CHECK(n > 0 && decode(big) == 1 && g_type == CHAT_EV_APP && g_len == 0, "an empty payload round trips");
        CHECK(smp_chat_app_msg_json(big, 40000, id16, "Bad ID", data, 3) < 0 && big[0] == '\0',
              "a bad App ID is not encoded");
        CHECK(smp_chat_app_msg_json(big, 100, id16, "track", data, 300) < 0, "no room: refused, nothing written");
        CHECK(smp_chat_wants_receipt(CHAT_EV_APP), "a payload gets a receipt, as any x.msg.new");
    }
    /* as the simplex-chat CLI stores and sends it again: keys sorted */
    CHECK(decode("{\"event\":\"x.msg.new\",\"msgId\":\"AAAA\",\"params\":{\"content\":{\"app\":\"lab.payload\","
                 "\"data\":\"AAEC/w==\",\"text\":\"SimpleGo app data\",\"type\":\"simplego.app\"}},\"v\":\"1-16\"}") == 1 &&
              g_type == CHAT_EV_APP && strcmp(g_app, "lab.payload") == 0 && g_len == 4 && g_data[3] == 0xFF,
          "payload with sorted keys (as the CLI re-encodes)");
    CHECK(decode("{\"v\":\"1-16\",\"msgId\":\"AAAA\",\"event\":\"x.msg.new\",\"params\":{\"content\":{\"type\":"
                 "\"simplego.app\",\"app\":\"Bad\",\"data\":\"AAAA\",\"text\":\"x\"}}}") == 1 &&
              g_type == CHAT_EV_IGNORED, "payload with a bad App ID: ignored, never a text");
    CHECK(decode("{\"v\":\"1-16\",\"msgId\":\"AAAA\",\"event\":\"x.msg.new\",\"params\":{\"content\":{\"type\":"
                 "\"simplego.app\",\"app\":\"ok\",\"text\":\"x\"}}}") == 1 && g_type == CHAT_EV_IGNORED,
          "payload without data: ignored");
    CHECK(decode("{\"v\":\"1-16\",\"msgId\":\"AAAA\",\"event\":\"x.msg.new\",\"params\":{\"content\":{\"type\":"
                 "\"other.unknown\",\"text\":\"shown\"}}}") == 1 && g_type == CHAT_EV_TEXT,
          "another unknown type stays a text (as before)");

    /* ---- routes ---- */
    {
        app_route_clear();
        sg_app_route_t r0 = { .on_payload = on_pay, .ctx = (void *)(intptr_t)0 };
        sg_app_route_t r1 = { .on_payload = on_pay, .ctx = (void *)(intptr_t)1 };
        sg_app_route_t bad = { .on_payload = NULL };
        CHECK(app_route_add("simplego.track", &r0) == SG_APP_PAY_OK, "route: register");
        CHECK(app_route_add("simplego.track", &r1) == SG_APP_PAY_E_TAKEN, "route: an ID registered twice refused");
        CHECK(app_route_add("simplego.moneypenny", &r1) == SG_APP_PAY_OK, "route: a second App");
        CHECK(app_route_add("Bad", &r1) == SG_APP_PAY_E_ARG && app_route_add("x", &bad) == SG_APP_PAY_E_ARG,
              "route: a bad ID or no on_payload refused");
        char b64[64];
        smp_chat_b64_encode((const uint8_t *)"\x42\x01\x02", 3, b64, sizeof(b64));
        uint8_t buf[64];
        memset(g_got, 0, sizeof(g_got));
        CHECK(app_route_deliver(5, "simplego.track", b64, strlen(b64), buf, sizeof(buf)) == 0 &&
              g_got[0] == 1 && g_got[1] == 0 && g_got_slot == 5 && g_got_len == 3 && g_got_first == 0x42,
              "route: a payload reaches only the App of its ID");
        CHECK(app_route_deliver(5, "simplego.moneypenny", b64, strlen(b64), buf, sizeof(buf)) == 0 &&
              g_got[0] == 1 && g_got[1] == 1, "route: the other App gets its own");
        CHECK(app_route_deliver(5, "simplego.other", b64, strlen(b64), buf, sizeof(buf)) == -1 &&
              g_got[0] == 1 && g_got[1] == 1, "route: no route, nobody gets it");
        CHECK(app_route_deliver(5, "simplego.track", "@@@@", 4, buf, sizeof(buf)) == -2 && g_got[0] == 1,
              "route: malformed data, nothing delivered");
        CHECK(app_route_deliver(5, "simplego.track", b64, strlen(b64), buf, 2) == -2 && g_got[0] == 1,
              "route: over the buffer, nothing delivered");
        app_route_remove("simplego.track");
        CHECK(!app_route_has("simplego.track") &&
              app_route_deliver(5, "simplego.track", b64, strlen(b64), buf, sizeof(buf)) == -1 && g_got[0] == 1,
              "route: removed, nothing more reaches it");
        CHECK(app_route_add("simplego.track", &r0) == SG_APP_PAY_OK, "route: registered again after removal");
        int ok = 1;
        char id[16];
        for (int i = 0; i < SG_APP_ROUTES_MAX; i++) {
            snprintf(id, sizeof(id), "app%d", i);
            int rc = app_route_add(id, &r1);
            if (i < SG_APP_ROUTES_MAX - 2 ? rc != SG_APP_PAY_OK : rc != SG_APP_PAY_E_FULL) ok = 0;
        }
        CHECK(ok, "route: SG_APP_ROUTES_MAX, then refused as full");
        sg_app_route_t held;
        int h = -1;
        CHECK(app_route_hold("simplego.moneypenny", &held, &h) && held.on_payload == on_pay, "route: held");
        app_route_release(h);
        app_route_clear();
        CHECK(!app_route_has("simplego.moneypenny"), "route: cleared with the core");
    }

    free(body);
    free(big);
    free(t);
    free(data);
    printf("%s (%d failed)\n", g_fail ? "FAIL" : "PASS", g_fail);
    return g_fail ? 1 : 0;
}
