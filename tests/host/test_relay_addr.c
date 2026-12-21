/* Host test (Phone 27c): the address an App gives for its home relay
 * (components/simplego_core/util/sg_relay_addr.c) and what setting it does.
 *
 * The parser: valid addresses (default port, a port, upper case host
 * lowered, IPv4, the key hash with and without "=", the standard base64
 * alphabet, a numeric DNS label) and refusals with their error: NULL,
 * empty, over 255 characters, another scheme, no key hash, a short, long,
 * non-canonical or bad-character key hash, a password, a second host, an
 * onion host, bad host characters, empty labels, a label starting or
 * ending with '-', a 64-character host, an IPv4 number over 255 or with
 * three parts, port 0, 65536, letters, empty, a path after the port; a
 * refused address leaves the output zeroed. The key hash decodes to the
 * bytes of the preset (vector from base64url).
 *
 * The plan: every state the call can meet, including a change while
 * connected (no contacts: from the next start; contacts: rotation;
 * rotation already running: busy), before the core runs (no contacts: at
 * once; contacts: refused), the same relay again, a conflict with a stored
 * entry, a full list, a test relay build, before simplego_core_load().
 *
 * Build: see build.sh. Prints one line per case and PASS or FAIL. */
#include "sg_relay_addr.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int g_fail;

static void check(bool ok, const char *name)
{
    printf("%-70s %s\n", name, ok ? "ok" : "FAILED");
    if (!ok) g_fail++;
}

/* a made-up key hash (not a real relay's): 32 bytes 0x00..0x1f */
#define H   "AAECAwQFBgcICQoLDA0ODxAREhMUFRYXGBkaGxwdHh8"
/* the same in the standard alphabet with padding */
#define HS  "AAECAwQFBgcICQoLDA0ODxAREhMUFRYXGBkaGxwdHh8="

/* the core's names, for the output (simplego_core.c is not linked here) */
static const char *sg_home_relay_result_name_host(int rc)
{
    static const char *const ok[] = { "SET", "UNCHANGED", "NEXT_START", "ROTATING" };
    static const char *const err[] = { "ERR_ARG", "ERR_SCHEME", "ERR_KEY_HASH", "ERR_HOST", "ERR_PORT",
                                       "ERR_UNSUPPORTED", "ERR_CONFLICT", "ERR_FULL", "ERR_BUSY",
                                       "ERR_STATE", "ERR_TEST_RELAY", "ERR_STORAGE" };
    if (rc >= 0 && rc < 4) return ok[rc];
    if (rc < 0 && rc >= -12) return err[-rc - 1];
    return "?";
}

static bool zeroed(const sg_relay_addr_t *a)
{
    const uint8_t *p = (const uint8_t *)a;
    for (size_t i = 0; i < sizeof(*a); i++)
        if (p[i]) return false;
    return true;
}

static void ok_case(const char *addr, const char *host, uint16_t port, const char *name)
{
    sg_relay_addr_t a;
    int rc = sg_relay_addr_parse(addr, &a);
    bool hash_ok = true;
    for (int i = 0; i < 32; i++)
        if (a.key_hash[i] != (uint8_t)i) hash_ok = false;
    check(rc == SG_HOME_RELAY_SET && strcmp(a.host, host) == 0 && a.port == port && hash_ok, name);
}

static void bad_case(const char *addr, int expect, const char *name)
{
    sg_relay_addr_t a;
    memset(&a, 0x5a, sizeof(a));
    int rc = sg_relay_addr_parse(addr, &a);
    char n[128];
    snprintf(n, sizeof(n), "%s: %s", name, sg_home_relay_result_name_host(rc));
    check(rc == expect && zeroed(&a), n);
}

static void test_parse(void)
{
    ok_case("smp://" H "@relay.example.com", "relay.example.com", 5223, "host only: port 5223");
    ok_case("smp://" H "@relay.example.com:5224", "relay.example.com", 5224, "host and port");
    ok_case("smp://" H "=@relay.example.com", "relay.example.com", 5223, "key hash with '=' padding");
    ok_case("smp://" HS "@relay.example.com", "relay.example.com", 5223, "standard alphabet with padding");
    ok_case("smp://" H "@Relay.EXAMPLE.com:1", "relay.example.com", 1, "upper case host lowered, port 1");
    ok_case("smp://" H "@192.168.1.20:65535", "192.168.1.20", 65535, "IPv4 address, port 65535");
    ok_case("smp://" H "@300.example.com", "300.example.com", 5223, "a numeric DNS label is not an IPv4");
    ok_case("smp://" H "@localhost", "localhost", 5223, "a single-label name");
    ok_case("smp://" H "@a-b.c-d.example", "a-b.c-d.example", 5223, "labels with '-' inside");
    {
        char h63[96];
        memset(h63, 'a', 63);
        h63[63] = '\0';
        char addr[160];
        snprintf(addr, sizeof(addr), "smp://" H "@%s", h63);
        ok_case(addr, h63, 5223, "a 63-character host");
        h63[63] = 'a';
        h63[64] = '\0';
        snprintf(addr, sizeof(addr), "smp://" H "@%s", h63);
        bad_case(addr, SG_HOME_RELAY_ERR_HOST, "a 64-character host");
    }

    bad_case(NULL, SG_HOME_RELAY_ERR_ARG, "NULL");
    bad_case("", SG_HOME_RELAY_ERR_ARG, "empty");
    {
        char *big = malloc(300);
        memset(big, 'a', 299);
        big[299] = '\0';
        memcpy(big, "smp://", 6);
        bad_case(big, SG_HOME_RELAY_ERR_ARG, "299 characters");
        free(big);
    }
    bad_case("xftp://" H "@relay.example.com", SG_HOME_RELAY_ERR_SCHEME, "xftp://");
    bad_case("SMP://" H "@relay.example.com", SG_HOME_RELAY_ERR_SCHEME, "SMP:// (upper case scheme)");
    bad_case("relay.example.com", SG_HOME_RELAY_ERR_SCHEME, "no scheme");
    bad_case("smp://relay.example.com", SG_HOME_RELAY_ERR_KEY_HASH, "no key hash (no '@')");
    bad_case("smp://@relay.example.com", SG_HOME_RELAY_ERR_KEY_HASH, "empty key hash");
    bad_case("smp://AAECAwQFBgcICQoLDA0ODxAREhMUFRYXGBkaGxwdHh@relay.example.com", SG_HOME_RELAY_ERR_KEY_HASH,
             "key hash of 42 characters");
    bad_case("smp://" H "A@relay.example.com", SG_HOME_RELAY_ERR_KEY_HASH, "key hash of 44 characters");
    bad_case("smp://" H "==@relay.example.com", SG_HOME_RELAY_ERR_KEY_HASH, "key hash with '=='");
    bad_case("smp://AAECAwQFBgcICQoLDA0ODxAREhMUFRYXGBkaGxwdHh9@relay.example.com", SG_HOME_RELAY_ERR_KEY_HASH,
             "key hash with bits after the end (not canonical)");
    bad_case("smp://AAECAwQFBgcICQoLDA0ODxAREhMUFRYXGBkaGxwdH.8@relay.example.com", SG_HOME_RELAY_ERR_KEY_HASH,
             "key hash with a '.'");
    bad_case("smp://dummy@relay.example.com", SG_HOME_RELAY_ERR_KEY_HASH, "a 4-byte key hash (upstream's dummy)");
    bad_case("smp://" H ":secret@relay.example.com", SG_HOME_RELAY_ERR_UNSUPPORTED, "a password");
    bad_case("smp://" H "@relay.example.com,abc.onion", SG_HOME_RELAY_ERR_UNSUPPORTED, "a second host");
    bad_case("smp://" H "@abcdefghijklmnop.onion", SG_HOME_RELAY_ERR_UNSUPPORTED, "an onion host");
    bad_case("smp://" H "@x_y.example.com", SG_HOME_RELAY_ERR_HOST, "'_' in the host");
    bad_case("smp://" H "@relay..example.com", SG_HOME_RELAY_ERR_HOST, "an empty label");
    bad_case("smp://" H "@.example.com", SG_HOME_RELAY_ERR_HOST, "a leading dot");
    bad_case("smp://" H "@example.com.", SG_HOME_RELAY_ERR_HOST, "a trailing dot");
    bad_case("smp://" H "@-a.example.com", SG_HOME_RELAY_ERR_HOST, "a label starting with '-'");
    bad_case("smp://" H "@a-.example.com", SG_HOME_RELAY_ERR_HOST, "a label ending with '-'");
    bad_case("smp://" H "@", SG_HOME_RELAY_ERR_HOST, "no host");
    bad_case("smp://" H "@:5223", SG_HOME_RELAY_ERR_HOST, "a port without a host");
    bad_case("smp://" H "@192.168.1.256", SG_HOME_RELAY_ERR_HOST, "IPv4 number 256");
    bad_case("smp://" H "@192.168.1", SG_HOME_RELAY_ERR_HOST, "IPv4 with three numbers");
    bad_case("smp://" H "@1.2.3.0004", SG_HOME_RELAY_ERR_HOST, "IPv4 number with four digits");
    bad_case("smp://" H "@relay.example.com/path", SG_HOME_RELAY_ERR_HOST, "a path after the host");
    bad_case("smp://" H "@relay example.com", SG_HOME_RELAY_ERR_HOST, "a space in the host");
    bad_case("smp://" H "@relay.example.com:0", SG_HOME_RELAY_ERR_PORT, "port 0");
    bad_case("smp://" H "@relay.example.com:65536", SG_HOME_RELAY_ERR_PORT, "port 65536");
    bad_case("smp://" H "@relay.example.com:123456", SG_HOME_RELAY_ERR_PORT, "port of six digits");
    bad_case("smp://" H "@relay.example.com:", SG_HOME_RELAY_ERR_PORT, "an empty port");
    bad_case("smp://" H "@relay.example.com:52a3", SG_HOME_RELAY_ERR_PORT, "letters in the port");
    bad_case("smp://" H "@relay.example.com:5223/", SG_HOME_RELAY_ERR_PORT, "a '/' after the port");
    bad_case("smp://" H "@relay.example.com:-1", SG_HOME_RELAY_ERR_PORT, "a negative port");
}

static sg_home_relay_state_t st(bool loaded, bool running, int contacts)
{
    sg_home_relay_state_t s = { .loaded = loaded, .running = running, .contacts = contacts };
    return s;
}

static void plan_case(sg_home_relay_state_t s, int expect, const char *name)
{
    int rc = sg_home_relay_plan(&s);
    char n[128];
    snprintf(n, sizeof(n), "%s: %s", name, sg_home_relay_result_name_host(rc));
    check(rc == expect, n);
}

static void test_plan(void)
{
    sg_home_relay_state_t s;
    check(sg_home_relay_plan(NULL) == SG_HOME_RELAY_ERR_ARG, "plan(NULL)");
    plan_case(st(true, false, 0), SG_HOME_RELAY_SET, "before run, no contacts: set at once");
    plan_case(st(true, true, 0), SG_HOME_RELAY_NEXT_START, "while connected, no contacts: next start");
    plan_case(st(true, true, 3), SG_HOME_RELAY_ROTATING, "while connected, 3 contacts: rotation");
    plan_case(st(true, false, 1), SG_HOME_RELAY_ERR_STATE, "before run, 1 contact: refused (no rotation yet)");
    plan_case(st(false, false, 0), SG_HOME_RELAY_ERR_STATE, "before simplego_core_load: refused");
    s = st(true, true, 3);
    s.rotation_active = true;
    plan_case(s, SG_HOME_RELAY_ERR_BUSY, "while a rotation runs: busy");
    s = st(true, true, 3);
    s.same_as_home = true;
    plan_case(s, SG_HOME_RELAY_UNCHANGED, "the same relay while connected: unchanged");
    s = st(true, false, 0);
    s.same_as_home = true;
    plan_case(s, SG_HOME_RELAY_UNCHANGED, "the same relay before run: unchanged");
    s = st(true, true, 3);
    s.same_as_home = true;
    s.rotation_active = true;
    plan_case(s, SG_HOME_RELAY_UNCHANGED, "the same relay during a rotation: unchanged");
    s = st(true, true, 3);
    s.conflict = true;
    plan_case(s, SG_HOME_RELAY_ERR_CONFLICT, "stored with another key hash, contacts: conflict, no rotation");
    s = st(true, false, 0);
    s.conflict = true;
    plan_case(s, SG_HOME_RELAY_ERR_CONFLICT, "stored with another key hash, before run: conflict");
    s = st(true, true, 0);
    s.list_full = true;
    plan_case(s, SG_HOME_RELAY_ERR_FULL, "server list full: refused");
    s = st(true, true, 3);
    s.test_relay = true;
    s.same_as_home = true;
    plan_case(s, SG_HOME_RELAY_ERR_TEST_RELAY, "a test relay build: refused before anything else");
    s = st(false, false, 0);
    s.test_relay = true;
    plan_case(s, SG_HOME_RELAY_ERR_TEST_RELAY, "a test relay build before load: refused");

    /* change while connected, step by step: a unit with no contacts moves
     * at its next start; one with contacts rotates; a second change while
     * the rotation runs is refused, the same relay is fine */
    s = st(true, true, 0);
    int a = sg_home_relay_plan(&s);
    s.contacts = 1;
    int b = sg_home_relay_plan(&s);
    s.rotation_active = true;
    int c = sg_home_relay_plan(&s);
    s.same_as_home = true;
    int d = sg_home_relay_plan(&s);
    check(a == SG_HOME_RELAY_NEXT_START && b == SG_HOME_RELAY_ROTATING && c == SG_HOME_RELAY_ERR_BUSY &&
              d == SG_HOME_RELAY_UNCHANGED,
          "change while connected: next start, rotation, busy, unchanged");
}

int main(void)
{
    test_parse();
    test_plan();
    printf("%s\n", g_fail ? "FAIL" : "PASS");
    return g_fail ? 1 : 0;
}
