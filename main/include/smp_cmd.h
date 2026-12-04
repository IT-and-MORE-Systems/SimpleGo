/**
 * SimpleGo - smp_cmd.h
 * SMP command encoders and response decoders that depend on the
 * negotiated SMP version. Pure functions: no I/O, no keys generated, no
 * logging, so they also build and run on a PC (tests/host).
 *
 * Copyright (c) 2025-2026 Sascha Dämgen, IT and More Systems
 * SPDX-License-Identifier: AGPL-3.0
 */

#ifndef SMP_CMD_H
#define SMP_CMD_H

#include <stdint.h>
#include <stdbool.h>
#include <stddef.h>

/* SMP versions that change what the device sends or reads. */
#define SMP_VERSION_AUTH_CMDS   7   /* sessionId signed, not on the wire */
#define SMP_VERSION_SND_SECURE  9   /* NEW and IDS carry sndSecure; SKEY */

#define SMP_SPKI_LEN    44          /* 12-byte X.509 header + 32-byte key */
#define SMP_QUEUE_ID_MAX 24
#define SMP_CORR_ID_LEN 24

/**
 * Body of a NEW command (what is signed after the sessionId):
 *   corrId entityId(empty) "NEW " rcvAuthKey rcvDhKey tail
 * tail below v9: subscribeMode 'S';
 * tail from v9:  basicAuth '0' (none), subscribeMode 'S', sndSecure 'T'/'F'.
 * sndSecure 'T' lets the sender secure the queue with SKEY (mode M);
 * 'F' at v9..14 creates a queue the server treats as a contact queue,
 * on which KEY and unauthorised SEND keep working.
 * corr_len may be 1..24. Returns the body length or -1 if it does not fit.
 */
int smp_cmd_new_body(uint8_t *out, size_t cap,
                     const uint8_t *corr_id, uint8_t corr_len,
                     const uint8_t rcv_auth_ed25519[32],
                     const uint8_t rcv_dh_x25519[32],
                     uint16_t version, bool snd_secure);

typedef struct {
    uint8_t rcv_id[SMP_QUEUE_ID_MAX];
    uint8_t rcv_id_len;
    uint8_t snd_id[SMP_QUEUE_ID_MAX];
    uint8_t snd_id_len;
    uint8_t srv_dh_public[32];   /* raw X25519 key from the SPKI */
    bool snd_secure;             /* v9+: the relay agreed to mode M */
} smp_ids_t;

/**
 * Parse an IDS response. cmd/cmd_len is the command part of the
 * transmission (smp_response_command()), starting with "IDS ".
 *   v7, v8: "IDS " rcvId sndId srvDh
 *   v9+:    "IDS " rcvId sndId srvDh sndSecure('T'/'F')
 * Every length is checked. Bytes after the fields of this version are
 * ignored. Returns 0, or -1 if malformed or not IDS.
 */
int smp_cmd_parse_ids(const uint8_t *cmd, int cmd_len, uint16_t version,
                      smp_ids_t *out);

/**
 * Body of SKEY (sender secures the queue, v9+):
 *   corrId(24) entityId(senderId) "SKEY " senderAuthKey
 * The key is the Ed25519 sender key as SPKI. The transmission must be
 * signed with that same key. Returns the length or -1.
 */
int smp_cmd_skey_body(uint8_t *out, size_t cap,
                      const uint8_t corr_id[SMP_CORR_ID_LEN],
                      const uint8_t *snd_id, uint8_t snd_id_len,
                      const uint8_t sender_auth_ed25519[32]);

/**
 * Head of a SEND body: corrId entityId(senderId) "SEND " flags ' '
 * (notification flag 'T' or 'F'); the message follows as Tail.
 * Returns the length or -1.
 */
int smp_cmd_send_head(uint8_t *out, size_t cap,
                      const uint8_t *corr_id, uint8_t corr_len,
                      const uint8_t *snd_id, uint8_t snd_id_len,
                      bool notification);

/**
 * The signed bytes from v7: smpEncode(sessionId) followed by the body,
 * i.e. [32][sessionId][body]. Returns the length or -1.
 */
int smp_cmd_authorized(uint8_t *out, size_t cap,
                       const uint8_t session_id[32],
                       const uint8_t *body, size_t body_len);

/**
 * A transmission from v7: authorization (length-prefixed signature, or a
 * single 0 for none) followed by the body; the sessionId is not sent.
 * sig may be NULL (sig_len 0). Returns the length or -1.
 */
int smp_cmd_transmission(uint8_t *out, size_t cap,
                         const uint8_t *sig, uint8_t sig_len,
                         const uint8_t *body, size_t body_len);

/**
 * Private header of an SMP confirmation (ClientMessage):
 *   key given:   'K' length senderAuthKey   (PHConfirmation: the recipient
 *                must secure the queue with KEY)
 *   key NULL:    '_'                         (PHEmpty: the sender already
 *                secured the queue with SKEY)
 * Returns the length or -1.
 */
int smp_cmd_priv_header(uint8_t *out, size_t cap,
                        const uint8_t *sender_auth_ed25519);

/**
 * SMPQueueInfo of a reply queue, as sent in AgentConnInfoReply:
 *   clientVersion(2) smpServer(hosts port keyHash) senderId dhPublicKey
 *   [queueMode]
 * with client version 4, so queueMode is 'M' (sender can secure) or left
 * out (the sender must hand over its key; the recipient uses KEY).
 * dh_x25519 is the E2E public key of this queue. Returns the length or -1.
 */
#define SMP_CLIENT_VERSION_QUEUE_INFO 4
int smp_cmd_queue_info(uint8_t *out, size_t cap,
                       const char *host, int port, const uint8_t key_hash[32],
                       const uint8_t *snd_id, uint8_t snd_id_len,
                       const uint8_t dh_x25519[32], bool sender_can_secure);

/**
 * true if the query of an SMP queue URI says the sender can secure the
 * queue: "q=m" (current) or "k=s" (sndSecure, SMP 9 links). uri is the
 * decoded queue URI starting at "smp://"; only its query, up to the end
 * or the next nested "simplex:"/"smp://" link, is read.
 */
bool smp_uri_sender_can_secure(const char *uri, size_t len);

/**
 * Pause before the next attempt of a refused or failed relay connection:
 * 5 s, doubling, at most 5 minutes; a version refusal waits the longest
 * interval at once (the relay will not change its range soon).
 * prev_ms is the pause used before (0 for the first failure).
 */
#define SMP_RETRY_FIRST_MS   5000u
#define SMP_RETRY_MAX_MS   300000u
uint32_t smp_retry_next_ms(uint32_t prev_ms, bool version_refused);

#endif /* SMP_CMD_H */
