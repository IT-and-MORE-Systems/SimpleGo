/**
 * SimpleGo - sg_transport.h
 * Byte-stream transport between the SimpleX core and the network
 *
 * API VERSION 1, frozen 2026-12-05 (proposal 2 of SimpleGo Engineering
 * Communication #004, approved by Sascha). Declarations only: the core
 * implements them in the messenger-side transport milestone. Any change
 * needs a new version number.
 *
 * The core opens one stream per relay connection and runs TLS 1.3 to the
 * SMP relay inside it (wolfSSL, ALPN "smp/1", CA pinned by keyHash, SMP
 * sessionId bound to tls-unique). The transport only carries bytes: it
 * never sees SMP, never terminates TLS and never resolves names for the
 * core. Two implementations are planned:
 *   - direct: lwIP TCP, built into the core (today's behaviour);
 *   - Tor:    components/simplego_tor, registered by the device.
 *
 * Dependency direction: simplego_tor may include this header and the
 * other public headers of simplego_core (sg_entropy.h, sg_storage.h,
 * sg_time.h). simplego_core never depends on simplego_tor; the device wires
 * them together (devices/<board>/app/).
 *
 * Lifecycle (C3): the device layer owns the transport lifecycle (init,
 * start, stop, network-state notification; the Tor component defines those
 * functions itself). The core only uses the sg_transport_t table and
 * reports mode changes to the device through
 * sg_platform_t.transport_mode_changed (see the end of this header).
 *
 * ---------------------------------------------------------------------------
 * Semantics (binding for every implementation)
 * ---------------------------------------------------------------------------
 *
 * Results
 *   Functions return a value >= 0 on success (bytes for read and write) or a
 *   negative sg_stream_result_t. A result never mixes data and error.
 *
 * Partial operations
 *   read() returns as soon as at least one byte is available, up to len.
 *   write() may accept fewer than len bytes and returns the number accepted;
 *   the caller writes the rest. Both are normal, not errors.
 *
 * Zero length
 *   read() or write() with len == 0 returns 0 at once and has no effect on
 *   the stream. 0 is returned in no other case: "nothing arrived" is
 *   SG_STREAM_TIMEOUT, end of stream is SG_STREAM_CLOSED.
 *
 * Timeouts and deadlines
 *   timeout_ms is relative and measured on the monotonic clock
 *   (esp_timer_get_time()), never on time(). 0 means poll: return data that
 *   is already there or SG_STREAM_TIMEOUT. The maximum is
 *   SG_STREAM_TIMEOUT_MAX_MS; there is no "wait forever". A timeout never
 *   closes the stream and never loses or reorders bytes: the next read()
 *   continues where the last one stopped.
 *
 * Arguments
 *   host and opts only need to be valid during the open() call; the
 *   transport copies what it keeps. buf only during read() or write().
 *
 * Ownership and lifetime
 *   open() creates the stream; *out belongs to the caller until close().
 *   close() frees it; the pointer is invalid afterwards. close(NULL) is a
 *   no-op. The transport may end a stream on its own (circuit lost, mode
 *   change): the stream stays allocated, every later read() and write()
 *   returns SG_STREAM_CLOSED (orderly end) or SG_STREAM_ERR_IO (failure),
 *   and the owner still calls close(). Data that arrived before the end is
 *   delivered first: read() returns buffered bytes, then the end result.
 *
 * Ownership transfer
 *   A stream may move between tasks (the core opens the main connection on
 *   its app task and hands it to its network task). The old owner stops
 *   calling the stream, then passes the pointer through a FreeRTOS queue,
 *   task notification or semaphore (which orders memory); only then does
 *   the new owner use it. The transport keeps no per-task state.
 *
 * Concurrency
 *   One stream has one owner task at a time. read(), write() and close() on
 *   the same stream are never called concurrently. Different streams may be
 *   used from different tasks at the same time. shutdown() is the only call
 *   that another task may make on a stream while the owner uses it.
 *
 * shutdown() and close() (C2)
 *   shutdown() and the owner's close() may run at the same time on the same
 *   stream: close() waits until a shutdown() in progress on that stream has
 *   returned before it frees anything. shutdown() must not be called after
 *   close() has returned. The core guarantees that with its stream registry:
 *   every open stream is in a table guarded by a mutex; shutdown() is only
 *   called on registered streams, under that mutex, and the owner removes
 *   the stream from the table under the same mutex before close().
 *
 * Cancellation (C2)
 *   shutdown() makes a pending read() or write() on that stream return
 *   SG_STREAM_CLOSED within SG_STREAM_CANCEL_MAX_MS, and every later call
 *   too. It does not free the stream. It is idempotent.
 *   cancel_opens() only requests: it returns at once, and every open() in
 *   progress returns SG_STREAM_CANCELLED within SG_STREAM_CANCEL_MAX_MS.
 *   An open() that completes after cancel_opens() was called returns
 *   SG_STREAM_CANCELLED too and leaves nothing open, never SG_STREAM_OK.
 *   cancel_opens() affects only opens that started before it; later opens
 *   are normal.
 *
 * Mode changes and stale streams (C2)
 *   The core keeps a transport epoch, incremented by every mode change. A
 *   mode change: (1) increments the epoch and blocks new opens, (2) calls
 *   cancel_opens() and shutdown() on every registered stream of the old
 *   transport, (3) waits until every old open has returned and every old
 *   stream is closed by its owner, (4) tells the device
 *   (transport_mode_changed), (5) allows opens through the new transport.
 *   Each open records the epoch it started in; a stream whose epoch is not
 *   the current one when open() returns is closed at once and treated as
 *   SG_STREAM_CANCELLED. After step 5 the core never uses a stream of a
 *   previous epoch.
 *
 * Names
 *   host is passed exactly as stored in the relay address: a DNS name, a
 *   v3 onion name (56 base32 characters + ".onion") or an IPv4 literal.
 *   The core never resolves names. The direct transport resolves DNS names
 *   itself and refuses onion names (SG_STREAM_ERR_UNREACHABLE); the Tor
 *   transport resolves through Tor only.
 *
 * Isolation (C5)
 *   Guarantee, stated narrowly: streams whose isolation tuples are not
 *   equal (sg_stream_isolation_equal) never share a Tor circuit. Equal
 *   tuples may share one. Nothing more is promised: this is not protection
 *   against every form of traffic correlation (timing, volume, a relay
 *   that sees both ends). The direct transport ignores isolation.
 *   Tuples are set up with sg_stream_isolation_init() and compared field by
 *   field with sg_stream_isolation_equal(), never with memcmp() of the
 *   struct (padding bytes are unspecified). A contact slot that is deleted
 *   and reused gets a new slot_generation, so a new contact in an old slot
 *   never shares a circuit with the old contact; streams of a deleted
 *   contact are closed when it is deleted.
 *
 * Modes and fallback
 *   The core holds the mode (sg_transport_mode_t, stored in NVS). In
 *   SG_TRANSPORT_TOR_STRICT every open() goes to the registered Tor
 *   transport; if none is registered or it is not ready, open() fails with
 *   SG_STREAM_NOT_READY. There is never a fallback to direct, neither
 *   automatic nor after errors.
 *
 * Mapping to wolfSSL custom I/O (core side, for the tests)
 *   read/write > 0 -> that count; SG_STREAM_TIMEOUT -> WANT_READ/WANT_WRITE;
 *   SG_STREAM_CLOSED -> CONN_CLOSE (read) or CONN_RST (write);
 *   any other negative -> GENERAL (the connection is closed and reconnected).
 *
 * ---------------------------------------------------------------------------
 * Copyright (C) 2026 Sascha Dämgen, IT & MORE Systems
 * SPDX-License-Identifier: AGPL-3.0
 */
#ifndef SG_TRANSPORT_H
#define SG_TRANSPORT_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define SG_TRANSPORT_API_VERSION   1
#define SG_STREAM_TIMEOUT_MAX_MS   120000u   /* longest allowed single wait */
#define SG_STREAM_CANCEL_MAX_MS    500u      /* shutdown() unblocks within this */
#define SG_RELAY_ID_LEN            32        /* SMP keyHash: SHA-256 of the relay CA */

typedef struct sg_stream sg_stream_t;        /* opaque, owned by the transport */

typedef enum {
    SG_STREAM_OK              =   0,
    SG_STREAM_TIMEOUT         =  -1,  /* read/write/open: deadline passed, stream intact (open: none) */
    SG_STREAM_CLOSED          =  -2,  /* orderly end or shutdown(); no more data */
    SG_STREAM_ERR_IO          =  -3,  /* connection failed or broken */
    SG_STREAM_ERR_RESOLVE     =  -4,  /* name could not be resolved */
    SG_STREAM_ERR_REFUSED     =  -5,  /* destination or exit refused the connection */
    SG_STREAM_ERR_UNREACHABLE =  -6,  /* no route: onion service not found, onion name on direct */
    SG_STREAM_NOT_READY       =  -7,  /* transport not usable now (no network, Tor not bootstrapped, none registered) */
    SG_STREAM_CANCELLED       =  -8,  /* open() cancelled by cancel_opens() */
    SG_STREAM_ERR_NOMEM       =  -9,
    SG_STREAM_ERR_ARG         = -10,
    SG_STREAM_ERR_INTERNAL    = -11,  /* bug or broken invariant in the transport */
} sg_stream_result_t;

/* Why the core opens a connection. Part of the isolation tuple: the relay
 * must not be able to link a user's receiving connection, the connections
 * it uses to send to different contacts, and queue rotation. */
typedef enum {
    SG_PURPOSE_MAIN     = 0,  /* home relay: receive, subscribe, create queues */
    SG_PURPOSE_PEER     = 1,  /* a contact's relay: send, join links, LGET */
    SG_PURPOSE_ROTATION = 2,  /* second connection during queue rotation */
    SG_PURPOSE_PROBE    = 3,  /* reachability check from the UI */
} sg_stream_purpose_t;

typedef struct {
    uint8_t             relay_id[SG_RELAY_ID_LEN]; /* canonical relay identity (keyHash); all hosts of one relay share it */
    sg_stream_purpose_t purpose;
    int16_t             peer_slot;                 /* SG_PURPOSE_PEER: contact slot, else -1 */
    uint32_t            slot_generation;           /* SG_PURPOSE_PEER: bumped when the slot is reused, else 0 */
} sg_stream_isolation_t;

/** Set every field: relay_id copied, peer_slot -1 and generation 0 unless
 *  purpose is SG_PURPOSE_PEER. */
static inline void sg_stream_isolation_init(sg_stream_isolation_t *iso,
                                            const uint8_t relay_id[SG_RELAY_ID_LEN],
                                            sg_stream_purpose_t purpose,
                                            int16_t peer_slot, uint32_t slot_generation)
{
    for (int i = 0; i < SG_RELAY_ID_LEN; i++) iso->relay_id[i] = relay_id[i];
    iso->purpose = purpose;
    iso->peer_slot = (purpose == SG_PURPOSE_PEER) ? peer_slot : (int16_t)-1;
    iso->slot_generation = (purpose == SG_PURPOSE_PEER) ? slot_generation : 0u;
}

/** Field-by-field comparison (not constant time; relay_id is not secret). */
static inline bool sg_stream_isolation_equal(const sg_stream_isolation_t *a,
                                             const sg_stream_isolation_t *b)
{
    for (int i = 0; i < SG_RELAY_ID_LEN; i++) {
        if (a->relay_id[i] != b->relay_id[i]) return false;
    }
    return a->purpose == b->purpose && a->peer_slot == b->peer_slot &&
           a->slot_generation == b->slot_generation;
}

typedef struct {
    sg_stream_isolation_t isolation;
    uint32_t              connect_timeout_ms;      /* <= SG_STREAM_TIMEOUT_MAX_MS */
} sg_stream_opts_t;

typedef enum {
    SG_TRANSPORT_STATE_OFF = 0,       /* not started */
    SG_TRANSPORT_STATE_WAITING_NETWORK,
    SG_TRANSPORT_STATE_WAITING_TIME,  /* Tor: no clock trusted enough for the consensus (sg_time.h) */
    SG_TRANSPORT_STATE_STARTING,      /* Tor: bootstrapping, see progress */
    SG_TRANSPORT_STATE_READY,
    SG_TRANSPORT_STATE_FAILED,        /* needs user action or a restart, see detail */
} sg_transport_state_t;

typedef struct {
    sg_transport_state_t state;
    uint8_t              progress;    /* 0..100 while STARTING */
    char                 detail[64];  /* short English text for logs and the UI, no secrets, no addresses */
} sg_transport_status_t;

typedef struct {
    uint32_t api_version;             /* SG_TRANSPORT_API_VERSION */
    const char *name;                 /* "direct", "tor" */

    /** Open a byte stream to host:port. Blocks at most
     *  opts->connect_timeout_ms. On success returns SG_STREAM_OK and sets
     *  *out; otherwise *out is NULL. */
    int  (*open)(const char *host, uint16_t port, const sg_stream_opts_t *opts,
                 sg_stream_t **out);

    /** Read up to len bytes: > 0 bytes, or a negative result. */
    int  (*read)(sg_stream_t *s, uint8_t *buf, size_t len, uint32_t timeout_ms);

    /** Write up to len bytes: > 0 bytes accepted, or a negative result. */
    int  (*write)(sg_stream_t *s, const uint8_t *buf, size_t len, uint32_t timeout_ms);

    /** Unblock and end the stream from any task. Does not free it. */
    void (*shutdown)(sg_stream_t *s);

    /** Free the stream (owner only). NULL is fine. */
    void (*close)(sg_stream_t *s);

    /** Request cancellation of every open() in progress (any task).
     *  Returns at once; see "Cancellation". */
    void (*cancel_opens)(void);

    /** Current state; cheap, any task. */
    void (*status)(sg_transport_status_t *out);
} sg_transport_t;

typedef enum {
    SG_TRANSPORT_DIRECT     = 0,
    SG_TRANSPORT_TOR_STRICT = 1,
} sg_transport_mode_t;

/*============================================================================
 * Implemented by the core
 *==========================================================================*/

/** Register the Tor transport (the direct one is built in). The table is
 *  used, not copied: keep it static. Call before simplego_core_init(). */
int simplego_core_register_tor_transport(const sg_transport_t *tor);

/** Switch the mode (stored in NVS) as described under "Mode changes".
 *  Blocks until step 5 or until timeout_ms; returns 0, or SG_STREAM_TIMEOUT
 *  if old streams were not closed in time (the switch then completes in
 *  the background and no new opens run until it has). Not from the
 *  network task. */
int simplego_core_set_transport_mode(sg_transport_mode_t mode, uint32_t timeout_ms);

sg_transport_mode_t simplego_core_transport_mode(void);

/** The transport of the current mode, or NULL in TOR_STRICT without a
 *  registered Tor transport (every open fails with SG_STREAM_NOT_READY). */
const sg_transport_t *simplego_core_transport(void);

/*============================================================================
 * Implemented by the device (new member of sg_platform_t, C3)
 *==========================================================================*/

/* sg_platform.h gains:
 *
 *   void (*transport_mode_changed)(sg_transport_mode_t mode);
 *
 * Called by the core at step 4 of a mode change and once after
 * simplego_core_init() with the stored mode. The device starts or stops the
 * Tor component accordingly. Runs on the task that changed the mode; it
 * must not block for long (start Tor asynchronously, report progress
 * through status()). NULL: the device has no Tor (the T-Deck). */

#ifdef __cplusplus
}
#endif

#endif /* SG_TRANSPORT_H */
