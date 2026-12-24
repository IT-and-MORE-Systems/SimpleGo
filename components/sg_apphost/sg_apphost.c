/**
 * SimpleGo - sg_apphost.c
 * The App host core: manager, hook registry, conflicts, the Dock's keys
 * (sg_apphost.h).
 *
 * Copyright (C) 2026 Sascha Dämgen, IT & MORE Systems
 * SPDX-License-Identifier: AGPL-3.0
 */
#include "sg_apphost.h"

#include <stdarg.h>
#include <stdio.h>
#include <string.h>

typedef struct {
    const sg_app_desc_t *d;
    sg_app_rec_t rec;
    uint8_t running;            /* bit per service: started and not stopped */
    uint8_t stopping;           /* of those: told to stop, not stopped in its time */
    uint8_t ended;              /* reported ended (sg_apphost_service_ended), not looked at yet */
    uint8_t granted;            /* bit per service: a grant held */
    int grant[SG_APPHOST_SVC_MAX];
} app_t;

typedef struct {
    uint8_t app, hook;          /* indexes into the Apps and the App's hooks */
    uint16_t seq;               /* the order of registration */
} reg_t;

typedef struct {
    app_t app[SG_APPHOST_APPS_MAX];
    int n;
    reg_t reg[SG_APPHOST_HOOKS_MAX];
    int nreg;
    uint16_t seq;
    bool open;
    bool busy;
    volatile uint32_t profile;  /* counts the profiles opened */
    sg_apphost_hook_host_t host[SG_HOOK_TYPE_COUNT];
    const sg_quickfn_t *hostfn;
    uint8_t n_hostfn;
    char dock[SG_DOCK_KEY_COUNT][SG_TOKEN_MAX];
    bool dock_loaded;
} state_t;

static const sg_apphost_port_t *P;
static state_t *S;

/* ======================================================================
 * small helpers
 * ====================================================================*/

static void logf_(const char *fmt, ...)
{
    if (!P || !P->log) return;
    char line[200];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(line, sizeof(line), fmt, ap);
    va_end(ap);
    P->log(line);
}

static void L(void)
{
    if (P && P->lock) P->lock();
}

static void U(void)
{
    if (P && P->unlock) P->unlock();
}

static const char *const HOOK_NAME[SG_HOOK_TYPE_COUNT] = {
    "settings_page", "section_entry", "status_line", "quick_fn", "lock_hint", "lock_unlock_path",
    "lock_surface", "boot_entry", "wipe", "lock_state", "radio_claim", "payload",
};

const char *sg_hook_type_name(sg_hook_type_t t)
{
    return t < SG_HOOK_TYPE_COUNT ? HOOK_NAME[t] : "?";
}

static const char *lock_name(sg_lock_state_t s)
{
    switch (s) {
    case SG_LOCK_STANDBY: return "standby";
    case SG_LOCK_DEACTIVATED: return "deactivated";
    case SG_LOCK_PROFILE_SWITCH: return "profile switch";
    default: return "?";
    }
}

const char *sg_apphost_err_name(sg_app_err_t e)
{
    switch (e) {
    case SG_APP_OK: return "ok";
    case SG_APP_E_FAIL: return "failed";
    case SG_APP_E_NO_MEMORY: return "no memory";
    case SG_APP_E_CONFLICT: return "conflict";
    case SG_APP_E_BLOCKED: return "blocked";
    case SG_APP_E_REQUIRED: return "required";
    case SG_APP_E_NOT_INSTALLED: return "not installed";
    case SG_APP_E_BUSY: return "busy";
    case SG_APP_E_WIPE: return "wipe failed";
    case SG_APP_E_ARG: return "bad argument";
    case SG_APP_E_STOP: return "did not stop";
    case SG_APP_E_PROFILE: return "profile closed";
    default: return "?";
    }
}

/* the hooks the HIDE_KEEP_RUNNING policy removes (section 4) */
static bool visible_hook(sg_hook_type_t t)
{
    return t == SG_HOOK_SECTION_ENTRY || t == SG_HOOK_QUICK_FN || t == SG_HOOK_STATUS_LINE ||
           t == SG_HOOK_LOCK_SURFACE || t == SG_HOOK_LOCK_UNLOCK_PATH || t == SG_HOOK_LOCK_HINT ||
           t == SG_HOOK_BOOT_ENTRY;
}

static int idx_of(const char *id)
{
    if (!S || !id) return -1;
    for (int i = 0; i < S->n; i++) {
        if (strcmp(S->app[i].d->id, id) == 0) return i;
    }
    return -1;
}

static int bits(uint32_t v)
{
    int n = 0;
    for (; v; v &= v - 1) n++;
    return n;
}

static bool list_has(const char *const *list, const char *id)
{
    for (int i = 0; list && list[i]; i++) {
        if (strcmp(list[i], id) == 0) return true;
    }
    return false;
}

/* ======================================================================
 * set-up
 * ====================================================================*/

void sg_apphost_init(const sg_apphost_port_t *port)
{
    P = port;
    if (!S && P && P->zalloc) S = P->zalloc(sizeof(state_t));
    if (!S) {
        logf_("app host: no memory for its state");
        return;
    }
    logf_("app host: up, state %u bytes", (unsigned)sizeof(state_t));
}

sg_app_err_t sg_apphost_add(const sg_app_desc_t *d)
{
    if (!S || !d || !d->id || d->sdk_version != SG_APP_SDK_VERSION) return SG_APP_E_ARG;
    if (S->n >= SG_APPHOST_APPS_MAX || idx_of(d->id) >= 0) return SG_APP_E_ARG;
    if (d->n_services > SG_APPHOST_SVC_MAX || d->n_hooks > 32) return SG_APP_E_ARG;
    if (strchr(d->id, '/') || strcmp(d->id, "host") == 0) return SG_APP_E_ARG;
    bool lock_hook = sg_app_hook(d, SG_HOOK_LOCK_STATE) != NULL;
    for (int s = 0; s < d->n_services; s++) {
        if (!d->services[s].id) return SG_APP_E_ARG;
        /* a service that wants the lock states needs its App's lock_state hook */
        if (d->services[s].svc_on_lock && !lock_hook) return SG_APP_E_ARG;
    }
    for (int h = 0; h < d->n_hooks; h++) {
        if (d->hooks[h].type >= SG_HOOK_TYPE_COUNT) return SG_APP_E_ARG;
    }
    L();
    app_t *a = &S->app[S->n++];
    memset(a, 0, sizeof(*a));
    a->d = d;
    for (int s = 0; s < SG_APPHOST_SVC_MAX; s++) a->grant[s] = -1;
    U();
    logf_("app host: %s added (%u service(s), %u hook(s), %u quick function(s))", d->id, d->n_services, d->n_hooks,
          d->n_quick);
    return SG_APP_OK;
}

void sg_apphost_set_hook_host(sg_hook_type_t t, const sg_apphost_hook_host_t *h)
{
    if (!S || t >= SG_HOOK_TYPE_COUNT) return;
    S->host[t] = h ? *h : (sg_apphost_hook_host_t){ 0 };
}

void sg_apphost_set_host_quickfns(const sg_quickfn_t *q, uint8_t n)
{
    if (!S) return;
    S->hostfn = q;
    S->n_hostfn = n;
}

/* ======================================================================
 * the hook registry
 * ====================================================================*/

static int reg_find(int a, int h)
{
    for (int i = 0; i < S->nreg; i++) {
        if (S->reg[i].app == a && S->reg[i].hook == h) return i;
    }
    return -1;
}

/* *added: the hook was not registered before */
static sg_app_err_t hook_add(int a, int h, bool *added)
{
    const sg_app_desc_t *d = S->app[a].d;
    const sg_hook_t *hk = &d->hooks[h];
    *added = false;
    L();
    if (reg_find(a, h) >= 0) {
        U();
        return SG_APP_OK;
    }
    if (S->nreg >= SG_APPHOST_HOOKS_MAX) {
        U();
        logf_("app host: %s hook %s: the registry is full", d->id, HOOK_NAME[hk->type]);
        return SG_APP_E_FAIL;
    }
    S->reg[S->nreg++] = (reg_t){ (uint8_t)a, (uint8_t)h, ++S->seq };
    U();
    if (S->host[hk->type].add) {
        sg_app_err_t e = S->host[hk->type].add(d, hk);
        if (e != SG_APP_OK) {
            L();
            int i = reg_find(a, h);
            if (i >= 0) {
                memmove(&S->reg[i], &S->reg[i + 1], (size_t)(S->nreg - i - 1) * sizeof(reg_t));
                S->nreg--;
            }
            U();
            logf_("app host: %s hook %s refused by the host (%s)", d->id, HOOK_NAME[hk->type], sg_apphost_err_name(e));
            return e;
        }
    }
    *added = true;
    return SG_APP_OK;
}

static void hook_remove(int a, int h)
{
    const sg_app_desc_t *d = S->app[a].d;
    L();
    int i = reg_find(a, h);
    if (i >= 0) {
        memmove(&S->reg[i], &S->reg[i + 1], (size_t)(S->nreg - i - 1) * sizeof(reg_t));
        S->nreg--;
    }
    U();
    if (i >= 0 && S->host[d->hooks[h].type].remove) S->host[d->hooks[h].type].remove(d, &d->hooks[h]);
}

/* Activate's order: by type (settings_page first, boot_entry last of the
 * section-4 list, then wipe, lock_state, radio_claim), within a type the
 * descriptor's order. *added: a bit per hook newly registered. */
static sg_app_err_t hooks_add(int a, uint32_t *added)
{
    const sg_app_desc_t *d = S->app[a].d;
    *added = 0;
    for (int t = 0; t < SG_HOOK_TYPE_COUNT; t++) {
        for (int h = 0; h < d->n_hooks; h++) {
            if ((int)d->hooks[h].type != t) continue;
            bool add = false;
            sg_app_err_t e = hook_add(a, h, &add);
            if (e != SG_APP_OK) return e;
            if (add) *added |= 1u << h;
        }
    }
    return SG_APP_OK;
}

/* the reverse order; mask: the hooks to remove (registered ones only) */
static void hooks_remove(int a, uint32_t mask)
{
    const sg_app_desc_t *d = S->app[a].d;
    for (int t = SG_HOOK_TYPE_COUNT - 1; t >= 0; t--) {
        for (int h = d->n_hooks - 1; h >= 0; h--) {
            if ((int)d->hooks[h].type == t && (mask & (1u << h))) hook_remove(a, h);
        }
    }
}

static uint32_t hooks_mask(int a, bool visible_only)
{
    const sg_app_desc_t *d = S->app[a].d;
    uint32_t m = 0;
    for (int h = 0; h < d->n_hooks; h++) {
        if (!visible_only || visible_hook(d->hooks[h].type)) m |= 1u << h;
    }
    return m;
}

static int hooks_of_app(int a)
{
    int n = 0;
    L();
    for (int i = 0; i < S->nreg; i++) n += S->reg[i].app == a;
    U();
    return n;
}

int sg_hooks_count(sg_hook_type_t t)
{
    if (!S) return 0;
    int n = 0;
    L();
    for (int i = 0; i < S->nreg; i++) n += S->app[S->reg[i].app].d->hooks[S->reg[i].hook].type == t;
    U();
    return n;
}

bool sg_hooks_at(sg_hook_type_t t, int k, const sg_app_desc_t **app, const sg_hook_t **hook)
{
    if (!S) return false;
    bool ok = false;
    L();
    for (int i = 0; i < S->nreg; i++) {
        const sg_app_desc_t *d = S->app[S->reg[i].app].d;
        const sg_hook_t *hk = &d->hooks[S->reg[i].hook];
        if (hk->type != t || k-- > 0) continue;
        if (app) *app = d;
        if (hook) *hook = hk;
        ok = true;
        break;
    }
    U();
    return ok;
}

const sg_hook_t *sg_hooks_of(sg_hook_type_t t, const char *id)
{
    int a = idx_of(id);
    if (a < 0) return NULL;
    const sg_hook_t *r = NULL;
    L();
    for (int i = 0; i < S->nreg && !r; i++) {
        if (S->reg[i].app != a) continue;
        const sg_hook_t *hk = &S->app[a].d->hooks[S->reg[i].hook];
        if (hk->type == t) r = hk;
    }
    U();
    return r;
}

const sg_hook_t *sg_app_hook(const sg_app_desc_t *d, sg_hook_type_t t)
{
    for (int h = 0; d && h < d->n_hooks; h++) {
        if (d->hooks[h].type == t) return &d->hooks[h];
    }
    return NULL;
}

/* ======================================================================
 * grants and services
 * ====================================================================*/

static void grants_release(int a, uint8_t mask)
{
    app_t *x = &S->app[a];
    for (int s = x->d->n_services - 1; s >= 0; s--) {
        uint8_t b = (uint8_t)(1u << s);
        if (!(mask & b) || !(x->granted & b)) continue;
        if (P->release && x->grant[s] >= 0) P->release(x->grant[s]);
        x->grant[s] = -1;
        x->granted &= (uint8_t)~b;
    }
}

/* a grant for every service that holds none; *took: the ones taken now */
static sg_app_err_t grants_take(int a, bool resume, uint8_t *took)
{
    app_t *x = &S->app[a];
    *took = 0;
    for (int s = 0; s < x->d->n_services; s++) {
        uint8_t b = (uint8_t)(1u << s);
        if (x->granted & b) continue;
        int h = -1;
        sg_app_err_t e = P->grant ? P->grant(x->d, &x->d->services[s], resume, &h) : SG_APP_OK;
        if (e != SG_APP_OK) {
            logf_("app host: %s/%s: no grant (%s)", x->d->id, x->d->services[s].id, sg_apphost_err_name(e));
            grants_release(a, *took);
            *took = 0;
            return SG_APP_E_NO_MEMORY;
        }
        x->grant[s] = h;
        x->granted |= b;
        *took |= b;
    }
    return SG_APP_OK;
}

/* a step keeps the number of the profile it began in (g): */
static bool next_open(uint32_t g)       /* another profile is open by now */
{
    return S->profile != g;
}

static bool closed(uint32_t g)          /* its own is not open any more */
{
    return !S->open || S->profile != g;
}

/* every running service in mask, in reverse; a service that did not stop
 * stays running (and keeps its grant): SG_APP_E_STOP */
static sg_app_err_t services_stop(int a, uint8_t mask, uint32_t g)
{
    app_t *x = &S->app[a];
    sg_app_err_t r = SG_APP_OK;
    for (int s = x->d->n_services - 1; s >= 0; s--) {
        uint8_t b = (uint8_t)(1u << s);
        if (!(mask & b) || !(x->running & b)) continue;
        const sg_service_desc_t *sv = &x->d->services[s];
        sg_app_err_t e = sv->svc_stop ? sv->svc_stop(sv->ctx) : SG_APP_OK;
        if (next_open(g)) return SG_APP_E_PROFILE;      /* its flags are not this step's any more */
        if (e != SG_APP_OK) {
            logf_("app host: %s/%s did not stop", x->d->id, sv->id);
            x->stopping |= b;
            r = SG_APP_E_STOP;
            continue;
        }
        x->running &= (uint8_t)~b;
        x->stopping &= (uint8_t)~b;
        logf_("app host: %s/%s stopped", x->d->id, sv->id);
    }
    return r;
}

/* every service that does not run; one that was told to stop and did not in
 * its time may have ended since: it is started again as well (svc_start only
 * makes sure that it runs) */
static sg_app_err_t services_start(int a, uint8_t *started, uint32_t g)
{
    app_t *x = &S->app[a];
    *started = 0;
    for (int s = 0; s < x->d->n_services; s++) {
        uint8_t b = (uint8_t)(1u << s);
        if ((x->running & b) && !(x->stopping & b)) continue;
        const sg_service_desc_t *sv = &x->d->services[s];
        sg_app_err_t e = sv->svc_start ? sv->svc_start(sv->ctx) : SG_APP_OK;
        if (next_open(g)) return SG_APP_E_PROFILE;
        if (e != SG_APP_OK) {
            logf_("app host: %s/%s did not start (%s)", x->d->id, sv->id, sg_apphost_err_name(e));
            services_stop(a, *started, g);
            *started = 0;
            return SG_APP_E_FAIL;
        }
        x->running |= b;
        x->stopping &= (uint8_t)~b;
        *started |= b;
        logf_("app host: %s/%s running", x->d->id, sv->id);
    }
    return SG_APP_OK;
}

/* ======================================================================
 * records
 * ====================================================================*/

static sg_app_rec_t rec_default(const sg_app_desc_t *d)
{
    sg_app_rec_t r = { 0 };
    r.installed = d->default_state != SG_APP_ABSENT;
    r.active = d->default_state == SG_APP_ACTIVE || d->default_state == SG_APP_REQUIRED;
    r.required = d->default_state == SG_APP_REQUIRED;
    return r;
}

static bool rec_save(int a, const sg_app_rec_t *r)
{
    app_t *x = &S->app[a];
    if (P->rec_save && !P->rec_save(x->d, r)) {
        logf_("app host: %s: record not stored", x->d->id);
        return false;
    }
    L();
    x->rec = *r;
    U();
    return true;
}

static void changed(int a)
{
    if (P->app_changed) P->app_changed(S->app[a].d);
}

/* ======================================================================
 * conflicts
 * ====================================================================*/

static bool pair_conflicts(const sg_app_desc_t *a, const sg_app_desc_t *b)
{
    return a != b && (list_has(a->conflicts, b->id) || list_has(b->conflicts, a->id));
}

const char *sg_apphost_conflict_reason(const sg_app_desc_t *a, const sg_app_desc_t *b)
{
    if (!a || !b) return NULL;
    if (list_has(a->conflicts, b->id) && a->conflict_reason_key) return a->conflict_reason_key;
    if (list_has(b->conflicts, a->id) && b->conflict_reason_key) return b->conflict_reason_key;
    return a->conflict_reason_key ? a->conflict_reason_key : b->conflict_reason_key;
}

static int conflicts_of(int a, int *out, int max, bool *blocked)
{
    int n = 0;
    if (blocked) *blocked = false;
    for (int j = 0; j < S->n; j++) {
        app_t *y = &S->app[j];
        if (j == a || !pair_conflicts(S->app[a].d, y->d)) continue;
        if (!y->rec.active && !y->running) continue;
        if (y->rec.required && blocked) *blocked = true;
        if (n < max) out[n] = j;
        n++;
    }
    /* a required App that is itself the one to stop blocks too */
    return n;
}

int sg_apphost_conflicts(const char *id, const sg_app_desc_t **out, int max, bool *blocked)
{
    int a = idx_of(id);
    if (a < 0) return 0;
    int j[SG_APPHOST_APPS_MAX];
    int n = conflicts_of(a, j, SG_APPHOST_APPS_MAX, blocked);
    for (int i = 0; i < n && i < max && out; i++) out[i] = S->app[j[i]].d;
    return n;
}

bool sg_apphost_conflict_applies(const char *id)
{
    int a = idx_of(id);
    if (a < 0 || !S->app[a].rec.installed) return false;
    for (int j = 0; j < S->n; j++) {
        app_t *y = &S->app[j];
        if (j == a || !y->rec.installed || !pair_conflicts(S->app[a].d, y->d)) continue;
        if (S->app[a].rec.active || y->rec.active) return true;
    }
    return false;
}

/* ======================================================================
 * the lifecycle
 * ====================================================================*/

static bool begin(void)
{
    if (!S) return false;
    L();
    bool ok = !S->busy;
    if (ok) S->busy = true;
    U();
    return ok;
}

/* Services that were told to stop, outlasted their time and have ended since
 * (sg_apphost_service_ended): not running any more, their grants released.
 * A report about a service that is not in that state changes nothing: it
 * stopped in its time, or it was started again. Within a step. */
static void settle(int a)
{
    app_t *x = &S->app[a];
    L();
    uint8_t gone = S->open ? (uint8_t)(x->ended & x->stopping & x->running) : 0;
    x->ended = 0;
    x->running &= (uint8_t)~gone;
    x->stopping &= (uint8_t)~gone;
    U();
    if (!gone) return;
    grants_release(a, gone);
    for (int s = 0; s < x->d->n_services; s++)
        if (gone & (1u << s)) logf_("app host: %s/%s stopped, after its time", x->d->id, x->d->services[s].id);
    changed(a);
}

static void end(void)
{
    for (;;) {
        int a = 0;
        L();
        while (a < S->n && !S->app[a].ended) a++;
        if (a == S->n) S->busy = false;
        U();
        if (a == S->n) return;
        settle(a);
    }
}

void sg_apphost_service_ended(const char *id, const char *service)
{
    int a = idx_of(id);
    if (a < 0 || !service) return;
    app_t *x = &S->app[a];
    for (int s = 0; s < x->d->n_services; s++) {
        if (strcmp(x->d->services[s].id, service) != 0) continue;
        L();
        x->ended |= (uint8_t)(1u << s);
        U();
        /* a step that runs looks at it when it ends */
        if (begin()) end();
        return;
    }
}

/* a step whose profile closed ends here; with a next one open, that one's
 * sg_apphost_open() has taken "busy" over */
static sg_app_err_t abandon(const char *id, uint32_t g)
{
    logf_("app host: %s: the profile closed while the step ran: nothing more of it is done", id);
    if (!next_open(g)) end();
    return SG_APP_E_PROFILE;
}

bool sg_apphost_busy(void)
{
    return S && S->busy;
}

/* everything of the App down (services stopped, every hook removed in
 * reverse, the grants of the stopped services released); the record is not
 * touched. SG_APP_E_STOP: a service still runs (and keeps its grant) */
static sg_app_err_t take_down(int a, uint32_t g)
{
    sg_app_err_t e = services_stop(a, 0xFF, g);
    if (e == SG_APP_E_PROFILE) return e;
    hooks_remove(a, hooks_mask(a, false));
    grants_release(a, (uint8_t)~S->app[a].running);
    return e;
}

static sg_app_err_t activate_in(int a, bool confirmed, bool resume, uint32_t g);

/* conflicting Apps the user agreed to stop: they are switched off (their
 * services stopped whatever their policy), and back on if Activate fails */
static void conflicts_undo(const int *stopped, int ns, uint32_t g)
{
    for (int i = ns - 1; i >= 0 && !closed(g); i--) {
        sg_app_err_t e = activate_in(stopped[i], true, false, g);
        logf_("app host: %s back on after a failed Activate: %s", S->app[stopped[i]].d->id, sg_apphost_err_name(e));
    }
}

static sg_app_err_t activate_in(int a, bool confirmed, bool resume, uint32_t g)
{
    app_t *x = &S->app[a];
    const sg_app_desc_t *d = x->d;
    if (!x->rec.installed) return SG_APP_E_NOT_INSTALLED;
    uint32_t visible = hooks_mask(a, true);
    if (!resume && x->rec.active) return SG_APP_OK;

    /* 1. conflicts */
    int cj[SG_APPHOST_APPS_MAX], stopped[SG_APPHOST_APPS_MAX], ns = 0;
    bool blocked = false;
    int nc = conflicts_of(a, cj, SG_APPHOST_APPS_MAX, &blocked);
    if (nc > 0) {
        if (blocked) {
            logf_("app host: %s: blocked by a required App it conflicts with", d->id);
            return SG_APP_E_BLOCKED;
        }
        if (resume) {
            logf_("app host: %s not resumed: an App it conflicts with runs", d->id);
            return SG_APP_E_CONFLICT;
        }
        if (!confirmed) return SG_APP_E_CONFLICT;
        for (int i = 0; i < nc && i < SG_APPHOST_APPS_MAX; i++) {
            int j = cj[i];
            sg_app_err_t down = take_down(j, g);
            if (down == SG_APP_E_PROFILE || closed(g)) return SG_APP_E_PROFILE;
            if (down != SG_APP_OK) {
                /* it is going off but did not stop: nothing of the new App
                 * starts beside it */
                sg_app_rec_t r = S->app[j].rec;
                r.active = 0;
                rec_save(j, &r);
                sg_dock_app_gone(S->app[j].d->id);
                changed(j);
                conflicts_undo(stopped, ns, g);
                logf_("app host: %s not activated: %s did not stop", d->id, S->app[j].d->id);
                return SG_APP_E_STOP;
            }
            sg_app_rec_t r = S->app[j].rec;
            r.active = 0;
            rec_save(j, &r);
            sg_dock_app_gone(S->app[j].d->id);
            stopped[ns++] = j;
            changed(j);
            logf_("app host: %s switched off for %s (conflict confirmed)", S->app[j].d->id, d->id);
        }
    }

    /* 2. grants */
    uint8_t took = 0;
    sg_app_err_t e = grants_take(a, resume, &took);
    if (e != SG_APP_OK) {
        conflicts_undo(stopped, ns, g);
        return e;
    }

    /* 3. hooks */
    uint32_t added = 0;
    e = hooks_add(a, &added);
    if (e != SG_APP_OK) {
        hooks_remove(a, added);
        grants_release(a, took);
        conflicts_undo(stopped, ns, g);
        return e;
    }

    /* 4. services */
    uint8_t started = 0;
    e = services_start(a, &started, g);
    /* a lock while a service started: close() took the hooks and grants */
    if (e == SG_APP_E_PROFILE || closed(g)) return SG_APP_E_PROFILE;
    if (e != SG_APP_OK) {
        hooks_remove(a, added);
        grants_release(a, took);
        conflicts_undo(stopped, ns, g);
        logf_("app host: %s: Activate undone", d->id);
        return e;
    }

    /* 5. the record */
    if (!resume) {
        sg_app_rec_t r = x->rec;
        r.active = 1;
        if (!rec_save(a, &r)) {
            services_stop(a, started, g);
            hooks_remove(a, added);
            grants_release(a, took);
            conflicts_undo(stopped, ns, g);
            logf_("app host: %s: Activate undone", d->id);
            return SG_APP_E_FAIL;
        }
    }
    (void)visible;
    logf_("app host: %s %s: %d hook(s), %d service(s) running", d->id, resume ? "resumed" : "activated",
          hooks_of_app(a), bits(x->running));
    changed(a);
    return SG_APP_OK;
}

sg_app_err_t sg_apphost_activate(const char *id, bool conflicts_confirmed)
{
    int a = idx_of(id);
    if (a < 0) return SG_APP_E_ARG;
    if (!begin()) return SG_APP_E_BUSY;
    const uint32_t g = S->profile;
    sg_app_err_t e = activate_in(a, conflicts_confirmed, false, g);
    if (e == SG_APP_E_PROFILE) return abandon(id, g);
    end();
    return e;
}

sg_app_err_t sg_apphost_deactivate(const char *id)
{
    int a = idx_of(id);
    if (a < 0) return SG_APP_E_ARG;
    app_t *x = &S->app[a];
    if (!x->rec.installed) return SG_APP_E_NOT_INSTALLED;
    if (x->rec.required) return SG_APP_E_REQUIRED;
    if (!begin()) return SG_APP_E_BUSY;
    const uint32_t g = S->profile;
    bool hide = x->d->deactivate_policy == SG_APP_HIDE_KEEP_RUNNING;
    sg_app_err_t e = SG_APP_OK;
    if (hide) {
        hooks_remove(a, hooks_mask(a, true));
    } else {
        e = take_down(a, g);
        if (e == SG_APP_E_PROFILE || closed(g)) return abandon(id, g);
    }
    if (x->rec.active) {
        sg_app_rec_t r = x->rec;
        r.active = 0;
        if (!rec_save(a, &r)) {
            L();
            x->rec.active = 0;      /* down now; the stored record is behind */
            U();
            if (e == SG_APP_OK) e = SG_APP_E_FAIL;
        }
    }
    sg_dock_app_gone(id);
    logf_("app host: %s deactivated (%s): %d hook(s), %d service(s) running", id, hide ? "hidden" : "stopped",
          hooks_of_app(a), bits(x->running));
    end();
    changed(a);
    return e;
}

/* every service's svc_wipe, then the App's wipe hooks (from the descriptor:
 * Remove has unwired them already); false: one did not confirm, or another
 * profile is open and the rest was not run */
static bool wipe_app(int a, uint32_t g)
{
    const sg_app_desc_t *d = S->app[a].d;
    bool ok = true;
    for (int s = 0; s < d->n_services; s++) {
        const sg_service_desc_t *sv = &d->services[s];
        if (!sv->svc_wipe) continue;
        if (next_open(g)) return false;
        sg_app_err_t e = sv->svc_wipe(sv->ctx);
        logf_("app host: %s/%s wipe: %s", d->id, sv->id, sg_apphost_err_name(e));
        ok = ok && e == SG_APP_OK;
    }
    for (int h = 0; h < d->n_hooks; h++) {
        if (d->hooks[h].type != SG_HOOK_WIPE) continue;
        if (next_open(g)) return false;
        const sg_hook_wipe_ops_t *w = d->hooks[h].ops;
        sg_app_err_t e = w && w->wipe ? w->wipe(d->hooks[h].ctx) : SG_APP_OK;
        logf_("app host: %s wipe: %s", d->id, sg_apphost_err_name(e));
        ok = ok && e == SG_APP_OK;
    }
    return ok;
}

sg_app_err_t sg_apphost_remove(const char *id)
{
    int a = idx_of(id);
    if (a < 0) return SG_APP_E_ARG;
    app_t *x = &S->app[a];
    if (!x->rec.installed) return SG_APP_E_NOT_INSTALLED;
    if (x->rec.required) return SG_APP_E_REQUIRED;
    if (!begin()) return SG_APP_E_BUSY;
    const uint32_t g = S->profile;
    /* 2. Deactivate (whatever the policy: everything goes) */
    sg_app_err_t st = take_down(a, g);
    if (st == SG_APP_E_PROFILE) return abandon(id, g);
    if (x->rec.active) {
        sg_app_rec_t r = x->rec;
        r.active = 0;
        rec_save(a, &r);
    }
    sg_dock_app_gone(id);
    changed(a);
    if (st != SG_APP_OK) {
        logf_("app host: %s: Remove stopped, a service did not stop (installed, off; try again)", id);
        end();
        return SG_APP_E_STOP;
    }
    /* 3. the wipe, confirmed */
    bool wiped = wipe_app(a, g);
    if (next_open(g)) return abandon(id, g);
    if (!wiped) {
        logf_("app host: %s: Remove stopped, a wipe did not confirm (installed, off; try again)", id);
        end();
        return SG_APP_E_WIPE;
    }
    /* 4. not installed */
    sg_app_rec_t r = x->rec;
    r.installed = 0;
    r.active = 0;
    sg_app_err_t e = rec_save(a, &r) ? SG_APP_OK : SG_APP_E_FAIL;
    logf_("app host: %s removed: %d hook(s), %d grant(s), %d service(s) running", id, hooks_of_app(a),
          bits(x->granted), bits(x->running));
    end();
    changed(a);
    return e;
}

sg_app_err_t sg_apphost_erase_all(void)
{
    if (!begin()) return SG_APP_E_BUSY;
    const uint32_t g = S->profile;
    int failed = 0;
    for (int a = S->n - 1; a >= 0; a--) {
        if (!S->app[a].rec.installed && !S->app[a].running) continue;
        if (take_down(a, g) != SG_APP_OK) failed++;
        if (!wipe_app(a, g)) failed++;
        if (next_open(g)) return abandon("erase all", g);
    }
    sg_app_err_t e = P->host_erase ? P->host_erase() : SG_APP_OK;
    logf_("app host: erase all: %d App wipe(s) failed, the host's erase %s", failed, sg_apphost_err_name(e));
    end();
    return failed ? SG_APP_E_WIPE : e;
}

sg_app_err_t sg_apphost_install(const char *id)
{
    int a = idx_of(id);
    if (a < 0) return SG_APP_E_ARG;
    if (S->app[a].rec.installed) return SG_APP_OK;
    sg_app_rec_t r = { 1, 0, 0 };
    sg_app_err_t e = rec_save(a, &r) ? SG_APP_OK : SG_APP_E_FAIL;
    changed(a);
    return e;
}

sg_app_err_t sg_apphost_set_required(const char *id, bool on)
{
    int a = idx_of(id);
    if (a < 0) return SG_APP_E_ARG;
    sg_app_rec_t r = S->app[a].rec;
    r.required = on ? 1 : 0;
    sg_app_err_t e = rec_save(a, &r) ? SG_APP_OK : SG_APP_E_FAIL;
    changed(a);
    return e;
}

/* ---- lock states ---- */

static void lock_notify(sg_lock_state_t st)
{
    reg_t list[SG_APPHOST_HOOKS_MAX];
    int n = 0;
    L();
    for (int i = 0; i < S->nreg; i++) {
        if (S->app[S->reg[i].app].d->hooks[S->reg[i].hook].type == SG_HOOK_LOCK_STATE) list[n++] = S->reg[i];
    }
    U();
    /* the reverse order of activation (of registration) */
    for (int i = n - 1; i >= 0; i--) {
        app_t *x = &S->app[list[i].app];
        for (int s = x->d->n_services - 1; s >= 0; s--) {
            const sg_service_desc_t *sv = &x->d->services[s];
            if (!(x->running & (1u << s)) || !sv->svc_on_lock) continue;
            logf_("app host: lock %s: %s/%s", lock_name(st), x->d->id, sv->id);
            sv->svc_on_lock(st, sv->ctx);
        }
        const sg_hook_t *hk = &x->d->hooks[list[i].hook];
        const sg_hook_lock_state_ops_t *o = hk->ops;
        if (o && o->on_lock) {
            logf_("app host: lock %s: %s", lock_name(st), x->d->id);
            o->on_lock(st, hk->ctx);
        }
    }
}

void sg_apphost_lock_state(sg_lock_state_t s)
{
    if (!S || !S->open) return;
    lock_notify(s);
}

/* ---- the profile ---- */

void sg_apphost_open(void)
{
    if (!S) return;
    if (S->open) sg_apphost_close(SG_LOCK_DEACTIVATED);
    L();
    S->open = true;
    S->busy = true;
    S->profile++;
    U();
    for (int a = 0; a < S->n; a++) {
        app_t *x = &S->app[a];
        sg_app_rec_t r;
        if (!P->rec_load || !P->rec_load(x->d, &r)) r = rec_default(x->d);
        if (r.required) {
            r.installed = 1;
            r.active = 1;
        }
        L();
        x->rec = r;
        /* nothing of a step that ran on into the lock carries over */
        x->running = 0;
        x->stopping = 0;
        x->ended = 0;
        U();
    }
    int resumed = 0;
    for (int a = 0; a < S->n; a++) {
        if (!S->app[a].rec.active) continue;
        sg_app_err_t e = activate_in(a, false, true, S->profile);
        if (e == SG_APP_OK) resumed++;
    }
    end();
    logf_("app host: profile open, %d App(s), %d resumed", S->n, resumed);
}

void sg_apphost_close(sg_lock_state_t why)
{
    if (!S || !S->open) return;
    lock_notify(why);
    L();
    S->open = false;
    U();
    /* every hook in the reverse order of registration */
    for (;;) {
        L();
        int i = S->nreg - 1;
        reg_t r = i >= 0 ? S->reg[i] : (reg_t){ 0 };
        U();
        if (i < 0) break;
        hook_remove(r.app, r.hook);
    }
    for (int a = S->n - 1; a >= 0; a--) {
        grants_release(a, 0xFF);
        S->app[a].running = 0;      /* the lock takes the services down */
        S->app[a].stopping = 0;
    }
    logf_("app host: profile closed (%s)", lock_name(why));
}

bool sg_apphost_is_open(void)
{
    return S && S->open;
}

uint32_t sg_apphost_profile(void)
{
    return S ? S->profile : 0;
}

/* ======================================================================
 * queries
 * ====================================================================*/

int sg_apphost_count(void)
{
    return S ? S->n : 0;
}

const sg_app_desc_t *sg_apphost_at(int i)
{
    return S && i >= 0 && i < S->n ? S->app[i].d : NULL;
}

const sg_app_desc_t *sg_apphost_find(const char *id)
{
    int a = idx_of(id);
    return a < 0 ? NULL : S->app[a].d;
}

bool sg_apphost_installed(const char *id)
{
    int a = idx_of(id);
    return a >= 0 && S->app[a].rec.installed;
}

bool sg_apphost_active(const char *id)
{
    int a = idx_of(id);
    return a >= 0 && S->app[a].rec.installed && S->app[a].rec.active;
}

bool sg_apphost_required(const char *id)
{
    int a = idx_of(id);
    return a >= 0 && S->app[a].rec.required;
}

int sg_apphost_running(const char *id)
{
    int a = idx_of(id);
    return a < 0 ? 0 : bits(S->app[a].running);
}

void sg_apphost_stats(sg_apphost_stats_t *out)
{
    memset(out, 0, sizeof(*out));
    if (!S) return;
    L();
    for (int i = 0; i < S->nreg; i++) out->hooks[S->app[S->reg[i].app].d->hooks[S->reg[i].hook].type]++;
    out->hooks_total = S->nreg;
    for (int a = 0; a < S->n; a++) {
        out->grants += bits(S->app[a].granted);
        out->running += bits(S->app[a].running);
    }
    U();
}

/* ======================================================================
 * quick functions
 * ====================================================================*/

const sg_quickfn_t *sg_apphost_quickfn(const char *token)
{
    if (!S || !token) return NULL;
    const char *slash = strrchr(token, '/');
    if (!slash || !slash[1]) return NULL;
    const char *fn = slash + 1;
    size_t al = (size_t)(slash - token);
    if (al == 4 && strncmp(token, "host", 4) == 0) {
        for (int i = 0; i < S->n_hostfn; i++) {
            if (strcmp(S->hostfn[i].fn, fn) == 0) return &S->hostfn[i];
        }
        return NULL;
    }
    char id[SG_TOKEN_MAX];
    if (al >= sizeof(id)) return NULL;
    memcpy(id, token, al);
    id[al] = 0;
    if (!sg_hooks_of(SG_HOOK_QUICK_FN, id)) return NULL;
    const sg_app_desc_t *d = sg_apphost_find(id);
    for (int i = 0; d && i < d->n_quick; i++) {
        if (strcmp(d->quick[i].fn, fn) == 0) return &d->quick[i];
    }
    return NULL;
}

/* ======================================================================
 * the Dock's keys
 * ====================================================================*/

static const char *const DOCK_KEY[SG_DOCK_KEY_COUNT] = {
    "dock.package",
    "dock.right.1", "dock.right.2", "dock.right.3", "dock.right.4",
    "dock.left.1", "dock.left.2", "dock.left.3", "dock.left.4",
    "dock.double_tap",
};

const char *sg_dock_key_name(sg_dock_key_t k)
{
    return k < SG_DOCK_KEY_COUNT ? DOCK_KEY[k] : "?";
}

static bool word_ok(const char *s, size_t n)
{
    if (n == 0) return false;
    for (size_t i = 0; i < n; i++) {
        char c = s[i];
        if (!((c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '.' || c == '_' || c == '-')) return false;
    }
    return true;
}

/* a token's form; for a slot or the double tap of an App: the App is
 * active and offers the function */
static bool token_valid(sg_dock_key_t k, const char *t)
{
    size_t n = t ? strlen(t) : 0;
    if (n == 0 || n >= SG_TOKEN_MAX) return false;
    if (k == SG_DOCK_PACKAGE) return word_ok(t, n);
    if (strcmp(t, SG_DOCK_FREE) == 0) return k != SG_DOCK_DOUBLE_TAP;
    const char *slash = strchr(t, '/');
    if (!slash || strchr(slash + 1, '/')) return false;
    size_t al = (size_t)(slash - t);
    if (!word_ok(t, al) || !word_ok(slash + 1, n - al - 1)) return false;
    if (al == 4 && strncmp(t, "host", 4) == 0) return true;
    char id[SG_TOKEN_MAX];
    memcpy(id, t, al);
    id[al] = 0;
    const sg_app_desc_t *d = sg_apphost_find(id);
    if (!d || !sg_apphost_active(id)) return false;
    for (int i = 0; i < d->n_quick; i++) {
        if (strcmp(d->quick[i].fn, slash + 1) == 0) return true;
    }
    return false;
}

static const char *fallback(sg_dock_key_t k)
{
    return k == SG_DOCK_DOUBLE_TAP ? SG_DOCK_HOST_LOCK : SG_DOCK_FREE;
}

size_t sg_dock_text(char *buf, size_t cap)
{
    size_t at = 0;
    if (!S || !buf || cap == 0) return 0;
    buf[0] = 0;
    L();
    for (int k = 0; k < SG_DOCK_KEY_COUNT; k++) {
        int w = snprintf(buf + at, cap - at, "%s=%s\n", DOCK_KEY[k], S->dock[k]);
        if (w < 0 || (size_t)w >= cap - at) break;
        at += (size_t)w;
    }
    U();
    return at;
}

static void dock_store(void)
{
    char text[SG_DOCK_KEY_COUNT * (SG_TOKEN_MAX + 20)];
    size_t n = sg_dock_text(text, sizeof(text));
    if (P->dock_save && !P->dock_save(text, n)) logf_("app host: the Dock's keys not stored");
    if (P->dock_changed) P->dock_changed();
}

void sg_dock_load(const char *const defaults[SG_DOCK_KEY_COUNT])
{
    if (!S) return;
    char text[SG_DOCK_KEY_COUNT * (SG_TOKEN_MAX + 20)];
    size_t len = 0;
    bool have = P->dock_load && P->dock_load(text, sizeof(text) - 1, &len) && len < sizeof(text);
    bool seen[SG_DOCK_KEY_COUNT] = { false };
    char got[SG_DOCK_KEY_COUNT][SG_TOKEN_MAX];
    memset(got, 0, sizeof(got));
    if (have) {
        text[len] = 0;
        for (char *line = text; line && *line;) {
            char *nl = strchr(line, '\n');
            if (nl) *nl = 0;
            char *eq = strchr(line, '=');
            if (eq) {
                *eq = 0;
                for (int k = 0; k < SG_DOCK_KEY_COUNT; k++) {
                    if (strcmp(line, DOCK_KEY[k]) == 0 && strlen(eq + 1) < SG_TOKEN_MAX) {
                        strcpy(got[k], eq + 1);
                        seen[k] = true;
                    }
                }
            }
            line = nl ? nl + 1 : NULL;
        }
    }
    int taken = 0, freed = 0;
    L();
    S->dock_loaded = true;
    U();
    for (int k = 0; k < SG_DOCK_KEY_COUNT; k++) {
        const char *t = seen[k] ? got[k] : (defaults && defaults[k] ? defaults[k] : fallback((sg_dock_key_t)k));
        if (!seen[k]) taken++;
        if (!token_valid((sg_dock_key_t)k, t)) {
            /* an App that is not active (or a malformed token): free */
            if (strcmp(t, fallback((sg_dock_key_t)k)) != 0) freed++;
            t = k == SG_DOCK_PACKAGE ? "custom" : fallback((sg_dock_key_t)k);
        }
        L();
        snprintf(S->dock[k], SG_TOKEN_MAX, "%s", t);
        U();
    }
    if (!have || taken || freed) dock_store();
    logf_("app host: the Dock's keys %s; %d default(s) taken, %d freed", have ? "loaded" : "made from the defaults",
          taken, freed);
}

const char *sg_dock_get(sg_dock_key_t k)
{
    if (!S || k >= SG_DOCK_KEY_COUNT || !S->dock[k][0]) return fallback(k);
    return S->dock[k];
}

bool sg_dock_set(sg_dock_key_t k, const char *token)
{
    if (!S || k >= SG_DOCK_KEY_COUNT || !token_valid(k, token)) return false;
    L();
    bool same = strcmp(S->dock[k], token) == 0;
    if (!same) snprintf(S->dock[k], SG_TOKEN_MAX, "%s", token);
    U();
    if (!same) dock_store();
    return true;
}

int sg_dock_app_gone(const char *id)
{
    if (!S || !id || !S->dock_loaded) return 0;
    size_t n = strlen(id);
    int changed_n = 0;
    L();
    for (int k = SG_DOCK_RIGHT_1; k <= SG_DOCK_DOUBLE_TAP; k++) {
        if (strncmp(S->dock[k], id, n) == 0 && S->dock[k][n] == '/') {
            snprintf(S->dock[k], SG_TOKEN_MAX, "%s", fallback((sg_dock_key_t)k));
            changed_n++;
        }
    }
    U();
    if (changed_n) {
        dock_store();
        logf_("app host: %s left the Dock: %d key(s) freed", id, changed_n);
    }
    return changed_n;
}
