/**
 * SimpleGo - sg_apphost.h
 * The App host core (App host design, build step 1): the App manager with
 * the lifecycle of section 4, the hook registry of section 3, the conflicts
 * of section 6 and the Dock's stored keys of section 5.3 with the rule that
 * an App's slots become free when it goes.
 *
 * Portable C: the host (the Phone) plugs in through sg_apphost_port_t
 * (memory, a lock, the records, the broker's grants, the log), so the same
 * code runs in the host test (tests/host/test_app_host.c).
 *
 * Lifecycle, in order (section 4):
 *  Activate    conflicts (confirmed by the user, a required App blocks),
 *              grants, hooks in the order of sg_hook_type_t, services,
 *              the record; any failure undoes the steps done, in reverse.
 *  Deactivate  by the App's policy (STOP_KEEP_DATA: services stopped, every
 *              hook removed in reverse, grants released; HIDE_KEEP_RUNNING:
 *              only the visible hooks removed). Its Dock slots become free
 *              and the double tap falls back to host/lock. A service whose
 *              stop does not end in its time stays running with its grant:
 *              SG_APP_E_STOP (shown, Deactivate can be tried again).
 *  Remove      everything of Deactivate (services too; SG_APP_E_STOP stops
 *              it before any wipe), then each service's
 *              svc_wipe and the App's wipe hooks; only when every wipe
 *              confirmed, the record becomes not installed. A failed wipe
 *              returns SG_APP_E_WIPE: shown, and Remove can be tried again.
 *  Lock states Standby, Deactivated, profile switch: svc_on_lock of every
 *              running service of an App with a lock_state hook, in the
 *              reverse order of activation.
 *  Erase all   every installed App's wipe, then the host's own erase.
 *
 * Lifecycle calls run one at a time, never on the UI task (a service's start
 * or a wipe may take seconds). The queries and the registry's readers may be
 * called from any task.
 *
 * A lock does not wait for a running step. When the step comes back from a
 * service's start or stop or from a wipe and the profile it began in has
 * closed, Activate and Deactivate end there (SG_APP_E_PROFILE). Remove goes
 * on while no profile is open (the user confirmed it; what is the device's
 * can still be done) and ends as soon as another one is open: nothing of an
 * old step is recorded, wired or wiped in the next profile.
 *
 * Copyright (C) 2026 Sascha Dämgen, IT & MORE Systems
 * SPDX-License-Identifier: AGPL-3.0
 */
#ifndef SG_APPHOST_H
#define SG_APPHOST_H

#include "sg_app.h"

#ifdef __cplusplus
extern "C" {
#endif

#define SG_APPHOST_APPS_MAX     8
#define SG_APPHOST_SVC_MAX      4       /* services per App */
#define SG_APPHOST_HOOKS_MAX    48      /* registered hooks, all Apps */
#define SG_APPHOST_HOST_FN_MAX  8       /* host quick functions */

/** An App's record (per profile or per device: the host's port decides) */
typedef struct {
    uint8_t installed;
    uint8_t active;
    uint8_t required;
} sg_app_rec_t;

typedef struct {
    /* the core's state, once at init (the Phone: PSRAM); zeroed */
    void *(*zalloc)(size_t n);
    /* short critical sections around the registry and the records */
    void (*lock)(void);
    void (*unlock)(void);
    /* one log line: fixed words, App IDs and numbers only */
    void (*log)(const char *line);
    /* the record; false: none stored (the descriptor's default state) */
    bool (*rec_load)(const sg_app_desc_t *d, sg_app_rec_t *out);
    bool (*rec_save)(const sg_app_desc_t *d, const sg_app_rec_t *r);
    /* the broker: a grant for a service's budgets (SG_APP_OK and a handle
     * >= 0, or SG_APP_E_NO_MEMORY: nothing changed); resume: the service
     * runs already (after an unlock), the grant is booked, not checked */
    sg_app_err_t (*grant)(const sg_app_desc_t *d, const sg_service_desc_t *s, bool resume, int *handle);
    void (*release)(int handle);
    /* the host's own part of Erase all, after every App's wipe; optional */
    sg_app_err_t (*host_erase)(void);
    /* the Dock's keys as text ("dock.right.1=<token>\n..."); optional */
    bool (*dock_load)(char *buf, size_t cap, size_t *len);
    bool (*dock_save)(const char *buf, size_t len);
    /* the Dock's keys changed (the UI may show it); optional */
    void (*dock_changed)(void);
    /* an App's state changed (the Apps page may show it); optional */
    void (*app_changed)(const sg_app_desc_t *d);
} sg_apphost_port_t;

/** The host's side of a hook type: what registering and removing a hook of
 *  that type does in the host (refresh the section row, the header, ...).
 *  add may refuse (anything but SG_APP_OK): Activate is undone. */
typedef struct {
    sg_app_err_t (*add)(const sg_app_desc_t *d, const sg_hook_t *h);
    void (*remove)(const sg_app_desc_t *d, const sg_hook_t *h);
} sg_apphost_hook_host_t;

/* ---- set-up (once, at boot) ---- */

void sg_apphost_init(const sg_apphost_port_t *port);
/** A compiled-in App (static descriptor, kept). SG_APP_E_ARG: malformed
 *  (wrong SDK version, too many services, a service with svc_on_lock but no
 *  lock_state hook, a duplicate ID) */
sg_app_err_t sg_apphost_add(const sg_app_desc_t *d);
void sg_apphost_set_hook_host(sg_hook_type_t t, const sg_apphost_hook_host_t *h);
/** The host's quick functions, tokens "host/<fn>" (static, kept) */
void sg_apphost_set_host_quickfns(const sg_quickfn_t *q, uint8_t n);

/* ---- the profile ---- */

/** After a profile opened: the records loaded, the active Apps resumed
 *  (grants booked, hooks registered, services ensured running) */
void sg_apphost_open(void);
/** Before a profile closes (Deactivated or a profile switch): the running
 *  services hear it (reverse order), then every hook goes and every grant
 *  is released; the records stay as they are */
void sg_apphost_close(sg_lock_state_t why);
bool sg_apphost_is_open(void);

/* ---- the lifecycle (one at a time, not on the UI task) ---- */

sg_app_err_t sg_apphost_activate(const char *id, bool conflicts_confirmed);
sg_app_err_t sg_apphost_deactivate(const char *id);
sg_app_err_t sg_apphost_remove(const char *id);
sg_app_err_t sg_apphost_erase_all(void);
/** A service whose svc_stop gave SG_APP_E_STOP has ended after all (its App
 *  reports it, for every end, late or not): it does not count as running any
 *  more and its grant is released, at once or when the step that runs ends.
 *  Nothing changes for a service that stopped in its time or was started
 *  again. Writes no record. Any task but an interrupt. */
void sg_apphost_service_ended(const char *id, const char *service);
/** Standby (or any lock state without a close): the running services hear
 *  it, in the reverse order of activation. Any task. */
void sg_apphost_lock_state(sg_lock_state_t s);
/** Tests and deliveries: installed again (switched off, its data as the
 *  wipe left it); marked required or not */
sg_app_err_t sg_apphost_install(const char *id);
sg_app_err_t sg_apphost_set_required(const char *id, bool on);
/** A lifecycle step runs */
bool sg_apphost_busy(void);
/** Counts the profiles opened. A wipe that takes long asks it between its
 *  parts and ends when it changed: what follows would be another profile's. */
uint32_t sg_apphost_profile(void);

/* ---- conflicts (section 6) ---- */

/** The Apps that conflict with id and are active or running now (either
 *  side may declare it), at most max into out; *blocked: one of them is
 *  required. The count. */
int sg_apphost_conflicts(const char *id, const sg_app_desc_t **out, int max, bool *blocked);
/** The Apps page marks both Apps while a conflict applies: id is active and
 *  so is an App it conflicts with, or id is off and activating it would
 *  stop one */
bool sg_apphost_conflict_applies(const char *id);
/** The explanation's i18n key for a pair (whichever side declares it) */
const char *sg_apphost_conflict_reason(const sg_app_desc_t *a, const sg_app_desc_t *b);

/* ---- queries ---- */

int sg_apphost_count(void);
const sg_app_desc_t *sg_apphost_at(int i);
const sg_app_desc_t *sg_apphost_find(const char *id);
bool sg_apphost_installed(const char *id);
bool sg_apphost_active(const char *id);
bool sg_apphost_required(const char *id);
/** Services of the App that run now */
int sg_apphost_running(const char *id);
const char *sg_apphost_err_name(sg_app_err_t e);

/* ---- the hook registry (section 3) ---- */

int sg_hooks_count(sg_hook_type_t t);
/** The i-th registered hook of a type, in the order of registration */
bool sg_hooks_at(sg_hook_type_t t, int i, const sg_app_desc_t **app, const sg_hook_t **hook);
/** The registered hook of type t of the App id, or NULL */
const sg_hook_t *sg_hooks_of(sg_hook_type_t t, const char *id);
/** A hook of type t in the App's descriptor (registered or not), or NULL */
const sg_hook_t *sg_app_hook(const sg_app_desc_t *d, sg_hook_type_t t);
const char *sg_hook_type_name(sg_hook_type_t t);

/* ---- quick functions ---- */

/** The quick function a token names, if offered now: "host/<fn>" from the
 *  host's table, "<appId>/<fn>" while the App's quick_fn hook is registered */
const sg_quickfn_t *sg_apphost_quickfn(const char *token);

/* ---- the Dock's keys (section 5.3) ---- */

typedef enum {
    SG_DOCK_PACKAGE = 0,
    SG_DOCK_RIGHT_1, SG_DOCK_RIGHT_2, SG_DOCK_RIGHT_3, SG_DOCK_RIGHT_4,
    SG_DOCK_LEFT_1, SG_DOCK_LEFT_2, SG_DOCK_LEFT_3, SG_DOCK_LEFT_4,
    SG_DOCK_DOUBLE_TAP,
    SG_DOCK_KEY_COUNT,
} sg_dock_key_t;

#define SG_DOCK_FREE        "free"
#define SG_DOCK_HOST_LOCK   "host/lock"

/** "dock.right.1" */
const char *sg_dock_key_name(sg_dock_key_t k);
/** Loaded from the port; without a stored record (or a malformed one) the
 *  defaults (SG_DOCK_KEY_COUNT tokens) are taken and stored: the
 *  migration. Tokens of Apps that are not active become free (the double
 *  tap host/lock). Call after sg_apphost_open(). */
void sg_dock_load(const char *const defaults[SG_DOCK_KEY_COUNT]);
/** The token (never NULL; "free" for an empty slot) */
const char *sg_dock_get(sg_dock_key_t k);
/** Set and store a key; false: a malformed token or one of an App that is
 *  not active */
bool sg_dock_set(sg_dock_key_t k, const char *token);
/** The rule (Sascha 2026-12-18 22:54): every slot that points to the App
 *  becomes free, the double tap falls back to host/lock; stored. The number
 *  of keys changed. Deactivate and Remove call it. */
int sg_dock_app_gone(const char *id);
/** The keys as text, for the log of a test (tokens are App IDs and function
 *  names, no user data) */
size_t sg_dock_text(char *buf, size_t cap);

/* ---- tests ---- */

typedef struct {
    int hooks[SG_HOOK_TYPE_COUNT];
    int hooks_total;
    int grants;                 /* grant handles held by the manager */
    int running;                /* running services, all Apps */
} sg_apphost_stats_t;

void sg_apphost_stats(sg_apphost_stats_t *out);

#ifdef __cplusplus
}
#endif

#endif /* SG_APPHOST_H */
