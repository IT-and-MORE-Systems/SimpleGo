/**
 * SimpleGo - app_vault.c
 * Phone 26: the Vault App's descriptor (simplego.vault).
 *
 * Phone 37: a fresh profile does not have it. While it is not active (off
 * or not installed) the section row and the GO menu have no entry, and a
 * received file stays in its chat only: nothing is filed behind the user's
 * back (sg_files_set_vault). It opens from the chat, and from there it can
 * still be copied into the Vault once that is active. Deactivate hides it
 * (HIDE_KEEP_RUNNING), its files stay.
 * Its hooks: settings_page (its own page), section_entry (the Vault's
 * cell of the section row), wipe (every item and folder of every area, and
 * every link in Spaces). It has no service of its own: the storing is the
 * host's file path.
 *
 * Copyright (C) 2026 Sascha Dämgen, IT & MORE Systems
 * SPDX-License-Identifier: AGPL-3.0
 */
#include "p4_apps.h"
#include "ui_main.h"
#include "ui_apps.h"
#include "ui_spaces.h"
#include "screens/ui_screens.h"
#include "screens/ui_home.h"
#include "sg_files.h"

#include "esp_log.h"
#include "esp_heap_caps.h"
#include "esp_lvgl_port.h"

static const char *TAG = "APP_VAULT";

static void vault_settings(void *ctx)
{
    (void)ctx;
    ui_apps_show(UI_APP_VAULT);
}

static void vault_open(void *ctx)
{
    (void)ctx;
    ui_home_section(UI_SEC_VAULT);
}

/* every item and folder of every area (the files go with their last
 * reference; a chat's own copy stays in the chat), and every link in
 * Spaces; confirmed when every area lists nothing */
static sg_app_err_t vault_wipe(void *ctx)
{
    (void)ctx;
    /* no lock waits for this: once another profile is open, the store is
     * that one's, and nothing of it is deleted */
    const uint32_t profile = sg_apphost_profile();
    if (p4_apps_wipe_should_fail(P4_APP_VAULT_ID)) return SG_APP_E_FAIL;
    if (sg_apphost_profile() != profile) return SG_APP_E_PROFILE;
    if (!sg_files_ready()) {
        ESP_LOGW(TAG, "Vault wipe: the store is not open");
        return SG_APP_E_FAIL;
    }
    /* the links go with the files (the Spaces' record is the UI's) */
    if (lvgl_port_lock(5000)) {
        ui_spaces_drop_file_links();
        lvgl_port_unlock();
    } else {
        ESP_LOGW(TAG, "Vault wipe: the UI is busy, the Spaces' links stay");
        return SG_APP_E_FAIL;
    }
    sg_files_node_t *nodes = heap_caps_malloc(sizeof(sg_files_node_t) * 256, MALLOC_CAP_SPIRAM);
    if (!nodes) return SG_APP_E_FAIL;
    int gone = 0, left = 0;
    bool stopped = false;               /* Phone 34: a lock: what is left is listed, Remove again takes it */
    for (int a = 0; a < SG_AREA_COUNT && !stopped; a++) {
        for (int round = 0; round < 64 && !stopped; round++) {
            int n = sg_files_list((sg_area_t)a, 0, nodes, 256);
            if (n <= 0) break;
            for (int i = 0; i < (n < 256 ? n : 256) && !stopped && sg_apphost_profile() == profile; i++) {
                int rc = sg_files_delete(nodes[i].id);
                if (rc == SG_FILES_OK) gone++;
                stopped = rc == SG_FILES_ERR_CANCELLED || rc == SG_FILES_ERR_CLOSED;
            }
            if (sg_apphost_profile() != profile) {
                heap_caps_free(nodes);
                return SG_APP_E_PROFILE;
            }
        }
        int n = sg_files_list((sg_area_t)a, 0, nodes, 256);
        if (n > 0) left += n;
    }
    heap_caps_free(nodes);
    if (stopped) {
        ESP_LOGI(TAG, "Vault wipe: stopped by the lock, %d top item(s) and folder(s) deleted", gone);  // log-ok: counts
        return SG_APP_E_FAIL;
    }
    ESP_LOGI(TAG, "Vault wiped: %d top item(s) and folder(s) deleted, %d left", gone, left);  // log-ok: counts
    /* a store that closed under the wipe lists nothing: not a confirmation */
    return left == 0 && sg_files_ready() ? SG_APP_OK : SG_APP_E_FAIL;
}

static const sg_hook_settings_ops_t SETTINGS = { vault_settings };
static const sg_hook_section_ops_t SECTION = { UI_SEC_VAULT, vault_open };
static const sg_hook_wipe_ops_t WIPE = { vault_wipe };

static const sg_hook_t HOOKS[] = {
    { SG_HOOK_SETTINGS_PAGE, "S_SEC_VAULT", &SETTINGS, NULL },
    { SG_HOOK_SECTION_ENTRY, "S_SEC_VAULT", &SECTION, NULL },
    { SG_HOOK_WIPE, "S_APP_LOST_VAULT", &WIPE, NULL },
};

/* what the Store says about it (each sentence true for this firmware) */
static const sg_app_info_t INFO = {
    .line_key = "S_AV_LINE",
    .about_key = "S_AV_ABOUT",
    .does = { "S_AV_D1", "S_AV_D2", "S_AV_D4", "S_AV_D5", "S_AV_D3" },
    .news = { "S_AV_N1", "S_AV_N2" },
    .date = 20261225,
    .category_key = "S_AP_C_FILES",
    .scope_key = "S_AP_PROFILE",
    .scope_sub_key = "S_AP_THIS_PROF",
    .stored_key = "S_AV_STORED",
    .leaves_key = "S_AV_LEAVES",
    .sees_key = "S_AP_NOTHING",
    .use = { { SG_APP_USE_CARD, "S_AV_U1" },
             { SG_APP_USE_CHATS, "S_AV_U2" } },
    .know = { "S_AV_K1", "S_AV_K2", "S_AV_K3" },
    .needs_key = "S_AP_N_CARD",
    .offline_key = "S_AP_WORKS",
    .settings_key = "S_AV_SET",
};

const sg_app_desc_t p4_app_vault = {
    .sdk_version = SG_APP_SDK_VERSION,
    .id = P4_APP_VAULT_ID,
    .name_key = "S_SEC_VAULT",
    .version = 1,
    .default_state = SG_APP_ABSENT,
    .deactivate_policy = SG_APP_HIDE_KEEP_RUNNING,
    .hooks = HOOKS,
    .n_hooks = SG_APP_COUNT_OF(HOOKS),
    .remove_warning_key = "S_APP_LOST_VAULT",
    .info = &INFO,
};
