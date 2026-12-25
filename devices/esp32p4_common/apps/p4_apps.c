/**
 * SimpleGo - p4_apps.c
 * Phone 26: the Phone's side of the App host (p4_apps.h).
 *
 * Copyright (C) 2026 Sascha Dämgen, IT & MORE Systems
 * SPDX-License-Identifier: AGPL-3.0
 */
#include "p4_apps.h"
#include "p4_broker.h"
#include "p4_tor.h"
#include "ui_dock.h"
#include "ui_main.h"
#include "simplego_core.h"
#include "sg_profile.h"
#include "sg_files.h"
#include "sg_app_payload.h"     /* Phone 27: the payload hook's routes */
#include "sg_transport.h"

#include <stdatomic.h>
#include <stdio.h>
#include <string.h>
#include "esp_log.h"
#include "esp_heap_caps.h"
#include "sodium.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "esp_lvgl_port.h"

static const char *TAG = "P4_APPS";

/* the hook types changed since the UI last looked (p4_apps_dirty_take) */
static atomic_uint s_dirty;

/* ======================================================================
 * the profile's record (Phone 22; Phone 37: the mark in what was padding,
 * so a firmware before it still reads the record)
 * ====================================================================*/

#define APPS_KEY        "ui_apps"
#define APPS_VERSION    1
enum { A_VAULT = 0, A_TOR, A_INCOGNITO, A_COUNT };

typedef struct {
    uint8_t version;
    uint8_t installed;          /* bit per App (Tor's bit unused) */
    uint8_t active;
    uint8_t required;
    uint8_t order[A_COUNT];
    uint8_t mark;               /* 1: Incognito's installed bit is meant (Phone 37); 0: an older record */
} apps_t;

/* a fresh profile: no App; an older firmware wrote no record while nothing
 * was changed, and there the Vault was installed and active */
#define APPS_DEFAULT { APPS_VERSION, 0x00, 0x00, 0x00, { A_VAULT, A_TOR, A_INCOGNITO }, 1 }
#define APPS_BEFORE_37 ((1u << A_VAULT) | (1u << A_TOR))

static apps_t s_apps = APPS_DEFAULT;
static bool s_tor_required;     /* tests: Tor marked required (a Pro device's tor_required) */

static bool order_valid(const uint8_t *o)
{
    uint8_t seen = 0;
    for (int i = 0; i < A_COUNT; i++) {
        if (o[i] >= A_COUNT || (seen & (1u << o[i]))) return false;
        seen |= (uint8_t)(1u << o[i]);
    }
    return true;
}

static bool apps_save(void)
{
    if (smp_storage_save_blob(APPS_KEY, &s_apps, sizeof(s_apps)) != ESP_OK) {
        ESP_LOGW(TAG, "App records not stored");
        return false;
    }
    return true;
}

static void apps_load(void)
{
    apps_t a;
    size_t n = 0;
    s_apps = (apps_t)APPS_DEFAULT;
    if (smp_storage_load_blob(APPS_KEY, &a, sizeof(a), &n) == ESP_OK && n == sizeof(a) && a.version == APPS_VERSION &&
        order_valid(a.order)) {
        s_apps = a;
        if (!s_apps.mark) {
            /* every older record says "installed", also where the calculator
             * was never switched on: installed only where it is on */
            if (!sg_profile_calc_enabled()) s_apps.installed &= (uint8_t)~(1u << A_INCOGNITO);
            s_apps.mark = 1;
            apps_save();
        }
        return;
    }
    /* the first opening: the profile has a name and was not made just now
     * (the emergency calculation's), so it was in use before Phone 37 */
    if (storage_has_display_name() && !sg_profile_is_new()) s_apps.installed = s_apps.active = APPS_BEFORE_37;
    /* a device without a name in its first profile is fresh: no Tor App
     * (Tor's record is the device's; before the first name nothing has
     * chosen it) */
    if (!storage_has_display_name() && !simplego_core_stored_tor_strict() && !p4_tor_app_removed()) {
        p4_tor_app_set_removed(true);
    }
    if (apps_save()) sg_profile_new_done();
}

const uint8_t *p4_apps_order(void)
{
    return s_apps.order;
}

void p4_apps_order_first(uint8_t app)
{
    int k = 0;
    for (int i = 0; i < A_COUNT; i++) {
        if (s_apps.order[i] == app) k = i;
    }
    for (int i = k; i > 0; i--) s_apps.order[i] = s_apps.order[i - 1];
    s_apps.order[0] = app;
    apps_save();
}

static int bit_of(const sg_app_desc_t *d)
{
    if (d == &p4_app_vault) return A_VAULT;
    if (d == &p4_app_incognito) return A_INCOGNITO;
    return -1;
}

/* ======================================================================
 * the lab Apps (test builds): records in RAM
 * ====================================================================*/

#if CONFIG_SIMPLEGO_TEST_SERIAL_BY_DEVICE

static sg_app_rec_t s_lab_rec[4];     /* LAB[] below (Phone 27: lab.payload the 4th) */
static bool s_lab_rec_set[4];
static bool s_lab_show;

/* lab.fail: two services, the second fails its start when asked; hooks of
 * the types today's Apps use. lab.order: a service that logs its lock
 * states. lab.conflict: cannot run beside Tor. */

static volatile bool s_fail_start;
static int s_lab_running[4];

void p4_apps_test_fail_start(bool on)
{
    s_fail_start = on;
    ESP_LOGW(TAG, "test: lab.fail's second service %s", on ? "fails its start" : "starts");
}

void p4_apps_test_lab_show(bool on)
{
    s_lab_show = on;
    atomic_fetch_or(&s_dirty, 1u << SG_HOOK_SECTION_ENTRY);
}

bool p4_apps_test_lab_shown(void)
{
    return s_lab_show;
}

static sg_app_err_t lab_start(void *ctx)
{
    int i = (int)(intptr_t)ctx;
    if (i == 1 && s_fail_start) return SG_APP_E_FAIL;
    s_lab_running[i] = 1;
    return SG_APP_OK;
}

static sg_app_err_t lab_stop(void *ctx)
{
    s_lab_running[(int)(intptr_t)ctx] = 0;
    return SG_APP_OK;
}

static void lab_on_lock(sg_lock_state_t st, void *ctx)
{
    ESP_LOGI(TAG, "LOCKSTATE %d heard by lab service %d", (int)st, (int)(intptr_t)ctx);
}

static sg_app_err_t lab_wipe(void *ctx)
{
    const char *id = ctx;
    if (p4_apps_wipe_should_fail(id)) return SG_APP_E_FAIL;
    ESP_LOGI(TAG, "%s wiped (lab: nothing stored)", id);  // log-ok: an App ID
    return SG_APP_OK;
}

static void lab_open(void *ctx)
{
    (void)ctx;
}

static const sg_hook_settings_ops_t LAB_SETTINGS = { lab_open };
static const sg_hook_section_ops_t LAB_SECTION = { 99, lab_open };     /* a place the section row does not have */
static const sg_hook_wipe_ops_t LAB_WIPE = { lab_wipe };
static const sg_hook_lock_state_ops_t LAB_LOCK = { NULL };

static sg_app_err_t lab_qf(void *ctx)
{
    (void)ctx;
    return SG_APP_OK;
}

static const sg_service_desc_t LABFAIL_SVC[] = {
    { "first", lab_start, lab_stop, lab_on_lock, NULL, NULL, 8 * 1024, 64 * 1024, 0, 0, (void *)0 },
    { "second", lab_start, lab_stop, lab_on_lock, NULL, NULL, 16 * 1024, 1024 * 1024, 0, 0, (void *)1 },
};
static const sg_hook_t LABFAIL_HOOKS[] = {
    { SG_HOOK_SETTINGS_PAGE, NULL, &LAB_SETTINGS, NULL },
    { SG_HOOK_SECTION_ENTRY, NULL, &LAB_SECTION, NULL },
    { SG_HOOK_QUICK_FN, NULL, NULL, NULL },
    { SG_HOOK_WIPE, NULL, &LAB_WIPE, (void *)"lab.fail" },
    { SG_HOOK_LOCK_STATE, NULL, &LAB_LOCK, NULL },
};
static const sg_quickfn_t LABFAIL_QF[] = { { "ping", NULL, lab_qf, NULL, NULL } };
static const sg_app_desc_t LAB_FAIL = {
    .sdk_version = SG_APP_SDK_VERSION, .id = "lab.fail", .name_key = "S_APP_LAB_FAIL", .version = 1,
    .default_state = SG_APP_INSTALLED, .deactivate_policy = SG_APP_STOP_KEEP_DATA,
    .services = LABFAIL_SVC, .n_services = 2, .hooks = LABFAIL_HOOKS, .n_hooks = SG_APP_COUNT_OF(LABFAIL_HOOKS),
    .quick = LABFAIL_QF, .n_quick = 1, .remove_warning_key = "S_APP_LAB_LOST",
};

static const sg_service_desc_t LABORDER_SVC[] = {
    { "ticker", lab_start, lab_stop, lab_on_lock, NULL, NULL, 4 * 1024, 0, 0, 0, (void *)2 },
};
static const sg_hook_t LABORDER_HOOKS[] = {
    { SG_HOOK_SETTINGS_PAGE, NULL, &LAB_SETTINGS, NULL },
    { SG_HOOK_WIPE, NULL, &LAB_WIPE, (void *)"lab.order" },
    { SG_HOOK_LOCK_STATE, NULL, &LAB_LOCK, NULL },
};
static const sg_app_desc_t LAB_ORDER = {
    .sdk_version = SG_APP_SDK_VERSION, .id = "lab.order", .name_key = "S_APP_LAB_ORDER", .version = 1,
    .default_state = SG_APP_INSTALLED, .deactivate_policy = SG_APP_STOP_KEEP_DATA,
    .services = LABORDER_SVC, .n_services = 1, .hooks = LABORDER_HOOKS, .n_hooks = SG_APP_COUNT_OF(LABORDER_HOOKS),
    .remove_warning_key = "S_APP_LAB_LOST",
};

static const char *const LABCONF_WITH[] = { P4_APP_TOR_ID, NULL };
static const sg_service_desc_t LABCONF_SVC[] = {
    { "engine", lab_start, lab_stop, lab_on_lock, NULL, NULL, 4 * 1024, 0, SG_RADIO_WIFI, 0, (void *)3 },
};
static const sg_hook_t LABCONF_HOOKS[] = {
    { SG_HOOK_SETTINGS_PAGE, NULL, &LAB_SETTINGS, NULL },
    { SG_HOOK_WIPE, NULL, &LAB_WIPE, (void *)"lab.conflict" },
    { SG_HOOK_LOCK_STATE, NULL, &LAB_LOCK, NULL },
};
static const sg_app_desc_t LAB_CONFLICT = {
    .sdk_version = SG_APP_SDK_VERSION, .id = "lab.conflict", .name_key = "S_APP_LAB_CONF", .version = 1,
    .default_state = SG_APP_INSTALLED, .deactivate_policy = SG_APP_STOP_KEEP_DATA,
    .services = LABCONF_SVC, .n_services = 1, .hooks = LABCONF_HOOKS, .n_hooks = SG_APP_COUNT_OF(LABCONF_HOOKS),
    .conflicts = LABCONF_WITH, .conflict_reason_key = "S_APP_LAB_CONFLICT", .remove_warning_key = "S_APP_LAB_LOST",
};

/* Phone 27: an App with a payload hook; it logs what reaches it (a hash) */
static void lab_payload(int slot, const uint8_t *data, size_t len, void *ctx)
{
    (void)ctx;
    uint8_t h[32];
    char hex[65];
    crypto_hash_sha256(h, data, len);
    // log-ok: test builds only; a SHA-256 of the lab payload for the lab to compare, never its bytes
    for (int i = 0; i < 32; i++) snprintf(hex + 2 * i, 3, "%02x", h[i]);
    ESP_LOGI(TAG, "TEST: lab.payload got from [%d] len %u sha256 %s", slot, (unsigned)len, hex);
}

static void lab_pay_status(int slot, uint32_t seq, uint8_t st, void *ctx)
{
    (void)ctx;
    ESP_LOGI(TAG, "TEST: lab.payload seq %lu to [%d] %s", (unsigned long)seq, slot, st == 0 ? "SENT" : "FAILED");
}

static const sg_hook_payload_ops_t LAB_PAY = { lab_payload, lab_pay_status };
static const sg_hook_t LABPAY_HOOKS[] = {
    { SG_HOOK_SETTINGS_PAGE, NULL, &LAB_SETTINGS, NULL },
    { SG_HOOK_WIPE, NULL, &LAB_WIPE, (void *)"lab.payload" },
    { SG_HOOK_PAYLOAD, NULL, &LAB_PAY, NULL },
};
static const sg_app_desc_t LAB_PAYLOAD = {
    .sdk_version = SG_APP_SDK_VERSION, .id = "lab.payload", .name_key = "S_APP_LAB_ORDER", .version = 1,
    .default_state = SG_APP_INSTALLED, .deactivate_policy = SG_APP_STOP_KEEP_DATA,
    .hooks = LABPAY_HOOKS, .n_hooks = SG_APP_COUNT_OF(LABPAY_HOOKS), .remove_warning_key = "S_APP_LAB_LOST",
};

static const sg_app_desc_t *const LAB[] = { &LAB_FAIL, &LAB_ORDER, &LAB_CONFLICT, &LAB_PAYLOAD };

static int lab_of(const sg_app_desc_t *d)
{
    for (int i = 0; i < (int)SG_APP_COUNT_OF(LAB); i++) {
        if (LAB[i] == d) return i;
    }
    return -1;
}

#else

void p4_apps_test_fail_start(bool on)
{
    (void)on;
}

void p4_apps_test_lab_show(bool on)
{
    (void)on;
}

bool p4_apps_test_lab_shown(void)
{
    return false;
}

#endif


/* ======================================================================
 * the port
 * ====================================================================*/

static SemaphoreHandle_t s_mu;

static void *port_zalloc(size_t n)
{
    return heap_caps_calloc(1, n, MALLOC_CAP_SPIRAM);
}

static void port_lock(void)
{
    xSemaphoreTake(s_mu, portMAX_DELAY);
}

static void port_unlock(void)
{
    xSemaphoreGive(s_mu);
}

static void port_log(const char *line)
{
    ESP_LOGI(TAG, "%s", line);  // log-ok: the App host's lines hold fixed words, App IDs and numbers only
}

static bool port_rec_load(const sg_app_desc_t *d, sg_app_rec_t *out)
{
    if (d == &p4_app_tor) {
        out->installed = !p4_tor_app_removed();
        out->active = out->installed && simplego_core_stored_tor_strict();
        out->required = s_tor_required;
        return true;
    }
    int b = bit_of(d);
    if (b >= 0) {
        out->installed = (s_apps.installed >> b) & 1;
        out->active = (s_apps.active >> b) & 1;
        out->required = (s_apps.required >> b) & 1;
        if (b == A_INCOGNITO) {
            /* the key store is the truth: active exactly while a calculation
             * opens the device (whatever ended between it and the record) */
            out->active = sg_profile_calc_enabled();
            if (out->active) out->installed = 1;
        }
        return true;
    }
#if CONFIG_SIMPLEGO_TEST_SERIAL_BY_DEVICE
    int l = lab_of(d);
    if (l >= 0 && s_lab_rec_set[l]) {
        *out = s_lab_rec[l];
        return true;
    }
#endif
    return false;
}

static bool port_rec_save(const sg_app_desc_t *d, const sg_app_rec_t *r)
{
    if (d == &p4_app_tor) {
        /* active is the stored transport mode (the service's start and stop
         * set it); installed is the device's note */
        if (r->installed == p4_tor_app_removed()) p4_tor_app_set_removed(!r->installed);
        s_tor_required = r->required;
        return true;
    }
    int b = bit_of(d);
    if (b >= 0) {
        uint8_t m = (uint8_t)(1u << b);
        s_apps.installed = (uint8_t)(r->installed ? s_apps.installed | m : s_apps.installed & ~m);
        s_apps.active = (uint8_t)(r->active ? s_apps.active | m : s_apps.active & ~m);
        s_apps.required = (uint8_t)(r->required ? s_apps.required | m : s_apps.required & ~m);
        return apps_save();
    }
#if CONFIG_SIMPLEGO_TEST_SERIAL_BY_DEVICE
    int l = lab_of(d);
    if (l >= 0) {
        s_lab_rec[l] = *r;
        s_lab_rec_set[l] = true;
        return true;
    }
#endif
    return false;
}

static sg_app_err_t port_grant(const sg_app_desc_t *d, const sg_service_desc_t *s, bool resume, int *handle)
{
    (void)d;
    /* the service's own region: only Tor has one (reserved at boot) */
    bool region = (s->flags & SG_SVC_PSRAM_REGION) && p4_tor_region(NULL, NULL);
    /* the broker keeps the name: one per grant slot, in PSRAM (internal
     * RAM is the scarce one) */
    static char (*who)[SG_TOKEN_MAX];
    static int k;
    if (!who) who = heap_caps_calloc(P4_BROKER_GRANTS_MAX, SG_TOKEN_MAX, MALLOC_CAP_SPIRAM);
    if (!who) return SG_APP_E_NO_MEMORY;
    char *w = who[k++ % P4_BROKER_GRANTS_MAX];
    snprintf(w, SG_TOKEN_MAX, "%s/%s", d->id, s->id);
    int h = p4_broker_grant(w, s->budget_internal, s->budget_psram, region, resume);
    if (h < 0) return SG_APP_E_NO_MEMORY;
    *handle = h;
    return SG_APP_OK;
}

static void port_release(int h)
{
    p4_broker_grant_release(h);
}

#define DOCK_KEYS_KEY   "dock_keys"

/* Standby and Deactivated were Incognito's until Phone 37: a stored key
 * keeps its function under the host's name (which is shorter) */
static void dock_to_host(char *buf, size_t *len)
{
    static const char *const fn[] = { "standby", "deactivate" };
    for (size_t f = 0; f < SG_APP_COUNT_OF(fn); f++) {
        char was[SG_TOKEN_MAX], now[SG_TOKEN_MAX];
        size_t a = (size_t)snprintf(was, sizeof(was), "=" P4_APP_INCOGNITO_ID "/%s", fn[f]);
        size_t b = (size_t)snprintf(now, sizeof(now), "=host/%s", fn[f]);
        for (size_t i = 0; i + a <= *len; i++) {
            if (memcmp(buf + i, was, a) != 0) continue;
            memcpy(buf + i, now, b);
            memmove(buf + i + b, buf + i + a, *len - i - a);
            *len -= a - b;
        }
    }
}

static bool port_dock_load(char *buf, size_t cap, size_t *len)
{
    if (smp_storage_load_blob(DOCK_KEYS_KEY, buf, cap, len) != ESP_OK) return false;
    if (*len <= cap) dock_to_host(buf, len);
    return true;
}

static bool port_dock_save(const char *buf, size_t len)
{
    return smp_storage_save_blob(DOCK_KEYS_KEY, buf, len) == ESP_OK;
}

/* the UI's refresh, on the LVGL task as soon as it is free: what a hook or
 * a record changed shows at once (the Vault's cell goes when its Remove
 * begins, not after its wipe), coalesced */
static void (*s_refresh)(void);
static atomic_bool s_refresh_queued;

static void refresh_cb(void *user)
{
    (void)user;
    atomic_store(&s_refresh_queued, false);
    if (s_refresh && sg_apphost_is_open()) s_refresh();
}

static void refresh_request(void)
{
    if (!s_refresh || atomic_exchange(&s_refresh_queued, true)) return;
    if (lvgl_port_lock(500)) {
        lv_async_call(refresh_cb, NULL);
        lvgl_port_unlock();
    } else {
        atomic_store(&s_refresh_queued, false);
    }
}

void p4_apps_set_refresh(void (*fn)(void))
{
    s_refresh = fn;
}

static void port_dock_changed(void)
{
    atomic_fetch_or(&s_dirty, 1u << SG_HOOK_QUICK_FN);
    refresh_request();
}

static void port_app_changed(const sg_app_desc_t *d)
{
    if (d == &p4_app_vault) sg_files_set_vault(sg_apphost_active(d->id));
    atomic_fetch_or(&s_dirty, 1u << SG_HOOK_SECTION_ENTRY);
    refresh_request();
}

uint32_t p4_apps_dirty_take(void)
{
    return atomic_exchange(&s_dirty, 0);
}

static const sg_apphost_port_t PORT = {
    .zalloc = port_zalloc,
    .lock = port_lock,
    .unlock = port_unlock,
    .log = port_log,
    .rec_load = port_rec_load,
    .rec_save = port_rec_save,
    .grant = port_grant,
    .release = port_release,
    /* Erase all has no caller on the Phone yet (the Dock's "Erase all",
     * build step 3): no host part here */
    .host_erase = NULL,
    .dock_load = port_dock_load,
    .dock_save = port_dock_save,
    .dock_changed = port_dock_changed,
    .app_changed = port_app_changed,
};

/* ---- the host's side of the hooks: the UI shows what changed (the
 * section row, the header's status, the Dock, the Apps page), refreshed on
 * the LVGL task after the lifecycle step (ui_apps.c) ---- */

/* Phone 27: the payload hook is the App's route in the core: payloads of
 * its ID reach it only while the hook is registered (the App is active) */
static void pay_payload(int slot, const uint8_t *data, size_t len, void *ctx)
{
    const sg_hook_t *h = ctx;
    const sg_hook_payload_ops_t *o = h->ops;
    o->on_payload(slot, data, len, h->ctx);
}

static void pay_status(int slot, uint32_t seq, sg_app_pay_status_t st, void *ctx)
{
    const sg_hook_t *h = ctx;
    const sg_hook_payload_ops_t *o = h->ops;
    if (o->on_status) o->on_status(slot, seq, st == SG_APP_PAY_SENT ? 0 : 1, h->ctx);
}

static sg_app_err_t pay_route_add(const sg_app_desc_t *d, const sg_hook_t *h)
{
    const sg_hook_payload_ops_t *o = h->ops;
    if (!o || !o->on_payload) return SG_APP_E_ARG;
    /* the descriptor and its hooks are static: h stays valid while registered */
    sg_app_route_t r = { .on_payload = pay_payload, .on_status = pay_status, .ctx = (void *)h };
    int rc = sg_app_route_register(d->id, &r);
    if (rc != SG_APP_PAY_OK) {
        ESP_LOGE(TAG, "payload route of %s refused: %s", d->id, sg_app_pay_err_name(rc));  // log-ok: an App ID
        return SG_APP_E_FAIL;
    }
    return SG_APP_OK;
}

static sg_app_err_t hook_add(const sg_app_desc_t *d, const sg_hook_t *h)
{
    /* Phone 37: a surface in front of the device needs a calculation that
     * opens it; without one the App does not become active */
    if (h->type == SG_HOOK_LOCK_SURFACE && !sg_profile_calc_enabled()) return SG_APP_E_FAIL;
    if (h->type == SG_HOOK_PAYLOAD) {
        sg_app_err_t e = pay_route_add(d, h);
        if (e != SG_APP_OK) return e;
    }
    atomic_fetch_or(&s_dirty, 1u << h->type);
    ESP_LOGI(TAG, "hook %s of %s registered", sg_hook_type_name(h->type), d->id);  // log-ok: fixed words, an App ID
    refresh_request();
    return SG_APP_OK;
}

static void hook_remove(const sg_app_desc_t *d, const sg_hook_t *h)
{
    if (h->type == SG_HOOK_PAYLOAD) sg_app_route_unregister(d->id);   /* returns once no call runs */
    atomic_fetch_or(&s_dirty, 1u << h->type);
    ESP_LOGI(TAG, "hook %s of %s removed", sg_hook_type_name(h->type), d->id);  // log-ok: fixed words, an App ID
    refresh_request();
}

/* ---- the host's quick functions (host/lock and host/mute) ---- */

static sg_app_err_t qf_lock(void *ctx)
{
    (void)ctx;
    ui_dock_quick_lock();
    return SG_APP_OK;
}

static sg_app_err_t qf_mute(void *ctx)
{
    (void)ctx;
    ui_dock_quick_mute();
    return SG_APP_OK;
}

static bool qf_mute_on(void *ctx)
{
    (void)ctx;
    return ui_dock_muted();
}

/* Phone 37: they lock without any App (with a PIN, the calculator, or
 * neither) */
static sg_app_err_t qf_standby(void *ctx)
{
    (void)ctx;
    ui_lock_standby();
    return SG_APP_OK;
}

static sg_app_err_t qf_deactivate(void *ctx)
{
    (void)ctx;
    ui_lock_deactivate();
    return SG_APP_OK;
}

static const sg_quickfn_t HOST_QF[] = {
    { "lock", "S_DK_STANDBY", qf_lock, NULL, NULL },
    { "standby", "S_DK_STANDBY", qf_standby, NULL, NULL },
    { "deactivate", "S_DK_DEACT", qf_deactivate, NULL, NULL },
    { "mute", "S_DK_MUTE", qf_mute, qf_mute_on, NULL },
};

/* ======================================================================
 * set-up, open, close
 * ====================================================================*/

void p4_apps_init(void)
{
    static bool done;
    if (done) return;
    done = true;
    s_mu = xSemaphoreCreateMutex();
    sg_apphost_init(&PORT);
    static const sg_apphost_hook_host_t HOST = { hook_add, hook_remove };
    for (int t = 0; t < SG_HOOK_TYPE_COUNT; t++) sg_apphost_set_hook_host((sg_hook_type_t)t, &HOST);
    sg_apphost_set_host_quickfns(HOST_QF, SG_APP_COUNT_OF(HOST_QF));
    sg_app_err_t e = sg_apphost_add(&p4_app_vault);
    if (e == SG_APP_OK) e = sg_apphost_add(&p4_app_tor);
    if (e == SG_APP_OK) e = sg_apphost_add(&p4_app_incognito);
    app_tor_init();
    if (e != SG_APP_OK) ESP_LOGE(TAG, "an App's descriptor was refused: %s", sg_apphost_err_name(e));
#if CONFIG_SIMPLEGO_TEST_SERIAL_BY_DEVICE
    for (int i = 0; i < (int)SG_APP_COUNT_OF(LAB); i++) {
        if (sg_apphost_add(LAB[i]) != SG_APP_OK) ESP_LOGE(TAG, "lab App %d refused", i);
    }
#endif
}

void p4_apps_open(void)
{
    apps_load();
#if CONFIG_SIMPLEGO_TEST_SERIAL_BY_DEVICE
    memset(s_lab_rec_set, 0, sizeof(s_lab_rec_set));
#endif
    sg_apphost_open();
    sg_files_set_vault(sg_apphost_active(P4_APP_VAULT_ID));
    ui_dock_keys_load();
    p4_apps_dirty_take();
    size_t li, lp;
    int n;
    p4_broker_ledger(&li, &lp, &n);
    ESP_LOGI(TAG, "Apps: installed 0x%02x, active 0x%02x, Tor %s%s; ledger internal %u KB, PSRAM %u KB, %d grant(s)",
             s_apps.installed, s_apps.active,
             p4_tor_app_removed() ? "removed" : simplego_core_stored_tor_strict() ? "active" : "off",
             p4_tor_linked() ? "" : " (not in this build)", (unsigned)(li / 1024), (unsigned)(lp / 1024), n);  // log-ok: flags and numbers
}

void p4_apps_close(sg_lock_state_t why)
{
    sg_apphost_close(why);
    p4_apps_dirty_take();
}

void p4_apps_lock_state(sg_lock_state_t s)
{
    sg_apphost_lock_state(s);
}

/* ======================================================================
 * tests
 * ====================================================================*/

static const char *s_wipe_fail_id;
static int s_wipe_fail_n;

void p4_apps_test_wipe_fail(const char *id, int n)
{
    const sg_app_desc_t *d = sg_apphost_find(id);
    s_wipe_fail_id = d ? d->id : NULL;
    s_wipe_fail_n = d ? n : 0;
    ESP_LOGW(TAG, "test: the next %d wipe(s) of %s fail", s_wipe_fail_n, d ? d->id : "-");  // log-ok: an App ID
}

static const char *s_wipe_slow_id;
static int s_wipe_slow_ms;

void p4_apps_test_wipe_delay(const char *id, int ms)
{
    const sg_app_desc_t *d = sg_apphost_find(id);
    s_wipe_slow_id = d && ms > 0 ? d->id : NULL;
    s_wipe_slow_ms = d && ms > 0 ? ms : 0;
    ESP_LOGW(TAG, "test: the wipes of %s take %d ms longer", d ? d->id : "-", s_wipe_slow_ms);  // log-ok: an App ID
}

bool p4_apps_wipe_should_fail(const char *id)
{
    if (s_wipe_slow_ms > 0 && s_wipe_slow_id && strcmp(id, s_wipe_slow_id) == 0) vTaskDelay(pdMS_TO_TICKS(s_wipe_slow_ms));
    if (s_wipe_fail_n <= 0 || !s_wipe_fail_id || strcmp(id, s_wipe_fail_id) != 0) return false;
    s_wipe_fail_n--;
    ESP_LOGW(TAG, "test: the wipe of %s fails (as asked)", id);  // log-ok: an App ID
    return true;
}

void p4_apps_test_report(void)
{
    for (int i = 0; i < sg_apphost_count(); i++) {
        const sg_app_desc_t *d = sg_apphost_at(i);
        int hooks = 0;
        for (int t = 0; t < SG_HOOK_TYPE_COUNT; t++) hooks += sg_hooks_of((sg_hook_type_t)t, d->id) != NULL;
        ESP_LOGI(TAG, "APP %s: installed %d, active %d, required %d, hooks %d, services running %d, conflict %d",
                 d->id, sg_apphost_installed(d->id), sg_apphost_active(d->id), sg_apphost_required(d->id), hooks,
                 sg_apphost_running(d->id), sg_apphost_conflict_applies(d->id));  // log-ok: App IDs and numbers
    }
    sg_apphost_stats_t st;
    sg_apphost_stats(&st);
    char per[160];
    int at = 0;
    for (int t = 0; t < SG_HOOK_TYPE_COUNT; t++) {
        int w = snprintf(per + at, sizeof(per) - at, "%s%s %d", t ? ", " : "", sg_hook_type_name((sg_hook_type_t)t),
                         st.hooks[t]);
        if (w > 0 && w < (int)sizeof(per) - at) at += w;
    }
    ESP_LOGI(TAG, "HOOKS total %d: %s; grants %d, services running %d", st.hooks_total, per, st.grants, st.running);
    char dock[600];
    sg_dock_text(dock, sizeof(dock));
    for (char *l = dock; l && *l;) {
        char *nl = strchr(l, '\n');
        if (nl) *nl = 0;
        ESP_LOGI(TAG, "DOCK %s", l);  // log-ok: a Dock key and its token (App IDs and function names)
        l = nl ? nl + 1 : NULL;
    }
    p4_broker_ledger_report();
}
