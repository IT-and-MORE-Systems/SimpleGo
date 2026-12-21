/**
 * SimpleGo - simplego_core.c
 * Start of the protocol core: crypto, stored state, SD card, relay
 * connection and the app loop (simplego_core.h). Moved from the T-Deck's
 * main.c; the splash screen now gets SG_EVT_BOOT_STATUS events.
 *
 * Copyright (C) 2026 Sascha Dämgen, IT & MORE Systems
 * SPDX-License-Identifier: AGPL-3.0
 */

#include "sg_files.h"
#include "simplego_core.h"
#include "sg_outfile.h"
#include "sg_profile.h"
#include "core_platform.h"

#include <string.h>
#include <stdio.h>
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "esp_system.h"
#include "esp_heap_caps.h"
#include "sodium.h"

#include "smp_types.h"
#include "smp_network.h"
#include "smp_tls.h"
#include "smp_ratchet.h"
#include "smp_contacts.h"
#include "smp_peer.h"
#include "reply_queue.h"     // per-contact reply queues
#include "smp_storage.h"
#include "smp_tasks.h"
#include "smp_x448.h"
#include "smp_home_relay.h"
#include "smp_handshake.h"   // handshake_load_state
#include "smp_contact_hs.h"  // sg_contact_state
#include "smp_servers.h"
#include "smp_rotation.h"    // Phone 27c: the home relay call moves contacts
#include "sg_relay_addr.h"   // Phone 27c: the home relay call
#include "smp_entropy.h"     // libsodium RNG backend
#include "sg_transport_core.h" // transport mode, slot generations
#include "sg_xftp.h"
#include "xftp_client.h"
#include "sg_transport_test.h" // test builds: the test transport
#include "sntrup761_test.h"  // pq_crypto_selftest_run (test builds)
#include "pq_crypto_task.h"  // PQ crypto task
#include "sdkconfig.h"
#include "sg_mem.h"          // tracked allocator (lock without a restart)

static const char *TAG = "SMP";

// Auftrag 50b: Session restoration flag (set in simplego_core_run, read in smp_start_offline)
static bool session_restored = false;

/* Phone 27c: simplego_core_load() succeeded, simplego_core_run() started
 * (both back to false on a lock: sg_mem resets the static state) */
static bool s_core_loaded = false;
static bool s_core_running = false;

const char *simplego_core_version(void)
{
    return SIMPLEGO_CORE_VERSION;
}

/* Progress for the boot screen. text NULL or progress -1: unchanged. */
static void boot_status(const char *text, int progress)
{
    smp_notify_boot_status(text, progress);
}

// ============== CONFIG ==============
// Session 49: SMP_HOST/SMP_PORT removed. Server chosen via
// smp_servers_get_active() from NVS-persisted selection.
static smp_server_t *s_active_server = NULL;

// ============== Contacts, tasks and the app loop ==============

/* Phone 15: everything the chats need is loaded from storage first, then
 * the tasks start and the App Task makes the relay connection the way it
 * makes every reconnection (wait for the network and the transport,
 * connect, subscribe, back-off). Chats, history, search and the vault work
 * without a connection; a message waits in the send queue until there is
 * one. */
static void smp_start_offline(void) {
    /* the contacts were loaded by simplego_core_load. Phone 02a: contacts
     * are never deleted here. A failed session restore used to call
     * clear_all_contacts(), a leftover test path that erased every contact
     * on the device when, for example, the network was down at boot. */
    boot_status("Loading contacts...", 75);
    if (contacts_db.num_contacts == 0) {
        if (session_restored) {
            ESP_LOGE(TAG, "      Session restored but no contacts! Falling back to fresh start...");
            session_restored = false;
        }
        ESP_LOGI(TAG, "      No contacts - user can add via Contacts screen");
    } else {
        ESP_LOGI(TAG, "      %d contact(s) loaded from NVS", contacts_db.num_contacts);
    }

    list_contacts();

    // Invite links printed to console for debug (not auto-displayed on screen)
    if (contacts_db.num_contacts > 0) {
        print_invitation_links(s_active_server->key_hash, s_active_server->host, s_active_server->port);
    }

    // ========== Phase 2: Start FreeRTOS Tasks (all PSRAM) ==========
    ESP_LOGI(TAG, "Free heap before tasks: %lu bytes",
             (unsigned long)esp_get_free_heap_size());
    ESP_LOGI(TAG, "Free INTERNAL heap: %lu bytes",
             (unsigned long)esp_get_free_internal_heap_size());

    if (smp_tasks_init() != 0) {
        ESP_LOGE(TAG, "Task infrastructure init failed!");
        return;
    }
    /* no connection yet: the App Task connects and subscribes */
    if (smp_tasks_start(NULL) != 0) {
        ESP_LOGE(TAG, "Task start failed!");
        return;
    }

    // ========== App Logic (runs on main task for NVS access) ==========
    ESP_LOGI(TAG, "+--------------------------------------+");
    ESP_LOGI(TAG, "|   App logic on main task (64KB)      |");
    ESP_LOGI(TAG, "+--------------------------------------+");

    /* Session 48: Splash done - the stored state is loaded, tasks
     * started, ready for messages. */
    {
#if defined(CONFIG_NVS_ENCRYPTION)
        bool vault = true;
#else
        bool vault = false;
#endif
        uint8_t pq = smp_settings_get_pq_enabled();
        int layers = pq ? 5 : 4;
        if (vault && pq) {
            char msg[64];
            snprintf(msg, sizeof(msg), "eFuse sealed. %d layers. Quantum-ready.", layers);
            boot_status(msg, -1);
        } else if (vault) {
            char msg[64];
            snprintf(msg, sizeof(msg), "eFuse sealed. %d layers active.", layers);
            boot_status(msg, -1);
        } else if (pq) {
            char msg[64];
            snprintf(msg, sizeof(msg), "%d layers active. Quantum-ready.", layers);
            boot_status(msg, -1);
        } else {
            boot_status("All systems go.", -1);
        }
        boot_status(NULL, 100);
    }

    // This blocks forever (ring buffer read loop)
    smp_app_run();

    ESP_LOGI(TAG, "");
    ESP_LOGI(TAG, "+--------------------------------------+");
    ESP_LOGI(TAG, "|       Session ended                  |");
    ESP_LOGI(TAG, "+--------------------------------------+");
}

// ============== Start ==============

bool simplego_core_entropy_safe_state(void)
{
    return smp_entropy_safe_state();
}

int simplego_core_init(void)
{
    /* Start-up test of the entropy source before anything can make a key
     * (sg_entropy.h). A first failure does not return (the system stops
     * and the next boot tests again); the second in a row: safe state. */
    if (smp_entropy_startup() != 0) {
        ESP_LOGE(TAG, "entropy safe state: the core does not start");
        return SIMPLEGO_CORE_SAFE_STATE;
    }

#if CONFIG_SIMPLEGO_TEST_TRANSPORT
    /* test builds: the fault-injecting transport stands in for Tor */
    simplego_core_register_tor_transport(sg_test_transport());
#endif

    /* libsodium key pairs from the seeded entropy pool (smp_entropy.h) */
    if (smp_entropy_install_sodium() != 0) {
        ESP_LOGE(TAG, "libsodium RNG setup failed!");
        return -1;
    }
    if (sodium_init() < 0) {
        ESP_LOGE(TAG, "libsodium init failed!");
        return -1;
    }
    ESP_LOGI(TAG, "libsodium initialized");

    if (!x448_init()) {
        ESP_LOGE(TAG, "X448 init failed!");
        return -1;
    }
    ESP_LOGI(TAG, "X448 initialized (wolfSSL)");

    if (smp_tls_global_init() != SMP_TLS_OK) {
        ESP_LOGE(TAG, "TLS init failed!");
        return -1;
    }

    return 0;
}

void simplego_core_request_stop(void)
{
    /* the loops first, so none starts a new connection; then every
     * stream is shut down, which ends the reads they wait in */
    smp_tasks_request_stop();
    sg_xftp_cancel_all();
    sg_core_transport_stop();
}

int simplego_core_reset(void)
{
#if CONFIG_SG_MEM_TRACK
    int64_t t0 = esp_timer_get_time();
    /* 1. every task of the core ends; on any failure a task may still
     *    hold keys or a lock: the caller restarts */
    smp_tasks_request_stop();
    sg_core_transport_stop();
    if (smp_tasks_stop() != 0) return -1;
    sg_xftp_cancel_all();
    if (!sg_core_transport_idle(3000)) {
        ESP_LOGE(TAG, "reset: a relay connection is still open");
        return -1;
    }
    /* a file download ends within one stream wait once its stream is
     * shut down; its keys and buffers are freed when it returns */
    for (int i = 0; i < 60 && xftp_client_busy(); i++) vTaskDelay(pdMS_TO_TICKS(50));
    if (xftp_client_busy()) {
        ESP_LOGE(TAG, "reset: a file download did not stop");
        return -1;
    }
#if CONFIG_SIMPLEGO_FILES
    /* the file index (wiped; its blocks go with the rest below) */
    sg_files_close();
#endif
    if (pq_crypto_task_deinit() != ESP_OK) return -1;
    if (!sg_profile_stop_cleanup(5000)) {
        ESP_LOGE(TAG, "reset: the profile cleanup did not stop");
        return -1;
    }
    /* 2. libraries with global state */
    smp_tls_global_cleanup();
    smp_storage_release();
    /* 3. the keys, every heap block, the static state */
    sg_profile_wipe();
    size_t blocks = sg_mem_release_all();
    size_t bytes = sg_mem_state_reset();
    /* from here on the core is as after a fresh boot */
    ESP_LOGI(TAG, "reset: %u heap block(s) zeroed and freed, %u bytes of static state reset, %lld ms",
             (unsigned)blocks, (unsigned)bytes, (long long)((esp_timer_get_time() - t0) / 1000));
    return 0;
#else
    return -1;
#endif
}

int simplego_core_load(void)
{
    // Storage Phase 1: NVS only (before display, no SPI conflict)
    smp_storage_init();
    smp_storage_print_info();
    storage_load_tz_offset();  /* Session 48: Before first clock display */
    // Bug #30: Boot test removed (saved ~50ms)

    // Session 33: Allocate multi-contact arrays in PSRAM (Phone 19i: the
    // ratchet array with the file index below, or later: deferred)
    if (!handshake_multi_init()) {
        ESP_LOGE(TAG, "Handshake multi-init failed!");
        return -1;
    }
    // Session 33: Allocate contacts array in PSRAM
    if (!contacts_init_psram()) {
        ESP_LOGE(TAG, "Contacts PSRAM init failed!");
        return -1;
    }

    // Session 34 Phase 6: Per-contact reply queues in PSRAM
    if (!reply_queues_init()) {
        ESP_LOGE(TAG, "Reply queues PSRAM init failed!");
    }

    /* Phone 15c: the contacts from NVS (no relay needed) before the device
     * builds its UI, so a chat list is complete on its first frame */
    int64_t t0 = esp_timer_get_time();
    load_contacts_from_nvs();
    ESP_LOGI(TAG, "contacts loaded in %lld ms", (long long)((esp_timer_get_time() - t0) / 1000));

    /* transport mode and contact slot generations from NVS; tells the
     * device the stored mode (sg_platform_t.transport_mode_changed) */
    sg_core_transport_load();

    /* Phone 19i: the ratchets and the file index now, or once chats can be
     * opened (simplego_core_defer_chats) */
    if (!sg_core_chats_deferred() && sg_core_chats_core_load() != 0) return -1;

    s_core_loaded = true;
    return 0;
}

void simplego_core_mount_storage(void)
{
    // Storage Phase 2: SD card (after the display owns the shared bus)
    boot_status("Mounting secure storage...", 10);
    sg_platform_storage_lock(1000);   /* Session 48: SPI2 bus shared with display */
    smp_storage_init_sd();
    sg_platform_storage_unlock();
}

void simplego_core_run(void)
{
    s_core_running = true;
    // Bug #30: sntrup761 standalone test removed (saved ~2200ms)
    // PQ KEM verified in Session 46, crypto task validates on every use.

    // Session 46 Teil E: Start PQ crypto task (80 KB PSRAM, for keygen/encap/decap)
    boot_status("Loading quantum encryption...", 50);
    if (pq_crypto_task_init() != ESP_OK) {
        ESP_LOGE(TAG, "PQ crypto task init failed! PQ operations will block.");
    } else {
#if CONFIG_SIMPLEGO_TEST_PQ_TASK
        pq_crypto_selftest_run();  // Test builds only (menu "SimpleGo tests")
#endif
        pq_crypto_precompute_keypair();  // Pre-generate first keypair in background
    }

    // Session 46: Read PQ setting from NVS (creates default ON if missing)
    uint8_t pq_on = smp_settings_get_pq_enabled();
    ESP_LOGI(TAG, "SEC-06: Post-Quantum Encryption = %s", pq_on ? "ON" : "OFF");

    // Bug #30: PQ header + HKDF KAT tests removed (saved ~170ms)
    // Verified in Session 46, crypto correctness proven by successful PQ messages.

    // Session 49: Initialize multi-server list (NVS or presets on first boot)
    boot_status("Loading servers...", 55);
    smp_servers_init();
    s_active_server = smp_servers_get_active();
    if (!s_active_server) {
        ESP_LOGE(TAG, "No storage server available! Cannot continue.");
        while (1) vTaskDelay(pdMS_TO_TICKS(10000));
    }
    ESP_LOGI(TAG, "Active server chosen");

    // ========== Home relay: where our queues are ==========
    // Queues live on the home relay - we MUST connect there, regardless of
    // what the user selected as "active server"; the user-selected server
    // only applies to the first start. A test relay
    // (CONFIG_SIMPLEGO_TEST_RELAY) wins and is not stored: it exists to aim
    // the main connection at a lab relay or a MITM proxy.
    bool have_home = home_relay_load();
    if (smp_servers_test_relay_set()) {
        ESP_LOGW(TAG, "Test relay set: home relay for this run only");
        home_relay_set(s_active_server->host, s_active_server->port,
                       s_active_server->key_hash, false);
    } else if (have_home) {
        smp_server_t *home_srv = smp_servers_find_by_host(home_relay.host);
        if (home_srv) {
            s_active_server = home_srv;
            ESP_LOGI(TAG, "Queues are on the home relay - connecting there (not user-selected server)");
        } else {
            ESP_LOGW(TAG, "Home relay not in server list - using as-is");
        }
    } else {
        // First start, or a device from before the home relay record:
        // queues are created on (and were created on) the active server.
        home_relay_set(s_active_server->host, s_active_server->port,
                       s_active_server->key_hash, true);
    }
    home_relay_drop_old_keys();

    // ========== Auftrag 50b: Session Restoration or Fresh Start ==========
    boot_status("Restoring encrypted session...", 60);
    if (smp_storage_exists("rat_00")) {
        ESP_LOGI(TAG, "");
        ESP_LOGI(TAG, "+----------------------------------------+");
        ESP_LOGI(TAG, "|  [LOAD] RESTORING PREVIOUS SESSION                               |");
        ESP_LOGI(TAG, "+----------------------------------------+");
        ESP_LOGI(TAG, "");

        bool ratchet_ok = ratchet_load_state(0);
        bool peer_ok = peer_load_state(0);
        bool hand_ok = handshake_load_state();

        if (ratchet_ok) {
            session_restored = true;
            ESP_LOGI(TAG, "[OK] Session restored! (peer=%s, hand=%s)",
                     peer_ok ? "[OK]" : "[WARN]",
                     hand_ok ? "[OK]" : "[WARN]");

            // Session 34 Phase 6: Load per-contact reply queues
            int rq_loaded = reply_queues_load_all();
            ESP_LOGI(TAG, "Reply queues: %d loaded from NVS", rq_loaded);

            // Session 46 Teil F: Load PQ KEM state from separate NVS keys
            if (pq_nvs_load(0)) {
                ESP_LOGI(TAG, "SEC-06: PQ state restored from NVS");
            }
        } else {
            ESP_LOGW(TAG, "[WARN] Ratchet restore failed - fresh start");
            session_restored = false;
        }
    } else {
        ESP_LOGI(TAG, "No previous session found - fresh start");
        session_restored = false;
    }

    /* Phone 15: an erase asked for by an emergency calculation (or by
     * switching the calculator off) removes the other profile's records and
     * files in the background, after the open profile has loaded */
    sg_profile_start_cleanup();

    smp_start_offline();

    ESP_LOGI(TAG, "Done!");
}

/*============================================================================
 * Contacts and status for the UI (simplego_core.h)
 *==========================================================================*/

static const contact_t *contact_at(int idx)
{
    if (idx < 0 || idx >= MAX_CONTACTS || !contacts_db.contacts) return NULL;
    return &contacts_db.contacts[idx];
}

/*============================================================================
 * Phone 27c: the home relay an App sets (simplego_core.h)
 *==========================================================================*/

static const char *const s_home_names[] = {
    "SET", "UNCHANGED", "NEXT_START", "ROTATING",
};
static const char *const s_home_err_names[] = {
    "ERR_ARG", "ERR_SCHEME", "ERR_KEY_HASH", "ERR_HOST", "ERR_PORT", "ERR_UNSUPPORTED",
    "ERR_CONFLICT", "ERR_FULL", "ERR_BUSY", "ERR_STATE", "ERR_TEST_RELAY", "ERR_STORAGE",
};

const char *sg_home_relay_result_name(int result)
{
    if (result >= 0 && result < (int)(sizeof(s_home_names) / sizeof(s_home_names[0])))
        return s_home_names[result];
    if (result < 0 && -result <= (int)(sizeof(s_home_err_names) / sizeof(s_home_err_names[0])))
        return s_home_err_names[-result - 1];
    return "?";
}

static bool build_has_test_relay(void)
{
#ifdef CONFIG_SIMPLEGO_TEST_RELAY
    return CONFIG_SIMPLEGO_TEST_RELAY[0] != '\0';
#else
    return false;
#endif
}

/* The index of a stored server, -1 if it is not in the list */
static int server_index(const smp_server_t *srv)
{
    for (int i = 0; srv && i < smp_servers_count(); i++) {
        if (smp_servers_get(i) == srv) return i;
    }
    return -1;
}

int simplego_core_set_home_relay(const char *address)
{
    sg_relay_addr_t a;
    int rc = sg_relay_addr_parse(address, &a);
    if (rc != SG_HOME_RELAY_SET) {
        ESP_LOGW(TAG, "home relay call refused: %s", sg_home_relay_result_name(rc));
        return rc;
    }

    sg_home_relay_state_t st = {
        .loaded = s_core_loaded,
        .running = s_core_running,
        .test_relay = build_has_test_relay(),
    };
    smp_server_t *listed = NULL;
    if (st.loaded && !st.test_relay) {
        smp_servers_init();     /* once; simplego_core_run() calls it again */
        if (!home_relay.host[0]) home_relay_load();
        st.rotation_active = rotation_is_active();
        st.contacts = sg_contact_count();
        st.same_as_home = home_relay.host[0] && strcmp(home_relay.host, a.host) == 0 &&
                          home_relay.port == a.port &&
                          memcmp(home_relay.key_hash, a.key_hash, 32) == 0;
        listed = smp_servers_find_by_host(a.host);
        st.conflict = listed && (listed->port != a.port || memcmp(listed->key_hash, a.key_hash, 32) != 0);
        st.list_full = !listed && smp_servers_count() >= MAX_SMP_SERVERS;
    }
    rc = sg_home_relay_plan(&st);

    if (rc == SG_HOME_RELAY_SET || rc == SG_HOME_RELAY_NEXT_START || rc == SG_HOME_RELAY_ROTATING) {
        int idx = listed ? server_index(listed) : smp_servers_add_custom(a.host, a.port, a.key_hash);
        if (idx < 0) {
            rc = SG_HOME_RELAY_ERR_FULL;
        } else if (rc == SG_HOME_RELAY_ROTATING) {
            /* as the server page: the contacts' queues move by rotation */
            if (!rotation_start((uint8_t)idx)) rc = SG_HOME_RELAY_ERR_BUSY;
        } else {
            smp_servers_set_active(idx);
            bool ok = rc == SG_HOME_RELAY_SET
                          ? home_relay_set(a.host, a.port, a.key_hash, true)
                          : home_relay_store_next(a.host, a.port, a.key_hash);
            if (!ok) rc = SG_HOME_RELAY_ERR_STORAGE;
        }
    }
    sodium_memzero(&a, sizeof(a));
    ESP_LOGI(TAG, "home relay call: %s (%d contact(s), core %s)", sg_home_relay_result_name(rc),
             st.contacts, st.running ? "running" : "not started");
    return rc;
}

int sg_contact_count(void)
{
    int n = 0;
    for (int i = 0; i < MAX_CONTACTS; i++) {
        const contact_t *c = contact_at(i);
        if (c && c->active) n++;
    }
    return n;
}

bool sg_contact_is_active(int idx)
{
    const contact_t *c = contact_at(idx);
    return c && c->active;
}

const char *sg_contact_name(int idx)
{
    const contact_t *c = contact_at(idx);
    return (c && c->active) ? c->name : "";
}

bool sg_contact_is_connected(int idx)
{
    const contact_t *c = contact_at(idx);
    return c && c->active && c->have_srv_dh;
}

sg_contact_state_t sg_contact_state(int idx)
{
    const contact_t *c = contact_at(idx);
    if (!c || !c->active) return SG_CONTACT_NONE;
    uint8_t f = contact_hs_flags(idx);
    if (f & CONTACT_HS_BLOCKED) return SG_CONTACT_BLOCKED;
    if (f & (CONTACT_HS_PEER_GONE | CONTACT_HS_CQ_GONE | CONTACT_HS_RQ_GONE)) return SG_CONTACT_DELETED;
    switch (contact_hs_get(idx)) {
    case CONTACT_HS_DONE:     return SG_CONTACT_READY;
    case CONTACT_HS_UNUSABLE: return SG_CONTACT_UNUSABLE;
    case CONTACT_HS_NONE:     /* no record in RAM yet: keys agreed means connected */
        return c->have_srv_dh ? SG_CONTACT_READY : SG_CONTACT_PENDING;
    default:                  return SG_CONTACT_PENDING;
    }
}

void sg_contact_delete(int idx)
{
    if (!contact_at(idx)) return;
    ESP_LOGW(TAG, "DELETE [%d]", idx);
#if CONFIG_SIMPLEGO_FILES
    /* its chat's files go (a vault copy stays); its folders keep the name */
    char last[SG_FILES_NAME_MAX];
    snprintf(last, sizeof(last), "%s", sg_contact_name(idx));
    sg_files_contact_gone(idx, last);
    sg_outfile_contact_gone(idx);       /* Phone 18f: files queued for it */
    sodium_memzero(last, sizeof(last));
#endif

    sodium_memzero(&contacts_db.contacts[idx], sizeof(contact_t));

    // NVS keys, ratchet, reply queue, SD history, history salt, 42d state
    contact_delete_local_state(idx);

    contacts_db.num_contacts = sg_contact_count();
    save_contacts_to_nvs();
}

sg_pq_status_t sg_contact_pq_status(int idx)
{
    uint8_t active = 0, kem = 0;
    if (!contact_at(idx) || !ratchet_pq_of((uint8_t)idx, &active, &kem) || !active)
        return SG_PQ_STANDARD;
    if (kem >= 2) return SG_PQ_ACTIVE;
    if (kem == 1) return SG_PQ_NEGOTIATING;
    return SG_PQ_STANDARD;
}

sg_pq_status_t sg_pq_status(void)
{
    const ratchet_state_t *rs = ratchet_get_state();
    if (!rs || !rs->initialized || !rs->pq.pq_active) return SG_PQ_STANDARD;
    if (rs->pq.pq_kem_state >= 2) return SG_PQ_ACTIVE;
    if (rs->pq.pq_kem_state == 1) return SG_PQ_NEGOTIATING;
    return SG_PQ_STANDARD;
}
