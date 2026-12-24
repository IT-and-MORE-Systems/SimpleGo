/**
 * SimpleGo - test_app_host.c
 * Phone 26: the App host core (components/sg_apphost) on a PC, with a
 * stand-in host: records in memory, a broker with an internal RAM and a
 * PSRAM ledger and limits, services that count their starts and stops.
 *
 * Checks: the lifecycle of design section 4 (Activate, Deactivate by policy,
 * Remove with a confirmed wipe) 20 times for a Vault-, a Tor- and an
 * Incognito-like App with every hook unwired, every grant released and both
 * ledgers back at their start values after each cycle; a service whose
 * start fails, a hook the host refuses, a grant that does not fit and a
 * record that cannot be stored roll Activate back completely; lock states
 * reach the running services in the reverse order of activation; conflicts
 * (confirmation, a required App blocks, the stopped App back on after a
 * failed Activate); the Dock's keys (migration, the rule that an App's
 * slots become free, no refill); Erase all; a failed wipe is reported and
 * Remove can be tried again; a lock that closes the profile while a step
 * runs, with and without the next one opened before the step ends.
 *
 * Copyright (C) 2026 Sascha Dämgen, IT & MORE Systems
 * SPDX-License-Identifier: AGPL-3.0
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "sg_apphost.h"

static int s_ok, s_bad;

static void check(int cond, const char *what, int line)
{
    if (cond) {
        s_ok++;
        return;
    }
    s_bad++;
    printf("FAILED line %d: %s\n", line, what);
}
#define CHECK(c) check((c), #c, __LINE__)

static int s_verbose;

/* ======================================================================
 * the stand-in host
 * ====================================================================*/

static char s_log[64][200];
static int s_nlog;

static void port_log(const char *line)
{
    if (s_verbose) printf("  | %s\n", line);
    if (s_nlog < 64) snprintf(s_log[s_nlog++], sizeof(s_log[0]), "%s", line);
}

static void *port_zalloc(size_t n)
{
    return calloc(1, n);
}

/* records: by App ID */
typedef struct {
    const char *id;
    sg_app_rec_t rec;
    int stored;
} rec_slot_t;
static rec_slot_t s_rec[8];
static int s_rec_fail;          /* the next rec_save fails */
static int s_rec_saves;

static rec_slot_t *rec_slot(const char *id)
{
    for (int i = 0; i < 8; i++) {
        if (s_rec[i].id && strcmp(s_rec[i].id, id) == 0) return &s_rec[i];
    }
    for (int i = 0; i < 8; i++) {
        if (!s_rec[i].id) {
            s_rec[i].id = id;
            return &s_rec[i];
        }
    }
    return NULL;
}

static bool port_rec_load(const sg_app_desc_t *d, sg_app_rec_t *out)
{
    rec_slot_t *r = rec_slot(d->id);
    if (!r || !r->stored) return false;
    *out = r->rec;
    return true;
}

static bool port_rec_save(const sg_app_desc_t *d, const sg_app_rec_t *rec)
{
    if (s_rec_fail) {
        s_rec_fail = 0;
        return false;
    }
    s_rec_saves++;
    rec_slot_t *r = rec_slot(d->id);
    r->rec = *rec;
    r->stored = 1;
    return true;
}

/* the broker: ledgers and limits */
static long s_free_int = 200 * 1024, s_free_ps = 16 * 1024 * 1024;
static long s_floor_int = 48 * 1024;
static long s_ledger_int, s_ledger_ps;
static int s_grants_open;
static struct {
    int used;
    long in, ps;
} s_grant[16];

static sg_app_err_t port_grant(const sg_app_desc_t *d, const sg_service_desc_t *s, bool resume, int *handle)
{
    (void)d;
    if (!resume) {
        if ((long)s->budget_internal + s_floor_int > s_free_int - s_ledger_int) return SG_APP_E_NO_MEMORY;
        if ((long)s->budget_psram > s_free_ps - s_ledger_ps) return SG_APP_E_NO_MEMORY;
    }
    for (int i = 0; i < 16; i++) {
        if (s_grant[i].used) continue;
        s_grant[i].used = 1;
        s_grant[i].in = s->budget_internal;
        s_grant[i].ps = s->budget_psram;
        s_ledger_int += s->budget_internal;
        s_ledger_ps += s->budget_psram;
        s_grants_open++;
        *handle = i;
        return SG_APP_OK;
    }
    return SG_APP_E_NO_MEMORY;
}

static void port_release(int h)
{
    if (h < 0 || h >= 16 || !s_grant[h].used) {
        printf("FAILED: release of a grant not held (%d)\n", h);
        s_bad++;
        return;
    }
    s_ledger_int -= s_grant[h].in;
    s_ledger_ps -= s_grant[h].ps;
    s_grant[h].used = 0;
    s_grants_open--;
}

static int s_host_erased;
static sg_app_err_t port_host_erase(void)
{
    s_host_erased++;
    return SG_APP_OK;
}

static char s_dock_store[1024];
static size_t s_dock_len;
static int s_dock_stored, s_dock_saves;

static bool port_dock_load(char *buf, size_t cap, size_t *len)
{
    if (!s_dock_stored || s_dock_len > cap) return false;
    memcpy(buf, s_dock_store, s_dock_len);
    *len = s_dock_len;
    return true;
}

static bool port_dock_save(const char *buf, size_t len)
{
    memcpy(s_dock_store, buf, len);
    s_dock_len = len;
    s_dock_stored = 1;
    s_dock_saves++;
    return true;
}

static const sg_apphost_port_t PORT = {
    .zalloc = port_zalloc,
    .log = port_log,
    .rec_load = port_rec_load,
    .rec_save = port_rec_save,
    .grant = port_grant,
    .release = port_release,
    .host_erase = port_host_erase,
    .dock_load = port_dock_load,
    .dock_save = port_dock_save,
};

/* the host's side of the hooks: counts, and a refusal on demand */
static int s_host_add[SG_HOOK_TYPE_COUNT], s_host_rm[SG_HOOK_TYPE_COUNT];
static int s_refuse_type = -1;

static sg_app_err_t host_add(const sg_app_desc_t *d, const sg_hook_t *h)
{
    (void)d;
    if ((int)h->type == s_refuse_type) {
        s_refuse_type = -1;
        return SG_APP_E_FAIL;
    }
    s_host_add[h->type]++;
    return SG_APP_OK;
}

static void host_rm(const sg_app_desc_t *d, const sg_hook_t *h)
{
    (void)d;
    s_host_rm[h->type]++;
}

/* ======================================================================
 * the Apps (stand-ins for the Phone's three, and lab Apps)
 * ====================================================================*/

typedef struct {
    int starts, stops, wipes, svc_wipes;
    int fail_start, fail_wipe, fail_stop;
    int running;
} counter_t;

static counter_t c_vault, c_tor, c_inc, c_fail, c_bt, c_conf;
static char s_order[256];

/* a lock while a step runs: in the next service start, stop or wipe the
 * profile closes (1), or closes and the next one opens (2) */
static int s_during;
static int s_saves_after;       /* rec_saves when that happened */

static void lock_during(void)
{
    int w = s_during;
    s_during = 0;
    if (!w) return;
    sg_apphost_close(SG_LOCK_DEACTIVATED);
    if (w == 2) sg_apphost_open();
    s_saves_after = s_rec_saves;
}

static sg_app_err_t svc_start(void *ctx)
{
    counter_t *c = ctx;
    if (c->fail_start) return SG_APP_E_FAIL;
    if (!c->running) c->starts++;
    c->running = 1;
    lock_during();
    return SG_APP_OK;
}

static bool s_end_during_stop;      /* Tor reports its end while svc_stop runs */

static sg_app_err_t svc_stop(void *ctx)
{
    counter_t *c = ctx;
    lock_during();
    if (s_end_during_stop) sg_apphost_service_ended("simplego.tor", "tor");
    if (c->fail_stop) {
        c->fail_stop--;
        return SG_APP_E_STOP;
    }
    if (c->running) c->stops++;
    c->running = 0;
    return SG_APP_OK;
}

static void svc_on_lock(sg_lock_state_t st, void *ctx)
{
    const char *who = ctx == &c_tor ? "tor" : ctx == &c_bt ? "bt" : ctx == &c_conf ? "conf" : "?";
    char w[32];
    snprintf(w, sizeof(w), "%s:%d ", who, (int)st);
    strncat(s_order, w, sizeof(s_order) - strlen(s_order) - 1);
}

static sg_app_err_t svc_wipe(void *ctx)
{
    ((counter_t *)ctx)->svc_wipes++;
    return SG_APP_OK;
}

static sg_app_err_t app_wipe(void *ctx)
{
    counter_t *c = ctx;
    if (c->fail_wipe) {
        c->fail_wipe--;
        return SG_APP_E_FAIL;
    }
    c->wipes++;
    lock_during();
    return SG_APP_OK;
}

static void open_noop(void *ctx)
{
    (void)ctx;
}

static bool tor_line(const char **key, uint8_t *tone, void *ctx)
{
    (void)ctx;
    *key = "S_HEAD_TOR";
    *tone = 2;
    return true;
}

static sg_app_err_t qf_run(void *ctx)
{
    (void)ctx;
    return SG_APP_OK;
}

static const sg_hook_settings_ops_t SETTINGS = { open_noop };
static const sg_hook_section_ops_t SECTION = { 0, open_noop };
static const sg_hook_status_ops_t STATUS = { tor_line };
static const sg_hook_wipe_ops_t WIPE = { app_wipe };
static const sg_hook_lock_state_ops_t LOCKST = { NULL };

/* Vault: hidden while deactivated, keeps storing (no service of its own here) */
static const sg_hook_t VAULT_HOOKS[] = {
    { SG_HOOK_WIPE, "S_APP_LOST_VAULT", &WIPE, &c_vault },
    { SG_HOOK_SECTION_ENTRY, "S_SEC_VAULT", &SECTION, NULL },
    { SG_HOOK_SETTINGS_PAGE, "S_SEC_VAULT", &SETTINGS, NULL },
};
static const sg_app_desc_t VAULT = {
    .sdk_version = SG_APP_SDK_VERSION, .id = "simplego.vault", .name_key = "S_SEC_VAULT", .version = 1,
    .default_state = SG_APP_ACTIVE, .deactivate_policy = SG_APP_HIDE_KEEP_RUNNING,
    .hooks = VAULT_HOOKS, .n_hooks = SG_APP_COUNT_OF(VAULT_HOOKS),
    .remove_warning_key = "S_APP_LOST_VAULT",
};

/* Tor: one service with budgets and the lock states */
static const sg_service_desc_t TOR_SVC[] = {
    { "tor", svc_start, svc_stop, svc_on_lock, NULL, svc_wipe, 48 * 1024, 8000000, SG_RADIO_WIFI, SG_SVC_PSRAM_REGION,
      &c_tor },
};
static const sg_hook_t TOR_HOOKS[] = {
    { SG_HOOK_SETTINGS_PAGE, "S_APP_TOR", &SETTINGS, NULL },
    { SG_HOOK_STATUS_LINE, "S_HEAD_TOR", &STATUS, NULL },
    { SG_HOOK_WIPE, "S_APP_LOST_TOR", &WIPE, &c_tor },
    { SG_HOOK_LOCK_STATE, NULL, &LOCKST, NULL },
};
static const sg_app_desc_t TOR = {
    .sdk_version = SG_APP_SDK_VERSION, .id = "simplego.tor", .name_key = "S_APP_TOR", .version = 1,
    .default_state = SG_APP_INSTALLED, .deactivate_policy = SG_APP_STOP_KEEP_DATA,
    .services = TOR_SVC, .n_services = 1, .hooks = TOR_HOOKS, .n_hooks = SG_APP_COUNT_OF(TOR_HOOKS),
    .remove_warning_key = "S_APP_LOST_TOR",
};

/* Incognito: quick functions for the Dock and the double tap */
static const sg_quickfn_t INC_QF[] = {
    { "standby", "S_DK_STANDBY", qf_run, NULL, NULL },
    { "deactivate", "S_DK_DEACT", qf_run, NULL, NULL },
    { "memory_hint", "S_DK_MEMORY", qf_run, NULL, NULL },
    { "count_hint", "S_DK_COUNT", qf_run, NULL, NULL },
};
static const sg_hook_t INC_HOOKS[] = {
    { SG_HOOK_SETTINGS_PAGE, "S_APP_INCOGNITO", &SETTINGS, NULL },
    { SG_HOOK_QUICK_FN, NULL, NULL, NULL },
    { SG_HOOK_WIPE, "S_APP_LOST_INCOGNITO", &WIPE, &c_inc },
};
static const sg_app_desc_t INC = {
    .sdk_version = SG_APP_SDK_VERSION, .id = "simplego.incognito", .name_key = "S_APP_INCOGNITO", .version = 1,
    .default_state = SG_APP_ACTIVE, .deactivate_policy = SG_APP_HIDE_KEEP_RUNNING,
    .hooks = INC_HOOKS, .n_hooks = SG_APP_COUNT_OF(INC_HOOKS), .quick = INC_QF, .n_quick = SG_APP_COUNT_OF(INC_QF),
    .remove_warning_key = "S_APP_LOST_INCOGNITO",
};

/* lab: a service whose start fails (after its hooks are wired) */
static const sg_service_desc_t FAIL_SVC[] = {
    { "ok", svc_start, svc_stop, NULL, NULL, NULL, 8 * 1024, 64 * 1024, 0, 0, &c_bt },
    { "bad", svc_start, svc_stop, NULL, NULL, NULL, 16 * 1024, 1024 * 1024, 0, 0, &c_fail },
};
static const sg_hook_t FAIL_HOOKS[] = {
    { SG_HOOK_SETTINGS_PAGE, NULL, &SETTINGS, NULL },
    { SG_HOOK_SECTION_ENTRY, NULL, &SECTION, NULL },
    { SG_HOOK_STATUS_LINE, NULL, &STATUS, NULL },
    { SG_HOOK_QUICK_FN, NULL, NULL, NULL },
    { SG_HOOK_WIPE, NULL, &WIPE, &c_fail },
};
static const sg_quickfn_t FAIL_QF[] = { { "ping", NULL, qf_run, NULL, NULL } };
static const sg_app_desc_t LABFAIL = {
    .sdk_version = SG_APP_SDK_VERSION, .id = "lab.fail", .version = 1, .default_state = SG_APP_INSTALLED,
    .deactivate_policy = SG_APP_STOP_KEEP_DATA, .services = FAIL_SVC, .n_services = 2,
    .hooks = FAIL_HOOKS, .n_hooks = SG_APP_COUNT_OF(FAIL_HOOKS), .quick = FAIL_QF, .n_quick = 1,
};

/* lab: an App with a lock_state service (activated after Tor: hears first) */
static const sg_service_desc_t BT_SVC[] = {
    { "radio", svc_start, svc_stop, svc_on_lock, NULL, NULL, 4 * 1024, 0, SG_RADIO_BLE, 0, &c_bt },
};
static const sg_hook_t BT_HOOKS[] = { { SG_HOOK_LOCK_STATE, NULL, &LOCKST, NULL } };
static const sg_app_desc_t LABBT = {
    .sdk_version = SG_APP_SDK_VERSION, .id = "lab.bt", .version = 1, .default_state = SG_APP_INSTALLED,
    .deactivate_policy = SG_APP_STOP_KEEP_DATA, .services = BT_SVC, .n_services = 1,
    .hooks = BT_HOOKS, .n_hooks = 1,
};

/* lab: an App that cannot run beside Tor */
static const char *const CONF_WITH[] = { "simplego.tor", NULL };
static const sg_service_desc_t CONF_SVC[] = {
    { "engine", svc_start, svc_stop, svc_on_lock, NULL, NULL, 4 * 1024, 0, SG_RADIO_BLE, 0, &c_conf },
};
static const sg_hook_t CONF_HOOKS[] = { { SG_HOOK_LOCK_STATE, NULL, &LOCKST, NULL } };
static const sg_app_desc_t LABCONF = {
    .sdk_version = SG_APP_SDK_VERSION, .id = "lab.conflict", .version = 1, .default_state = SG_APP_INSTALLED,
    .deactivate_policy = SG_APP_STOP_KEEP_DATA, .services = CONF_SVC, .n_services = 1,
    .hooks = CONF_HOOKS, .n_hooks = 1, .conflicts = CONF_WITH, .conflict_reason_key = "S_APP_LAB_CONFLICT",
};

/* malformed: a lock-state service without the hook */
static const sg_service_desc_t BAD_SVC[] = { { "x", svc_start, svc_stop, svc_on_lock, NULL, NULL, 0, 0, 0, 0, NULL } };
static const sg_app_desc_t BAD = {
    .sdk_version = SG_APP_SDK_VERSION, .id = "lab.bad", .services = BAD_SVC, .n_services = 1,
};

static const char *const DOCK_DEFAULTS[SG_DOCK_KEY_COUNT] = {
    "security",
    "simplego.incognito/standby", "simplego.incognito/deactivate", "free", "free",
    "host/mute", "simplego.incognito/memory_hint", "simplego.incognito/count_hint", "free",
    "simplego.incognito/standby",
};

static const sg_quickfn_t HOST_QF[] = {
    { "lock", "S_LOCK", qf_run, NULL, NULL },
    { "mute", "S_DK_MUTE", qf_run, NULL, NULL },
};

/* ======================================================================
 * helpers
 * ====================================================================*/

static int hooks_of(const char *id)
{
    int n = 0;
    for (int t = 0; t < SG_HOOK_TYPE_COUNT; t++) n += sg_hooks_of((sg_hook_type_t)t, id) != NULL;
    return n;
}

static long base_int, base_ps;
static int base_grants;

static void ledger_mark(void)
{
    base_int = s_ledger_int;
    base_ps = s_ledger_ps;
    base_grants = s_grants_open;
}

static int ledger_back(void)
{
    return s_ledger_int == base_int && s_ledger_ps == base_ps && s_grants_open == base_grants;
}

/* ======================================================================
 * cases
 * ====================================================================*/

static void case_setup(void)
{
    sg_apphost_init(&PORT);
    static const sg_apphost_hook_host_t HOST = { host_add, host_rm };
    for (int t = 0; t < SG_HOOK_TYPE_COUNT; t++) sg_apphost_set_hook_host((sg_hook_type_t)t, &HOST);
    sg_apphost_set_host_quickfns(HOST_QF, 2);
    CHECK(sg_apphost_add(&VAULT) == SG_APP_OK);
    CHECK(sg_apphost_add(&TOR) == SG_APP_OK);
    CHECK(sg_apphost_add(&INC) == SG_APP_OK);
    CHECK(sg_apphost_add(&LABFAIL) == SG_APP_OK);
    CHECK(sg_apphost_add(&LABBT) == SG_APP_OK);
    CHECK(sg_apphost_add(&LABCONF) == SG_APP_OK);
    CHECK(sg_apphost_add(&VAULT) == SG_APP_E_ARG);     /* twice */
    CHECK(sg_apphost_add(&BAD) == SG_APP_E_ARG);       /* lock-state service without its hook */
    sg_apphost_open();
    CHECK(sg_apphost_is_open());
    CHECK(sg_apphost_active("simplego.vault") && sg_apphost_active("simplego.incognito"));
    CHECK(sg_apphost_installed("simplego.tor") && !sg_apphost_active("simplego.tor"));
    CHECK(hooks_of("simplego.vault") == 3 && hooks_of("simplego.incognito") == 3 && hooks_of("simplego.tor") == 0);
    sg_dock_load(DOCK_DEFAULTS);
    CHECK(s_dock_stored == 1);                          /* the migration stored them */
    CHECK(strcmp(sg_dock_get(SG_DOCK_RIGHT_1), "simplego.incognito/standby") == 0);
    CHECK(strcmp(sg_dock_get(SG_DOCK_DOUBLE_TAP), "simplego.incognito/standby") == 0);
    CHECK(sg_apphost_quickfn("simplego.incognito/memory_hint") != NULL);
    CHECK(sg_apphost_quickfn("host/lock") != NULL);
    CHECK(sg_apphost_quickfn("host/nothing") == NULL);
    printf("setup: %d ok\n", s_ok);
}

static void case_cycles(const char *id, counter_t *c, int expect_hooks_active)
{
    int bad0 = s_bad;
    sg_app_err_t e;
    ledger_mark();
    int wipes0 = c->wipes + c->svc_wipes;
    for (int i = 0; i < 20; i++) {
        if (!sg_apphost_installed(id)) CHECK(sg_apphost_install(id) == SG_APP_OK);
        if (!sg_apphost_active(id)) {
            e = sg_apphost_activate(id, false);
            CHECK(e == SG_APP_OK);
        }
        CHECK(sg_apphost_active(id));
        CHECK(hooks_of(id) == expect_hooks_active);
        e = sg_apphost_deactivate(id);
        CHECK(e == SG_APP_OK);
        CHECK(!sg_apphost_active(id));
        const sg_app_desc_t *d = sg_apphost_find(id);
        if (d->deactivate_policy == SG_APP_STOP_KEEP_DATA) {
            CHECK(hooks_of(id) == 0);
            CHECK(sg_apphost_running(id) == 0);
            CHECK(ledger_back());
        } else {
            /* hidden: only the visible hooks went */
            CHECK(sg_hooks_of(SG_HOOK_SECTION_ENTRY, id) == NULL && sg_hooks_of(SG_HOOK_QUICK_FN, id) == NULL);
            CHECK(sg_hooks_of(SG_HOOK_WIPE, id) != NULL);
        }
        e = sg_apphost_activate(id, false);
        CHECK(e == SG_APP_OK);
        CHECK(hooks_of(id) == expect_hooks_active);
        int w = c->wipes + c->svc_wipes;
        e = sg_apphost_remove(id);
        CHECK(e == SG_APP_OK);
        CHECK(!sg_apphost_installed(id));
        CHECK(hooks_of(id) == 0);
        CHECK(sg_apphost_running(id) == 0);
        CHECK(ledger_back());
        /* the wipe ran once per Remove (Tor: its service's and the App's) */
        CHECK(c->wipes + c->svc_wipes - w == (strcmp(id, "simplego.tor") == 0 ? 2 : 1));
        CHECK(sg_apphost_remove(id) == SG_APP_E_NOT_INSTALLED);
    }
    CHECK(c->wipes + c->svc_wipes - wipes0 == 20 * (strcmp(id, "simplego.tor") == 0 ? 2 : 1));
    /* installed again for the next cases (Tor off, the others on) */
    CHECK(sg_apphost_install(id) == SG_APP_OK);
    if (strcmp(id, "simplego.tor") != 0) CHECK(sg_apphost_activate(id, false) == SG_APP_OK);
    printf("20 cycles %s: %s (ledger internal %ld, PSRAM %ld, grants %d)\n", id, s_bad == bad0 ? "ok" : "FAILED",
           s_ledger_int, s_ledger_ps, s_grants_open);
}

static void case_rollback(void)
{
    int bad0 = s_bad;
    ledger_mark();
    int add0[SG_HOOK_TYPE_COUNT], rm0[SG_HOOK_TYPE_COUNT];
    memcpy(add0, s_host_add, sizeof(add0));
    memcpy(rm0, s_host_rm, sizeof(rm0));
    /* a service fails in the middle (the first one started, the second fails) */
    c_fail.fail_start = 1;
    int bt_starts = c_bt.starts, bt_stops = c_bt.stops;
    CHECK(sg_apphost_activate("lab.fail", false) == SG_APP_E_FAIL);
    CHECK(!sg_apphost_active("lab.fail"));
    CHECK(hooks_of("lab.fail") == 0);
    CHECK(sg_apphost_running("lab.fail") == 0);
    CHECK(ledger_back());
    CHECK(c_bt.starts == bt_starts + 1 && c_bt.stops == bt_stops + 1);     /* the first one started and stopped */
    CHECK(sg_apphost_quickfn("lab.fail/ping") == NULL);
    /* every hook the host added was removed again */
    for (int t = 0; t < SG_HOOK_TYPE_COUNT; t++) CHECK(s_host_add[t] - add0[t] == s_host_rm[t] - rm0[t]);
    c_fail.fail_start = 0;
    /* the host refuses a hook (status_line, the third type) */
    s_refuse_type = SG_HOOK_STATUS_LINE;
    CHECK(sg_apphost_activate("lab.fail", false) == SG_APP_E_FAIL);
    CHECK(hooks_of("lab.fail") == 0 && sg_apphost_running("lab.fail") == 0 && ledger_back());
    /* a grant that does not fit: nothing changes */
    long f = s_free_int;
    s_free_int = 60 * 1024;
    CHECK(sg_apphost_activate("lab.fail", false) == SG_APP_E_NO_MEMORY);
    CHECK(hooks_of("lab.fail") == 0 && sg_apphost_running("lab.fail") == 0 && ledger_back());
    s_free_int = f;
    /* the record cannot be stored: undone */
    s_rec_fail = 1;
    CHECK(sg_apphost_activate("lab.fail", false) == SG_APP_E_FAIL);
    CHECK(!sg_apphost_active("lab.fail") && hooks_of("lab.fail") == 0 && sg_apphost_running("lab.fail") == 0);
    CHECK(ledger_back());
    /* and then it works */
    CHECK(sg_apphost_activate("lab.fail", false) == SG_APP_OK);
    CHECK(hooks_of("lab.fail") == 5 && sg_apphost_running("lab.fail") == 2);
    CHECK(s_ledger_int - base_int == 24 * 1024 && s_ledger_ps - base_ps == 64 * 1024 + 1024 * 1024);
    CHECK(sg_apphost_deactivate("lab.fail") == SG_APP_OK);
    CHECK(ledger_back());
    printf("rollback: %s\n", s_bad == bad0 ? "ok" : "FAILED");
}

static void case_locks(void)
{
    int bad0 = s_bad;
    CHECK(sg_apphost_activate("simplego.tor", false) == SG_APP_OK);
    CHECK(sg_apphost_activate("lab.bt", false) == SG_APP_OK);
    s_order[0] = 0;
    sg_apphost_lock_state(SG_LOCK_STANDBY);
    CHECK(strcmp(s_order, "bt:0 tor:0 ") == 0);         /* reverse order of activation */
    /* activated the other way round: heard the other way round */
    CHECK(sg_apphost_deactivate("simplego.tor") == SG_APP_OK);
    CHECK(sg_apphost_activate("simplego.tor", false) == SG_APP_OK);
    s_order[0] = 0;
    sg_apphost_lock_state(SG_LOCK_STANDBY);
    CHECK(strcmp(s_order, "tor:0 bt:0 ") == 0);
    /* a stopped service hears nothing */
    CHECK(sg_apphost_deactivate("lab.bt") == SG_APP_OK);
    s_order[0] = 0;
    sg_apphost_lock_state(SG_LOCK_STANDBY);
    CHECK(strcmp(s_order, "tor:0 ") == 0);
    CHECK(sg_apphost_activate("lab.bt", false) == SG_APP_OK);
    /* Deactivated: the profile closes; every hook and grant goes */
    ledger_mark();
    s_order[0] = 0;
    sg_apphost_close(SG_LOCK_DEACTIVATED);
    CHECK(strcmp(s_order, "bt:1 tor:1 ") == 0);
    sg_apphost_stats_t st;
    sg_apphost_stats(&st);
    CHECK(st.hooks_total == 0 && st.grants == 0 && st.running == 0);
    CHECK(s_ledger_int == 0 && s_ledger_ps == 0 && s_grants_open == 0);
    CHECK(!sg_apphost_is_open());
    sg_apphost_lock_state(SG_LOCK_STANDBY);             /* closed: nobody hears */
    /* the profile again: the records bring the same Apps back (resumed) */
    sg_apphost_open();
    CHECK(sg_apphost_active("simplego.tor") && sg_apphost_active("lab.bt"));
    CHECK(sg_apphost_running("simplego.tor") == 1 && sg_apphost_running("lab.bt") == 1);
    /* the resume follows the descriptors' order: Tor before lab.bt */
    s_order[0] = 0;
    sg_apphost_close(SG_LOCK_PROFILE_SWITCH);
    CHECK(strcmp(s_order, "bt:2 tor:2 ") == 0);
    sg_apphost_open();
    CHECK(sg_apphost_deactivate("lab.bt") == SG_APP_OK);
    CHECK(sg_apphost_deactivate("simplego.tor") == SG_APP_OK);
    CHECK(s_ledger_int == 0 && s_ledger_ps == 0);
    printf("lock states: %s\n", s_bad == bad0 ? "ok" : "FAILED");
}

static void case_conflicts(void)
{
    int bad0 = s_bad;
    const sg_app_desc_t *cf[4];
    bool blocked;
    CHECK(sg_apphost_activate("simplego.tor", false) == SG_APP_OK);
    CHECK(sg_apphost_conflicts("lab.conflict", cf, 4, &blocked) == 1 && cf[0] == &TOR && !blocked);
    CHECK(strcmp(sg_apphost_conflict_reason(&LABCONF, &TOR), "S_APP_LAB_CONFLICT") == 0);
    CHECK(strcmp(sg_apphost_conflict_reason(&TOR, &LABCONF), "S_APP_LAB_CONFLICT") == 0);
    CHECK(sg_apphost_conflict_applies("lab.conflict") && sg_apphost_conflict_applies("simplego.tor"));
    CHECK(!sg_apphost_conflict_applies("simplego.vault"));
    /* not confirmed: nothing changes */
    ledger_mark();
    CHECK(sg_apphost_activate("lab.conflict", false) == SG_APP_E_CONFLICT);
    CHECK(!sg_apphost_active("lab.conflict") && sg_apphost_active("simplego.tor") && ledger_back());
    /* confirmed: Tor goes off, the lab App on */
    CHECK(sg_apphost_activate("lab.conflict", true) == SG_APP_OK);
    CHECK(sg_apphost_active("lab.conflict") && !sg_apphost_active("simplego.tor"));
    CHECK(sg_apphost_running("simplego.tor") == 0 && hooks_of("simplego.tor") == 0);
    /* the other way: Tor's Activate is the one that needs the confirmation */
    CHECK(sg_apphost_activate("simplego.tor", false) == SG_APP_E_CONFLICT);
    CHECK(sg_apphost_deactivate("lab.conflict") == SG_APP_OK);
    /* a required Tor blocks it */
    CHECK(sg_apphost_activate("simplego.tor", false) == SG_APP_OK);
    CHECK(sg_apphost_set_required("simplego.tor", true) == SG_APP_OK);
    CHECK(sg_apphost_activate("lab.conflict", true) == SG_APP_E_BLOCKED);
    CHECK(sg_apphost_active("simplego.tor") && !sg_apphost_active("lab.conflict"));
    CHECK(sg_apphost_deactivate("simplego.tor") == SG_APP_E_REQUIRED);
    CHECK(sg_apphost_remove("simplego.tor") == SG_APP_E_REQUIRED);
    CHECK(sg_apphost_set_required("simplego.tor", false) == SG_APP_OK);
    /* a confirmed Activate that fails later brings the stopped App back */
    c_conf.fail_start = 1;
    CHECK(sg_apphost_activate("lab.conflict", true) == SG_APP_E_FAIL);
    CHECK(sg_apphost_active("simplego.tor") && sg_apphost_running("simplego.tor") == 1);
    CHECK(!sg_apphost_active("lab.conflict") && hooks_of("lab.conflict") == 0);
    c_conf.fail_start = 0;
    CHECK(sg_apphost_deactivate("simplego.tor") == SG_APP_OK);
    CHECK(s_ledger_int == 0 && s_ledger_ps == 0 && s_grants_open == 0);
    printf("conflicts: %s\n", s_bad == bad0 ? "ok" : "FAILED");
}

static void case_dock(void)
{
    int bad0 = s_bad;
    if (!sg_apphost_installed("simplego.incognito")) sg_apphost_install("simplego.incognito");
    if (!sg_apphost_active("simplego.incognito")) CHECK(sg_apphost_activate("simplego.incognito", false) == SG_APP_OK);
    /* the user's assignment */
    CHECK(sg_dock_set(SG_DOCK_RIGHT_1, "simplego.incognito/standby"));
    CHECK(sg_dock_set(SG_DOCK_RIGHT_2, "simplego.incognito/deactivate"));
    CHECK(sg_dock_set(SG_DOCK_LEFT_1, "host/mute"));
    CHECK(sg_dock_set(SG_DOCK_LEFT_2, "simplego.incognito/memory_hint"));
    CHECK(sg_dock_set(SG_DOCK_DOUBLE_TAP, "simplego.incognito/deactivate"));
    CHECK(!sg_dock_set(SG_DOCK_LEFT_3, "simplego.incognito/nothing"));   /* not a function of it */
    CHECK(!sg_dock_set(SG_DOCK_LEFT_3, "simplego.tor/on"));              /* not active, no such function */
    CHECK(!sg_dock_set(SG_DOCK_DOUBLE_TAP, "free"));                     /* the double tap is never empty */
    CHECK(!sg_dock_set(SG_DOCK_LEFT_3, "A/B"));
    /* deactivated: every slot that pointed to it is free, the double tap host/lock */
    CHECK(sg_apphost_deactivate("simplego.incognito") == SG_APP_OK);
    CHECK(strcmp(sg_dock_get(SG_DOCK_RIGHT_1), "free") == 0 && strcmp(sg_dock_get(SG_DOCK_RIGHT_2), "free") == 0);
    CHECK(strcmp(sg_dock_get(SG_DOCK_LEFT_2), "free") == 0);
    CHECK(strcmp(sg_dock_get(SG_DOCK_LEFT_1), "host/mute") == 0);       /* the host's stays */
    CHECK(strcmp(sg_dock_get(SG_DOCK_DOUBLE_TAP), "host/lock") == 0);
    CHECK(sg_apphost_quickfn("simplego.incognito/standby") == NULL);
    CHECK(strstr(s_dock_store, "dock.right.1=free\n") != NULL);          /* stored */
    /* activated again: the slots are not refilled */
    CHECK(sg_apphost_activate("simplego.incognito", false) == SG_APP_OK);
    CHECK(strcmp(sg_dock_get(SG_DOCK_RIGHT_1), "free") == 0);
    CHECK(strcmp(sg_dock_get(SG_DOCK_DOUBLE_TAP), "host/lock") == 0);
    /* Remove acts the same way */
    CHECK(sg_dock_set(SG_DOCK_RIGHT_3, "simplego.incognito/count_hint"));
    CHECK(sg_apphost_remove("simplego.incognito") == SG_APP_OK);
    CHECK(strcmp(sg_dock_get(SG_DOCK_RIGHT_3), "free") == 0);
    /* loading: a stored token of an App that is not active becomes free */
    strcpy(s_dock_store, "dock.package=security\ndock.right.1=simplego.incognito/standby\n"
                         "dock.double_tap=simplego.incognito/standby\ndock.left.1=host/mute\n");
    s_dock_len = strlen(s_dock_store);
    sg_dock_load(DOCK_DEFAULTS);
    CHECK(strcmp(sg_dock_get(SG_DOCK_RIGHT_1), "free") == 0);
    CHECK(strcmp(sg_dock_get(SG_DOCK_DOUBLE_TAP), "host/lock") == 0);
    CHECK(strcmp(sg_dock_get(SG_DOCK_PACKAGE), "security") == 0);
    CHECK(strcmp(sg_dock_get(SG_DOCK_LEFT_1), "host/mute") == 0);
    /* a malformed record: the keys that are there count, the rest defaults */
    strcpy(s_dock_store, "garbage\ndock.left.4=../x\n");
    s_dock_len = strlen(s_dock_store);
    sg_dock_load(DOCK_DEFAULTS);
    CHECK(strcmp(sg_dock_get(SG_DOCK_LEFT_4), "free") == 0);
    CHECK(strcmp(sg_dock_get(SG_DOCK_LEFT_1), "host/mute") == 0);
    sg_apphost_install("simplego.incognito");
    CHECK(sg_apphost_activate("simplego.incognito", false) == SG_APP_OK);
    printf("dock keys: %s\n", s_bad == bad0 ? "ok" : "FAILED");
}

/* a service that does not stop in its time: it keeps running with its
 * grant, its hooks go, the record is off; Deactivate again stops it */
static void case_stop_fail(void)
{
    int bad0 = s_bad;
    ledger_mark();
    CHECK(sg_apphost_activate("simplego.tor", false) == SG_APP_OK);
    c_tor.fail_stop = 1;
    CHECK(sg_apphost_deactivate("simplego.tor") == SG_APP_E_STOP);
    CHECK(!sg_apphost_active("simplego.tor") && hooks_of("simplego.tor") == 0);
    CHECK(sg_apphost_running("simplego.tor") == 1);
    CHECK(s_ledger_int - base_int == 48 * 1024 && s_grants_open == base_grants + 1);  /* its grant kept */
    CHECK(sg_apphost_deactivate("simplego.tor") == SG_APP_OK);                       /* tried again */
    CHECK(sg_apphost_running("simplego.tor") == 0 && ledger_back());
    /* Phone 30: the stop ends late, after its time: Activate starts the
     * service again instead of taking it for running */
    CHECK(sg_apphost_activate("simplego.tor", false) == SG_APP_OK);
    c_tor.fail_stop = 1;
    CHECK(sg_apphost_deactivate("simplego.tor") == SG_APP_E_STOP);
    c_tor.running = 0;
    int n = c_tor.starts;
    c_tor.fail_start = 1;       /* a start that fails: not active, still to be stopped */
    CHECK(sg_apphost_activate("simplego.tor", false) == SG_APP_E_FAIL);
    CHECK(!sg_apphost_active("simplego.tor") && sg_apphost_running("simplego.tor") == 1);
    c_tor.fail_start = 0;
    CHECK(sg_apphost_activate("simplego.tor", false) == SG_APP_OK);
    CHECK(c_tor.starts == n + 1 && c_tor.running == 1 && sg_apphost_running("simplego.tor") == 1);
    CHECK(s_grants_open == base_grants + 1);
    CHECK(sg_apphost_deactivate("simplego.tor") == SG_APP_OK && c_tor.running == 0 && ledger_back());
    /* Remove: a service that does not stop stops it before any wipe */
    CHECK(sg_apphost_activate("simplego.tor", false) == SG_APP_OK);
    int w = c_tor.wipes;
    c_tor.fail_stop = 1;
    CHECK(sg_apphost_remove("simplego.tor") == SG_APP_E_STOP);
    CHECK(c_tor.wipes == w && sg_apphost_installed("simplego.tor") && !sg_apphost_active("simplego.tor"));
    CHECK(sg_apphost_remove("simplego.tor") == SG_APP_OK && c_tor.wipes == w + 1 && ledger_back());
    CHECK(sg_apphost_install("simplego.tor") == SG_APP_OK);
    printf("stop that does not end: %s\n", s_bad == bad0 ? "ok" : "FAILED");
}

/* Phone 34: a service reports that it has ended after its time */
static void case_late_end(void)
{
    int bad0 = s_bad;
    ledger_mark();
    CHECK(sg_apphost_activate("simplego.tor", false) == SG_APP_OK);
    /* a report about a running service changes nothing */
    sg_apphost_service_ended("simplego.tor", "tor");
    CHECK(sg_apphost_running("simplego.tor") == 1 && s_grants_open == base_grants + 1);
    c_tor.fail_stop = 1;
    CHECK(sg_apphost_deactivate("simplego.tor") == SG_APP_E_STOP);
    CHECK(sg_apphost_running("simplego.tor") == 1 && s_grants_open == base_grants + 1);
    /* unknown names */
    sg_apphost_service_ended("simplego.tor", "nothing");
    sg_apphost_service_ended("simplego.nothing", "tor");
    sg_apphost_service_ended("simplego.tor", NULL);
    CHECK(sg_apphost_running("simplego.tor") == 1);
    /* the end: not running, the grant released, off, no record written */
    int stops = c_tor.stops, saves = s_rec_saves;
    c_tor.running = 0;
    sg_apphost_service_ended("simplego.tor", "tor");
    CHECK(sg_apphost_running("simplego.tor") == 0 && ledger_back());
    CHECK(!sg_apphost_active("simplego.tor") && sg_apphost_installed("simplego.tor"));
    CHECK(c_tor.stops == stops && s_rec_saves == saves && !sg_apphost_busy());
    /* a second report: nothing left to do */
    sg_apphost_service_ended("simplego.tor", "tor");
    CHECK(sg_apphost_running("simplego.tor") == 0 && ledger_back());
    /* started again before the report: it stays running, with its grant */
    CHECK(sg_apphost_activate("simplego.tor", false) == SG_APP_OK);
    c_tor.fail_stop = 1;
    CHECK(sg_apphost_deactivate("simplego.tor") == SG_APP_E_STOP);
    CHECK(sg_apphost_activate("simplego.tor", false) == SG_APP_OK);
    sg_apphost_service_ended("simplego.tor", "tor");
    CHECK(sg_apphost_running("simplego.tor") == 1 && s_grants_open == base_grants + 1);
    CHECK(sg_apphost_deactivate("simplego.tor") == SG_APP_OK && ledger_back());
    /* the report comes while the stop's own step still runs */
    CHECK(sg_apphost_activate("simplego.tor", false) == SG_APP_OK);
    c_tor.fail_stop = 1;
    s_end_during_stop = true;
    CHECK(sg_apphost_deactivate("simplego.tor") == SG_APP_E_STOP);
    s_end_during_stop = false;
    CHECK(sg_apphost_running("simplego.tor") == 0 && ledger_back() && !sg_apphost_busy());
    /* and while a stop in its time runs: nothing is counted twice */
    CHECK(sg_apphost_activate("simplego.tor", false) == SG_APP_OK);
    s_end_during_stop = true;
    CHECK(sg_apphost_deactivate("simplego.tor") == SG_APP_OK);
    s_end_during_stop = false;
    CHECK(sg_apphost_running("simplego.tor") == 0 && ledger_back());
    /* the profile closed meanwhile: a late report belongs to nobody */
    CHECK(sg_apphost_activate("simplego.tor", false) == SG_APP_OK);
    c_tor.fail_stop = 1;
    CHECK(sg_apphost_deactivate("simplego.tor") == SG_APP_E_STOP);
    sg_apphost_close(SG_LOCK_DEACTIVATED);
    sg_apphost_service_ended("simplego.tor", "tor");
    CHECK(!sg_apphost_busy());
    sg_apphost_open();
    CHECK(sg_apphost_running("simplego.tor") == 0 && sg_apphost_activate("simplego.tor", false) == SG_APP_OK);
    CHECK(sg_apphost_running("simplego.tor") == 1);
    CHECK(sg_apphost_deactivate("simplego.tor") == SG_APP_OK && sg_apphost_running("simplego.tor") == 0);
    printf("end after its time: %s\n", s_bad == bad0 ? "ok" : "FAILED");
}

static void case_wipe_fail_and_erase(void)
{
    int bad0 = s_bad;
    /* a wipe that does not confirm: Remove stops, the App stays installed and off */
    c_vault.fail_wipe = 1;
    CHECK(sg_apphost_remove("simplego.vault") == SG_APP_E_WIPE);
    CHECK(sg_apphost_installed("simplego.vault") && !sg_apphost_active("simplego.vault"));
    CHECK(hooks_of("simplego.vault") == 0);
    /* tried again: done */
    CHECK(sg_apphost_remove("simplego.vault") == SG_APP_OK);
    CHECK(!sg_apphost_installed("simplego.vault"));
    sg_apphost_install("simplego.vault");
    CHECK(sg_apphost_activate("simplego.vault", false) == SG_APP_OK);
    /* Erase all: every installed App's wipe, then the host's */
    CHECK(sg_apphost_activate("simplego.tor", false) == SG_APP_OK);
    int v = c_vault.wipes, t = c_tor.wipes, i = c_inc.wipes, h = s_host_erased;
    CHECK(sg_apphost_erase_all() == SG_APP_OK);
    CHECK(c_vault.wipes == v + 1 && c_tor.wipes == t + 1 && c_inc.wipes == i + 1 && s_host_erased == h + 1);
    sg_apphost_stats_t st;
    sg_apphost_stats(&st);
    CHECK(st.running == 0 && st.grants == 0);
    printf("wipe failure and erase all: %s\n", s_bad == bad0 ? "ok" : "FAILED");
}

/* a lock does not wait for a step: what the step does when it comes back */
static void case_lock_during_step(void)
{
    int bad0 = s_bad;
    const char *tor = "simplego.tor";
    /* Erase all left the records as they were: from off */
    if (sg_apphost_active(tor)) CHECK(sg_apphost_deactivate(tor) == SG_APP_OK);
    /* Deactivate, locked while the stop runs: it ends there, nothing recorded */
    CHECK(sg_apphost_activate(tor, false) == SG_APP_OK);
    s_during = 1;
    CHECK(sg_apphost_deactivate(tor) == SG_APP_E_PROFILE);
    CHECK(!sg_apphost_is_open() && !sg_apphost_busy());
    CHECK(s_rec_saves == s_saves_after && s_grants_open == 0);
    sg_apphost_open();
    CHECK(sg_apphost_active(tor) && sg_apphost_running(tor) == 1);      /* as recorded */
    /* the next profile opens while the stop runs: its state is left alone */
    uint32_t p = sg_apphost_profile();
    s_during = 2;
    CHECK(sg_apphost_deactivate(tor) == SG_APP_E_PROFILE);
    CHECK(sg_apphost_profile() == p + 1 && !sg_apphost_busy());
    CHECK(s_rec_saves == s_saves_after);
    CHECK(sg_apphost_active(tor) && sg_apphost_running(tor) == 1 && hooks_of(tor) == 4);
    CHECK(sg_apphost_deactivate(tor) == SG_APP_OK);
    CHECK(s_ledger_int == 0 && s_grants_open == 0);
    /* Activate, locked while the service starts: not recorded */
    s_during = 1;
    CHECK(sg_apphost_activate(tor, false) == SG_APP_E_PROFILE);
    CHECK(s_rec_saves == s_saves_after && s_grants_open == 0 && !sg_apphost_busy());
    sg_apphost_open();
    CHECK(!sg_apphost_active(tor) && sg_apphost_running(tor) == 0 && hooks_of(tor) == 0);
    s_during = 2;
    CHECK(sg_apphost_activate(tor, false) == SG_APP_E_PROFILE);
    CHECK(s_rec_saves == s_saves_after && !sg_apphost_active(tor) && s_grants_open == 0);
    /* Remove, the next profile open before the stop ends: no wipe, installed */
    CHECK(sg_apphost_activate(tor, false) == SG_APP_OK);
    int w = c_tor.wipes, v = c_tor.svc_wipes;
    s_during = 2;
    CHECK(sg_apphost_remove(tor) == SG_APP_E_PROFILE);
    CHECK(c_tor.wipes == w && c_tor.svc_wipes == v && sg_apphost_installed(tor));
    CHECK(s_rec_saves == s_saves_after && !sg_apphost_busy());
    /* the next profile open during the first wipe: the second does not run */
    CHECK(sg_apphost_deactivate(tor) == SG_APP_OK);
    CHECK(sg_apphost_activate("simplego.vault", false) == SG_APP_OK);
    s_during = 2;
    CHECK(sg_apphost_remove("simplego.vault") == SG_APP_E_PROFILE);
    CHECK(sg_apphost_installed("simplego.vault") && s_rec_saves == s_saves_after);
    /* Remove, only locked: the confirmed wipe is finished */
    CHECK(sg_apphost_activate(tor, false) == SG_APP_OK);
    w = c_tor.wipes;
    s_during = 1;
    CHECK(sg_apphost_remove(tor) == SG_APP_OK);
    CHECK(c_tor.wipes == w + 1 && !sg_apphost_busy());
    sg_apphost_open();
    CHECK(!sg_apphost_installed(tor) && s_grants_open == 0);
    CHECK(sg_apphost_install(tor) == SG_APP_OK);
    printf("lock during a step: %s\n", s_bad == bad0 ? "ok" : "FAILED");
}

int main(int argc, char **argv)
{
    s_verbose = argc > 1 && strcmp(argv[1], "-v") == 0;
    case_setup();
    case_cycles("simplego.vault", &c_vault, 3);
    case_cycles("simplego.tor", &c_tor, 4);
    case_cycles("simplego.incognito", &c_inc, 3);
    case_rollback();
    case_locks();
    case_conflicts();
    case_dock();
    case_stop_fail();
    case_late_end();
    case_wipe_fail_and_erase();
    case_lock_during_step();
    printf("%d ok, %d failed\n%s\n", s_ok, s_bad, s_bad ? "FAIL" : "PASS");
    return s_bad ? 1 : 0;
}
