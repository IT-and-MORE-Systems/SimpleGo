/* Phone 19d, v2 since Phone 19g, updated in Phone 19z5: a copy of the Native Tor chat's
 * status interface, from arti-esp32p4 at 74cad205 (archive 0.150.0,
 * components/simplego_tor/include/simplego_tor_status.h), unchanged below this comment.
 * Builds without the Tor component need it (the component's own header
 * is the same file); keep both in step. */
/**
 * simplego_tor_status.h - what Tor does, for the device's screens (#096)
 *
 * Separate from the frozen transport API v1 (sg_transport.h,
 * simplego_tor.h), which is unchanged. A data source for status screens:
 * the phases from power on to ready, the state afterwards, and a snapshot
 * in two classes. No UI.
 *
 * Classes
 *   PUBLIC    may be shown on a locked device: phase, progress, readiness,
 *             TOR_STRICT, leak counters, exit path state.
 *   UNLOCKED  for an unlocked device only: counts and ages, all rounded
 *             (see each field).
 *   NEVER     there is no field and no getter for guard or relay
 *             identities, fingerprints, addresses or countries, onion
 *             addresses, server names, keys, or exact timestamps of
 *             activity. test/test_status_header.py fails if a field or a
 *             function is added without updating its allow list, if a name
 *             looks like one of these, or if a struct's size changes;
 *             sg_tor_status.c checks the sizes and offsets at build time.
 *
 * Progress is Arti's own bootstrap status (BootstrapStatus::as_frac,
 * rounded): 0 until the clock is accepted (Arti does not start before),
 * 100 only when Arti is ready for traffic.
 *
 * Versions (#105): v1 (SG_TOR_STATUS_VERSION 1, simplego_tor_status_public)
 * is unchanged, field for field. v2 (sg_tor_status_public_v2_t, getter
 * simplego_tor_status_public_v2) is v1 with an estimated time to READY
 * appended; its version field is 2. A device built against v1 keeps working.
 *
 * Cost: both getters copy a few counters under a short lock; polling at
 * 10 Hz is fine. Phase changes are detected by a small task every 100 ms;
 * the callback runs on that task and must return quickly.
 *
 * Built with the Tor client of the Arti laboratory (#096; the #105 package).
 *
 * Copyright (C) 2026 Sascha Dämgen, IT & MORE Systems
 * SPDX-License-Identifier: AGPL-3.0
 */
#ifndef SIMPLEGO_TOR_STATUS_H
#define SIMPLEGO_TOR_STATUS_H

#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define SG_TOR_STATUS_VERSION 1

/** Where the device is between power on and ready, and afterwards. The
 *  boot phases are listed in the order a warm start passes them; a phase
 *  that has nothing to do is skipped. */
typedef enum {
    SG_TOR_PHASE_OFF = 0,          /* Tor not started (or stopped) */
    /* network wait */
    SG_TOR_PHASE_NET_LINK,         /* no link (cable, PHY) */
    SG_TOR_PHASE_NET_DHCP,         /* link up, waiting for an address */
    /* guards: the durable state */
    SG_TOR_PHASE_GUARDS_LOAD,      /* reading the Guard state and the stored directory from flash */
    /* clock: authenticated relays tell the time (UNLOCKED: heard, agreeing) */
    SG_TOR_PHASE_CLOCK,
    /* guards: Arti connects to its Guards (after the clock) */
    SG_TOR_PHASE_GUARDS_CONNECT,
    /* directory (UNLOCKED: done and total of the phase) */
    SG_TOR_PHASE_DIR_STORED,       /* a stored copy was found and is being loaded (UNLOCKED: its age) */
    SG_TOR_PHASE_DIR_CONSENSUS,    /* fetching a consensus */
    SG_TOR_PHASE_DIR_CERTS,        /* fetching authority certificates */
    SG_TOR_PHASE_DIR_MICRODESCS,   /* fetching microdescriptors */
    SG_TOR_PHASE_FIRST_CIRCUIT,    /* directory usable, the first circuit is being built */
    SG_TOR_PHASE_RELAY_CONNECT,    /* Tor ready, the messenger's relay is being reached */
    SG_TOR_PHASE_READY,            /* Tor ready and the messenger's relay online */
    /* background states (after the first READY) */
    SG_TOR_PHASE_DIR_UPDATE,       /* ready, a newer directory is being fetched */
    SG_TOR_PHASE_LINK_LOST,        /* the link or the address went away */
    SG_TOR_PHASE_RECONNECTING,     /* Tor ready, the messenger's relay is being reached again */
    SG_TOR_PHASE_BLOCKED,          /* cannot go on by itself; see blocked */
    SG_TOR_PHASE_COUNT
} sg_tor_phase_t;

typedef enum {
    SG_TOR_BLOCKED_NONE = 0,
    SG_TOR_BLOCKED_CLOCK_UNTRUSTED,   /* too few or disagreeing relays, or the clock left the consensus window */
    SG_TOR_BLOCKED_DIR_EXPIRED,       /* no consensus valid for the clock */
    SG_TOR_BLOCKED_GUARD_UNREACHABLE, /* Arti cannot reach the Tor network */
    SG_TOR_BLOCKED_NO_NETWORK,        /* Arti sees no network although the address is up */
    SG_TOR_BLOCKED_FAILED,            /* the Tor service stopped with an error */
    SG_TOR_BLOCKED_MEMORY,            /* #103: the start exceeded its memory ceiling (sgtor_set_start_ceiling) */
} sg_tor_blocked_t;

typedef enum {
    SG_TOR_EXIT_ON = 0,        /* exits allowed (within the lab budget) */
    SG_TOR_EXIT_OFF_BUILD,     /* off by the image (onion only) */
    SG_TOR_EXIT_OFF_STALL,     /* switched off after exit handshakes stalled */
    SG_TOR_EXIT_OFF_ASKED,     /* switched off on request */
} sg_tor_exit_t;

typedef enum {
    SG_TOR_LINK_NONE = 0,
    SG_TOR_LINK_ETHERNET,
    SG_TOR_LINK_WIFI,
} sg_tor_link_t;

/** PUBLIC: may be shown on a locked device. */
typedef struct {
    uint16_t version;          /* SG_TOR_STATUS_VERSION */
    uint8_t  phase;            /* sg_tor_phase_t */
    uint8_t  progress;         /* 0..100, Arti's bootstrap status */
    uint8_t  blocked;          /* sg_tor_blocked_t, NONE unless phase is BLOCKED */
    uint8_t  exit_path;        /* sg_tor_exit_t */
    bool     tor_ready;        /* streams can open */
    bool     tor_only;         /* the core is in TOR_STRICT */
    uint32_t leak_direct_tcp;  /* TCP connects of the IP stack not made by Tor */
    uint32_t leak_dns;         /* DNS lookups tried (all are refused) */
    uint32_t leak_udp;         /* UDP datagrams other than DHCP */
} sg_tor_status_public_t;

/** #105: how an estimate was made. */
typedef enum {
    SG_TOR_ETA_NONE = 0,       /* no estimate (eta_s is SG_TOR_ETA_UNKNOWN) */
    SG_TOR_ETA_WARM,           /* from the measured phase times of warm starts */
    SG_TOR_ETA_COLD,           /* from the measured phase times of cold starts */
    SG_TOR_ETA_PROGRESS,       /* #133: the phase's rest from its progress so far
                                * (simplego_tor_status_eta only; v2 keeps WARM or COLD) */
} sg_tor_eta_basis_t;

/** #105: eta_s when there is no estimate: Tor off, waiting for the network
 *  or the link, blocked, or a phase without measured times. */
#define SG_TOR_ETA_UNKNOWN 0xFFFF
#define SG_TOR_STATUS_PUBLIC_V2_VERSION 2

/** PUBLIC, v2 (#105): the v1 fields in the same places, then the estimate.
 *  May be shown on a locked device. The estimate comes from the medians of
 *  measured starts on the desk board (seconds from entering each phase to
 *  READY, warm and cold; sg_tor_status.c names the runs), minus the time
 *  already spent in the current phase, and never below the next phase's
 *  measured remainder. 0 at READY. */
typedef struct {
    uint16_t version;          /* SG_TOR_STATUS_PUBLIC_V2_VERSION */
    uint8_t  phase;            /* sg_tor_phase_t */
    uint8_t  progress;         /* 0..100, Arti's bootstrap status */
    uint8_t  blocked;          /* sg_tor_blocked_t, NONE unless phase is BLOCKED */
    uint8_t  exit_path;        /* sg_tor_exit_t */
    bool     tor_ready;        /* streams can open */
    bool     tor_only;         /* the core is in TOR_STRICT */
    uint32_t leak_direct_tcp;  /* TCP connects of the IP stack not made by Tor */
    uint32_t leak_dns;         /* DNS lookups tried (all are refused) */
    uint32_t leak_udp;         /* UDP datagrams other than DHCP */
    uint16_t eta_s;            /* estimated seconds to READY, or SG_TOR_ETA_UNKNOWN */
    uint8_t  eta_basis;        /* sg_tor_eta_basis_t */
    uint8_t  reserved;         /* 0 */
} sg_tor_status_public_v2_t;

/** UNLOCKED: an unlocked device only. Not known yet: 0xFF (8 bit),
 *  0xFFFF (16 bit), -1 (dir_age_min). */
typedef struct {
    uint8_t  clock_relays_heard;   /* authenticated relays that told the time */
    uint8_t  clock_relays_agree;   /* of them, within 30 s of the median */
    uint16_t clock_spread_ds;      /* their spread, in 0.1 s */
    int16_t  dir_age_min;          /* consensus age (now minus valid-after), rounded to 5 min */
    uint16_t dir_relays;           /* relays in the directory, rounded to 100 */
    uint16_t phase_done;           /* DIR_CERTS: certificates, exact; DIR_MICRODESCS: */
    uint16_t phase_total;          /*   microdescriptors, rounded to 100; else 0 */
    uint8_t  dir_update_pct;       /* DIR_UPDATE: microdescriptors of the new directory, 0..100 */
    uint8_t  guards_usable;        /* primary Guards Arti would use now */
    uint16_t circuits_open;        /* Arti's open general circuits */
    uint16_t onion_streams;        /* open streams to onion services */
    uint8_t  link_type;            /* sg_tor_link_t */
    uint8_t  reserved;             /* 0 */
    uint16_t reconnects;           /* READY left for RECONNECTING or LINK_LOST, since boot; #105: not
                                    * the RECONNECTING after the user's own new circuits */
    uint16_t tor_heap_half_mb;     /* Tor's heap, in 0.5 MB, rounded */
    uint32_t uptime_min;           /* since boot, whole minutes */
} sg_tor_status_unlocked_t;

#define SG_TOR_STATUS_UNLOCKED_V2_VERSION 2

/** UNLOCKED, v2 (#105): the v1 fields in the same places, then two fields
 *  from Arti's configuration as it runs. An unlocked device only. Not known
 *  yet: 0xFF. */
typedef struct {
    uint8_t  clock_relays_heard;   /* as v1 */
    uint8_t  clock_relays_agree;
    uint16_t clock_spread_ds;
    int16_t  dir_age_min;
    uint16_t dir_relays;
    uint16_t phase_done;
    uint16_t phase_total;
    uint8_t  dir_update_pct;
    uint8_t  guards_usable;        /* primary Guards Arti would use now ("2 of 3": the 2) */
    uint16_t circuits_open;
    uint16_t onion_streams;
    uint8_t  link_type;
    uint8_t  reserved;
    uint16_t reconnects;           /* not counting the user's own new circuits (sgtor_new_circuits) */
    uint16_t tor_heap_half_mb;
    uint32_t uptime_min;
    uint8_t  vanguards_mode;       /* 0 off, 1 lite, 2 full */
    uint8_t  guards_primary;       /* primary Guards Arti keeps ("2 of 3": the 3) */
    uint16_t version;              /* SG_TOR_STATUS_UNLOCKED_V2_VERSION */
} sg_tor_status_unlocked_v2_t;

typedef void (*sg_tor_phase_cb_t)(sg_tor_phase_t phase, void *ctx);

/** The device's IP stack counters, for the leak counters: TCP connects to a
 *  target Tor did not connect to, DNS lookups tried, UDP datagrams other
 *  than DHCP. */
typedef void (*sg_tor_net_counts_fn)(uint32_t *tcp_connects, uint32_t *dns, uint32_t *udp_other);

/** Start the phase task (once, after simplego_tor_init). 0 or -1. */
int simplego_tor_status_init(void);

/** Fill the PUBLIC snapshot. Any task; cheap. */
void simplego_tor_status_public(sg_tor_status_public_t *out);

/** #105: fill the PUBLIC snapshot, v2 (with the estimate). Any task; cheap. */
void simplego_tor_status_public_v2(sg_tor_status_public_v2_t *out);

/** #133: the estimate to READY with its basis and an "uncertain" flag. PUBLIC
 *  (may be shown on a locked device). eta_s is the same value as v2's, which
 *  since #133 is revised inside a phase from real progress: the consensus's
 *  kilobytes received against its expected size, certificates and
 *  microdescriptors fetched against needed; once a phase runs past its
 *  measured time without progress figures the estimate grows with the
 *  overrun. It never stands still while the phase goes on. uncertain = 1:
 *  past the measured time, or from an early rate (under 20 % progress): a
 *  display should say "about" or show no number. */
#define SG_TOR_ETA_VERSION 1
typedef struct {
    uint16_t version;          /* SG_TOR_ETA_VERSION */
    uint8_t  phase;            /* sg_tor_phase_t */
    uint8_t  eta_basis;        /* sg_tor_eta_basis_t (PROGRESS when revised from progress) */
    uint16_t eta_s;            /* seconds to READY, or SG_TOR_ETA_UNKNOWN */
    uint8_t  uncertain;        /* 1: the estimate is rough (see above) */
    uint8_t  reserved;         /* 0 */
    uint16_t phase_permille;   /* the phase's progress, 0..1000, or 0xFFFF: none */
    uint16_t reserved2;        /* 0 */
} sg_tor_eta_t;
void simplego_tor_status_eta(sg_tor_eta_t *out);

/** Fill the UNLOCKED snapshot. Any task; cheap. The caller decides that
 *  the device is unlocked. */
void simplego_tor_status_unlocked(sg_tor_status_unlocked_t *out);

/** #105: fill the UNLOCKED snapshot, v2. Any task; cheap. The caller decides
 *  that the device is unlocked. */
void simplego_tor_status_unlocked_v2(sg_tor_status_unlocked_v2_t *out);

/** One callback for phase changes (NULL removes it). With
 * CONFIG_SIMPLEGO_TOR_STATUS_STACK_PSRAM (default off) it runs on a PSRAM stack and
 * must not write flash or NVS. */
void simplego_tor_status_set_callback(sg_tor_phase_cb_t cb, void *ctx);

/** The device reports its link (PHY, cable) and its type. The address
 *  comes with simplego_tor_network_changed() (simplego_tor.h). */
void simplego_tor_status_link(bool up, sg_tor_link_t type);

/** The device's IP stack counters (once; NULL: the leak counters stay 0). */
void simplego_tor_status_set_net_counts(sg_tor_net_counts_fn fn);

/** A short English name of a phase, for logs ("clock", "dir_microdescs"). */
const char *simplego_tor_phase_name(sg_tor_phase_t phase);

#ifdef __cplusplus
}
#endif

#endif /* SIMPLEGO_TOR_STATUS_H */
