/**
 * SimpleGo - ui_apps.c
 * Template release 1, section 7: the App system and the Apps page (see
 * ui_apps.h); Phone 26: on the App host. Phone 37: the Store, an App's own
 * page, its settings and the list of them, as pages of the Apps section.
 * Addendum 1: "Get" installs and activates in one step; an App's page says
 * what a store says, from its descriptor's sg_app_info_t.
 *
 * Copyright (C) 2026 Sascha Dämgen, IT & MORE Systems
 * SPDX-License-Identifier: AGPL-3.0
 */
#include "ui_apps.h"
#include "ui_app_preview.h"
#include "ui_main.h"
#include "ui_dock.h"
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
#include "p4_files.h"
#include "p4_apps.h"
#include "p4_app_sizes.h"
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
#define C_STATE         0xB4B4BB
#define C_DOES          0xD4D4D9
#define C_REMOVE        0xF2645A
#define C_GET           0x2A2416
#define C_PILL_OFF      0x232327

/* ======================================================================
 * what each App is (its look and its size are the host's: the descriptors
 * carry no pictures)
 * ====================================================================*/

static const struct {
    const sg_app_desc_t *d;
    const lv_image_dsc_t *icon, *icon_off;
    const lv_image_dsc_t *big, *big_off;        /* its own page */
    uint32_t size;                              /* its share of the image (tools/app_sizes.py) */
} APP[UI_APP_COUNT] = {
    [UI_APP_VAULT] = { &p4_app_vault, &ui_img_c18_vault, &ui_img_c18_vault_off, &ui_img_app84_vault,
                       &ui_img_app84_vault_off, P4_APP_SIZE_VAULT },
    [UI_APP_TOR] = { &p4_app_tor, &ui_img_c18_sec_tor, &ui_img_c18_sec_tor_off, &ui_img_app84_sec_tor,
                     &ui_img_app84_sec_tor_off, P4_APP_SIZE_TOR },
    [UI_APP_INCOGNITO] = { &p4_app_incognito, &ui_img_c18_calculator, &ui_img_c18_calculator_off,
                           &ui_img_app84_calculator, &ui_img_app84_calculator_off, P4_APP_SIZE_INCOGNITO },
};

/* the descriptors' i18n keys */
#define K(k) { #k, k }
static const struct {
    const char *key;
    ui_str_t s;
} KEYS[] = {
    K(S_SEC_VAULT), K(S_APP_TOR), K(S_APP_INCOGNITO), K(S_APP_LOST_VAULT), K(S_APP_LOST_TOR), K(S_APP_LOST_INCOGNITO),
    K(S_HEAD_TOR), K(S_HEAD_TOR_WAIT), K(S_DK_STANDBY), K(S_DK_DEACT), K(S_DK_MEMORY), K(S_DK_COUNT), K(S_DK_MUTE),
    K(S_APP_LAB_CONFLICT), K(S_APP_LAB_LOST),
    /* what the Store says (sg_app_info_t) */
    K(S_AI_ABOUT), K(S_AI_D1), K(S_AI_D3), K(S_AI_D4), K(S_AI_D5), K(S_AI_D6), K(S_AI_K1), K(S_AI_K2), K(S_AI_K3),
    K(S_AI_K4), K(S_AI_LINE), K(S_AI_N1), K(S_AI_N2), K(S_AI_SET), K(S_AI_STORED), K(S_AI_U1), K(S_AI_U2),
    K(S_AP_ALL_PROF), K(S_AP_C_CONN), K(S_AP_C_FILES), K(S_AP_C_PROT), K(S_AP_DEVICE), K(S_AP_NOTHING),
    K(S_AP_N_CARD), K(S_AP_PROFILE), K(S_AP_THIS_PROF), K(S_AP_WORKS), K(S_AT_ABOUT), K(S_AT_D1), K(S_AT_D2),
    K(S_AT_D3), K(S_AT_D4), K(S_AT_D5), K(S_AT_K1), K(S_AT_K2), K(S_AT_K3), K(S_AT_K4), K(S_AT_LEAVES),
    K(S_AT_LINE), K(S_AT_N1), K(S_AT_N2), K(S_AT_NEEDS), K(S_AT_OFF), K(S_AT_SEES), K(S_AT_SET), K(S_AT_STORED),
    K(S_AT_U1), K(S_AT_U2), K(S_AV_ABOUT), K(S_AV_D1), K(S_AV_D2), K(S_AV_D3), K(S_AV_D4), K(S_AV_D5), K(S_AV_K1),
    K(S_AV_K2), K(S_AV_K3), K(S_AV_LEAVES), K(S_AV_LINE), K(S_AV_N1), K(S_AV_N2), K(S_AV_SET), K(S_AV_STORED),
    K(S_AV_U1), K(S_AV_U2),
};
#undef K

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

/* a text of the Store's description; "" for a key nobody translates */
static const char *info_text(const char *key)
{
    const char *t = ui_apps_text(key);
    if (key && !t) ESP_LOGE(TAG, "no text for %s", key);  // log-ok: an i18n key
    return t ? t : "";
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

/* OP_GET: installed and activated in one step; OP_INSTALL: tests only */
typedef enum { OP_ACT = 0, OP_DEACT, OP_REMOVE, OP_INSTALL, OP_GET } op_t;

typedef struct {
    op_t op;
    const sg_app_desc_t *d;
    bool confirmed;
    bool quiet;                 /* tests: no sheet, the result in the log */
    uint32_t wipes;             /* ui_apps_wipe's count when it began */
    bool got;                   /* OP_GET: it is installed (rc says whether it is on too) */
    sg_app_err_t rc;
    int64_t us;
} job_t;

static const char *const OP_NAME[] = { "activate", "deactivate", "remove", "install", "get" };
static volatile bool s_job_busy;

/* Sascha 2026-12-20: a cell's state while a step runs, instead of its
 * switch: "Removing…" with a spinner while the wipe runs (it goes when the
 * wipe is confirmed; a failed wipe brings the switch back with the sheet's
 * "Try again"); "Stopping…" with a spinner while a service's stop is
 * waited for; "<App> did not stop" with "Try again" when it did not stop
 * in its time (never a silent stop in the background). It goes when Tor has
 * really stopped, and every cell state goes when the profile closes
 * (ui_apps_wipe) */
typedef enum { CS_NONE = 0, CS_REMOVING, CS_STOPPING, CS_NOSTOP, CS_INSTALLING } cell_state_t;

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
static bool page_app_gone(const sg_app_desc_t *d);

static void job_run(void *arg)
{
    job_t *j = arg;
    int64_t t0 = esp_timer_get_time();
    /* Incognito goes off after its calculation only (the code page switches
     * the calculator off first); a step that skips it is refused */
    if ((j->op == OP_DEACT || j->op == OP_REMOVE) && j->d == &p4_app_incognito && sg_profile_calc_enabled()) {
        j->rc = SG_APP_E_ARG;
        return;
    }
    switch (j->op) {
    case OP_ACT: j->rc = sg_apphost_activate(j->d->id, j->confirmed); break;
    case OP_DEACT: j->rc = sg_apphost_deactivate(j->d->id); break;
    case OP_INSTALL: j->rc = sg_apphost_install(j->d->id); break;
    case OP_GET:
        j->rc = sg_apphost_installed(j->d->id) ? SG_APP_OK : sg_apphost_install(j->d->id);
        j->got = j->rc == SG_APP_OK;
        if (j->got) j->rc = sg_apphost_activate(j->d->id, j->confirmed);
        break;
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
    /* chosen from "Get": only now is it installed */
    job_start(on ? (sg_apphost_installed(d->id) ? OP_ACT : OP_GET) : remove ? OP_REMOVE : OP_DEACT, d, false, false);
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
    if (j->op != OP_REMOVE || j->rc != SG_APP_OK || !page_app_gone(j->d)) refresh();
    /* Phone 34: a lock ends a step at once, before its profile closes: its
     * result is not shown over the calculator (a Standby's waits below it) */
    ui_page_t *top = j->quiet || !(ui_lock_is_open() || ui_lock_standby_on()) ? NULL : ui_nav_top();
    char t[96], body[256];
    if (top) {
        switch (j->rc) {
        case SG_APP_OK:
            /* Incognito's switching is said by the page that did it */
            if (j->d == &p4_app_incognito && (j->op == OP_ACT || j->op == OP_DEACT)) break;
            snprintf(body, sizeof(body), ui_str(j->op == OP_REMOVE ? S_APP_REMOVED : j->op == OP_GET ? S_APP_IS_GOT
                                                : j->op == OP_ACT ? S_APP_IS_ON : S_APP_IS_OFF), app_name(j->d));
            ui_toast(body);
            /* Tor is on: its start screen, as after every start with Tor */
            if (j->d == &p4_app_tor && (j->op == OP_GET || j->op == OP_ACT)) ui_torstart_open();
            break;
        case SG_APP_E_CONFLICT:
        case SG_APP_E_BLOCKED:
            ask_conflict(j->d);
            break;
        case SG_APP_E_NO_MEMORY:
            snprintf(body, sizeof(body), ui_str(j->got ? S_APP_GOT_NO_MEM : S_APP_NO_MEM), app_name(j->d));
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
            snprintf(body, sizeof(body), ui_str(j->got ? S_APP_GOT_FAIL : S_APP_START_FAIL), app_name(j->d));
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
    else if (op == OP_INSTALL || op == OP_GET) cell_state_set(d, CS_INSTALLING, op);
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
        if (on && sg_profile_lock_kind() == SG_LOCK_KIND_PIN) ui_nav_push(&ui_pg_pin, UI_PIN_INCOGNITO, UI_TR_PUSH);
        else ui_nav_push(&ui_pg_code, on ? UI_CODE_ON : UI_CODE_OFF, UI_TR_PUSH);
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

/* ---- Get: installed and active in one step (addendum 1) ---- */

static void app_get(const sg_app_desc_t *d)
{
    if (cell_state(d) != CS_NONE || sg_apphost_installed(d->id)) return;
    ESP_LOGI(TAG, "%s: get", d->id);  // log-ok: an App ID
    /* Incognito: its calculation first (after the PIN, if there is one).
     * The App follows once it is set (ui_apps_calculator_changed); Cancel
     * leaves everything as it was. */
    if (d == &p4_app_incognito) own_confirm(d, true, false);
    else job_start(OP_GET, d, false, false);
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
 * the pages of the section (Phone 37): the Apps, the Store, one App, its
 * settings, the list of all settings; Back leads to the one before
 * ====================================================================*/

typedef enum { V_APPS = 0, V_STORE, V_APP, V_SET, V_LIST } view_t;

#define BACK_MAX 6
static struct {
    view_t v;
    const sg_app_desc_t *d;             /* V_APP, V_SET */
    struct {
        view_t v;
        const sg_app_desc_t *d;
    } back[BACK_MAX];
    int n;
    bool keep;                          /* the next opening shows this page, not the Apps */
    int32_t scroll;                     /* V_APP: where its page stands (a step rebuilds it) */
} s_pg;

static void page_to(view_t v, const sg_app_desc_t *d)
{
    if (s_pg.n == BACK_MAX) {
        memmove(&s_pg.back[0], &s_pg.back[1], sizeof(s_pg.back[0]) * (BACK_MAX - 1));
        s_pg.n--;
    }
    s_pg.back[s_pg.n].v = s_pg.v;
    s_pg.back[s_pg.n++].d = s_pg.d;
    s_pg.v = v;
    s_pg.d = d;
    s_pg.scroll = 0;
    ESP_LOGI(TAG, "Apps: page %d %s", (int)v, d ? d->id : "");  // log-ok: a number, an App ID
    ui_home_section_turn(1);
}

static void page_back(lv_event_t *e)
{
    (void)e;
    if (ui_nav_busy()) return;
    s_pg.v = V_APPS;
    s_pg.d = NULL;
    s_pg.scroll = 0;
    if (s_pg.n > 0) {
        s_pg.n--;
        s_pg.v = s_pg.back[s_pg.n].v;
        s_pg.d = s_pg.back[s_pg.n].d;
    }
    ui_home_section_turn(-1);
}

/* the section opens: with the Apps, unless a page was asked for */
void ui_apps_page_opens(void)
{
    if (!s_pg.keep) {
        s_pg.v = V_APPS;
        s_pg.d = NULL;
        s_pg.n = 0;
    }
    s_pg.keep = false;
}

/* an App is gone: its own pages with it (true: the Apps come in) */
static bool page_app_gone(const sg_app_desc_t *d)
{
    if (ui_home_section_active() != UI_SEC_APPS || (s_pg.v != V_APP && s_pg.v != V_SET) || s_pg.d != d) return false;
    ui_home_apps_changed();             /* the section row; the page follows */
    s_pg.v = V_APPS;
    s_pg.d = NULL;
    s_pg.n = 0;
    ui_home_section_turn(-1);
    return true;
}

static void page_show(view_t v, const sg_app_desc_t *d)
{
    ui_page_t *top = ui_nav_top();
    if (ui_home_section_active() == UI_SEC_APPS && top && top->def == &ui_pg_chats) {
        if (s_pg.v != v || s_pg.d != d) page_to(v, d);
        return;
    }
    memset(&s_pg, 0, sizeof(s_pg));
    s_pg.v = v;
    s_pg.d = d;
    s_pg.keep = true;
    ui_home_open_section(UI_SEC_APPS);
    if (ui_home_section_active() == UI_SEC_APPS && s_pg.keep) {
        s_pg.keep = false;              /* it was open under another page */
        ui_home_section_turn(0);
    }
}

void ui_apps_show(ui_app_t a)
{
    if (a < UI_APP_COUNT) page_show(ui_app_active(a) ? V_SET : V_APP, APP[a].d);
}

void ui_apps_show_settings(void)
{
    page_show(V_LIST, NULL);
}

static void app_open(const sg_app_desc_t *d)
{
    /* its section entry, else its settings */
    const sg_hook_t *h = sg_app_hook(d, SG_HOOK_SECTION_ENTRY);
    const sg_hook_section_ops_t *so = h ? h->ops : NULL;
    if (so && so->open && app_index(d) >= 0) so->open(h->ctx);
    else page_show(V_SET, d);
}

/* the context functions of a long press on a cell */
static const sg_app_desc_t *s_ctx;

static void ctx_open(void *u) { (void)u; app_open(s_ctx); }
static void ctx_settings(void *u) { (void)u; page_show(V_SET, s_ctx); }
static void ctx_info(void *u) { (void)u; page_show(V_APP, s_ctx); }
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
    bool on = sg_apphost_active(d->id);
    snprintf(sub, sizeof(sub), "v%s · SimpleGo", version());
    /* Phone 24b: the menu component (screens/ui_menu.c) */
    lv_obj_t *s = ui_menu(top->root, app_name(d), sub);
    if (on) {
        ui_menu_item(s, &ui_img_lr_open_44, ui_str(S_APP_OPEN), NULL, UI_MENU_CHEVRON, ctx_open, NULL);
        ui_menu_item(s, &ui_img_lr_settings_44, ui_str(S_APP_SETTINGS), NULL, UI_MENU_CHEVRON, ctx_settings, NULL);
    }
    ui_menu_item(s, &ui_img_lr_info_44, ui_str(S_APP_INFO), NULL, UI_MENU_CHEVRON, ctx_info, NULL);
    if (!sg_apphost_required(d->id)) {
        ui_menu_item(s, &ui_img_lr_power_44, ui_str(on ? S_APP_DEACTIVATE : S_APP_ACTIVATE), NULL, 0, ctx_toggle, NULL);
        ui_menu_group(s);
        ui_menu_item(s, &ui_img_lr_trash_danger_44, ui_str(S_APP_REMOVE), NULL, UI_MENU_DANGER_ROW, ctx_remove, NULL);
    }
    ESP_LOGI(TAG, "%s: context functions", d->id);  // log-ok: an App ID
}

/* a tap: an active App opens, one that is off shows its page */
static void cell_click(lv_event_t *e)
{
    const sg_app_desc_t *d = lv_event_get_user_data(e);
    if (ui_nav_busy()) return;
    if (cell_state(d) == CS_NOSTOP) {
        ask_nostop(d);
        return;
    }
    if (cell_state(d) != CS_NONE) return;
    if (sg_apphost_active(d->id)) app_open(d);
    else page_to(V_APP, d);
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

/* no App is updated on its own */
static void updates(lv_event_t *e)
{
    (void)e;
    ui_toast(ui_str(S_APPS_UP_NOTE));
}

static void to_store(lv_event_t *e)
{
    (void)e;
    if (!ui_nav_busy()) page_to(V_STORE, NULL);
}

static void to_list(lv_event_t *e)
{
    (void)e;
    if (!ui_nav_busy()) page_to(V_LIST, NULL);
}

static void to_app(lv_event_t *e)
{
    if (!ui_nav_busy()) page_to(V_APP, lv_event_get_user_data(e));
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

/* what this image carries: Tor only where it is linked in */
static bool in_image(const sg_app_desc_t *d)
{
    return d != &p4_app_tor || p4_tor_linked();
}

/* the order: a tap moves an App to the top */
static void manage_order(void *user)
{
    p4_apps_order_first((uint8_t)(intptr_t)user);
    ui_home_apps_changed();
}

static void ask_order(lv_event_t *e)
{
    (void)e;
    ui_page_t *top = ui_nav_top();
    if (!top || ui_nav_busy()) return;
    lv_obj_t *s = ui_menu(top->root, ui_str(S_APPS_ORDER_T), ui_str(S_APPS_ORDER));
    const uint8_t *order = p4_apps_order();
    for (int i = 0; i < UI_APP_COUNT; i++) {
        ui_app_t a = (ui_app_t)order[i];
        if (ui_app_installed(a))
            ui_menu_item(s, &ui_img_lr_order_44, app_name(APP[a].d), NULL, 0, manage_order, (void *)(intptr_t)a);
    }
}

/* ---- the rows of an App's page and of its settings ---- */

/* 58 u high under a 1 u line: a title (Inter 600 15/20), a line below it,
 * and on the right a value, an arrow or a switch */
static lv_obj_t *row(lv_obj_t *col, const char *title, const char *sub, uint32_t sub_color, const char *value, bool arrow,
                     lv_event_cb_t cb, void *user, lv_obj_t **sub_out)
{
    bool first = lv_obj_get_child_count(col) == 0;      /* under the head's own line */
    lv_obj_t *r = ui_box(col);
    lv_obj_set_size(r, lv_pct(100), sub ? LV_SIZE_CONTENT : 58);
    lv_obj_set_style_min_height(r, 58, 0);
    lv_obj_set_style_pad_ver(r, 8, 0);
    lv_obj_set_style_border_side(r, LV_BORDER_SIDE_TOP, 0);
    lv_obj_set_style_border_width(r, first ? 0 : 1, 0);
    lv_obj_set_style_border_color(r, UI_COL(UI_C_LINE), 0);
    lv_obj_set_flex_flow(r, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(r, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_set_style_pad_column(r, 12, 0);
    lv_obj_t *tx = ui_box(r);
    lv_obj_set_flex_grow(tx, 1);
    lv_obj_set_height(tx, LV_SIZE_CONTENT);
    lv_obj_set_flex_flow(tx, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_clickable(tx, false);
    lv_obj_t *t = ui_label(tx, UI_F_LABEL, UI_C_TEXT, 20, title);
    lv_obj_set_width(t, lv_pct(100));
    if (sub) {
        t = ui_label(tx, UI_F_SMALL, sub_color, 17, sub);
        lv_obj_set_width(t, lv_pct(100));
        lv_label_set_long_mode(t, LV_LABEL_LONG_MODE_WRAP);
        if (sub_out) *sub_out = t;
    }
    if (value) ui_label(r, UI_F_META, UI_C_ACC, 18, value);
    if (arrow) {
        lv_obj_t *a = lv_image_create(r);
        lv_image_set_src(a, &ui_img_chevron_row);
    }
    if (cb) {
        lv_obj_set_clickable(r, true);
        ui_style_pressable(r, 0x141416);
        lv_obj_add_event_cb(r, cb, LV_EVENT_CLICKED, user);
    }
    return r;
}

static const char *state_text(const sg_app_desc_t *d, uint32_t *color)
{
    cell_state_t cs = cell_state(d);
    bool on = sg_apphost_active(d->id);
    *color = cs == CS_NOSTOP ? C_CONFLICT : cs == CS_NONE && on ? C_ACTIVE : C_STATE;
    switch (cs) {
    case CS_INSTALLING: return ui_str(S_APP_ST_INSTALLING);
    case CS_REMOVING: return ui_str(S_APP_ST_REMOVING);
    case CS_STOPPING: return ui_str(S_APP_ST_STOPPING);
    case CS_NOSTOP: return ui_str(S_APP_ST_NOSTOP_1);
    default: break;
    }
    return ui_str(!on ? S_APP_ST_INST_OFF : sg_apphost_required(d->id) ? S_APP_ST_REQUIRED : S_APP_ST_ACTIVE);
}

/* ---- the Store ---- */

typedef enum { B_GET, B_SPIN, B_OPEN, B_OFF } btn_t;

static btn_t button_of(const sg_app_desc_t *d)
{
    cell_state_t cs = cell_state(d);
    if (cs != CS_NONE && cs != CS_NOSTOP) return B_SPIN;
    return !sg_apphost_installed(d->id) ? B_GET : sg_apphost_active(d->id) ? B_OPEN : B_OFF;
}

/* a pill: h high, its label in font */
static lv_obj_t *pill(lv_obj_t *parent, int h, int pad, int min_w, const lv_font_t *font, uint32_t bg, uint32_t col,
                      const char *text, lv_event_cb_t cb, const sg_app_desc_t *d)
{
    lv_obj_t *g = ui_box(parent);
    lv_obj_set_size(g, LV_SIZE_CONTENT, h);
    lv_obj_set_style_min_width(g, min_w, 0);
    lv_obj_set_style_pad_hor(g, pad, 0);
    lv_obj_set_style_radius(g, h / 2, 0);
    lv_obj_set_style_bg_color(g, UI_COL(bg), 0);
    lv_obj_set_style_bg_opa(g, LV_OPA_COVER, 0);
    lv_obj_set_ext_click_area(g, 14);
    lv_obj_set_clickable(g, true);
    lv_obj_set_style_opa(g, LV_OPA_60, LV_STATE_PRESSED);
    lv_obj_add_event_cb(g, cb, LV_EVENT_CLICKED, (void *)d);
    lv_obj_center(ui_label(g, font, col, 0, text));
    return g;
}

/* the list's button: Get, Open, or Off (its page then has "Turn on") */
static void store_clicked(lv_event_t *e)
{
    const sg_app_desc_t *d = lv_event_get_user_data(e);
    if (ui_nav_busy()) return;
    switch (button_of(d)) {
    case B_GET: app_get(d); break;
    case B_OPEN: app_open(d); break;
    case B_OFF: page_to(V_APP, d); break;
    default: break;
    }
}

static void store_build(ui_l2_t *l)
{
    ui_l2_head(l, ui_str(S_APPS_STORE), ui_str(S_STORE_SUB), page_back);
    const sg_app_desc_t *list[SG_APPHOST_APPS_MAX];
    int n = page_apps(list, SG_APPHOST_APPS_MAX);
    for (int i = 0; i < n; i++) {
        const sg_app_desc_t *d = list[i];
        if (!in_image(d)) continue;
        int k = app_index(d);
        ui_l2_cell_t c = {
            .ring = &ui_img_ring40_on,
            .icon = k >= 0 ? APP[k].icon : &ui_img_a18_settings,
            .name = app_name(d),
            .text = d->info ? info_text(d->info->line_key) : ui_str(S_APP_LAB_LOST),
            .clicked = to_app,
            .user = (void *)d,
        };
        lv_obj_t *right = ui_l2_cell_right(ui_l2_cell(l, &c));
        if (!right) continue;
        btn_t b = button_of(d);
        if (b == B_SPIN) app_spinner(right, d);
        else pill(right, 30, 10, 44, UI_F_CAP, b == B_GET ? C_GET : C_PILL_OFF, b == B_GET ? C_REQUIRED : C_STATE,
                  ui_str(b == B_GET ? S_STORE_GET : b == B_OPEN ? S_APP_OPEN : S_APP_ST_OFF), store_clicked, d);
    }
    ui_l2_note(l, ui_str(S_STORE_NOTE));
}

/* ---- one App: its page as in a store (addendum 1) ---- */

#define PG_W    (UI_W - 40)             /* the page's column */

static void toggle_clicked(lv_event_t *e)
{
    const sg_app_desc_t *d = lv_event_get_user_data(e);
    if (ui_nav_busy() || cell_state(d) != CS_NONE) return;
    set_active(d, !sg_apphost_active(d->id));
}

static void settings_clicked(lv_event_t *e)
{
    const sg_app_desc_t *d = lv_event_get_user_data(e);
    if (!ui_nav_busy() && cell_state(d) == CS_NONE) page_to(V_SET, d);
}

static void remove_clicked(lv_event_t *e)
{
    const sg_app_desc_t *d = lv_event_get_user_data(e);
    if (ui_nav_busy()) return;
    if (cell_state(d) == CS_NOSTOP) ask_nostop(d);
    else if (cell_state(d) == CS_NONE) ask_remove(d);
}

/* the head's button: Get, Open, Turn on */
static void head_clicked(lv_event_t *e)
{
    const sg_app_desc_t *d = lv_event_get_user_data(e);
    if (ui_nav_busy()) return;
    switch (button_of(d)) {
    case B_GET: app_get(d); break;
    case B_OPEN: app_open(d); break;
    case B_OFF:
        if (cell_state(d) == CS_NOSTOP) ask_nostop(d);
        else set_active(d, true);
        break;
    default: break;
    }
}

static lv_obj_t *wrap(lv_obj_t *l)
{
    lv_obj_set_width(l, lv_pct(100));
    lv_label_set_long_mode(l, LV_LABEL_LONG_MODE_WRAP);
    return l;
}

/* a column of the page's width under a 1 u line, with its title */
static lv_obj_t *section(lv_obj_t *b, ui_str_t title, bool line)
{
    lv_obj_t *s = ui_box(b);
    lv_obj_set_size(s, PG_W, LV_SIZE_CONTENT);
    lv_obj_set_style_pad_top(s, 16, 0);
    lv_obj_set_style_pad_bottom(s, 14, 0);
    lv_obj_set_flex_flow(s, LV_FLEX_FLOW_COLUMN);
    if (line) {
        lv_obj_set_style_border_side(s, LV_BORDER_SIDE_TOP, 0);
        lv_obj_set_style_border_width(s, 1, 0);
        lv_obj_set_style_border_color(s, UI_COL(UI_C_LINE), 0);
    }
    lv_obj_t *t = wrap(ui_label(s, &ui_font_sg_600_19, UI_C_TEXT, 24, ui_str(title)));
    lv_obj_set_style_margin_bottom(t, 8, 0);
    return s;
}

static void bullets(lv_obj_t *s, const char *const *key, uint32_t dot_color)
{
    for (int i = 0; i < SG_APP_INFO_LINES && key[i]; i++) {
        lv_obj_t *li = ui_box(s);
        lv_obj_set_size(li, lv_pct(100), LV_SIZE_CONTENT);
        lv_obj_set_style_pad_left(li, 18, 0);
        lv_obj_set_style_pad_bottom(li, 3, 0);
        lv_obj_t *dot = ui_box(li);
        lv_obj_set_size(dot, 5, 5);
        lv_obj_set_pos(dot, -13, 8);
        lv_obj_set_style_radius(dot, LV_RADIUS_CIRCLE, 0);
        lv_obj_set_style_bg_color(dot, UI_COL(dot_color), 0);
        lv_obj_set_style_bg_opa(dot, LV_OPA_COVER, 0);
        wrap(ui_label(li, UI_F_SUB, C_DOES, 20, info_text(key[i])));
    }
}

/* a name on the left, its value on the right */
static void fact_row(lv_obj_t *s, ui_str_t name, const char *value)
{
    bool first = lv_obj_get_child_count(s) == 1;        /* under the section's title */
    lv_obj_t *r = ui_box(s);
    lv_obj_set_size(r, lv_pct(100), LV_SIZE_CONTENT);
    lv_obj_set_style_pad_ver(r, 9, 0);
    lv_obj_set_style_pad_column(r, 18, 0);
    lv_obj_set_flex_flow(r, LV_FLEX_FLOW_ROW);
    if (!first) {
        lv_obj_set_style_border_side(r, LV_BORDER_SIDE_TOP, 0);
        lv_obj_set_style_border_width(r, 1, 0);
        lv_obj_set_style_border_color(r, UI_COL(0x1A1A1D), 0);
    }
    ui_label(r, UI_F_SUB, UI_C_TEXT_SECONDARY, 19, ui_str(name));
    lv_obj_t *v = ui_label(r, UI_F_META, UI_C_TEXT, 19, value);
    lv_obj_set_flex_grow(v, 1);
    lv_label_set_long_mode(v, LV_LABEL_LONG_MODE_WRAP);
    lv_obj_set_style_text_align(v, LV_TEXT_ALIGN_RIGHT, 0);
}

/* a strip over the screen's whole width that moves sideways */
static lv_obj_t *strip(lv_obj_t *parent)
{
    lv_obj_t *r = ui_box(parent);
    lv_obj_set_size(r, UI_W, LV_SIZE_CONTENT);
    lv_obj_set_flex_flow(r, LV_FLEX_FLOW_ROW);
    lv_obj_set_scrollable(r, true);
    lv_obj_set_scroll_dir(r, LV_DIR_HOR);
    lv_obj_set_scrollbar_mode(r, LV_SCROLLBAR_MODE_OFF);
    lv_obj_set_scroll_elastic(r, true);
    lv_obj_set_scroll_momentum(r, true);
    lv_obj_set_clickable(r, true);
    ui_nav_pace_scroll(r);
    return r;
}

static void fact_cell(lv_obj_t *r, ui_str_t name, const char *value, const char *sub)
{
    if (lv_obj_get_child_count(r) > 0) {
        lv_obj_t *d = ui_box(r);
        lv_obj_set_size(d, 1, 40);
        lv_obj_set_style_margin_top(d, 16, 0);
        lv_obj_set_style_bg_color(d, UI_COL(0x26262A), 0);
        lv_obj_set_style_bg_opa(d, LV_OPA_COVER, 0);
    }
    lv_obj_t *c = ui_box(r);
    lv_obj_set_size(c, LV_SIZE_CONTENT, LV_SIZE_CONTENT);
    lv_obj_set_style_min_width(c, 108, 0);
    lv_obj_set_style_pad_ver(c, 11, 0);
    lv_obj_set_style_pad_hor(c, 12, 0);
    lv_obj_set_flex_flow(c, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_flex_align(c, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_set_clickable(c, false);
    ui_label(c, UI_F_CAPTION, UI_C_TEXT_SECONDARY, 16, ui_str(name));
    ui_label(c, &ui_font_sg_600_19, UI_C_TEXT, 25, value);
    ui_label(c, UI_F_CAPTION, UI_C_TEXT_SECONDARY, 16, sub);
}

static void app_scrolled(lv_event_t *e)
{
    s_pg.scroll = lv_obj_get_scroll_y(lv_event_get_current_target(e));
}

/* 1. the ring, the name, what it is in a line, whose it is, the button */
static void app_head(lv_obj_t *b, const sg_app_desc_t *d, int k)
{
    btn_t bt = button_of(d);
    lv_obj_t *top = ui_box(b);
    lv_obj_set_size(top, PG_W, LV_SIZE_CONTENT);
    lv_obj_set_flex_flow(top, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(top, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_set_style_pad_column(top, 14, 0);
    lv_obj_set_style_margin_bottom(top, 16, 0);
    ui_overflow(top, 20);
    ui_icon(top, k < 0 ? &ui_img_lr_settings_44 : bt == B_OFF ? APP[k].big_off : APP[k].big, 84);
    lv_obj_t *tx = ui_box(top);
    lv_obj_set_flex_grow(tx, 1);
    lv_obj_set_height(tx, LV_SIZE_CONTENT);
    lv_obj_set_flex_flow(tx, LV_FLEX_FLOW_COLUMN);
    wrap(ui_label(tx, &ui_font_sg_600_24, UI_C_TEXT, 28, app_name(d)));
    wrap(ui_label(tx, UI_F_SMALL, C_STATE, 18, d->info ? info_text(d->info->line_key) : ui_str(S_APP_LAB_LOST)));
    lv_obj_t *by = ui_box(tx);
    lv_obj_set_size(by, LV_SIZE_CONTENT, 17);
    lv_obj_set_style_margin_top(by, 3, 0);
    lv_obj_set_flex_flow(by, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(by, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_set_style_pad_column(by, 5, 0);
    ui_label(by, &ui_font_inter_500_13, UI_C_ACC_TOP, 17, ui_str(S_AP_BY));
    lv_image_set_src(lv_image_create(by), &ui_img_check_gold_14);
    if (bt == B_SPIN) {
        lv_obj_t *w = ui_box(top);
        lv_obj_set_size(w, 84, 40);
        lv_obj_center(app_spinner(w, d));
    } else if (bt == B_OPEN) {
        pill(top, 40, 18, 84, UI_F_ROW, C_GET, C_REQUIRED, ui_str(S_APP_OPEN), head_clicked, d);
    } else {
        lv_obj_t *g = pill(top, 40, 18, 84, UI_F_ROW, UI_C_ACC_TOP, UI_C_ON_GOLD,
                           ui_str(bt == B_GET ? S_STORE_GET : S_AP_TURN_ON), head_clicked, d);
        lv_obj_set_style_bg_grad_color(g, UI_COL(UI_C_ACC_BOTTOM), 0);
        lv_obj_set_style_bg_grad_dir(g, LV_GRAD_DIR_VER, 0);
    }
}

/* 3. while it is installed: the switch and its settings */
static void app_switch_rows(lv_obj_t *b, const sg_app_desc_t *d)
{
    bool on = sg_apphost_active(d->id);
    cell_state_t cs = cell_state(d);
    lv_obj_t *box = ui_box(b);
    lv_obj_set_size(box, PG_W, LV_SIZE_CONTENT);
    lv_obj_set_flex_flow(box, LV_FLEX_FLOW_COLUMN);
    /* a PIN and the calculator exclude each other: said before */
    bool ends_pin = !on && d == &p4_app_incognito && sg_profile_lock_kind() == SG_LOCK_KIND_PIN;
    uint32_t col;
    const char *st = state_text(d, &col);
    lv_obj_t *r = row(box, st, ui_str(on ? S_APP_ON_SUB : ends_pin ? S_AI_ENDS_PIN : S_APP_OFF_SUB),
                      ends_pin ? UI_C_WARNING : UI_C_TEXT_SECONDARY, NULL, false,
                      sg_apphost_required(d->id) ? NULL : toggle_clicked, (void *)d, NULL);
    if (cs == CS_NONE) app_switch(r, d);
    else if (cs != CS_NOSTOP) app_spinner(r, d);
    if (on && cs == CS_NONE && d->info && d->info->settings_key)
        row(box, ui_str(S_APP_SETTINGS), info_text(d->info->settings_key), UI_C_TEXT_SECONDARY, NULL, true,
            settings_clicked, (void *)d, NULL);
}

static const struct {
    const lv_image_dsc_t *icon;
    ui_str_t name;
} USE[SG_APP_USE_COUNT] = {
    [SG_APP_USE_CARD] = { &ui_img_a20_card, S_AP_U_CARD },
    [SG_APP_USE_NETWORK] = { &ui_img_a20_net, S_AP_U_NET },
    [SG_APP_USE_LOCK] = { &ui_img_a20_lock, S_AP_U_LOCK },
    [SG_APP_USE_CHATS] = { &ui_img_a20_chats, S_AP_U_CHATS },
    [SG_APP_USE_DOCK] = { &ui_img_a20_dock, S_AP_U_DOCK },
};

static void app_uses(lv_obj_t *s, const sg_app_info_t *in)
{
    for (int i = 0; i < SG_APP_USE_COUNT && in->use[i].text_key; i++) {
        if (in->use[i].kind >= SG_APP_USE_COUNT) continue;
        lv_obj_t *r = ui_box(s);
        lv_obj_set_size(r, lv_pct(100), LV_SIZE_CONTENT);
        lv_obj_set_style_pad_ver(r, 7, 0);
        lv_obj_set_style_pad_column(r, 14, 0);
        lv_obj_set_flex_flow(r, LV_FLEX_FLOW_ROW);
        lv_obj_set_flex_align(r, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
        ui_icon(r, USE[in->use[i].kind].icon, 20);
        lv_obj_t *tx = ui_box(r);
        lv_obj_set_flex_grow(tx, 1);
        lv_obj_set_height(tx, LV_SIZE_CONTENT);
        lv_obj_set_flex_flow(tx, LV_FLEX_FLOW_COLUMN);
        wrap(ui_label(tx, UI_F_LABEL, UI_C_TEXT, 19, ui_str(USE[in->use[i].kind].name)));
        wrap(ui_label(tx, UI_F_SMALL, UI_C_TEXT_SECONDARY, 17, info_text(in->use[i].text_key)));
    }
}

/* 2. and 4. to 11. */
static void app_story(lv_obj_t *b, const sg_app_desc_t *d, int k)
{
    const sg_app_info_t *in = d->info;
    char size[24] = "", date[32], ver[96], t[96];
    if (k >= 0 && APP[k].size) ui_size_text(APP[k].size, size, sizeof(size));
    unsigned day = in->date % 100, mon = in->date / 100 % 100, year = in->date / 10000;
    snprintf(date, sizeof(date), ui_lang() == UI_LANG_DE ? "%u. %s %u" : "%u %s %u", day,
             ui_month_short((int)mon - 1), year);

    lv_obj_t *f = strip(b);
    lv_obj_set_style_pad_hor(f, 6, 0);
    lv_obj_set_style_border_side(f, LV_BORDER_SIDE_TOP | LV_BORDER_SIDE_BOTTOM, 0);
    lv_obj_set_style_border_width(f, 1, 0);
    lv_obj_set_style_border_color(f, UI_COL(UI_C_LINE), 0);
    if (size[0]) fact_cell(f, S_AP_SIZE, size, ui_str(S_AP_SIZE_SUB));
    fact_cell(f, S_AP_VERSION, version(), date);
    fact_cell(f, S_AP_CATEGORY, info_text(in->category_key), ui_str(S_AP_CATEGORY_SUB));
    fact_cell(f, S_AP_SCOPE, info_text(in->scope_key), info_text(in->scope_sub_key));
    fact_cell(f, S_AP_LANG, ui_str(S_AP_LANG_V), ui_str(S_AP_LANG_SUB));

    if (sg_apphost_installed(d->id)) app_switch_rows(b, d);

    lv_obj_t *s;
    int n = k >= 0 ? ui_app_preview_count((ui_app_t)k) : 0;
    if (n > 0) {
        s = section(b, S_AP_PREVIEW, sg_apphost_installed(d->id));
        lv_obj_set_style_pad_bottom(s, 0, 0);
        lv_obj_t *pv = strip(b);
        lv_obj_set_style_pad_hor(pv, 20, 0);
        lv_obj_set_style_pad_column(pv, 12, 0);
        lv_obj_set_style_margin_bottom(pv, 14, 0);
        for (int i = 0; i < n; i++) {
            snprintf(t, sizeof(t), "%s, %s %d", app_name(d), ui_str(S_AP_PREVIEW), i + 1);
            ui_app_preview(pv, (ui_app_t)k, i, t);
        }
    }
    s = section(b, S_AP_ABOUT, n > 0 || sg_apphost_installed(d->id));
    wrap(ui_label(s, UI_F_SUB, C_DOES, 21, info_text(in->about_key)));
    bullets(section(b, S_APP_DOES, true), in->does, UI_C_ACC);
    s = section(b, S_AP_NEWS, true);
    snprintf(ver, sizeof(ver), "%s %s, %s", ui_str(S_AP_VERSION), version(), date);
    lv_obj_set_style_margin_bottom(wrap(ui_label(s, UI_F_SUB, UI_C_TEXT_SECONDARY, 19, ver)), 6, 0);
    bullets(s, in->news, UI_C_ACC);
    s = section(b, S_AP_DATA, true);
    fact_row(s, S_AP_STORED, info_text(in->stored_key));
    fact_row(s, S_AP_LEAVES, info_text(in->leaves_key));
    fact_row(s, S_AP_SEES, info_text(in->sees_key));
    app_uses(section(b, S_AP_USE, true), in);
    bullets(section(b, S_AP_KNOW, true), in->know, UI_C_WARNING);
    s = section(b, S_AP_INFO, true);
    fact_row(s, S_AP_PUBLISHER, "IT & MORE Systems");
    fact_row(s, S_AP_CHECKED, ui_str(S_AP_BY));
    fact_row(s, S_AP_CATEGORY, info_text(in->category_key));
    snprintf(ver, sizeof(ver), "%s, %s", version(), date);
    fact_row(s, S_AP_VERSION, ver);
    if (size[0]) {
        snprintf(t, sizeof(t), ui_str(S_AP_SIZE_L), size);
        fact_row(s, S_AP_SIZE, t);
    }
    fact_row(s, S_AP_LANGS, ui_str(S_AP_LANGS_V));
    fact_row(s, S_AP_NEEDS, info_text(in->needs_key));
    fact_row(s, S_AP_OFFLINE, info_text(in->offline_key));
    fact_row(s, S_AP_LICENCE, "AGPL-3.0");
    fact_row(s, S_AP_PRICE, ui_str(S_AP_FREE));
}

static void app_build(ui_l2_t *l, const sg_app_desc_t *d)
{
    int64_t t0 = esp_timer_get_time();
    int k = app_index(d);
    cell_state_t cs = cell_state(d);
    int32_t at = s_pg.scroll;           /* a rebuild keeps the place */
    ui_l2_head(l, ui_str(S_APPS_STORE), ui_str(S_APP_ABOUT), page_back);
    lv_obj_t *b = ui_l2_body(l);
    lv_obj_set_style_pad_hor(b, 0, 0);
    lv_obj_set_flex_align(b, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    app_head(b, d, k);
    if (d->info) app_story(b, d, k);
    else if (sg_apphost_installed(d->id)) app_switch_rows(b, d);
    if (sg_apphost_installed(d->id) && !sg_apphost_required(d->id)) {
        lv_obj_t *r = ui_box(b);
        lv_obj_set_size(r, PG_W, 50);
        lv_obj_set_style_border_side(r, LV_BORDER_SIDE_TOP, 0);
        lv_obj_set_style_border_width(r, 1, 0);
        lv_obj_set_style_border_color(r, UI_COL(UI_C_LINE), 0);
        lv_obj_set_clickable(r, true);
        ui_style_pressable(r, 0x141416);
        lv_obj_add_event_cb(r, remove_clicked, LV_EVENT_CLICKED, (void *)d);
        lv_obj_center(ui_label(r, UI_F_ROW, C_REMOVE, 0, ui_str(cs == CS_REMOVING ? S_APP_ST_REMOVING
                                                                : cs == CS_NOSTOP ? S_APP_RETRY : S_APP_REMOVE)));
    }
    if (at > 0) {
        lv_obj_update_layout(b);
        lv_obj_scroll_to_y(b, at, LV_ANIM_OFF);
    }
    lv_obj_add_event_cb(b, app_scrolled, LV_EVENT_SCROLL, NULL);
    ESP_LOGI(TAG, "%s: its page built in %lld ms", d->id, (long long)((esp_timer_get_time() - t0) / 1000));  // log-ok: an App ID
}

/* ---- an App's settings ---- */

static void copy_clicked(lv_event_t *e)
{
    (void)e;
    if (sg_files_set_auto_copy(!sg_files_auto_copy()) != SG_FILES_OK) ui_toast(ui_str(S_SETTING_NOT_SAVED));
    ui_home_section_turn(0);
}

/* the search for lost files: its line follows while the page shows */
static void rec_tick(lv_timer_t *t)
{
    char x[96];
    ui_recover_text(x, sizeof(x));
    lv_obj_t *l = lv_timer_get_user_data(t);
    if (strcmp(lv_label_get_text(l), x) != 0) lv_label_set_text(l, x);
}

static void rec_deleted(lv_event_t *e)
{
    lv_timer_delete(lv_event_get_user_data(e));
}

static void rec_clicked(lv_event_t *e)
{
    (void)e;
    ui_recover_toggle();
}

static void calc_change(lv_event_t *e)
{
    (void)e;
    if (!ui_nav_busy()) ui_nav_push(&ui_pg_cc_intro, 0, UI_TR_PUSH);
}

static void calc_emergency(lv_event_t *e)
{
    (void)e;
    if (ui_nav_busy()) return;
    if (sg_profile_emergency_is_set()) ui_nav_push(&ui_pg_emg_mode, 1, UI_TR_PUSH);
    else ui_nav_push(&ui_pg_emg_intro, 0, UI_TR_PUSH);
}

/* off, "M", "( 3", off */
static void calc_hint(lv_event_t *e)
{
    (void)e;
    ui_dock_hint_set((ui_hint_t)((ui_dock_hint() + 1) % (UI_HINT_COUNT + 1)));
    ui_home_section_turn(0);
}

static void tor_status(lv_event_t *e)
{
    (void)e;
    if (!ui_nav_busy()) ui_nav_push(&ui_pg_security_tor, 0, UI_TR_PUSH);
}

static void tor_relays(lv_event_t *e)
{
    (void)e;
    if (!ui_nav_busy()) ui_nav_push(&ui_pg_security_relays, 0, UI_TR_PUSH);
}

static void set_build(ui_l2_t *l, const sg_app_desc_t *d)
{
    ui_l2_head(l, app_name(d), ui_str(S_APP_SET_SUB), page_back);
    lv_obj_t *b = ui_l2_body(l), *sub = NULL;
    lv_obj_set_style_pad_top(b, 0, 0);
    if (d == &p4_app_vault && sg_files_ready()) {
        char t[96];
        row(b, ui_str(S_SET_COPY), ui_str(S_SET_COPY_SUB), UI_C_TEXT_SECONDARY,
            ui_str(sg_files_auto_copy() ? S_SET_ON : S_SEC_OFF), false, copy_clicked, NULL, NULL);
        ui_recover_text(t, sizeof(t));
        row(b, ui_str(S_REC_TITLE), t, UI_C_TEXT_SECONDARY, NULL, true, rec_clicked, NULL, &sub);
        lv_timer_t *tm = lv_timer_create(rec_tick, 500, sub);
        lv_obj_add_event_cb(sub, rec_deleted, LV_EVENT_DELETE, tm);
        ui_size_text(ui_apps_vault_bytes(), t, sizeof(t));
        row(b, ui_str(S_APPS_STORAGE), NULL, 0, t, false, NULL, NULL, NULL);
    } else if (d == &p4_app_vault) {
        row(b, ui_str(S_APPS_STORAGE), ui_str(S_NO_SD), UI_C_TEXT_SECONDARY, NULL, false, NULL, NULL, NULL);
    } else if (d == &p4_app_tor) {
        bool good;
        const char *st = ui_tor_state_text(&good);
        row(b, ui_str(S_SEC_STATE), ui_str(S_AT_STATE_SUB), UI_C_TEXT_SECONDARY, st, true, tor_status, NULL, NULL);
        row(b, ui_str(S_RELAYS), ui_str(S_AT_RELAYS_SUB), UI_C_TEXT_SECONDARY, NULL, true, tor_relays, NULL, NULL);
    } else if (d == &p4_app_incognito) {
        ui_hint_t h = ui_dock_hint();
        row(b, ui_str(S_CHANGE_CALC), ui_str(S_CHANGE_CALC_SUB), UI_C_TEXT_SECONDARY, NULL, true, calc_change, NULL, NULL);
        row(b, ui_str(S_EMERGENCY), !sg_profile_emergency_is_set() ? ui_str(S_EMG_SUB)
            : ui_str(sg_profile_emergency_erases() ? S_EMG_ERASE_SHORT : S_EMG_KEEP_SHORT), UI_C_TEXT_SECONDARY,
            ui_str(sg_profile_emergency_is_set() ? S_SEC_EMG_SET : S_NOT_SET), true, calc_emergency, NULL, NULL);
        row(b, ui_str(S_SET_HINTS), ui_str(S_SET_HINTS_SUB), UI_C_TEXT_SECONDARY,
            h == UI_HINT_MEMORY ? "M" : h == UI_HINT_COUNT ? "( 3" : ui_str(S_SEC_OFF), false, calc_hint, NULL, NULL);
    }
    row(b, ui_str(S_APP_ABOUT), ui_str(S_APP_ABOUT_SUB), UI_C_TEXT_SECONDARY, NULL, true, to_app, (void *)d, NULL);
    if (d == &p4_app_incognito || (d == &p4_app_vault && sg_files_ready())) {
        lv_obj_t *n = ui_label_center(b, UI_F_SMALL, UI_C_TEXT_SECONDARY, 18, UI_W - 40,
                                      ui_str(d == &p4_app_vault ? S_REC_NOTE : S_LOCK_NOTE));
        lv_obj_set_style_margin_top(n, 14, 0);
    }
}

/* ---- the list of the installed Apps' settings (also Settings > Apps) ---- */

static void list_clicked(lv_event_t *e)
{
    const sg_app_desc_t *d = lv_event_get_user_data(e);
    if (!ui_nav_busy()) page_to(sg_apphost_active(d->id) ? V_SET : V_APP, d);
}

static void list_build(ui_l2_t *l)
{
    ui_l2_head(l, ui_str(S_APPS_LIST_T), ui_str(S_APPS_LIST_SUB), page_back);
    lv_obj_t *b = ui_l2_body(l);
    lv_obj_set_style_pad_top(b, 0, 0);
    const sg_app_desc_t *list[SG_APPHOST_APPS_MAX];
    int n = page_apps(list, SG_APPHOST_APPS_MAX), shown = 0;
    for (int i = 0; i < n; i++) {
        const sg_app_desc_t *d = list[i];
        if (!sg_apphost_installed(d->id)) continue;
        int k = app_index(d);
        bool on = sg_apphost_active(d->id);
        uint32_t col;
        const char *st = state_text(d, &col);
        lv_obj_t *r = row(b, app_name(d), st, col, NULL, true, list_clicked, (void *)d, NULL);
        lv_obj_t *ring = ui_icon(r, on ? &ui_img_ring40_on : &ui_img_ring40_off, 40);
        lv_obj_set_clickable(ring, false);
        lv_obj_t *ic = lv_image_create(ring);
        lv_image_set_src(ic, k < 0 ? &ui_img_a18_settings : on ? APP[k].icon : APP[k].icon_off);
        lv_obj_center(ic);
        lv_obj_move_to_index(ring, 0);
        shown++;
    }
    if (shown > 1) row(b, ui_str(S_APPS_ORDER_T), ui_str(S_APPS_ORDER_SUB), UI_C_TEXT_SECONDARY, NULL, true, ask_order,
                       NULL, NULL);
    if (!shown) {
        lv_obj_t *t = ui_label_center(b, UI_F_BODY_S, UI_C_TEXT_SECONDARY, 20, UI_W - 40, ui_str(S_APPS_LIST_NONE));
        lv_obj_set_style_margin_top(t, 60, 0);
    }
}

/* ---- the Apps ---- */

static void apps_build(ui_l2_t *l)
{
    switch (s_pg.v) {
    case V_STORE: store_build(l); return;
    case V_APP: app_build(l, s_pg.d); return;
    case V_SET: set_build(l, s_pg.d); return;
    case V_LIST: list_build(l); return;
    default: break;
    }
    const sg_app_desc_t *list[SG_APPHOST_APPS_MAX];
    int n_list = page_apps(list, SG_APPHOST_APPS_MAX);
    int installed = 0, active = 0, store = 0;
    for (int i = 0; i < n_list; i++) {
        const sg_app_desc_t *d = list[i];
        installed += sg_apphost_installed(d->id);
        store += in_image(d);
        /* Sascha 2026-12-20: an App that is stopping (or removing, or did
         * not stop) is not counted as active */
        active += sg_apphost_active(d->id) && cell_state(d) == CS_NONE;
    }
    ui_l2_summary(l, 0, installed, NULL, ui_str(S_APPS_INSTALLED));
    ui_l2_summary(l, 1, active, NULL, ui_str(S_APPS_ACTIVE));
    ui_l2_summary(l, 2, store, NULL, ui_str(S_APPS_IN_STORE));
    if (!installed) {
        lv_obj_t *m = ui_l2_middle(l);
        ui_icon(m, &ui_img_lr_bag_84, 84);
        lv_obj_t *t = ui_label_center(m, UI_F_TITLE, UI_C_TEXT, 28, UI_W - 88, ui_str(S_APPS_NONE_T));
        lv_obj_set_style_margin_top(t, 6, 0);
        ui_label_center(m, UI_F_BODY_S, C_STATE, 22, UI_W - 88, ui_str(S_APPS_NONE));
        lv_obj_t *pl = ui_plate(m, ui_str(S_APPS_OPEN_STORE), to_store, NULL);
        lv_obj_set_ignore_layout(pl, false);
        lv_obj_set_width(pl, lv_pct(100));
        lv_obj_set_style_margin_top(pl, 8, 0);
    }
    char tech[48];
    snprintf(tech, sizeof(tech), "v%s · SimpleGo", version());
    for (int i = 0; i < n_list; i++) {
        const sg_app_desc_t *d = list[i];
        if (!sg_apphost_installed(d->id)) continue;
        int k = app_index(d);
        bool on = sg_apphost_active(d->id), req = sg_apphost_required(d->id);
        bool built = in_image(d);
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
        if (cs == CS_REMOVING || cs == CS_STOPPING || cs == CS_INSTALLING) app_spinner(ui_l2_cell_right(cell), d);
        else if (cs == CS_NONE) app_switch(ui_l2_cell_right(cell), d);
    }
    ui_l2_action(l, 0, &ui_img_a18_sec_refresh, ui_str(S_APPS_UPDATES), updates, NULL);
    ui_l2_action(l, 1, &ui_img_a18_bag, ui_str(S_APPS_STORE), to_store, NULL);
    ui_l2_action(l, 2, &ui_img_a18_settings, ui_str(S_APP_SETTINGS), to_list, NULL);
}

void ui_apps_wipe(void)
{
    s_wipes++;                  /* a step still running reports to nobody */
    memset(s_cells, 0, sizeof(s_cells));
    nostop_unwatch();
    s_ctx = NULL;
    s_calc_changed = s_calc_remove = false;
    memset(&s_pg, 0, sizeof(s_pg));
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
    op_t o = strcmp(op, "act") == 0 ? OP_ACT : strcmp(op, "deact") == 0 ? OP_DEACT
             : strcmp(op, "install") == 0 ? OP_INSTALL : strcmp(op, "get") == 0 ? OP_GET : OP_REMOVE;
    return job_start(o, d, confirmed, true);
}

bool ui_apps_test_ui(const char *what, const char *id)
{
    const sg_app_desc_t *d = desc_of(id);
    if (!d) return false;
    if (strcmp(what, "toggle") == 0) set_active(d, !sg_apphost_active(d->id));
    else if (strcmp(what, "remove") == 0) ask_remove(d);
    else if (strcmp(what, "get") == 0) app_get(d);
    else return false;
    return true;
}
