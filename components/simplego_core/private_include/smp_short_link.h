/**
 * SimpleGo - smp_short_link.h
 * SimpleX short links: parse the link string, derive the link keys,
 * verify and decrypt the link data a relay returns (LNK), and build the
 * link data of the device's own one-time invitation.
 *
 * Link string:
 *   https://<host>/<t>#[<linkId>/]<linkKey>[?h=<hosts>&p=<port>&c=<keyHash>]
 *   simplex:/<t>#[<linkId>/]<linkKey>?h=<hosts>[&p=..][&c=..]
 * t is 'i' (one-time invitation, with a 24-byte link id) or 'a', 'c', 'g',
 * 'r' (contact address, channel, group, relay; no link id). Values are
 * base64url. A preset server may leave out the port and the key hash; they
 * are then restored from the preset server list by the first host.
 *
 * Link data (two parts, each nonce(24) || secretbox(pad(sig || data))):
 *   fixed  2048 bytes  FixedLinkData: agent versions, root key, connection
 *                      request (queues, e2e keys); linkKey = SHA3-256(data)
 *   user   13824 bytes ConnLinkData: user data (chat profile JSON) and, for
 *                      addresses, the owners
 * Invitation key: HKDF-SHA512("", linkKey, "SimpleXInvLink", 32).
 * Contact keys:   HKDF-SHA512("", linkKey, "SimpleXContactLink", 56) gives
 *                 linkId (24) and the key (32).
 *
 * The module is pure (no ESP-IDF): libsodium and wolfSSL SHA3 only.
 *
 * Copyright (C) 2026 Sascha Dämgen, IT & MORE Systems
 * SPDX-License-Identifier: AGPL-3.0
 */

#ifndef SMP_SHORT_LINK_H
#define SMP_SHORT_LINK_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include "simplego_core.h"   // sl_find

#define SL_LINK_ID_LEN      24
#define SL_KEY_LEN          32
#define SL_MAX_HOSTS        4
#define SL_HOST_MAX         64
#define SL_MAX_QUEUE_ID     32
#define SL_ENC_FIXED_LEN    2048
#define SL_ENC_USER_LEN     13824
#define SL_FIXED_PAD_LEN    2008     /* 2048 - nonce - tag */
#define SL_USER_PAD_LEN     13784    /* 13824 - nonce - tag */
#define SL_DEFAULT_PORT     5223
/* Work buffer sl_decrypt needs: both plaintexts */
#define SL_WORK_LEN         (SL_FIXED_PAD_LEN + SL_USER_PAD_LEN)

typedef enum {
    SL_OK = 0,
    SL_ERR_FORMAT,      /* not a short link, or malformed */
    SL_ERR_TYPE,        /* group, channel or relay link: not supported */
    SL_ERR_SERVER,      /* no key hash and not a preset server */
    SL_ERR_DECRYPT,     /* link data does not decrypt with the link key */
    SL_ERR_PARSE,       /* link data malformed */
    SL_ERR_HASH,        /* link data does not match the link key */
    SL_ERR_SIGNATURE,   /* link data signature invalid */
    SL_ERR_USER_SIG,    /* user data signature invalid */
    SL_ERR_OWNERS,      /* owner list invalid */
    SL_ERR_ADDRESS,     /* link data names a different queue */
    SL_ERR_MODE,        /* connection request of the wrong kind */
    SL_ERR_SIZE,        /* buffer too small, or data too large */
} sl_err_t;

/** A short, user-facing message for an error. */
const char *sl_err_str(sl_err_t e);

typedef struct {
    char     type;                          /* 'i' or 'a' ('c','g','r' refused) */
    char     hosts[SL_MAX_HOSTS][SL_HOST_MAX];
    uint8_t  n_hosts;
    uint16_t port;                          /* SL_DEFAULT_PORT if not given */
    uint8_t  key_hash[32];
    bool     preset;                        /* port and key hash from the preset list */
    uint8_t  link_id[SL_LINK_ID_LEN];       /* from the link ('i') or the KDF ('a') */
    uint8_t  link_key[SL_KEY_LEN];
    uint8_t  sb_key[SL_KEY_LEN];            /* secretbox key of the link data */
} sl_link_t;

/**
 * Parse a link string (surrounding white space ignored) and derive its
 * keys. Returns SL_OK, SL_ERR_FORMAT, SL_ERR_TYPE or SL_ERR_SERVER.
 */
sl_err_t sl_parse(const char *s, size_t len, sl_link_t *out);

/* sl_find (the first one-time link or address in a text that sl_parse
 * accepts): simplego_core.h */

/** Key hash of a preset server by host name; false if not a preset. */
bool sl_preset_key_hash(const char *host, uint8_t key_hash[32]);

/** The host the device uses: smp_host_choose() of the link's hosts (in
 *  TOR_STRICT its onion host if it has one, else its other host; in DIRECT
 *  never an onion host). NULL if none is usable. */
const char *sl_use_host(const sl_link_t *l);

typedef struct {
    uint16_t agent_min, agent_max;
    uint8_t  root_key[32];                  /* Ed25519 */
    char     mode;                          /* 'I' invitation, 'C' contact */
    /* first queue of the connection request */
    uint16_t q_min, q_max;                  /* SMP client versions */
    uint8_t  q_snd_id[SL_MAX_QUEUE_ID];
    uint8_t  q_snd_id_len;
    uint8_t  q_dh_public[32];               /* X25519 */
    char     q_mode;                        /* 'M' messaging, 'C' contact */
    /* invitation: the inviter's e2e ratchet keys */
    uint16_t e2e_min, e2e_max;
    uint8_t  e2e_key1[56];                  /* X448 */
    uint8_t  e2e_key2[56];
    bool     e2e_kem;                       /* a PQ KEM key is offered */
    /* contact */
    bool     direct;
    bool     ratchet_keys;                  /* address offers ratchet keys */
    /* user data (chat profile JSON, or 'X' + zstd); points into work */
    const uint8_t *user_data;
    size_t   user_data_len;
} sl_data_t;

/**
 * Verify and decrypt the link data of a LNK response.
 *   snd_id          the LNK's sender id
 *   enc_fixed/user  the two encrypted parts (nonce || box), without the
 *                   Large length prefix
 *   work            SL_WORK_LEN bytes; user_data points into it
 * Checks, in order: decryption, format, hash == link key, fixed data signed
 * by the root key, user data signed by the root key (invitation) or by the
 * root key or a valid owner (contact), connection request of the link's
 * kind, the link's first host among the queue's hosts, snd_id equal to the
 * queue's sender id.
 */
sl_err_t sl_decrypt(const sl_link_t *link,
                    const uint8_t *snd_id, size_t snd_id_len,
                    const uint8_t *enc_fixed, size_t enc_fixed_len,
                    const uint8_t *enc_user, size_t enc_user_len,
                    uint8_t *work, size_t work_cap, sl_data_t *out);

/* ---- the device's own one-time invitation ---- */

typedef struct {
    const char    *host;                    /* the queue's server */
    const char    *onion;                   /* its onion host, NULL if none */
    uint16_t       port;
    const uint8_t *key_hash;                /* 32 */
    const uint8_t *snd_id;                  /* queue sender id */
    size_t         snd_id_len;
    const uint8_t *dh_public;               /* X25519, 32: the queue's e2e DH key */
    const uint8_t *e2e_key1;                /* X448, 56 */
    const uint8_t *e2e_key2;
    const uint8_t *root_public;             /* Ed25519, 32 */
    const uint8_t *root_secret;             /* Ed25519, 64 */
    const uint8_t *user_data;               /* chat profile JSON */
    size_t         user_data_len;
} sl_own_inv_t;

/**
 * Build and encrypt the link data of a one-time invitation.
 *   link_key   out: SHA3-256 of the fixed data
 *   enc_fixed  out: SL_ENC_FIXED_LEN bytes
 *   enc_user   out: SL_ENC_USER_LEN bytes
 *   work       SL_USER_PAD_LEN bytes
 */
sl_err_t sl_encode_invitation(const sl_own_inv_t *in, uint8_t link_key[SL_KEY_LEN],
                              uint8_t *enc_fixed, uint8_t *enc_user,
                              uint8_t *work, size_t work_cap);

/**
 * Format a one-time invitation link:
 *   https://<host>/i#<linkId>/<linkKey>?[h=<onion>&][p=<port>&]c=<keyHash>
 * (h only with an onion host, p only if the port is not 5223). Returns the
 * length, or -1.
 */
int sl_format_invitation(const char *host, const char *onion, uint16_t port, const uint8_t key_hash[32],
                         const uint8_t link_id[SL_LINK_ID_LEN],
                         const uint8_t link_key[SL_KEY_LEN], char *out, size_t cap);

/**
 * The full one-time invitation URI of a queue, as the device sends it in a
 * contact request (AgentInvitation) to an address:
 *   simplex:/invitation#/?v=6-8&smp=<queue>&e2e=<v=3&x3dh=k1,k2>
 *   queue = smp://keyHash@host:port/senderId#/?v=1-4&dh=<key>&q=m&k=s
 *           [&srv=<onion>]
 * Keys and ids base64url with padding, both parameters query-escaped.
 * Returns the length, or -1 if it does not fit.
 */
int sl_format_invitation_uri(const char *host, const char *onion, uint16_t port,
                             const uint8_t *key_hash, size_t key_hash_len,
                             const uint8_t *snd_id, size_t snd_id_len,
                             const uint8_t dh_public[32],
                             const uint8_t e2e_key1[56], const uint8_t e2e_key2[56],
                             char *out, size_t cap);

/** The queue sender id of a NEW with link data: SHA3-384(corr_id)[0..24). */
void sl_sender_id(const uint8_t *corr_id, size_t len, uint8_t out[24]);

/** SHA3-256. */
void sl_sha3_256(const uint8_t *in, size_t len, uint8_t out[32]);

#endif /* SMP_SHORT_LINK_H */
