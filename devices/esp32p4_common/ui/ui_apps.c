/**
 * SimpleGo - ui_apps.c
 * Template release 1, section 7: the App system and the Apps page (see
 * ui_apps.h); Phone 26: on the App host.
 *
 * Copyright (C) 2026 Sascha Dämgen, IT & MORE Systems
 * SPDX-License-Identifier: AGPL-3.0
 */
#include "ui_apps.h"
#include "ui_main.h"
#include "ui_strings.h"
#include "screens/ui_screens.h"
#include "screens/ui_menu.h"
#include "screens/ui_home.h"
#include "screens/ui_level2.h"
#include "theme/ui_theme.h"
#include "widgets/ui_go.h"
#include "simplego_core.h"
#include "sg_files.h"
#include "p4_tor.h"
#include "p4_apps.h"
#include "sg_profile.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "esp_log.h"
#include "esp_heap_caps.h"
#include "esp_app_desc.h"
#include "esp_timer.h"
#include "esp_lvgl_port.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

static const char *TAG = "UI_APPS";

#define C_ACTIVE        0x8FD9A8
#define C_REQUIRED      0xEACB6B
#define C_OFF_NAME      0x8A8A92
#define C_CONFLICT      0xF2A23A
#define C_SW_ON         0xD4AF37
#define C_SW_OFF        0x2A2A2E
#define C_SW_LOCK       0x6B5418
#define C_KNOB_OFF      0x9C9CA3

/* ======================================================================
 * what each App is (its look is the host's: the descriptors carry no
 * pictures)
 * ====================================================================*/

static const struct {
    const sg_app_desc_t *d;
    const lv_image_dsc_t *icon, *icon_off;
} APP[UI_APP_COUNT] = {
    [UI_APP_VAULT] = { &p4_app_vault, &ui_img_c18_vault, &ui_img_c18_vault_off },
    [UI_APP_TOR] = { &p4_app_tor, &ui_img_c18_sec_tor, &ui_img_c18_sec_tor_off },
    [UI_APP_INCOGNITO] = { &p4_app_incognito, &ui_img_c18_calculator, &ui_img_c18_calculator_off },
};

/* the descriptors' i18n keys */
static const struct {
    const char *key;
    ui_str_t s;
} KEYS[] = {
    { "S_SEC_VAULT", S_SEC_VAULT },
    { "S_APP_TOR", S_APP_TOR },
    { "S_APP_INCOGNITO", S_APP_INCOGNITO },
    { "S_APP_LOST_VAULT", S_APP_LOST_VAULT },
    { "S_APP_LOST_TOR", S_APP_LOST_TOR },
    { "S_APP_LOST_INCOGNITO", S_APP_LOST_INCOGNITO },
    { "S_HEAD_TOR", S_HEAD_TOR },
    { "S_HEAD_TOR_WAIT", S_HEAD_TOR_WAIT },
    { "S_DK_STANDBY", S_DK_STANDBY },
    { "S_DK_DEACT", S_DK_DEACT },
    { "S_DK_MEMORY", S_DK_MEMORY },
    { "S_DK_COUNT", S_DK_COUNT },
    { "S_DK_MUTE", S_DK_MUTE },
    { "S_APP_LAB_CONFLICT", S_APP_LAB_CONFLICT },
    { "S_APP_LAB_LOST", S_APP_LAB_LOST },
};

const char *ui_apps_text(const char *key)
{
    for (size_t i = 0; key && i < sizeof(KEYS) / sizeof(KEYS[0]); i++) {
        if (strcmp(KEYS[i].key, key) == 0) return ui_str(KEYS[i].s);
    }
    return NULL;
}

static const char *app_name(const sg_app_desc_t *d)
{
    const char *t = ui_apps_text(d->name_key);
    return t ? t : d->id;       /* the lab Apps: their ID */
}

static int app_index(const sg_app_desc_t *d)
{
    for (int i = 0; i < UI_APP_COUNT; i++) {
        if (APP[i].d == d) return i;
    }
    return -1;
}

static const sg_app_desc_t *desc_of(const char *id)
{
    if (id && id[0] >= '0' && id[0] <= '2' && !id[1]) return APP[id[0] - '0'].d;
    return sg_apphost_find(id);
}

/* ======================================================================
 * records and hooks
 * ====================================================================*/

void ui_apps_load(void)
{
    p4_apps_open();
}

bool ui_app_installed(ui_app_t a)
{
    return a < UI_APP_COUNT && sg_apphost_installed(APP[a].d->id);
}

bool ui_app_active(ui_app_t a)
{
    return a < UI_APP_COUNT && sg_apphost_active(APP[a].d->id);
}

bool ui_app_required(ui_app_t a)
{
    return a < UI_APP_COUNT && sg_apphost_required(APP[a].d->id);
}

bool ui_apps_section(int sec)
{
    for (int i = 0; i < sg_hooks_count(SG_HOOK_SECTION_ENTRY); i++) {
        const sg_hook_t *h;
        if (!sg_hooks_at(SG_HOOK_SECTION_ENTRY, i, NULL, &h)) break;
        const sg_hook_section_ops_t *o = h->ops;
        if (o && o->place == sec) return true;
    }
    return false;
}

bool ui_apps_status_line(uint8_t *tone)
{
    for (int i = 0; i < sg_hooks_count(SG_HOOK_STATUS_LINE); i++) {
        const sg_hook_t *h;
        if (!sg_hooks_at(SG_HOOK_STATUS_LINE, i, NULL, &h)) break;
        const sg_hook_status_ops_t *o = h->ops;
        const char *key = NULL;
        uint8_t t = 0;
        if (o && o->line && o->line(&key, &t, h->ctx)) {
            *tone = t;
            return true;
        }
    }
    return false;
}

/* the UI shows what the hooks changed (LVGL task) */
static void refresh(void)
{
    uint32_t dirty = p4_apps_dirty_take();
    ui_home_apps_changed();
    if (dirty & (1u << SG_HOOK_STATUS_LINE)) ui_home_status_sync();
    if (dirty & (1u << SG_HOOK_QUICK_FN)) ui_go_handles_sync();
}

static const char *version(void)
{
    const esp_app_desc_t *d = esp_app_get_description();
    const char *v = d ? d->version : "";
    return v[0] == 'v' ? v + 1 : v;     /* "v" is the line's own */
}

/* the Vault's files, in bytes (the index is in RAM) */
uint64_t ui_apps_vault_bytes(void)
{
    if (!sg_files_ready()) return 0;
    enum { CAP = 512, QMAX = 256 };
    sg_files_node_t *nodes = heap_caps_malloc(sizeof(sg_files_node_t) * CAP, MALLOC_CAP_SPIRAM);
    uint32_t *queue = heap_caps_malloc(sizeof(uint32_t) * QMAX, MALLOC_CAP_SPIRAM);
    uint8_t *qarea = heap_caps_malloc(QMAX, MALLOC_CAP_SPIRAM);
    uint64_t sum = 0;
    if (nodes && queue && qarea) {
        int qn = 0;
        for (int a = 0; a < SG_AREA_COUNT && qn < QMAX; a++) {
            queue[qn] = 0;
            qarea[qn++] = (uint8_t)a;
        }
        for (int qi = 0; qi < qn; qi++) {
            int n = sg_files_list((sg_area_t)qarea[qi], queue[qi], nodes, CAP);
            for (int i = 0; i < LV_MIN(n, CAP); i++) {
                if (!nodes[i].folder) {
                    sum += nodes[i].size;
                } else if (qn < QMAX) {
                    queue[qn] = nodes[i].id;
                    qarea[qn++] = qarea[qi];
                }
            }
        }
    }
    heap_caps_free(nodes);
    heap_caps_free(queue);
    heap_caps_free(qarea);
    return sum;
}

/* ======================================================================
 * the lifecycle on the worker
 * ====================================================================*/

typedef enum { OP_ACT = 0, OP_DEACT, OP_REMOVE } op_t;

typedef struct {
    op_t op;
    const sg_app_desc_t *d;
    bool confirmed;
    bool quiet;                 /* tests: no sheet, the result in the log */
    uint32_t wipes;             /* ui_apps_wipe's count when it began */
    sg_app_err_t rc;
    int64_t us;
} job_t;

static const char *const OP_NAME[] = { "activate", "deactivate", "remove" };
static volatile bool s_job_busy;

/* Sascha 2026-12-20: a cell's state while a step runs, instead of its
 * switch: "Removing…" with a spinner while the wipe runs (it goes when the
 * wipe is confirmed; a failed wipe brings the switch back with the sheet's
 * "Try again"); "Stopping…" with a spinner while a service's stop is
 * waited for; "<App> did not stop" with "Try again" when it did not stop
 * in its time (never a silent stop in the background). It goes when Tor has
 * really stopped, and every cell state goes when the profile closes
 * (ui_apps_wipe) */
typedef enum { CS_NONE = 0, CS_REMOVING, CS_STOPPING, CS_NOSTOP } cell_state_t;

#define CELLS_MAX 4
static struct {
    const sg_app_desc_t *d;
    uint8_t st;                 /* cell_state_t */
    uint8_t op;                 /* CS_NOSTOP: the step to try again (op_t) */
} s_cells[CELLS_MAX];
static uint32_t s_wipes;                /* profiles closed (ui_apps_wipe) */
static lv_timer_t *s_nostop_watch;      /* while "Tor did not stop" shows */
static op_t s_retry_op;                 /* the step of the open sheet's "Try again" */

static cell_state_t cell_state(const sg_app_desc_t *d)
{
    for (int i = 0; i < CELLS_MAX; i++) {
        if (s_cells[i].d == d) return (cell_state_t)s_cells[i].st;
    }
    return CS_NONE;
}

static void cell_state_set(const sg_app_desc_t *d, cell_state_t st, op_t op)
{
    int k = -1;
    for (int i = 0; i < CELLS_MAX && k < 0; i++) {
        if (s_cells[i].d == d) k = i;
    }
    for (int i = 0; i < CELLS_MAX && k < 0; i++) {
        if (!s_cells[i].d) k = i;
    }
    if (k < 0) return;
    s_cells[k].d = st == CS_NONE ? NULL : d;
    s_cells[k].st = (uint8_t)st;
    s_cells[k].op = (uint8_t)op;
}

/* the page again, on the LVGL task (any task may ask) */
static void refresh_async_cb(void *u)
{
    (void)u;
    if (sg_apphost_is_open()) refresh();
}

static void refresh_async(void)
{
    if (lvgl_port_lock(0)) {
        lv_async_call(refresh_async_cb, NULL);
        lvgl_port_unlock();
    }
}

static bool job_start(op_t op, const sg_app_desc_t *d, bool confirmed, bool quiet);

static void job_run(void *arg)
{
    job_t *j = arg;
    int64_t t0 = esp_timer_get_time();
    /* Incognito goes off after its calculation only (the code page switches
     * the calculator off first); a step that skips it is refused */
    if (j->op != OP_ACT && j->d == &p4_app_incognito && sg_profile_calc_enabled()) {
        j->rc = SG_APP_E_ARG;
        return;
    }
    switch (j->op) {
    case OP_ACT: j->rc = sg_apphost_activate(j->d->id, j->confirmed); break;
    case OP_DEACT: j->rc = sg_apphost_deactivate(j->d->id); break;
    default: j->rc = sg_apphost_remove(j->d->id); break;
    }
    j->us = esp_timer_get_time() - t0;
}

static void conflict_yes(void *user);

/* a conflict, explained (section 6): the other App is switched off on yes;
 * a required one blocks it (only the explanation) */
static void ask_conflict(const sg_app_desc_t *d)
{
    ui_page_t *top = ui_nav_top();
    if (!top) return;
    const sg_app_desc_t *cf[4];
    bool blocked = false;
    int n = sg_apphost_conflicts(d->id, cf, 4, &blocked);
    if (n <= 0) {
        job_start(OP_ACT, d, false, false);
        return;
    }
    const char *reason = ui_apps_text(sg_apphost_conflict_reason(d, cf[0]));
    char t[96], body[320];
    snprintf(t, sizeof(t), ui_str(S_APP_CONFLICT_T), app_name(d), app_name(cf[0]));
    if (blocked) {
        snprintf(body, sizeof(body), ui_str(S_APP_CONFLICT_REQ), app_name(cf[0]), app_name(d));
        if (reason) {
            size_t k = strlen(body);
            snprintf(body + k, sizeof(body) - k, "\n%s", reason);
        }
        ui_sheet(top->root, &ui_img_lr_warning_72, t, body, NULL, false, NULL, NULL);
    } else {
        ui_sheet(top->root, &ui_img_lr_warning_72, t, reason ? reason : "", ui_str(S_APP_ACTIVATE), false,
                 conflict_yes, (void *)d);
    }
    ESP_LOGI(TAG, "%s: conflict with %s explained%s", d->id, cf[0]->id, blocked ? " (blocked: required)" : "");  // log-ok: App IDs
}

static void retry_remove(void *user)
{
    job_start(OP_REMOVE, user, false, false);
}

static void retry_stop(void *user)
{
    job_start(s_retry_op, user, false, false);
}

/* the App did not stop in its time: the sheet with "Try again" */
static void ask_nostop(const sg_app_desc_t *d)
{
    ui_page_t *top = ui_nav_top();
    if (!top) return;
    char t[96], body[256];
    /* the sheet may outlive the cell's state (Tor stopped meanwhile) */
    for (int i = 0; i < CELLS_MAX; i++) {
        if (s_cells[i].d == d) s_retry_op = (op_t)s_cells[i].op;
    }
    snprintf(t, sizeof(t), ui_str(S_APP_NOSTOP_T), app_name(d));
    snprintf(body, sizeof(body), ui_str(S_APP_NOSTOP), app_name(d));
    ui_sheet(top->root, &ui_img_lr_warning_72, t, body, ui_str(S_APP_RETRY), true, retry_stop, (void *)d);
}

static void nostop_unwatch(void)
{
    if (s_nostop_watch) lv_timer_delete(s_nostop_watch);
    s_nostop_watch = NULL;
}

/* only Tor's stop can outlast its time: its "did not stop" goes with it */
static void nostop_poll(lv_timer_t *t)
{
    (void)t;
    bool shown = cell_state(&p4_app_tor) == CS_NOSTOP;
    if (shown && !p4_tor_stop_over()) return;
    nostop_unwatch();
    if (!shown) return;
    cell_state_set(&p4_app_tor, CS_NONE, OP_ACT);
    ESP_LOGI(TAG, "%s: it has stopped", p4_app_tor.id);  // log-ok: an App ID
    refresh();
}

/* Phone 37: the calculator was switched on or off on the code page:
 * Incognito's record, hooks and Dock keys follow, once no other step runs.
 * Lost with a lock in between: the record is read from the key store again
 * when the profile opens (p4_apps.c). */
static bool s_calc_changed, s_calc_remove;

static void calc_follow(void *u)
{
    (void)u;
    if (!s_calc_changed || s_job_busy || !sg_apphost_is_open()) return;
    const sg_app_desc_t *d = &p4_app_incognito;
    bool on = sg_profile_calc_enabled(), remove = s_calc_remove && !on;
    s_calc_changed = s_calc_remove = false;
    if (on == sg_apphost_active(d->id) && !remove) return;
    job_start(on ? OP_ACT : remove ? OP_REMOVE : OP_DEACT, d, false, false);
}

void ui_apps_calculator_changed(bool remove)
{
    s_calc_changed = true;
    s_calc_remove = remove;
    calc_follow(NULL);
}

static void job_done(void *arg)
{
    job_t *j = arg;
    ESP_LOGI(TAG, "APPOP %s %s: %s in %lld ms", OP_NAME[j->op], j->d->id, sg_apphost_err_name(j->rc),
             (long long)(j->us / 1000));  // log-ok: an App ID and a result
    s_job_busy = false;
    if (j->wipes != s_wipes || !sg_apphost_is_open()) {
        /* its profile closed meanwhile (a lock): no state, nothing to show,
         * also when the next one is open by now */
        heap_caps_free(j);
        return;
    }
    cell_state_set(j->d, j->rc == SG_APP_E_STOP ? CS_NOSTOP : CS_NONE, j->op);
    if (s_calc_changed) lv_async_call(calc_follow, NULL);   /* it waited for this step */
    if (j->rc == SG_APP_E_STOP && j->d == &p4_app_tor && !s_nostop_watch)
        s_nostop_watch = lv_timer_create(nostop_poll, 500, NULL);
    refresh();
    /* Phone 34: a lock ends a step at once, before its profile closes: its
     * result is not shown over the calculator (a Standby's waits below it) */
    ui_page_t *top = j->quiet || !(ui_lock_is_open() || ui_lock_standby_on()) ? NULL : ui_nav_top();
    char t[96], body[256];
    if (top) {
        switch (j->rc) {
        case SG_APP_OK:
            if (j->op == OP_REMOVE) ui_toast(ui_str(S_APP_REMOVED));
            break;
        case SG_APP_E_CONFLICT:
        case SG_APP_E_BLOCKED:
            ask_conflict(j->d);
            break;
        case SG_APP_E_NO_MEMORY:
            snprintf(body, sizeof(body), ui_str(S_APP_NO_MEM), app_name(j->d));
            ui_sheet(top->root, &ui_img_lr_warning_72, ui_str(S_APP_NO_MEM_T), body, NULL, false, NULL, NULL);
            break;
        case SG_APP_E_WIPE:
            snprintf(t, sizeof(t), "%s", ui_str(S_APP_WIPE_FAIL_T));
            snprintf(body, sizeof(body), ui_str(S_APP_WIPE_FAIL), app_name(j->d), app_name(j->d));
            ui_sheet(top->root, &ui_img_lr_warning_72, t, body, ui_str(S_APP_RETRY), true, retry_remove,
                     (void *)j->d);
            break;
        case SG_APP_E_STOP:
            ask_nostop(j->d);
            break;
        case SG_APP_E_BUSY:
            ui_toast(ui_str(S_APP_BUSY));
            break;
        default:
            snprintf(body, sizeof(body), ui_str(S_APP_START_FAIL), app_name(j->d));
            ui_toast(body);
            break;
        }
    }
    heap_caps_free(j);
}

/* Phone 26: a lifecycle step runs on a task of its own, made for it (a
 * service's stop may be waited for up to 15 s: the UI worker stays free
 * for everything else, and no lock waits for it); its end is shown on the
 * LVGL task. One step at a time. The stack is internal RAM (a wipe writes
 * the flash), only while the step runs. */
#define JOB_STACK 8192

static void job_done_cb(void *arg)
{
    job_done(arg);
}

static void job_task(void *arg)
{
    job_run(arg);
    if (lvgl_port_lock(0)) {
        lv_async_call(job_done_cb, arg);
        lvgl_port_unlock();
    }
    vTaskDelete(NULL);
}

static bool job_start(op_t op, const sg_app_desc_t *d, bool confirmed, bool quiet)
{
    if (s_job_busy) {
        if (!quiet) ui_toast(ui_str(S_APP_BUSY));
        return false;
    }
    job_t *j = heap_caps_calloc(1, sizeof(job_t), MALLOC_CAP_SPIRAM);
    if (!j) return false;
    *j = (job_t){ .op = op, .d = d, .confirmed = confirmed, .quiet = quiet, .wipes = s_wipes };
    /* the cell's state from the first refresh on: "Removing…" (the App's
     * hooks go when Remove begins), "Stopping…" while a running service of
     * a stopping App is waited for */
    bool stops = op == OP_DEACT && d->deactivate_policy == SG_APP_STOP_KEEP_DATA && sg_apphost_running(d->id) > 0;
    cell_state_t was = cell_state(d);
    if (op == OP_REMOVE) cell_state_set(d, CS_REMOVING, op);
    else if (stops || was == CS_NOSTOP) cell_state_set(d, CS_STOPPING, op);
    s_job_busy = true;
    if (xTaskCreatePinnedToCore(job_task, "appjob", JOB_STACK, j, 4, NULL, tskNO_AFFINITY) != pdPASS) {
        s_job_busy = false;
        cell_state_set(d, was, op);
        heap_caps_free(j);
        if (!quiet) ui_toast(ui_str(S_APP_BUSY));
        return false;
    }
    refresh_async();
    return true;
}

/* ---- Activate and Deactivate from the page ---- */

static bool s_pending_confirmed;

/* Tor: its switch is the transport mode (an explicit choice, asked first) */
static void tor_switch_yes(void *user)
{
    bool on = (bool)(intptr_t)user;
    job_start(on ? OP_ACT : OP_DEACT, &p4_app_tor, s_pending_confirmed, false);
}

static void own_confirm(const sg_app_desc_t *d, bool on, bool conflicts_confirmed)
{
    if (d == &p4_app_tor) {
        ui_page_t *top = ui_nav_top();
        if (!top) return;
        s_pending_confirmed = conflicts_confirmed;
        ui_sheet(top->root, &ui_img_lr_sec_tor_40, ui_str(on ? S_APP_TOR_ON_T : S_APP_TOR_OFF_T),
                 ui_str(on ? S_APP_TOR_ON : S_APP_TOR_OFF), ui_str(on ? S_APP_ACTIVATE : S_APP_DEACTIVATE), !on,
                 tor_switch_yes, (void *)(intptr_t)on);
        return;
    }
    if (d == &p4_app_incognito && sg_profile_calc_enabled() != on) {
        /* on: a calculation is chosen first; off: the present one is asked.
         * The page does the switching, the App follows */
        ui_nav_push(&ui_pg_code, on ? UI_CODE_ON : UI_CODE_OFF, UI_TR_PUSH);
        return;
    }
    job_start(on ? OP_ACT : OP_DEACT, d, conflicts_confirmed, false);
}

static void conflict_yes(void *user)
{
    own_confirm(user, true, true);
}

static void set_active(const sg_app_desc_t *d, bool on)
{
    if (!sg_apphost_installed(d->id) || sg_apphost_active(d->id) == on) return;
    if (!on && sg_apphost_required(d->id)) return;
    if (d == &p4_app_tor && !p4_tor_linked()) {
        ui_toast(ui_str(S_APP_NOT_BUILT));
        return;
    }
    if (on) {
        /* 1. conflicts, explained before anything else */
        const sg_app_desc_t *cf[4];
        bool blocked = false;
        if (sg_apphost_conflicts(d->id, cf, 4, &blocked) > 0) {
            ask_conflict(d);
            return;
        }
    }
    own_confirm(d, on, false);
}

/* ---- Remove ---- */

static void remove_yes(void *user)
{
    const sg_app_desc_t *d = user;
    if (sg_apphost_required(d->id) || !sg_apphost_installed(d->id)) return;
    ESP_LOGI(TAG, "%s: remove", d->id);  // log-ok: an App ID
    if (d == &p4_app_incognito && sg_profile_calc_enabled()) {
        ui_nav_push(&ui_pg_code, UI_CODE_REMOVE, UI_TR_PUSH);
        return;
    }
    job_start(OP_REMOVE, d, false, false);
}

static void ask_remove(const sg_app_desc_t *d)
{
    ui_page_t *top = ui_nav_top();
    if (!top || sg_apphost_required(d->id)) return;
    char t[64];
    snprintf(t, sizeof(t), ui_str(S_APP_REMOVE_T), app_name(d));
    const char *lost = ui_apps_text(d->remove_warning_key);
    ui_sheet(top->root, &ui_img_lr_warning_72, t, lost ? lost : "", ui_str(S_APP_REMOVE), true, remove_yes, (void *)d);
}

/* ======================================================================
 * open, settings, info
 * ====================================================================*/

static void app_open(const sg_app_desc_t *d)
{
    /* its section entry, else its settings (Tor: the security centre,
     * Incognito: its own page) */
    const sg_hook_t *h = sg_app_hook(d, SG_HOOK_SECTION_ENTRY);
    const sg_hook_section_ops_t *so = h ? h->ops : NULL;
    if (so && so->open && app_index(d) >= 0) {
        so->open(h->ctx);
        return;
    }
    h = sg_app_hook(d, SG_HOOK_SETTINGS_PAGE);
    const sg_hook_settings_ops_t *o = h ? h->ops : NULL;
    if (o && o->open) o->open(h->ctx);
}

static void app_settings(const sg_app_desc_t *d)
{
    const sg_hook_t *h = sg_app_hook(d, SG_HOOK_SETTINGS_PAGE);
    const sg_hook_settings_ops_t *o = h ? h->ops : NULL;
    if (o && o->open) o->open(h->ctx);
}

static void app_info(const sg_app_desc_t *d)
{
    ui_page_t *top = ui_nav_top();
    if (!top) return;
    char t[200], sz[24] = "";
    if (d == &p4_app_vault) ui_size_text(ui_apps_vault_bytes(), sz, sizeof(sz));
    snprintf(t, sizeof(t), ui_str(S_APP_INFO_TEXT), d->id, version(),
             ui_str(!sg_apphost_active(d->id) ? S_APP_ST_OFF
                    : sg_apphost_required(d->id) ? S_APP_ST_REQUIRED : S_APP_ST_ACTIVE),
             sz[0] ? sz : "-");
    ui_sheet(top->root, d == &p4_app_tor ? &ui_img_lr_sec_tor_40 : &ui_img_lr_info_44, app_name(d), t, NULL, false,
             NULL, NULL);
}

/* the context functions of a long press on a cell */
static const sg_app_desc_t *s_ctx;

static void ctx_open(void *u) { (void)u; app_open(s_ctx); }
static void ctx_settings(void *u) { (void)u; app_settings(s_ctx); }
static void ctx_info(void *u) { (void)u; app_info(s_ctx); }
static void ctx_toggle(void *u) { (void)u; set_active(s_ctx, !sg_apphost_active(s_ctx->id)); }
static void ctx_remove(void *u) { (void)u; ask_remove(s_ctx); }

static void cell_long(lv_event_t *e)
{
    const sg_app_desc_t *d = lv_event_get_user_data(e);
    ui_page_t *top = ui_nav_top();
    if (!top || ui_nav_busy()) return;
    cell_state_t cs = cell_state(d);
    if (cs == CS_NOSTOP) {
        ask_nostop(d);
        return;
    }
    if (cs != CS_NONE) return;
    s_ctx = d;
    char sub[48];
    snprintf(sub, sizeof(sub), "v%s · SimpleGo", version());
    /* Phone 24b: the menu component (screens/ui_menu.c) */
    lv_obj_t *s = ui_menu(top->root, app_name(d), sub);
    ui_menu_item(s, &ui_img_lr_open_44, ui_str(S_APP_OPEN), NULL, UI_MENU_CHEVRON, ctx_open, NULL);
    ui_menu_item(s, &ui_img_lr_settings_44, ui_str(S_APP_SETTINGS), NULL, UI_MENU_CHEVRON, ctx_settings, NULL);
    ui_menu_item(s, &ui_img_lr_info_44, ui_str(S_APP_INFO), NULL, UI_MENU_CHEVRON, ctx_info, NULL);
    bool req = sg_apphost_required(d->id);
    if (!req)
        ui_menu_item(s, &ui_img_lr_power_44, ui_str(sg_apphost_active(d->id) ? S_APP_DEACTIVATE : S_APP_ACTIVATE),
                     NULL, 0, ctx_toggle, NULL);
    if (!req) {
        ui_menu_group(s);
        ui_menu_item(s, &ui_img_lr_trash_danger_44, ui_str(S_APP_REMOVE), NULL, UI_MENU_DANGER_ROW, ctx_remove, NULL);
    }
    ESP_LOGI(TAG, "%s: context functions", d->id);  // log-ok: an App ID
}

static void cell_click(lv_event_t *e)
{
    const sg_app_desc_t *d = lv_event_get_user_data(e);
    if (ui_nav_busy()) return;
    if (cell_state(d) == CS_NOSTOP) {
        ask_nostop(d);
        return;
    }
    if (cell_state(d) != CS_NONE || !sg_apphost_active(d->id)) return;
    app_open(d);
}

/* ======================================================================
 * the switch (the Phone canvas .sw): 40 x 24 u
 * ====================================================================*/

static void sw_paint(lv_obj_t *sw, bool on, bool locked)
{
    lv_obj_t *knob = lv_obj_get_child(sw, 0), *lock = lv_obj_get_child(sw, 1);
    lv_obj_set_style_bg_color(sw, UI_COL(locked ? C_SW_LOCK : on ? C_SW_ON : C_SW_OFF), 0);
    lv_obj_set_style_bg_color(knob, UI_COL(on || locked ? UI_C_BACKGROUND : C_KNOB_OFF), 0);
    lv_obj_set_x(knob, on || locked ? 40 - 20 - 2 : 2);
    lv_obj_set_hidden(lock, !locked);
}

static void sw_clicked(lv_event_t *e)
{
    const sg_app_desc_t *d = lv_event_get_user_data(e);
    if (ui_nav_busy() || sg_apphost_required(d->id)) return;
    set_active(d, !sg_apphost_active(d->id));
}

/* in the switch's place while the App's wipe runs: a 24 u spinner, gold on
 * the switch's off colour */
static lv_obj_t *app_spinner(lv_obj_t *parent, const sg_app_desc_t *d)
{
    lv_obj_t *sp = lv_spinner_create(parent);
    lv_obj_set_size(sp, 24, 24);
    lv_spinner_set_anim_params(sp, 1000, 270);
    lv_obj_set_style_arc_width(sp, 3, LV_PART_MAIN);
    lv_obj_set_style_arc_color(sp, UI_COL(C_SW_OFF), LV_PART_MAIN);
    lv_obj_set_style_arc_width(sp, 3, LV_PART_INDICATOR);
    lv_obj_set_style_arc_color(sp, UI_COL(C_SW_ON), LV_PART_INDICATOR);
    lv_obj_set_style_arc_rounded(sp, true, LV_PART_INDICATOR);
    lv_obj_set_clickable(sp, false);
    ui_a11y_name(sp, app_name(d));
    return sp;
}

static lv_obj_t *app_switch(lv_obj_t *parent, const sg_app_desc_t *d)
{
    lv_obj_t *sw = ui_box(parent);
    lv_obj_set_size(sw, 40, 24);
    lv_obj_set_style_radius(sw, 12, 0);
    lv_obj_set_style_bg_opa(sw, LV_OPA_COVER, 0);
    lv_obj_set_ext_click_area(sw, 14);
    lv_obj_set_clickable(sw, true);
    lv_obj_add_event_cb(sw, sw_clicked, LV_EVENT_CLICKED, (void *)d);
    lv_obj_t *knob = ui_box(sw);
    lv_obj_set_size(knob, 20, 20);
    lv_obj_set_y(knob, 2);
    lv_obj_set_style_radius(knob, LV_RADIUS_CIRCLE, 0);
    lv_obj_set_style_bg_opa(knob, LV_OPA_COVER, 0);
    lv_obj_t *lock = lv_image_create(sw);
    lv_image_set_src(lock, &ui_img_lock_small);
    lv_obj_align(lock, LV_ALIGN_LEFT_MID, 5, 0);
    sw_paint(sw, sg_apphost_active(d->id), sg_apphost_required(d->id));
    ui_a11y_name(sw, app_name(d));
    return sw;
}

/* ======================================================================
 * the Apps page (level 2)
 * ====================================================================*/

static void soon(lv_event_t *e)
{
    (void)e;
    ui_toast(ui_str(S_COMING_SOON));
}

/* the Apps in the page's order (the stored order of the three, then the lab
 * Apps of a test build when shown); n at most max */
static int page_apps(const sg_app_desc_t **out, int max)
{
    int n = 0;
    const uint8_t *order = p4_apps_order();
    for (int i = 0; i < UI_APP_COUNT && n < max; i++) out[n++] = APP[order[i]].d;
    if (p4_apps_test_lab_shown()) {
        for (int i = 0; i < sg_apphost_count() && n < max; i++) {
            const sg_app_desc_t *d = sg_apphost_at(i);
            if (app_index(d) < 0) out[n++] = d;
        }
    }
    return n;
}

/* Manage: the order (a tap moves an App to the top) and each App's settings */
static void manage_order(void *user)
{
    p4_apps_order_first((uint8_t)(intptr_t)user);
    ui_home_apps_changed();
}

static void manage_settings(void *user)
{
    app_settings(user);
}

static void manage_to_order(void *user)
{
    (void)user;
    ui_page_t *top = ui_nav_top();
    if (!top) return;
    lv_obj_t *s = ui_menu(top->root, ui_str(S_APPS_ORDER_T), ui_str(S_APPS_ORDER));
    const uint8_t *order = p4_apps_order();
    for (int i = 0; i < UI_APP_COUNT; i++) {
        ui_app_t a = (ui_app_t)order[i];
        if (ui_app_installed(a))
            ui_menu_item(s, &ui_img_lr_order_44, app_name(APP[a].d), NULL, 0, manage_order, (void *)(intptr_t)a);
    }
}

static void manage(lv_event_t *e)
{
    (void)e;
    ui_page_t *top = ui_nav_top();
    if (!top || ui_nav_busy()) return;
    lv_obj_t *s = ui_menu(top->root, ui_str(S_APPS_MANAGE), ui_str(S_APPS_MANAGE_TEXT));
    ui_menu_item(s, &ui_img_lr_order_44, ui_str(S_APPS_ORDER_T), NULL, UI_MENU_CHEVRON, manage_to_order, NULL);
    ui_menu_group(s);
    const sg_app_desc_t *list[SG_APPHOST_APPS_MAX];
    int n = page_apps(list, SG_APPHOST_APPS_MAX);
    for (int i = 0; i < n; i++) {
        const sg_app_desc_t *d = list[i];
        if (!sg_apphost_installed(d->id)) continue;
        char t[48];
        snprintf(t, sizeof(t), ui_str(S_APPS_SETTINGS_OF), app_name(d));
        ui_menu_item(s, &ui_img_lr_settings_44, t, NULL, UI_MENU_CHEVRON, manage_settings, (void *)d);
    }
}

static void apps_build(ui_l2_t *l)
{
    const sg_app_desc_t *list[SG_APPHOST_APPS_MAX];
    int n_list = page_apps(list, SG_APPHOST_APPS_MAX);
    int installed = 0, active = 0;
    for (int i = 0; i < UI_APP_COUNT; i++) {
        installed += ui_app_installed((ui_app_t)i);
        /* Sascha 2026-12-20: an App that is stopping (or removing, or did
         * not stop) is not counted as active */
        active += ui_app_active((ui_app_t)i) && cell_state(APP[i].d) == CS_NONE;
    }
    /* Storage: the Vault's files, in the unit they need */
    uint64_t b = ui_apps_vault_bytes();
    int32_t num;
    const char *unit;
    if (b >= 1000ull * 1000 * 1000) {
        num = (int32_t)(b / (1000ull * 1000 * 1000));
        unit = "GB";
    } else if (b >= 1000ull * 1000) {
        num = (int32_t)(b / (1000ull * 1000));
        unit = "MB";
    } else {
        num = (int32_t)(b / 1000);
        unit = "KB";
    }
    ui_l2_summary(l, 0, installed, NULL, ui_str(S_APPS_INSTALLED));
    ui_l2_summary(l, 1, active, NULL, ui_str(S_APPS_ACTIVE));
    ui_l2_summary(l, 2, num, unit, ui_str(S_APPS_STORAGE));
    char tech[48];
    snprintf(tech, sizeof(tech), "v%s · SimpleGo", version());
    for (int i = 0; i < n_list; i++) {
        const sg_app_desc_t *d = list[i];
        if (!sg_apphost_installed(d->id)) continue;
        int k = app_index(d);
        bool on = sg_apphost_active(d->id), req = sg_apphost_required(d->id);
        bool built = d != &p4_app_tor || p4_tor_linked();
        /* Phone 26: both Apps of a conflict are marked while it applies */
        bool conflict = sg_apphost_conflict_applies(d->id);
        cell_state_t cs = cell_state(d);
        if (cs != CS_NONE) on = false;      /* removing, stopping, did not stop: shown off */
        /* Phone 33: while Tor's stop is really being waited for, also during
         * Remove; other Apps say "Stopping…" */
        bool tor_wait = d == &p4_app_tor && (cs == CS_STOPPING || cs == CS_REMOVING) && p4_tor_stop_waiting();
        char nostop[64];
        snprintf(nostop, sizeof(nostop), ui_str(S_APP_ST_NOSTOP), app_name(d));
        ui_l2_cell_t c = {
            .ring = on ? &ui_img_ring40_on : &ui_img_ring40_off,
            .icon = k >= 0 ? (on ? APP[k].icon : APP[k].icon_off) : &ui_img_a18_settings,
            .name = app_name(d),
            .tech = tech,
            .status = cs == CS_NOSTOP ? nostop
                      : ui_str(tor_wait ? S_TOR_STOPPING_SCREEN
                               : cs == CS_REMOVING ? S_APP_ST_REMOVING
                               : cs == CS_STOPPING ? S_APP_ST_STOPPING
                               : !built ? S_APP_NOT_BUILT
                               : conflict ? S_APP_ST_CONFLICT
                               : req ? S_APP_ST_REQUIRED : on ? S_APP_ST_ACTIVE : S_APP_ST_OFF),
            .status_color = cs == CS_NOSTOP ? C_CONFLICT
                            : cs != CS_NONE || !built ? C_OFF_NAME : conflict ? C_CONFLICT : !on ? C_OFF_NAME
                            : req ? C_REQUIRED : C_ACTIVE,
            .active = on,
            .clicked = cell_click,
            .long_pressed = cell_long,
            .user = (void *)d,
        };
        lv_obj_t *cell = ui_l2_cell(l, &c);
        if (!cell) continue;
        if (!on) {
            /* Off: the name in #8A8A92 */
            lv_obj_t *col = lv_obj_get_child(cell, 1);
            if (col) lv_obj_set_style_text_color(lv_obj_get_child(col, 0), UI_COL(C_OFF_NAME), 0);
        }
        /* the switch is not offered while a step runs or did not end */
        if (cs == CS_REMOVING || cs == CS_STOPPING) app_spinner(ui_l2_cell_right(cell), d);
        else if (cs == CS_NONE) app_switch(ui_l2_cell_right(cell), d);
    }
    ui_l2_action(l, 0, &ui_img_a18_sec_refresh, ui_str(S_APPS_UPDATES), soon, NULL);
    ui_l2_action(l, 1, &ui_img_a18_bag, ui_str(S_APPS_STORE), soon, NULL);
    ui_l2_action(l, 2, &ui_img_a18_settings, ui_str(S_APPS_MANAGE), manage, NULL);
}

void ui_apps_wipe(void)
{
    s_wipes++;                  /* a step still running reports to nobody */
    memset(s_cells, 0, sizeof(s_cells));
    nostop_unwatch();
    s_ctx = NULL;
    s_calc_changed = s_calc_remove = false;
}

void ui_apps_init(void)
{
    p4_apps_init();
    p4_apps_set_refresh(refresh);
    p4_tor_on_stop_wait(refresh_async);     /* Phone 33: "Stopping Tor…" */
    ui_l2_register(UI_SEC_APPS, apps_build);
}

/* ======================================================================
 * tests
 * ====================================================================*/

void ui_app_test_install(ui_app_t a)
{
    if (a >= UI_APP_COUNT) return;
    sg_apphost_install(APP[a].d->id);
    if (a == UI_APP_VAULT) job_start(OP_ACT, APP[a].d, false, true);   /* Phone 22: installed and on */
    else refresh();
}

void ui_app_test_required(ui_app_t a, bool on)
{
    if (a >= UI_APP_COUNT) return;
    sg_apphost_set_required(APP[a].d->id, on);
    refresh();
}

bool ui_apps_test_op(const char *op, const char *id, bool confirmed)
{
    const sg_app_desc_t *d = desc_of(id);
    if (!d) return false;
    op_t o = strcmp(op, "act") == 0 ? OP_ACT : strcmp(op, "deact") == 0 ? OP_DEACT : OP_REMOVE;
    return job_start(o, d, confirmed, true);
}

bool ui_apps_test_ui(const char *what, const char *id)
{
    const sg_app_desc_t *d = desc_of(id);
    if (!d) return false;
    if (strcmp(what, "toggle") == 0) set_active(d, !sg_apphost_active(d->id));
    else if (strcmp(what, "remove") == 0) ask_remove(d);
    else return false;
    return true;
}
