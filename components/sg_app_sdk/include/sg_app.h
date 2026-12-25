/**
 * SimpleGo - sg_app.h
 * The App descriptor of the SimpleGo Phone (App host design, sections 2 to 6).
 *
 * An App is a module compiled into the firmware with one static descriptor
 * (sg_app_desc_t). "Install" on the Phone means enabling an App the build
 * carries; nothing is loaded at run time. The host (the Phone firmware: chats,
 * lock, profiles, Settings, Dock, GO, Erase all) never depends on an App; an
 * App reaches the host only through what its descriptor declares:
 *
 *  - services: its background parts (tasks, radio, memory) with their
 *    callbacks and budgets (sg_service_desc_t);
 *  - hooks: the places where it plugs into the host (sg_hook_t), wired at
 *    Activate and unwired at Deactivate and Remove;
 *  - quick functions: small actions for the Dock's slots and GO's double tap
 *    (sg_quickfn_t), addressed by the token "<appId>/<fn>";
 *  - package proposals: whole Dock assignments it suggests (sg_pkg_proposal_t);
 *  - conflicts: the Apps it cannot run beside, and why, in plain words;
 *  - the remove warning: what Remove deletes;
 *  - the deactivate policy.
 *
 * This header holds no host internals: it is meant to move unchanged into
 * the SDK repository (simplego-app-sdk). Texts are i18n keys the host
 * resolves (English and German); every callback gets the ctx pointer its
 * entry carries.
 *
 * Copyright (C) 2026 Sascha Dämgen, IT & MORE Systems
 * SPDX-License-Identifier: AGPL-3.0
 */
#ifndef SG_APP_H
#define SG_APP_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/** This header's version; a descriptor built against another major version
 *  is refused by the host */
#define SG_APP_SDK_VERSION  1

/* ======================================================================
 * results
 * ====================================================================*/

typedef enum {
    SG_APP_OK = 0,
    SG_APP_E_FAIL = -1,             /* a callback failed (its own reason is its own) */
    SG_APP_E_NO_MEMORY = -2,        /* the broker refused a grant: the start does not fit now */
    SG_APP_E_CONFLICT = -3,         /* a conflict needs the user's confirmation first */
    SG_APP_E_BLOCKED = -4,          /* a required App blocks it (a conflict that cannot be confirmed) */
    SG_APP_E_REQUIRED = -5,         /* a required App cannot be deactivated or removed */
    SG_APP_E_NOT_INSTALLED = -6,
    SG_APP_E_BUSY = -7,             /* another lifecycle step runs */
    SG_APP_E_WIPE = -8,             /* a wipe did not confirm: visible, can be tried again */
    SG_APP_E_ARG = -9,              /* an unknown App or a malformed descriptor */
    SG_APP_E_STOP = -10,            /* a service did not stop in its time: shown, can be tried again */
    SG_APP_E_PROFILE = -11,         /* the profile the step began in closed: it ended there */
} sg_app_err_t;

/* ======================================================================
 * states and policies
 * ====================================================================*/

/** default_state: what a fresh device has (a delivery may override it) */
typedef enum {
    SG_APP_ABSENT = 0,              /* not installed */
    SG_APP_INSTALLED,               /* installed, switched off */
    SG_APP_ACTIVE,                  /* installed and on */
    SG_APP_REQUIRED,                /* on, and can be neither deactivated nor removed */
} sg_app_state_t;

/** What Deactivate does (section 4) */
typedef enum {
    /* stop the services, remove every hook (reverse order), release the
     * grants; the data stays (Tor, Aura) */
    SG_APP_STOP_KEEP_DATA = 0,
    /* remove only the visible hooks (section_entry, quick_fn, status_line,
     * lock_surface, lock_unlock_path, lock_hint, boot_entry); the services
     * keep running (the Vault keeps storing while hidden) */
    SG_APP_HIDE_KEEP_RUNNING,
} sg_app_deact_policy_t;

/** The lock states a running service hears of (svc_on_lock) */
typedef enum {
    SG_LOCK_STANDBY = 0,            /* the lock surface over the open profile; the messenger keeps running */
    SG_LOCK_DEACTIVATED,            /* the profile closes: network off, keys wiped */
    SG_LOCK_PROFILE_SWITCH,         /* the profile closes and another one opens */
} sg_lock_state_t;

/** What svc_on_ui hears: the user interface shows or is held */
typedef enum {
    SG_UI_SHOWN = 0,
    SG_UI_HIDDEN,
} sg_ui_event_t;

/** Radios a service claims (through the radio manager, radio_claim) */
#define SG_RADIO_WIFI   0x01u
#define SG_RADIO_BLE    0x02u

/** Service flags */
#define SG_SVC_PSRAM_REGION 0x01u   /* its PSRAM budget is a region the host reserves at boot */

/* ======================================================================
 * services (architecture section 2)
 * ====================================================================*/

typedef struct sg_service_desc {
    const char *id;                 /* "tor", unique within its App */
    /* bring the service up; must be idempotent ("ensure running"): the host
     * calls it again after an unlock for an App that is already active */
    sg_app_err_t (*svc_start)(void *ctx);
    /* take it down (idempotent); returns when it has really stopped:
     * SG_APP_OK, or SG_APP_E_STOP if it did not stop in its time (it keeps
     * its grant, the host shows it and offers to try again) */
    sg_app_err_t (*svc_stop)(void *ctx);
    /* Standby, Deactivated, profile switch (in the reverse order of
     * activation); optional */
    void (*svc_on_lock)(sg_lock_state_t state, void *ctx);
    /* the UI shows or is held; optional */
    void (*svc_on_ui)(sg_ui_event_t ev, void *ctx);
    /* the service's own stored state, at Remove and Erase all (before the
     * App's wipe hooks); optional */
    sg_app_err_t (*svc_wipe)(void *ctx);
    uint32_t budget_internal;       /* bytes of internal RAM it may take while it runs */
    uint32_t budget_psram;          /* bytes of PSRAM */
    uint8_t radios;                 /* SG_RADIO_* */
    uint8_t flags;                  /* SG_SVC_* */
    void *ctx;
} sg_service_desc_t;

/* ======================================================================
 * hooks (section 3)
 * ====================================================================*/

/** The hook types. The host registers an Activate's hooks in this order
 *  (section 4: settings_page to boot_entry, then wipe, lock_state,
 *  radio_claim and payload) and removes them in the reverse order. */
typedef enum {
    SG_HOOK_SETTINGS_PAGE = 0,
    SG_HOOK_SECTION_ENTRY,
    SG_HOOK_STATUS_LINE,
    SG_HOOK_QUICK_FN,
    SG_HOOK_LOCK_HINT,
    SG_HOOK_LOCK_UNLOCK_PATH,
    SG_HOOK_LOCK_SURFACE,
    SG_HOOK_BOOT_ENTRY,
    SG_HOOK_WIPE,
    SG_HOOK_LOCK_STATE,
    SG_HOOK_RADIO_CLAIM,
    SG_HOOK_PAYLOAD,                /* Phone 27: the App's payloads from contacts */
    SG_HOOK_TYPE_COUNT,
} sg_hook_type_t;

/** settings_page: the App's own settings (Settings > Apps > the App, and
 *  its context menu) */
typedef struct {
    void (*open)(void *ctx);
} sg_hook_settings_ops_t;

/** section_entry: an entry in the section row or the GO menu */
typedef struct {
    uint8_t place;                  /* the slot it asks for (the host decides) */
    void (*open)(void *ctx);
} sg_hook_section_ops_t;

/** status_line: a line in the header's status. Writes the line's i18n key
 *  into *key_out and its tone into *tone_out (0 calm, 1 waiting, 2 good);
 *  false: the App has nothing to say now (the host's own line shows). */
typedef struct {
    bool (*line)(const char **key_out, uint8_t *tone_out, void *ctx);
} sg_hook_status_ops_t;

/** quick_fn: the descriptor's quick functions are offered while this hook
 *  is registered (no ops) */

/** wipe: what Remove and Erase all delete. Must not return before the data
 *  is gone; SG_APP_OK confirms it, anything else is shown and can be tried
 *  again. Not called on the UI task. */
typedef struct {
    sg_app_err_t (*wipe)(void *ctx);
} sg_hook_wipe_ops_t;

/** lock_state: the App's services hear Standby, Deactivated and a profile
 *  switch through svc_on_lock; on_lock (optional) is the App's own part,
 *  called after its services' */
typedef struct {
    void (*on_lock)(sg_lock_state_t state, void *ctx);
} sg_hook_lock_state_ops_t;

/** payload (Phone 27): while the hook is registered (the App is active),
 *  the core hands the App the payloads contacts send under the App's ID
 *  (its descriptor's id), and the App may send its own (the core's
 *  sg_app_payload.h). on_payload: data valid only during the call, on the
 *  core's App Task, do not block. on_status (optional): status 0 sent, 1
 *  failed, for the seq the send returned. */
typedef struct {
    void (*on_payload)(int slot, const uint8_t *data, size_t len, void *ctx);
    void (*on_status)(int slot, uint32_t seq, uint8_t status, void *ctx);
} sg_hook_payload_ops_t;

/* lock_surface, lock_unlock_path, lock_hint, boot_entry and radio_claim are
 * declared; their ops come with the host lock (build step 2) and Incognito
 * on its hooks (build step 4). Until then their ops pointer is opaque. */

typedef struct sg_hook {
    sg_hook_type_t type;
    const char *key;                /* i18n key of what the hook shows (may be NULL) */
    const void *ops;                /* the type's ops table above, or NULL */
    void *ctx;
} sg_hook_t;

/* ======================================================================
 * quick functions and package proposals
 * ====================================================================*/

typedef struct {
    const char *fn;                 /* "standby": the token is "<appId>/standby" */
    const char *name_key;           /* i18n key */
    sg_app_err_t (*run)(void *ctx);
    /* a switch's state (a hint on, mute on); optional */
    bool (*is_on)(void *ctx);
    void *ctx;
} sg_quickfn_t;

#define SG_DOCK_SIDE_SLOTS  4
#define SG_TOKEN_MAX        48      /* the longest token, with its zero */

/** A whole Dock assignment an App proposes: tokens "<appId>/<fn>",
 *  "host/<fn>" or "free"; NULL means free */
typedef struct {
    const char *id;                 /* "security" */
    const char *name_key;
    const char *right[SG_DOCK_SIDE_SLOTS];  /* 1 is next to the handle */
    const char *left[SG_DOCK_SIDE_SLOTS];
    const char *double_tap;
    const char * const *needs;      /* the App IDs it needs installed and active, NULL-terminated */
} sg_pkg_proposal_t;

/* ======================================================================
 * what the Store says about an App (Phone 37, addendum 1)
 *
 * i18n keys only, EN and DE. Every sentence has to be true for the
 * firmware it is in; what cannot be said for certain is left out. An App's
 * size and its pictures are the host's.
 * ====================================================================*/

#define SG_APP_INFO_LINES 6

/** What an App may use: the kind (its icon and name are the host's) and one
 *  line that says what for */
typedef enum {
    SG_APP_USE_CARD = 0,
    SG_APP_USE_NETWORK,
    SG_APP_USE_LOCK,
    SG_APP_USE_CHATS,
    SG_APP_USE_DOCK,
    SG_APP_USE_COUNT
} sg_app_use_kind_t;

typedef struct {
    uint8_t kind;                       /* sg_app_use_kind_t */
    const char *text_key;
} sg_app_use_t;

/* the lists end with the first NULL (or are full) */
typedef struct {
    const char *line_key;               /* one short line below the name */
    const char *about_key;
    const char *does[SG_APP_INFO_LINES];
    const char *news[SG_APP_INFO_LINES];    /* new in this version */
    uint32_t date;                      /* of this version: 20261225 */
    const char *category_key;
    const char *scope_key, *scope_sub_key;  /* counts for: this profile or the device */
    const char *stored_key;             /* its data: where */
    const char *leaves_key;             /* what leaves the device */
    const char *sees_key;               /* what SimpleGo sees */
    sg_app_use_t use[SG_APP_USE_COUNT];     /* ends with a NULL text_key */
    const char *know[SG_APP_INFO_LINES];    /* the honest limits */
    const char *needs_key;
    const char *offline_key;            /* without a network */
    const char *settings_key;           /* what its settings hold, NULL: none */
} sg_app_info_t;

/* ======================================================================
 * the descriptor
 * ====================================================================*/

typedef struct sg_app_desc {
    uint16_t sdk_version;           /* SG_APP_SDK_VERSION */
    const char *id;                 /* "simplego.incognito", the catalog ID */
    const char *name_key;           /* i18n key, EN and DE */
    uint32_t version;               /* the App's version, shown in App info */
    uint8_t default_state;          /* sg_app_state_t */
    uint8_t deactivate_policy;      /* sg_app_deact_policy_t */
    const sg_service_desc_t *services; uint8_t n_services;
    const sg_hook_t *hooks;         uint8_t n_hooks;
    const sg_quickfn_t *quick;      uint8_t n_quick;
    const sg_pkg_proposal_t *packages; uint8_t n_packages;
    const char * const *conflicts;  /* App IDs it cannot run beside, NULL-terminated, or NULL */
    const char *conflict_reason_key;    /* the plain explanation */
    const char *remove_warning_key;     /* what Remove deletes */
    const sg_app_info_t *info;          /* what the Store says about it, or NULL */
} sg_app_desc_t;

#define SG_APP_COUNT_OF(a) ((uint8_t)(sizeof(a) / sizeof((a)[0])))

#ifdef __cplusplus
}
#endif

#endif /* SG_APP_H */
