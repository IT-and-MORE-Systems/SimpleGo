/**
 * SimpleGo - p4_broker.h
 * Phone 19w: the memory broker of the P4.
 *
 * Large holders that can be made again (the chat backgrounds, the bubble
 * cache, the bubble pictures' places, the emoji blocks) register here with
 * a release and a rebuild. Someone who needs memory (Tor's start, its
 * directory refresh, a new identity, an allocation of Tor's that found no
 * room) asks the broker for a free total and a largest block; the broker
 * has the holders release what nothing shows until the need is met.
 *
 * Nothing changes on the screen: a holder releases only what is not shown
 * (or, marked "transparent", what is drawn the same way without it, only
 * slower: the bubble cache), and makes it again before it shows: before a
 * page's snapshot for a transition and before a page is shown without one
 * (ui_nav.c calls p4_broker_before_show). Without a need nothing is
 * released, so with Tor off every screen is as before.
 *
 * While "pressure" is on (Tor's heavy phases) the holders that fill on
 * their own (the bubble cache) take nothing new.
 *
 * Copyright (C) 2026 Sascha Dämgen, IT & MORE Systems
 * SPDX-License-Identifier: AGPL-3.0
 */
#ifndef P4_BROKER_H
#define P4_BROKER_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include "lvgl.h"

typedef struct {
    const char *what;           /* the holder in the log (a fixed word) */
    /* the bytes held now (any task, an estimate is fine) */
    size_t (*held)(void);
    /* LVGL task (or the LVGL lock held): free and zero what may go now (not
     * shown, or everything if the holder is transparent); the bytes freed */
    size_t (*release)(void);
    /* LVGL task: make again what was released and is in root (a page about
     * to be shown); root NULL: whatever shows now. Optional. */
    void (*before_show)(lv_obj_t *root);
    /* released after the holders with a lower order */
    uint8_t order;
} p4_holder_t;

/** Once, before the UI is built: a holder (static storage, kept) */
void p4_broker_add(const p4_holder_t *h);

/** The need is met now (PSRAM: free total and largest block) */
bool p4_broker_met(size_t free_need, size_t block_need);

/** Release holders until the PSRAM has free_need bytes free and a block of
 *  block_need; why names the asker in the log. Any task: takes the LVGL lock
 *  (waits at most lock_ms; recursive on the LVGL task). True: met. */
bool p4_broker_need(size_t free_need, size_t block_need, const char *why, uint32_t lock_ms);

/** The same for Tor (its start, consensus, refresh, new identity, an
 *  allocation that found no room): holders that keep their memory for
 *  anything else (a hidden chat's sky: it must come back before it shows,
 *  and only Tor's needs outweigh that risk) release for these too */
bool p4_broker_need_tor(size_t free_need, size_t block_need, const char *why, uint32_t lock_ms);

/** Inside a holder's release: the need is Tor's */
bool p4_broker_for_tor(void);

/** Tor's heavy phases: holders that fill on their own take nothing new */
void p4_broker_pressure(bool on, const char *why);
bool p4_broker_under_pressure(void);

/** LVGL task: root is about to be shown (ui_nav.c); NULL: the screen */
void p4_broker_before_show(lv_obj_t *root);

/** The holders' bytes, releases and rebuilds, the needs asked (numbers) */
void p4_broker_report(void);

/** The free PSRAM in blocks of at least 256 KB (their sum and count): what
 *  a start's larger allocations can use (a walk of the heap: not often) */
size_t p4_broker_big_free(uint32_t *count);

/** Tests ("broker off|on"): off, every need counts as met and nothing is
 *  released or refused (Tor starts and refreshes without a check, as before
 *  Phone 19w) */
void p4_broker_enable(bool on);
bool p4_broker_enabled(void);

/** Test console: release every holder now, as a need would */
void p4_broker_release_all(const char *why);

/* ---- Phone 26: grants for the App host's services ----
 * A service (sg_app.h) asks for its budgets when its App is activated: a
 * grant books them in a ledger of internal RAM next to the PSRAM. A grant
 * fits when the internal heap keeps P4_BROKER_INTERNAL_FLOOR free after the
 * service's internal budget, and the PSRAM budget is covered by the
 * service's own region (reserved at boot) or by the free PSRAM. A start
 * that does not fit is refused (-1, nothing booked): the App shows a clear
 * state, nothing aborts. A resumed service (it runs already, after an
 * unlock) is booked without the check. Released when the service stops. */
#define P4_BROKER_GRANTS_MAX        8
#define P4_BROKER_INTERNAL_FLOOR    (64u * 1024u)

/** who: "<appId>/<service>" (kept, static); the handle >= 0, or -1 */
int p4_broker_grant(const char *who, size_t internal, size_t psram, bool region, bool resume);
void p4_broker_grant_release(int handle);
/** The ledger: bytes granted now (internal, PSRAM), the grants held */
void p4_broker_ledger(size_t *internal, size_t *psram, int *grants);
/** The ledger and every grant in the log (numbers and App IDs only) */
void p4_broker_ledger_report(void);

#endif /* P4_BROKER_H */
