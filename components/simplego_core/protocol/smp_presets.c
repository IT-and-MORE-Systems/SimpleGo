/**
 * SimpleGo - smp_presets.c
 * The preset relays and the choice of the host for a relay (smp_presets.h).
 * Pure.
 *
 * Copyright (C) 2026 Sascha Dämgen, IT & MORE Systems
 * SPDX-License-Identifier: AGPL-3.0
 */

#include "smp_presets.h"
#include "smp_cmd.h"            /* smp_host_choose */
#include "simplego_core.h"      /* SMP_OP_* */

#include <string.h>

/* SimpleX Chat and Flux: simplex-chat v7.1.10, Simplex.Chat.Operators.Presets
 * (enabledSimplexChatSMPServers, disabledSimplexChatSMPServers,
 * fluxSMPServers_ and allPresetServers), names, keys and onion hosts.
 * The order of the listed ones is the order of the relay list in NVS. */
static const smp_preset_t PRESETS[] = {
    /* SimpleX Chat, enabled in the apps */
    {"smp8.simplex.im", "0YuTwO05YJWS8rkjn9eLJDjQhFKvIYd8d4xG8X1blIU=",
     "beccx4yfxxbvyhqypaavemqurytl6hozr47wfc7uuecacjqdvwpw2xid.onion", SMP_OP_SIMPLEX, true, true},
    {"smp9.simplex.im", "SkIkI6EPd2D63F4xFKfHk7I1UGZVNn6k1QWZ5rcyr6w=",
     "jssqzccmrcws6bhmn77vgmhfjmhwlyr3u7puw4erkyoosywgl67slqqd.onion", SMP_OP_SIMPLEX, true, true},
    {"smp10.simplex.im", "6iIcWT_dF2zN_w5xzZEY7HI2Prbh3ldP07YTyDexPjE=",
     "rb2pbttocvnbrngnwziclp2f4ckjq65kebafws6g4hy22cdaiv5dwjqd.onion", SMP_OP_SIMPLEX, true, true},
    {"smp11.simplex.im", "1OwYGt-yqOfe2IyVHhxz3ohqo3aCCMjtB-8wn4X_aoY=",
     "6ioorbm6i3yxmuoezrhjk6f6qgkc4syabh7m3so74xunb5nzr4pwgfqd.onion", SMP_OP_SIMPLEX, true, true},
    {"smp12.simplex.im", "UkMFNAXLXeAAe0beCa4w6X_zp18PwxSaSjY17BKUGXQ=",
     "ie42b5weq7zdkghocs3mgxdjeuycheeqqmksntj57rmejagmg4eor5yd.onion", SMP_OP_SIMPLEX, true, true},
    {"smp14.simplex.im", "enEkec4hlR3UtKx2NMpOUK_K4ZuDxjWBO1d9Y4YXVaA=",
     "aspkyu2sopsnizbyfabtsicikr2s4r3ti35jogbcekhm3fsoeyjvgrid.onion", SMP_OP_SIMPLEX, true, true},
    {"smp15.simplex.im", "h--vW7ZSkXPeOUpfxlFGgauQmXNFOzGoizak7Ult7cw=",
     "oauu4bgijybyhczbnxtlggo6hiubahmeutaqineuyy23aojpih3dajad.onion", SMP_OP_SIMPLEX, true, true},
    {"smp16.simplex.im", "hejn2gVIqNU6xjtGM3OwQeuk8ZEbDXVJXAlnSBJBWUA=",
     "p3ktngodzi6qrf7w64mmde3syuzrv57y55hxabqcq3l5p6oi7yzze6qd.onion", SMP_OP_SIMPLEX, true, true},
    {"smp17.simplex.im", "ZKe4uxF4Z_aLJJOEsC-Y6hSkXgQS5-oc442JQGkyP8M=",
     "ogtwfxyi3h2h5weftjjpjmxclhb5ugufa5rcyrmg7j4xlch7qsr5nuqd.onion", SMP_OP_SIMPLEX, true, true},
    {"smp18.simplex.im", "PtsqghzQKU83kYTlQ1VKg996dW4Cw4x_bvpKmiv8uns=",
     "lyqpnwbs2zqfr45jqkncwpywpbtq7jrhxnib5qddtr6npjyezuwd3nqd.onion", SMP_OP_SIMPLEX, true, true},
    {"smp19.simplex.im", "N_McQS3F9TGoh4ER0QstUf55kGnNSd-wXfNPZ7HukcM=",
     "i53bbtoqhlc365k6kxzwdp5w3cdt433s7bwh3y32rcbml2vztiyyz5id.onion", SMP_OP_SIMPLEX, true, true},
    /* SimpleX Chat, disabled by default */
    {"smp4.simplex.im", "u2dS9sG8nMNURyZwqASV4yROM28Er0luVTx5X1CsMrU=",
     "o5vmywmrnaxalvz6wi3zicyftgio6psuvyniis6gco6bp6ekl4cqj4id.onion", SMP_OP_SIMPLEX, true, true},
    {"smp5.simplex.im", "hpq7_4gGJiilmz5Rf-CswuU5kZGkm_zOIooSw6yALRg=",
     "jjbyvoemxysm7qxap7m5d5m35jzv5qq6gnlv7s4rsn7tdwwmuqciwpid.onion", SMP_OP_SIMPLEX, true, true},
    {"smp6.simplex.im", "PQUV2eL0t7OStZOoAsPEV2QYWt4-xilbakvGUGOItUo=",
     "bylepyau3ty4czmn77q4fglvperknl4bi2eb2fdy2bh4jxtf32kf73yd.onion", SMP_OP_SIMPLEX, true, true},
    /* Flux */
    {"smp1.simplexonflux.com", "xQW_ufMkGE20UrTlBl8QqceG1tbuylXhr9VOLPyRJmw=",
     "qb4yoanyl4p7o33yrknv4rs6qo7ugeb2tu2zo66sbebezs4cpyosarid.onion", SMP_OP_FLUX, true, true},
    {"smp2.simplexonflux.com", "LDnWZVlAUInmjmdpQQoIo6FUinRXGe0q3zi5okXDE4s=",
     "yiqtuh3q4x7hgovkomafsod52wvfjucdljqbbipg5sdssnklgongxbqd.onion", SMP_OP_FLUX, true, true},
    {"smp3.simplexonflux.com", "1jne379u7IDJSxAvXbWb_JgoE7iabcslX0LBF22Rej0=",
     "a5lm4k7ufei66cdck6fy63r4lmkqy3dekmmb7jkfdm5ivi6kfaojshad.onion", SMP_OP_FLUX, true, true},
    {"smp4.simplexonflux.com", "xmAmqj75I9mWrUihLUlI0ZuNLXlIwFIlHRq5Pb6cHAU=",
     "qpcz2axyy66u26hfdd2e23uohcf3y6c36mn7dcuilcgnwjasnrvnxjqd.onion", SMP_OP_FLUX, true, true},
    {"smp5.simplexonflux.com", "rWvBYyTamuRCBYb_KAn-nsejg879ndhiTg5Sq3k0xWA=",
     "4ao347qwiuluyd45xunmii4skjigzuuox53hpdsgbwxqafd4yrticead.onion", SMP_OP_FLUX, true, true},
    {"smp6.simplexonflux.com", "PN7-uqLBToqlf1NxHEaiL35lV2vBpXq8Nj8BW11bU48=",
     "hury6ot3ymebbr2535mlp7gcxzrjpc6oujhtfxcfh2m4fal4xw5fq6qd.onion", SMP_OP_FLUX, true, true},
    /* SimpleGo, the default */
    {"smp.simplego.dev", "r45Jpaq2qnuZCMS4aRvppt7yCz3cj0Ha-6LUOKpfhNM=",
     "53pnlxkkjwsmkuth4utxebmct2ursvwlctgbkixyrxbbklatjjnybpad.onion", SMP_OP_SIMPLEGO, true, false},
    /* test server of the apps: in links only, not in our list */
    {"smp7.simplex.im", "8Af90NX2TTkKEJAF1RCg69P_Odg2Z-6_J6DOKUqK3rQ=",
     "dbxqutskmmbkbrs7ofi7pmopeyhgi5cxbjbh4ummgmep4r6bz4cbrcid.onion", SMP_OP_SIMPLEX, false, true},
};

#define N_PRESETS ((int)(sizeof(PRESETS) / sizeof(PRESETS[0])))

const smp_preset_t *smp_preset_get(int i)
{
    return i >= 0 && i < N_PRESETS ? &PRESETS[i] : NULL;
}

/* base64url of 32 bytes, padding ignored; false if it is anything else */
static bool key_decode(const char *s, uint8_t out[32])
{
    uint32_t acc = 0;
    int bits = 0, n = 0;
    for (; *s && *s != '='; s++) {
        char c = *s;
        int v = c >= 'A' && c <= 'Z' ? c - 'A'
              : c >= 'a' && c <= 'z' ? c - 'a' + 26
              : c >= '0' && c <= '9' ? c - '0' + 52
              : c == '-' ? 62 : c == '_' ? 63 : -1;
        if (v < 0) return false;
        acc = (acc << 6) | (uint32_t)v;
        bits += 6;
        if (bits >= 8) {
            bits -= 8;
            if (n == 32) return false;
            out[n++] = (uint8_t)(acc >> bits);
        }
    }
    return n == 32;
}

bool smp_preset_key_hash(const smp_preset_t *p, uint8_t key_hash[32])
{
    return p && key_decode(p->fingerprint, key_hash);
}

const char *smp_preset_onion(const uint8_t key_hash[32])
{
    if (!key_hash) return NULL;
    for (int i = 0; i < N_PRESETS; i++) {
        uint8_t k[32];
        if (key_decode(PRESETS[i].fingerprint, k) && memcmp(k, key_hash, 32) == 0)
            return PRESETS[i].onion;
    }
    return NULL;
}

const char *smp_relay_host(const char *clear, const char *onion,
                           const uint8_t key_hash[32], bool tor_strict)
{
    const char *h = smp_host_choose(clear, onion, tor_strict);
    if (!tor_strict || !h || smp_host_is_onion(h, strlen(h))) return h;
    const char *known = smp_preset_onion(key_hash);
    return known ? known : h;
}

const char *smp_relay_second_host(const char *host, const uint8_t key_hash[32])
{
    if (!host || !host[0] || smp_host_is_onion(host, strlen(host))) return NULL;
    return smp_preset_onion(key_hash);
}
