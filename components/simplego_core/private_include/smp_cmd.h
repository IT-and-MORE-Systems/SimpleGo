/**
 * SimpleGo - smp_cmd.h
 * SMP command encoders and response decoders that depend on the
 * negotiated SMP version. Pure functions: no I/O, no keys generated, no
 * logging, so they also build and run on a PC (tests/host).
 *
 * Copyright (C) 2026 Sascha Dämgen, IT & MORE Systems
 * SPDX-License-Identifier: AGPL-3.0
 */

#ifndef SMP_CMD_H
#define SMP_CMD_H

#include <stdint.h>
#include <stdbool.h>
#include <stddef.h>

/* SMP versions inside the device's range (15 to 23, smp_types.h) that
 * change what it sends or reads. At 15: NEW queueReqData, IDS queueMode
 * and linkId, SKEY, the sessionId signed but not on the wire. */
#define SMP_VERSION_SERVICE    16   /* hello clientService, service signature
                                     * after each authorisation, IDS serviceId,
                                     * SUB answered with SOK */
#define SMP_VERSION_NTF_CREDS  17   /* NEW ntfCreds, IDS serverNtfCreds */

#define SMP_SPKI_LEN    44          /* 12-byte X.509 header + 32-byte key */
#define SMP_QUEUE_ID_MAX 24
#define SMP_CORR_ID_LEN 24
#define SMP_MSG_ID_MAX  32          /* a relay's msgId: at least 24 bytes */

/* Largest message body of SEND (everything after "SEND F "). */
#define SMP_MAX_SEND_BODY 16048

/**
 * Body of a NEW command (what is signed after the sessionId):
 *   corrId entityId(empty) "NEW " rcvAuthKey rcvDhKey tail
 * tail: basicAuth '0' (none), subscribeMode 'S', queueReqData:
 *                '1' 'M' '0' (messaging queue without link data: the sender
 *                secures it with SKEY) or '0' (no mode: senders write to it
 *                without securing it, the contact address);
 * from v17 ntfCreds '0' (no notifier) follows.
 * corrId: 24 random bytes (a new one per command). Returns the body
 * length or -1 if it does not fit.
 */
int smp_cmd_new_body(uint8_t *out, size_t cap,
                     const uint8_t corr_id[SMP_CORR_ID_LEN],
                     const uint8_t rcv_auth_ed25519[32],
                     const uint8_t rcv_dh_x25519[32],
                     uint16_t version, bool snd_secure);

/* Link data of a NEW (a one-time invitation with a short link) */
typedef struct {
    const uint8_t *snd_id;       /* SHA3-384(corrId)[0..24): the relay checks it */
    uint8_t snd_id_len;
    const uint8_t *enc_fixed;    /* nonce || box, 2048 bytes */
    size_t enc_fixed_len;
    const uint8_t *enc_user;     /* nonce || box, 13824 bytes */
    size_t enc_user_len;
} smp_new_link_t;

/**
 * NEW as smp_cmd_new_body; with link (snd_secure only) the queueReqData is
 *   '1' 'M' '1' senderId encFixedData(Large) encUserData(Large)
 * and the relay answers IDS with the link id. link NULL: as
 * smp_cmd_new_body. Returns the body length or -1.
 */
int smp_cmd_new_body_link(uint8_t *out, size_t cap,
                          const uint8_t corr_id[SMP_CORR_ID_LEN],
                          const uint8_t rcv_auth_ed25519[32],
                          const uint8_t rcv_dh_x25519[32],
                          uint16_t version, bool snd_secure,
                          const smp_new_link_t *link);

/**
 * Body of LKEY (sender of a one-time short link secures the queue and
 * gets its link data): corrId entityId(linkId) "LKEY " senderAuthKey(SPKI).
 * The transmission must be signed with that key. Returns the length or -1.
 */
int smp_cmd_lkey_body(uint8_t *out, size_t cap,
                      const uint8_t corr_id[SMP_CORR_ID_LEN],
                      const uint8_t *link_id, uint8_t link_id_len,
                      const uint8_t sender_auth_ed25519[32]);

/**
 * Body of LGET (link data of a contact address; not signed):
 *   corrId entityId(linkId) "LGET". Returns the length or -1.
 */
int smp_cmd_lget_body(uint8_t *out, size_t cap,
                      const uint8_t corr_id[SMP_CORR_ID_LEN],
                      const uint8_t *link_id, uint8_t link_id_len);

/* LNK response: pointers into the parsed command */
typedef struct {
    uint8_t snd_id[SMP_QUEUE_ID_MAX];
    uint8_t snd_id_len;
    const uint8_t *enc_fixed;
    size_t enc_fixed_len;
    const uint8_t *enc_user;
    size_t enc_user_len;
} smp_lnk_t;

/**
 * Parse "LNK " senderId encFixedData(Large) encUserData(Large). Lengths are
 * checked; trailing bytes are ignored. Returns 0, or -1.
 */
int smp_cmd_parse_lnk(const uint8_t *cmd, int cmd_len, smp_lnk_t *out);

typedef struct {
    uint8_t rcv_id[SMP_QUEUE_ID_MAX];
    uint8_t rcv_id_len;
    uint8_t snd_id[SMP_QUEUE_ID_MAX];
    uint8_t snd_id_len;
    uint8_t srv_dh_public[32];   /* raw X25519 key from the SPKI */
    bool snd_secure;             /* the relay made the queue mode M */
    char queue_mode;             /* v15+: 'M', 'C' or 0 (none) */
    bool has_link_id;            /* v15+: a short-link id was returned */
    uint8_t link_id[SMP_QUEUE_ID_MAX];
    uint8_t link_id_len;
    bool has_service_id;         /* v16+: queue associated with a service */
    bool has_ntf_creds;          /* v17+: notifier credentials returned */
} smp_ids_t;

/**
 * Parse an IDS response. cmd/cmd_len is the command part of the
 * transmission (smp_response_command()), starting with "IDS ".
 *   v15:    "IDS " rcvId sndId srvDh queueMode linkId
 *   v16:    ... serviceId
 *   v17+:   ... serverNtfCreds
 * where queueMode = '0' | '1' ('M'|'C'), linkId and serviceId = '0' | '1'
 * shortString, serverNtfCreds = '0' | '1' notifierId srvNtfDh.
 * Every length is checked. Bytes after the fields of this version are
 * ignored. Returns 0, or -1 if malformed or not IDS.
 */
int smp_cmd_parse_ids(const uint8_t *cmd, int cmd_len, uint16_t version,
                      smp_ids_t *out);

/**
 * Body of SKEY (sender secures the queue):
 *   corrId(24) entityId(senderId) "SKEY " senderAuthKey
 * The key is the Ed25519 sender key as SPKI. The transmission must be
 * signed with that same key. Returns the length or -1.
 */
int smp_cmd_skey_body(uint8_t *out, size_t cap,
                      const uint8_t corr_id[SMP_CORR_ID_LEN],
                      const uint8_t *snd_id, uint8_t snd_id_len,
                      const uint8_t sender_auth_ed25519[32]);

/**
 * Head of a SEND body: corrId(24) entityId(senderId) "SEND " flags ' '
 * (notification flag 'T' or 'F'); the message follows as Tail. The
 * message must pass smp_cmd_send_fits(). Returns the length or -1.
 */
int smp_cmd_send_head(uint8_t *out, size_t cap,
                      const uint8_t corr_id[SMP_CORR_ID_LEN],
                      const uint8_t *snd_id, uint8_t snd_id_len,
                      bool notification);

/**
 * The signed bytes: smpEncode(sessionId) followed by the body,
 * i.e. [32][sessionId][body]. Returns the length or -1.
 */
int smp_cmd_authorized(uint8_t *out, size_t cap,
                       const uint8_t session_id[32],
                       const uint8_t *body, size_t body_len);

/**
 * A transmission: authorization (length-prefixed signature, or a single 0
 * for none) followed by the body; the sessionId is not sent.
 * sig may be NULL (sig_len 0). Returns the length or -1.
 * From v16 the wire form also carries the service signature; the block
 * writer adds it (smp_cmd_wire_transmission), so callers build this form.
 */
int smp_cmd_transmission(uint8_t *out, size_t cap,
                         const uint8_t *sig, uint8_t sig_len,
                         const uint8_t *body, size_t body_len);

/**
 * The transmission as it goes on the wire at this version. From v16 a
 * non-empty authorization is followed by the optional service signature;
 * a client that is not a service sends '0' (Nothing). An empty
 * authorization is followed by nothing. Below v16 the bytes are copied.
 * Returns the length or -1 (malformed authorization, does not fit).
 */
int smp_cmd_wire_transmission(uint8_t *out, size_t cap,
                              const uint8_t *trans, size_t trans_len,
                              uint16_t version);

/**
 * Client hello: smpVersion(2) keyHash(shortString) proxyServer 'F'
 * (end-user client), from v16 clientService '0' (not a service). No
 * clientKey: transport block encryption stays off. Returns the length
 * (36 or 37) or -1.
 */
int smp_cmd_client_hello(uint8_t *out, size_t cap, uint16_t version,
                         const uint8_t key_hash[32]);

/** true if a message body of this length fits one SEND. */
bool smp_cmd_send_fits(size_t msg_body_len);

/* Kind of a relay response or event (the command part of a transmission). */
typedef enum {
    SMP_RESP_UNKNOWN = 0,
    SMP_RESP_OK,        /* "OK" */
    SMP_RESP_SOK,       /* "SOK " serviceId: SUB accepted, v16+ */
    SMP_RESP_IDS,
    SMP_RESP_LNK,       /* link data, the answer to LKEY and LGET */
    SMP_RESP_MSG,
    SMP_RESP_END,       /* subscription moved to another connection */
    SMP_RESP_DELD,      /* the queue was deleted, v10+ */
    SMP_RESP_ERR,
    SMP_RESP_PONG,
} smp_resp_kind_t;

smp_resp_kind_t smp_cmd_resp_kind(const uint8_t *cmd, int cmd_len);

/** true for "OK" and for "SOK" with its serviceId (the reply to SUB). */
bool smp_cmd_is_ok(const uint8_t *cmd, int cmd_len);

typedef enum {
    SMP_ERR_OTHER = 0,
    SMP_ERR_AUTH,       /* no such queue, or not allowed */
    SMP_ERR_BLOCKED,    /* the queue was blocked by the relay operator */
    SMP_ERR_PROXY,      /* proxy error (the device never asks for one) */
    SMP_ERR_QUOTA,      /* the peer's queue is full */
} smp_err_kind_t;

typedef struct smp_err_s {
    smp_err_kind_t kind;
    char code[40];               /* printable start of the error (its type), for logs */
    bool blocked_spam;           /* BLOCKED reason=spam (else content) */
    bool has_ttl;                /* BLOCKED notice with a ttl (v18+) */
    int64_t ttl_s;               /* seconds the block lasts */
} smp_err_t;

/**
 * Parse "ERR " type. BLOCKED: "BLOCKED reason=spam|content" optionally
 * followed by ",notice={...}" with a "ttl" in seconds. Returns 0, or -1
 * if cmd is not an ERR.
 */
int smp_cmd_parse_err(const uint8_t *cmd, int cmd_len, smp_err_t *out);

/**
 * Private header of an SMP confirmation (ClientMessage): '_' (PHEmpty, the
 * sender already secured the queue with SKEY). The device does not send
 * PHConfirmation ('K' with a key for KEY). Returns 1 or -1.
 */
int smp_cmd_priv_header_empty(uint8_t *out, size_t cap);

/**
 * SMPQueueInfo of a reply queue, as sent in AgentConnInfoReply:
 *   clientVersion(2) smpServer(hosts port keyHash) senderId dhPublicKey
 *   [queueMode]
 * with client version 4, so queueMode is 'M' (sender can secure) or left
 * out (the sender must hand over its key; the recipient uses KEY).
 * onion: the relay's onion host, the second one of the address; NULL or ""
 * for an address with one host.
 * dh_x25519 is the E2E public key of this queue. Returns the length or -1.
 */
#define SMP_CLIENT_VERSION_QUEUE_INFO 4
int smp_cmd_queue_info(uint8_t *out, size_t cap,
                       const char *host, const char *onion, int port,
                       const uint8_t key_hash[32],
                       const uint8_t *snd_id, uint8_t snd_id_len,
                       const uint8_t dh_x25519[32], bool sender_can_secure);

/* The hosts of one relay address: its first host that is not an onion
 * address and its first onion address ("" if it lists none). Hosts of 64
 * bytes or more are skipped. Filled by smp_hosts_add(); the host the core
 * connects to is smp_host_choose() of the two. */
#define SMP_HOST_MAX 64
typedef struct {
    char clear[SMP_HOST_MAX];
    char onion[SMP_HOST_MAX];
} smp_hosts_t;

/** True if host (len bytes, not NUL-terminated) ends in ".onion", case
 *  ignored. */
bool smp_host_is_onion(const char *host, size_t len);

/** Note one host of an address in h (kept if it is the first of its kind). */
void smp_hosts_add(smp_hosts_t *h, const char *host, size_t len);

/** Note a comma-separated host list ("a.example,b.onion", as in a queue
 *  URI's authority or its "srv=" parameter). */
void smp_hosts_add_list(smp_hosts_t *h, const char *list, size_t len);

/**
 * The choice between the hosts of one address (own relay, a contact's
 * queues, links; smp_relay_host() in smp_presets.h adds the preset list
 * where the connection is opened): in TOR_STRICT the onion host if
 * the address lists one, else its other host; in DIRECT the host that is
 * not an onion address, never an onion one. clear and onion may be NULL or
 * "". A clear argument that is itself an onion name counts as the onion
 * host (records stored before Phone 18t kept one host only). NULL if no
 * host is usable in this mode.
 */
const char *smp_host_choose(const char *clear, const char *onion, bool tor_strict);

/** smp_host_choose() of h in the current mode (smp_onion_allowed()). */
const char *smp_hosts_use(const smp_hosts_t *h);

/**
 * The server of a decoded queue URI "smp://keyHash@host1,host2[:port]/id
 * #/?v=..&srv=host3,host4&...": the hosts of the authority and of its
 * "srv=" parameter (where the apps put the onion host) into *h, the port
 * (5223 if none) into *port. uri starts at "smp://". Returns 0, or -1 if
 * there is no authority or no host.
 */
int smp_uri_server(const char *uri, size_t len, smp_hosts_t *h, int *port);

/* SMPQueueInfo of the peer (AgentConnInfoReply 'D'). */
typedef struct {
    uint16_t client_version;
    char     host[64];              /* the host to use now (smp_hosts_use) */
    smp_hosts_t hosts;              /* every host kind the address lists */
    uint16_t port;                 /* 5223 if the server leaves it out */
    uint8_t  key_hash[32];
    uint8_t  snd_id[SMP_QUEUE_ID_MAX];
    uint8_t  snd_id_len;
    uint8_t  dh_public[32];         /* X25519 E2E key of the queue */
    char     mode;                  /* 'M' sender can secure, 'C' contact, 0 none */
} smp_queue_info_t;

/**
 * Parse an SMPQueueInfo (client version 2 or later):
 *   clientVersion(2) hosts(count, shortString each) port keyHash senderId
 *   dhPublicKey [queueMode 'M' | 'C' | sndSecure 'T' | 'F']
 * *used (may be NULL) is set to the bytes read. Returns 0 or -1.
 */
int smp_cmd_parse_queue_info(const uint8_t *p, size_t n, smp_queue_info_t *out,
                             size_t *used);

/**
 * true if the query of an SMP queue URI says the sender can secure the
 * queue: "q=m" (queue mode messaging). uri is the
 * decoded queue URI starting at "smp://"; only its query, up to the end
 * or the next nested "simplex:"/"smp://" link, is read.
 */
bool smp_uri_sender_can_secure(const char *uri, size_t len);

/**
 * Agent version of a connection link ("simplex:/invitation#/?v=2-8&smp=...",
 * decoded): the highest version both the link's range "v=a-b" (or "v=a")
 * and min_v..max_v contain. Only the link's own query is read, up to the
 * nested "smp=" queue. Returns 0 and *agreed, or -1 without overlap or
 * without a range.
 */
int smp_link_agent_version(const char *uri, size_t len, uint16_t min_v, uint16_t max_v,
                           uint16_t *agreed);

/**
 * Pause before the next attempt of a refused or failed relay connection:
 * 5 s, doubling, at most 5 minutes; a version refusal waits the longest
 * interval at once (the relay will not change its range soon).
 * prev_ms is the pause used before (0 for the first failure).
 */
#define SMP_RETRY_FIRST_MS   5000u
#define SMP_RETRY_MAX_MS   300000u
uint32_t smp_retry_next_ms(uint32_t prev_ms, bool version_refused);

/* Onion hosts (".onion"). DIRECT mode: never chosen; a server with only
 * onion hosts is refused, as before API version 1. TOR_STRICT: allowed, and
 * an onion host is preferred when a server lists one (no exit relay). Set
 * by the core's transport mode (sg_transport_core.c); false until then. */
void smp_set_onion_allowed(bool allowed);
bool smp_onion_allowed(void);

#endif /* SMP_CMD_H */
