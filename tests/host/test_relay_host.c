/* Host test for the preset relays and the choice of a relay's host
 * (components/simplego_core/protocol/smp_presets.c, Phone 34).
 * Built and run by tests/host/build.sh. SPDX-License-Identifier: AGPL-3.0 */

#include <ctype.h>
#include <stdio.h>
#include <string.h>

#include "smp_presets.h"
#include "smp_cmd.h"

static int s_ok, s_fail;
static void check(bool ok, const char *name)
{
    printf("  %-4s %s\n", ok ? "ok" : "FAIL", name);
    if (ok) s_ok++; else s_fail++;
}

static bool is(const char *a, const char *b)
{
    return a == b || (a && b && strcmp(a, b) == 0);
}

int main(void)
{
    /* ---- the table ---- */
    int n = 0, listed = 0, app = 0;
    bool form = true, order = true, unique = true, found = true;
    const smp_preset_t *p, *ours = NULL;
    for (; (p = smp_preset_get(n)); n++) {
        uint8_t k[32], k2[32];
        listed += p->listed;
        app += p->app_preset;
        if (p->listed && n != listed - 1) order = false;
        size_t ol = strlen(p->onion);
        if (ol != 62 || !smp_host_is_onion(p->onion, ol) || smp_host_is_onion(p->host, strlen(p->host)))
            form = false;
        for (size_t i = 0; i < 56 && i < ol; i++)
            if (!islower((unsigned char)p->onion[i]) && !(p->onion[i] >= '2' && p->onion[i] <= '7')) form = false;
        if (strlen(p->host) >= SMP_HOST_MAX || !smp_preset_key_hash(p, k)) form = false;
        if (!is(smp_preset_onion(k), p->onion)) found = false;
        for (int j = 0; j < n; j++) {
            const smp_preset_t *q = smp_preset_get(j);
            smp_preset_key_hash(q, k2);
            if (is(q->host, p->host) || is(q->onion, p->onion) || memcmp(k, k2, 32) == 0) unique = false;
        }
        if (p->listed) ours = p;
    }
    check(n == 22 && listed == 21 && app == 21 && !smp_preset_get(-1), "presets: 21 in our list, 21 of the apps");
    check(order, "presets: the listed ones first, in one run (the order in NVS)");
    check(form, "presets: names, keys and version 3 onion hosts well formed");
    check(unique, "presets: every name, key and onion host once");
    check(found, "presets: every onion host found by its key hash");
    check(ours && is(ours->host, "smp.simplego.dev") && !ours->app_preset && is(smp_preset_get(20)->host, ours->host),
          "presets: ours is the last of the list and not one of the apps'");

    /* ---- the choice: address (public, onion, both, none) x key in the
     * list or not x mode ---- */
    uint8_t known[32], other[32];
    smp_preset_key_hash(ours, known);
    memset(other, 0x5a, sizeof(other));
    const char *pub = "relay.example.org";
    const char *own = "abcdefghijklmnopabcdefghijklmnopabcdefghijklmnopabcdefgh.onion";
    const char *lst = ours->onion;
    const struct {
        const char *clear, *onion;
        const uint8_t *key;
        const char *tor, *direct, *name;
    } T[] = {
        { pub,  NULL, known, lst,  pub,  "public host, key in the list" },
        { pub,  "",   known, lst,  pub,  "public host, onion host empty, key in the list" },
        { pub,  own,  known, own,  pub,  "both hosts, key in the list: the address's own" },
        { own,  NULL, known, own,  NULL, "onion host alone (in the first place), key in the list" },
        { NULL, own,  known, own,  NULL, "onion host alone, key in the list" },
        { own,  own,  known, own,  NULL, "onion host in both places, key in the list" },
        { NULL, NULL, known, NULL, NULL, "no host, key in the list" },
        { pub,  NULL, other, pub,  pub,  "public host, key not in the list" },
        { pub,  own,  other, own,  pub,  "both hosts, key not in the list" },
        { own,  NULL, other, own,  NULL, "onion host alone, key not in the list" },
        { NULL, own,  other, own,  NULL, "onion host alone (second place), key not in the list" },
        { NULL, NULL, other, NULL, NULL, "no host, key not in the list" },
        { pub,  NULL, NULL,  pub,  pub,  "public host, no key" },
        { pub,  own,  NULL,  own,  pub,  "both hosts, no key" },
    };
    for (size_t i = 0; i < sizeof(T) / sizeof(T[0]); i++) {
        char name[128];
        snprintf(name, sizeof(name), "Tor: %s", T[i].name);
        check(is(smp_relay_host(T[i].clear, T[i].onion, T[i].key, true), T[i].tor), name);
        snprintf(name, sizeof(name), "DIRECT: %s", T[i].name);
        check(is(smp_relay_host(T[i].clear, T[i].onion, T[i].key, false), T[i].direct), name);
    }

    /* ---- the onion host failed: the next attempt asks with what the last
     * one used, or with the address again; the public name never comes ---- */
    bool never = true, back = true;
    const char *h = ours->host;
    for (int i = 0; i < 5; i++) {
        h = smp_relay_host(h, NULL, known, true);
        if (!is(h, lst)) never = false;
        if (!is(smp_relay_host(ours->host, NULL, known, true), lst)) never = false;
    }
    if (!is(smp_relay_host(ours->host, NULL, known, false), ours->host)) back = false;
    check(never, "Tor: after a failed onion host the onion host again, never the public name");
    check(back, "back to DIRECT: the public name");
    bool all = true;
    for (int i = 0; (p = smp_preset_get(i)); i++) {
        uint8_t k[32];
        smp_preset_key_hash(p, k);
        if (!is(smp_relay_host(p->host, NULL, k, true), p->onion) ||
            !is(smp_relay_host(p->host, NULL, k, false), p->host)) all = false;
    }
    check(all, "every preset: onion host over Tor, public name in DIRECT");

    /* ---- the second host of our own addresses ---- */
    check(is(smp_relay_second_host(ours->host, known), lst), "own address: the onion host behind the public one");
    check(!smp_relay_second_host(pub, other), "own address: one host for a relay that is not in the list");
    check(!smp_relay_second_host(lst, known) && !smp_relay_second_host("", known) &&
          !smp_relay_second_host(NULL, known) && !smp_relay_second_host(pub, NULL),
          "own address: no second host behind an onion host, no host, no key");

    printf("%d ok, %d failed\n", s_ok, s_fail);
    return s_fail ? 1 : 0;
}
