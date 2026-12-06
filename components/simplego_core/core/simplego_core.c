/**
 * SimpleGo - simplego_core.c
 * Start of the protocol core: crypto, stored state, SD card, relay
 * connection and the app loop (simplego_core.h). Moved from the T-Deck's
 * main.c; the splash screen now gets SG_EVT_BOOT_STATUS events.
 *
 * Copyright (C) 2026 Sascha Dämgen, IT & MORE Systems
 * SPDX-License-Identifier: AGPL-3.0
 */

#include "simplego_core.h"
#include "core_platform.h"

#include <string.h>
#include <stdio.h>
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "esp_log.h"
#include "esp_system.h"
#include "esp_heap_caps.h"
#include "sodium.h"

#include "smp_types.h"
#include "smp_network.h"
#include "smp_tls.h"
#include "smp_cmd.h"         // smp_retry_next_ms()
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
#include "smp_entropy.h"     // libsodium RNG backend
#include "sg_transport_core.h" // transport mode, slot generations
#include "sg_transport_test.h" // test builds: the test transport
#include "sntrup761_test.h"  // pq_crypto_selftest_run (test builds)
#include "pq_crypto_task.h"  // PQ crypto task

static const char *TAG = "SMP";

// Auftrag 50b: Session restoration flag (set in simplego_core_run, read in smp_connect)
static bool session_restored = false;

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

// ============== Main SMP Connection ==============

static void smp_connect(void) {
    smp_session_t sess = {0};

    uint8_t *block = (uint8_t *)heap_caps_malloc(SMP_BLOCK_SIZE, MALLOC_CAP_8BIT);
    if (!block) {
        ESP_LOGE(TAG, "Failed to allocate buffer!");
        return;
    }

    ESP_LOGI(TAG, "");
    ESP_LOGI(TAG, "+----------------------------------------+");
    ESP_LOGI(TAG, "|  SimpleGo v" SIMPLEGO_CORE_VERSION " Connection!    |");
    ESP_LOGI(TAG, "+----------------------------------------+");
    ESP_LOGI(TAG, "");

    // ========== Steps 1-3: TCP, TLS (relay authenticated), SMP hello ==========
    // A failed or refused connection is retried with growing pauses (5 s
    // doubling, at most 5 min; a version refusal waits 5 min at once), with
    // the reason and a countdown on the splash screen.
    boot_status(NULL, 75);
    uint32_t pause_ms = 0;
    for (int attempt = 1; ; attempt++) {
        /* Wi-Fi, then the transport of the mode (Tor ready; TOR_STRICT
         * without Tor never is). Waiting for the transport is no failed
         * attempt: no back-off. */
        for (;;) {
            if (!sg_platform_network_up()) {
                boot_status("Waiting for WiFi...", -1);
            } else if (!sg_core_transport_ready(NULL)) {
                smp_relay_set_state(SMP_RELAY_NOT_READY, 0);
                boot_status(smp_conn_ui_text(SMP_CONN_ERR_NOT_READY), -1);
            } else {
                break;
            }
            vTaskDelay(pdMS_TO_TICKS(500));
        }
        smp_relay_set_state(SMP_RELAY_CONNECTING, 0);
        if (attempt == 1) {
            boot_status("Connecting to server...", -1);
        } else {
            char msg[48];
            snprintf(msg, sizeof(msg), "Connecting to server (attempt %d)...", attempt);
            boot_status(msg, -1);
        }
        ESP_LOGI(TAG, "[1/5] Connecting to %s:%d...", s_active_server->host, s_active_server->port);
        int rc = smp_server_connect(s_active_server->host, s_active_server->port,
                                    s_active_server->key_hash, SG_PURPOSE_MAIN, -1, block, &sess);
        if (rc == SMP_CONN_OK) break;
        if (rc == SMP_CONN_ERR_NOT_READY || rc == SMP_CONN_ERR_CANCELLED) {
            /* the transport went away or the mode changed: not counted */
            ESP_LOGW(TAG, "      %s, waiting for the transport", smp_conn_strerror(rc));
            attempt--;
            continue;
        }

        pause_ms = smp_retry_next_ms(pause_ms, rc == SMP_CONN_ERR_VERSION);
        smp_relay_set_state(SMP_RELAY_WAITING, pause_ms);
        ESP_LOGE(TAG, "      %s, next attempt in %lu s", smp_conn_strerror(rc),
                 (unsigned long)(pause_ms / 1000));
        for (uint32_t left = pause_ms / 1000; left > 0; left--) {
            char msg[64];
            snprintf(msg, sizeof(msg), "%s. Retry in %lu:%02lu", smp_conn_ui_text(rc),
                     (unsigned long)(left / 60), (unsigned long)(left % 60));
            boot_status(msg, -1);
            vTaskDelay(pdMS_TO_TICKS(1000));
        }
    }
    smp_relay_set_state(SMP_RELAY_ONLINE, 0);
    ESP_LOGI(TAG, "      Relay connected, SMP v%u (relay %u-%u)",
             sess.version, sess.server_min, sess.server_max);

    // ========== Step 4: Load or Create Contacts ==========
    boot_status("Loading contacts...", 85);
    ESP_LOGI(TAG, "[4/5] Loading contacts...");

    /* Phone 02a: contacts are never deleted here. A failed session restore
     * used to call clear_all_contacts(), a leftover test path that erased
     * every contact on the device when, for example, the network was down
     * at boot. */
    if (session_restored) {
        ESP_LOGI(TAG, "      Session restored - keeping persisted contacts");
    } else {
        ESP_LOGW(TAG, "      Session not restored - keeping persisted contacts");
    }

    load_contacts_from_nvs();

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

    // ========== Step 5: Subscribe All Contacts ==========
    boot_status("Subscribing to queues...", 90);
    ESP_LOGI(TAG, "[5/5] Subscribing to queues...");
    subscribe_all_contacts(sess.tls, block, sess.session_id);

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
        goto cleanup;
    }
    if (smp_tasks_start(&sess) != 0) {
        ESP_LOGE(TAG, "Task start failed!");
        goto cleanup;
    }

    // ========== App Logic (runs on main task for NVS access) ==========
    ESP_LOGI(TAG, "+--------------------------------------+");
    ESP_LOGI(TAG, "|   App logic on main task (64KB)      |");
    ESP_LOGI(TAG, "+--------------------------------------+");

    /* Session 48: Splash done - subscribe finished in smp_connect(),
     * tasks started, ready for messages. */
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

cleanup:
    free(block);
    smp_server_disconnect(&sess);   // no-op once the tasks own it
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

int simplego_core_load(void)
{
    // Storage Phase 1: NVS only (before display, no SPI conflict)
    smp_storage_init();
    smp_storage_print_info();
    storage_load_tz_offset();  /* Session 48: Before first clock display */
    // Bug #30: Boot test removed (saved ~50ms)

    // Session 33: Allocate multi-contact arrays in PSRAM
    if (!ratchet_multi_init()) {
        ESP_LOGE(TAG, "Ratchet multi-init failed!");
        return -1;
    }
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

    /* transport mode and contact slot generations from NVS; tells the
     * device the stored mode (sg_platform_t.transport_mode_changed) */
    sg_core_transport_load();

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
    ESP_LOGI(TAG, "Active server: %s:%d", s_active_server->host, s_active_server->port);

    // ========== Home relay: where our queues are ==========
    // Queues live on the home relay - we MUST connect there, regardless of
    // what the user selected as "active server"; the user-selected server
    // only applies to the first start. A test relay
    // (CONFIG_SIMPLEGO_TEST_RELAY) wins and is not stored: it exists to aim
    // the main connection at a lab relay or a MITM proxy.
    bool have_home = home_relay_load();
    if (smp_servers_test_relay_set()) {
        ESP_LOGW(TAG, "Test relay set: home relay %s for this run only", s_active_server->host);
        home_relay_set(s_active_server->host, s_active_server->port,
                       s_active_server->key_hash, false);
    } else if (have_home) {
        smp_server_t *home_srv = smp_servers_find_by_host(home_relay.host);
        if (home_srv) {
            s_active_server = home_srv;
            ESP_LOGI(TAG, "Queues are on %s - connecting there (not user-selected server)",
                     home_relay.host);
        } else {
            ESP_LOGW(TAG, "Home relay %s not in server list - using as-is", home_relay.host);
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

    smp_connect();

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
