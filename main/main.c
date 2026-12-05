/**
 * SimpleGo - main.c
 * Application entry point, TLS handshake, and UI poll timer
 *
 * Copyright (C) 2026 Sascha Dämgen, IT & MORE Systems
 * SPDX-License-Identifier: AGPL-3.0
 */

#include <string.h>
#include <stdbool.h>
#include <stdio.h>
#include <unistd.h>
#include <time.h>
#include <inttypes.h>          // Session 47: PRId64 for timing
#include "esp_sntp.h"

#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "freertos/event_groups.h"
#include "freertos/queue.h"
#include "esp_system.h"
#include "esp_wifi.h"
#include "esp_event.h"
#include "esp_log.h"
#include "esp_random.h"
#include "esp_heap_caps.h"
#include "esp_timer.h"        // Session 47: Timing analysis
#include "nvs_flash.h"

#include "sodium.h"

// SimpleGo modules
#include "smp_types.h"
#include "smp_utils.h"
#include "smp_crypto.h"
#include "smp_network.h"
#include "smp_cmd.h"         // smp_retry_next_ms()
#include "smp_ratchet.h"
#include "smp_contacts.h"
#include "smp_parser.h"
#include "smp_peer.h"
#include "smp_ack.h"
#include "smp_e2e.h"
#include "reply_queue.h"   // Session 34 Phase 6: per-contact reply queues
#include "smp_agent.h"
#include "wifi_manager.h"
#include "smp_storage.h"
#include "smp_tasks.h"
#include "smp_history.h"   // Session 37: history_message_t, HISTORY_DIR_SENT
#include "sntrup761_test.h" // Session 46: Post-quantum KEM verification
#include "pq_crypto_task.h" // Session 46 Teil E: PQ crypto task init
#include "smp_ratchet.h"    // Session 46: smp_settings_get_pq_enabled()

#include "smp_x448.h"
#include "smp_home_relay.h"
#include "smp_handshake.h"  // Auftrag 50d: handshake_load_state
#include "simplex_crypto.h"
#include "smp_servers.h"    // Session 49: Multi-server management
#include "smp_entropy.h"    // libsodium RNG backend

// T-Deck Display Driver
#include "tdeck_display.h"
#include "tdeck_backlight.h"
#include "tdeck_lvgl.h"
#include "tdeck_touch.h"
#include "tdeck_keyboard.h"  // Auftrag 50d: T-Deck keyboard

// UI System
#include "ui_manager.h"
#include "ui_splash.h"
#include "ui/screens/ui_connect.h"
#include "ui_join.h"           // joining short links
#include "ui_chat.h"
#include "ui_contacts.h"       // Auftrag 2a: live refresh on incoming message
#include "ui_main.h"           // Auftrag 2a: live refresh on incoming message
#include "ui_settings.h"
#include "ui_theme.h"
#include "simplego_fonts.h"

static const char *TAG = "SMP";

// NTP sync success callback (non-blocking, fires when time is available)
static void ntp_sync_callback(struct timeval *tv)
{
    (void)tv;
    time_t now = time(NULL);
    struct tm ti;
    gmtime_r(&now, &ti);
    ESP_LOGI(TAG, "NTP synced! %04d-%02d-%02d %02d:%02d:%02d UTC",
             ti.tm_year + 1900, ti.tm_mon + 1, ti.tm_mday,
             ti.tm_hour, ti.tm_min, ti.tm_sec);
}

// Session 37c: RAM copies of Montserrat with German umlaut fallback
lv_font_t simplego_font_14;
lv_font_t simplego_font_12;
lv_font_t simplego_font_10;

// Auftrag 50b: Session restoration flag (set in app_main, read in smp_connect)
static bool session_restored = false;

// Text typed on the keyboard goes to the core (simplego_core_send_text)
static bool s_keyboard_ok = false;

// Chat send callback (LVGL thread -> core send queue -> smp_app_run).
// The chat screen has just added the bubble: its number is the last one.
static void chat_send_cb(const char *text)
{
    if (s_keyboard_ok && text && text[0] != '\0') {
        if (simplego_core_send_text(text, ui_chat_get_last_seq()) == 0)
            ESP_LOGI("CHAT_CB", "Send queued");
    }
}

// Core events -> LVGL thread. The core calls the handler from its tasks;
// the LVGL timer below takes the events from this queue.
static QueueHandle_t s_ui_evt_queue = NULL;

static void core_event_handler(const sg_event_t *evt, void *ctx)
{
    (void)ctx;
    if (!s_ui_evt_queue) return;
    /* Link events wait a little for room, the others are dropped when the
     * queue is full (the screen catches up from the stored state). */
    bool link = evt->type == SG_EVT_LINK_PREVIEW || evt->type == SG_EVT_LINK_ERROR ||
                evt->type == SG_EVT_LINK_DONE || evt->type == SG_EVT_LINK_PASTE ||
                evt->type == SG_EVT_LINK_CONFIRM;
    xQueueSend(s_ui_evt_queue, evt, link ? pdMS_TO_TICKS(100) : 0);
}

// Session 32: LVGL timer polls the core's events (runs in LVGL thread context)
// Session 33 Phase 4A: Pending QR code (thread-safe handoff from smp_connect)
static char s_pending_qr_link[1500] = {0};
static volatile bool s_show_qr_pending = false;

// Session 39k: Auto-launch WiFi setup when no credentials exist
static volatile bool s_wifi_setup_pending = false;

// Session 37b: Progressive history rendering - 3 messages per timer tick
#define HISTORY_CHUNK_SIZE  3   // messages per 50ms tick - smooth UX
// Session 40c: MAX_VISIBLE_BUBBLES removed - replaced by BUBBLE_WINDOW_SIZE in ui_chat.c
static int  s_hist_render_idx   = 0;     // current position in batch
static int  s_hist_render_end   = 0;     // Session 40c: stop index (window end)
static bool s_hist_rendering    = false; // true while progressively rendering

static void ui_poll_timer_cb(lv_timer_t *t)
{
    (void)t;

    // Session 47 2d: Check connection timeouts every ~5s (100 ticks x 50ms)
    {
        static int s_timeout_counter = 0;
        if (++s_timeout_counter >= 100) {
            s_timeout_counter = 0;
            ui_contacts_check_connect_timeouts();
        }
    }

    // Session 37b: Progressive history rendering - 3 messages per tick
    // Session 40c: Renders only the window portion [window_start..window_end)
    if (s_hist_rendering && smp_history_batch && smp_history_batch_count > 0) {
        int end = s_hist_render_idx + HISTORY_CHUNK_SIZE;
        if (end > s_hist_render_end) end = s_hist_render_end;

        for (int h = s_hist_render_idx; h < end; h++) {
            history_message_t *m = &smp_history_batch[h];
            ui_chat_add_history_message(
                m->text,
                m->direction == HISTORY_DIR_SENT,
                smp_history_batch_slot,
                m->timestamp,
                m->delivery_status);
        }

        s_hist_render_idx = end;

        // All done?
        if (s_hist_render_idx >= s_hist_render_end) {
            // Scroll to bottom after final chunk
            ui_chat_scroll_to_bottom();

            // Session 40c: Clear setup guard so scroll-cb can fire
            ui_chat_window_render_done();

            // Session 40c: Log actual rendered count, not total batch size
            int rendered = s_hist_render_end - ui_chat_get_window_start();
            ESP_LOGI("UI", "History: render complete (%d bubbles, window [%d..%d))",
                     rendered, ui_chat_get_window_start(), s_hist_render_end);

            // Clear batch state (buffer stays allocated for reuse)
            // Cache in ui_chat.c retains data for scroll-up access
            smp_history_batch_count = 0;
            smp_history_batch_slot = -1;
            s_hist_rendering = false;
        }
    }

    // Session 33 Phase 4A: Show QR code from smp_connect (thread-safe)
    if (s_show_qr_pending) {
        s_show_qr_pending = false;
        ui_manager_show_screen(UI_SCREEN_CONNECT, LV_SCR_LOAD_ANIM_NONE);
        ui_connect_set_invite_link(s_pending_qr_link);
        ESP_LOGI("UI", "QR code displayed from pending buffer");
    }

    // Session 39k: Auto-launch WiFi Settings on first boot (no credentials)
    if (s_wifi_setup_pending) {
        s_wifi_setup_pending = false;
        ui_manager_show_screen(UI_SCREEN_SETTINGS, LV_SCR_LOAD_ANIM_NONE);
        ui_settings_show_wifi_tab();
        ESP_LOGI("UI", "Auto-launched WiFi setup (no credentials)");
    }

    if (!s_ui_evt_queue) return;

    sg_event_t evt;
    while (xQueueReceive(s_ui_evt_queue, &evt, 0) == pdTRUE) {
        switch (evt.type) {
            case SG_EVT_MESSAGE:
                // Auftrag 2a: No auto-navigate. SD history is written in
                // smp_agent.c before this event. PSRAM cache updates if
                // chat screen is open (guard in ui_chat_add_message).
                ui_chat_add_message(evt.text, evt.is_outgoing, evt.contact_idx);
                // Live-refresh unread counters on whichever screen is visible
                if (ui_manager_get_current() == UI_SCREEN_CONTACTS) {
                    ui_contacts_refresh();
                } else if (ui_manager_get_current() == UI_SCREEN_MAIN) {
                    ui_main_refresh();
                }
                break;
            case SG_EVT_SET_CONTACT:
                ui_chat_set_contact(evt.text);
                break;
            case SG_EVT_DELIVERY_STATUS:
                /* Only update bubble status if chat screen is active.
                 * Receipt events can arrive after navigating away from chat.
                 * Stale events are harmless - next chat open loads from history. */
                if (ui_manager_get_current() == UI_SCREEN_CHAT) {
                    ui_chat_update_status(evt.msg_seq, (int)evt.status);
                }
                break;
            case SG_EVT_SHOW_QR:
                // Session 33 Phase 4A: Show QR code on connect screen.
                // While locked only keep the link: the connect screen
                // shows it when it is rebuilt after the unlock.
                if (ui_manager_get_current() != UI_SCREEN_LOCK)
                    ui_manager_show_screen(UI_SCREEN_CONNECT, LV_SCR_LOAD_ANIM_NONE);
                ui_connect_set_invite_link(evt.text);
                break;
            case SG_EVT_UPDATE_STATUS:
                // Session 33 Phase 4A: Update status text
                ui_connect_set_status(evt.text);
                // Session 47 2d: Also update contact row status during handshake
                ui_contacts_update_connecting_status(evt.text);
                break;
            case SG_EVT_SWITCH_CONTACT:
                // 35e: Switch chat view to different contact
                ui_chat_switch_contact(evt.contact_idx, evt.text);
                break;

            case SG_EVT_HISTORY_BATCH:
                // Session 40c: Cache batch in PSRAM and render sliding window.
                // cache_history() clears all bubbles internally before setting
                // window state, and sets a guard to block scroll-cb during setup.
                if (smp_history_batch && smp_history_batch_count > 0
                    && smp_history_batch_slot == evt.contact_idx) {

                    // 40c: Cache + clear + set window (atomic, guard ON)
                    ui_chat_cache_history(smp_history_batch,
                                          smp_history_batch_count,
                                          evt.contact_idx);

                    // 40c: Progressive render starts at window_start, ends at window_end.
                    // IMPORTANT: Window indices are cache indices. Since HISTORY_MAX_LOAD (20)
                    // <= MSG_CACHE_SIZE (30), batch and cache indices are always identical.
                    // If HISTORY_MAX_LOAD ever exceeds MSG_CACHE_SIZE, add batch_offset here.
                    s_hist_render_idx = ui_chat_get_window_start();
                    s_hist_render_end = ui_chat_get_window_end();
                    s_hist_rendering = true;

                    ESP_LOGI("UI", "History: starting render, %d msgs cached, window [%d..%d)",
                             smp_history_batch_count,
                             s_hist_render_idx, s_hist_render_end);
                } else {
                    // Empty history (new contact) - just hide loading
                    ui_chat_hide_loading();
                }
                break;

            // Session 47 2d: Connection progress events
            case SG_EVT_CONNECT_SCANNED: {
                int64_t t2 = esp_timer_get_time();
                ESP_LOGI("TIMING", "[2] CONNECT_SCANNED received in UI timer at %" PRId64 " us", t2);

                ui_contacts_set_connect_status(evt.contact_idx, CONN_ST_SCANNED, "SCANNED");

                int64_t t3 = esp_timer_get_time();
                ESP_LOGI("TIMING", "[3] show_screen(CONTACTS) called at %" PRId64 " us", t3);
                // While locked the lock screen stays; the unlock then
                // returns to the screen below the QR screen.
                if (ui_manager_get_current() != UI_SCREEN_LOCK)
                    ui_manager_show_screen(UI_SCREEN_CONTACTS, LV_SCR_LOAD_ANIM_NONE);
                // Remove QR screen from nav stack so "back" doesn't return to it
                ui_manager_remove_from_nav_stack(UI_SCREEN_CONNECT);

                int64_t t3b = esp_timer_get_time();
                ESP_LOGI("TIMING", "[3b] show_screen done at %" PRId64 " us (delta from [2]: %" PRId64 " ms)",
                         t3b, (t3b - t2) / 1000);
                break;
            }
            case SG_EVT_CONNECT_NAME:
                ESP_LOGI("UI", "CONNECT_NAME: contact [%d]", evt.contact_idx);
                ui_contacts_set_connect_status(evt.contact_idx, CONN_ST_NAME, "EXCHANGING KEYS");
                if (ui_manager_get_current() == UI_SCREEN_CONTACTS) {
                    ui_contacts_refresh();
                }
                break;
            case SG_EVT_SHOW_QR_FULL: {
                /* the full contact link: alternative to the short link,
                 * or the only link if the short one was not made */
                char *full = heap_caps_malloc(1024, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
                if (full && smp_get_qr_full(full, 1024) > 0) {
                    if (ui_manager_get_current() != UI_SCREEN_LOCK &&
                        ui_manager_get_current() != UI_SCREEN_CONNECT)
                        ui_manager_show_screen(UI_SCREEN_CONNECT, LV_SCR_LOAD_ANIM_NONE);
                    ui_connect_set_full_link(full);
                }
                if (full) {
                    sodium_memzero(full, 1024);
                    heap_caps_free(full);
                }
                break;
            }
            case SG_EVT_LINK_PREVIEW:
                ui_join_show_preview(evt.text, (char)evt.contact_idx);
                break;
            case SG_EVT_LINK_ERROR:
                ui_join_show_error(evt.text);
                break;
            case SG_EVT_LINK_DONE:
                ui_join_show_done(evt.text);
                if (ui_manager_get_current() == UI_SCREEN_CONTACTS) ui_contacts_refresh();
                break;
            case SG_EVT_LINK_PASTE:
                /* test builds: as if typed on the Join screen. A typed key
                 * also leaves the lock screen (any key unlocks). */
                ESP_LOGI("UI", "LINK_PASTE on screen %d", (int)ui_manager_get_current());
                lv_display_trigger_activity(NULL);
                if (ui_manager_get_current() == UI_SCREEN_LOCK) ui_manager_unlock();
                if (ui_manager_get_current() != UI_SCREEN_LOCK) {
                    if (ui_manager_get_current() != UI_SCREEN_JOIN)
                        ui_manager_show_screen(UI_SCREEN_JOIN, LV_SCR_LOAD_ANIM_NONE);
                    ui_join_paste(evt.text);
                }
                sodium_memzero(evt.text, sizeof(evt.text));
                break;
            case SG_EVT_LINK_CONFIRM:
                lv_display_trigger_activity(NULL);
                ui_join_confirm();
                break;
            case SG_EVT_CONNECT_DONE:
                ESP_LOGI("UI", "CONNECT_DONE: contact [%d] - handshake complete", evt.contact_idx);
                ui_contacts_clear_connect_status(evt.contact_idx);
                if (ui_manager_get_current() == UI_SCREEN_CONTACTS) {
                    ui_contacts_refresh();
                }
                break;
        }
    }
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
    ESP_LOGI(TAG, "|  SimpleGo v0.4.0-beta Connection!    |");
    ESP_LOGI(TAG, "+----------------------------------------+");
    ESP_LOGI(TAG, "");

    // ========== Steps 1-3: TCP, TLS (relay authenticated), SMP hello ==========
    // A failed or refused connection is retried with growing pauses (5 s
    // doubling, at most 5 min; a version refusal waits 5 min at once), with
    // the reason and a countdown on the splash screen.
    ui_splash_set_progress(75);
    uint32_t pause_ms = 0;
    for (int attempt = 1; ; attempt++) {
        while (!wifi_connected) {
            ui_splash_set_status("Waiting for WiFi...");
            vTaskDelay(pdMS_TO_TICKS(500));
        }
        smp_relay_set_state(SMP_RELAY_CONNECTING, 0);
        if (attempt == 1) {
            ui_splash_set_status("Connecting to server...");
        } else {
            char msg[48];
            snprintf(msg, sizeof(msg), "Connecting to server (attempt %d)...", attempt);
            ui_splash_set_status(msg);
        }
        ESP_LOGI(TAG, "[1/5] Connecting to %s:%d...", s_active_server->host, s_active_server->port);
        int rc = smp_server_connect(s_active_server->host, s_active_server->port,
                                    s_active_server->key_hash, block, &sess);
        if (rc == SMP_CONN_OK) break;

        pause_ms = smp_retry_next_ms(pause_ms, rc == SMP_CONN_ERR_VERSION);
        smp_relay_set_state(SMP_RELAY_WAITING, pause_ms);
        ESP_LOGE(TAG, "      %s, next attempt in %lu s", smp_conn_strerror(rc),
                 (unsigned long)(pause_ms / 1000));
        for (uint32_t left = pause_ms / 1000; left > 0; left--) {
            char msg[64];
            snprintf(msg, sizeof(msg), "%s. Retry in %lu:%02lu", smp_conn_ui_text(rc),
                     (unsigned long)(left / 60), (unsigned long)(left % 60));
            ui_splash_set_status(msg);
            vTaskDelay(pdMS_TO_TICKS(1000));
        }
    }
    smp_relay_set_state(SMP_RELAY_ONLINE, 0);
    ESP_LOGI(TAG, "      Relay connected, SMP v%u (relay %u-%u)",
             sess.version, sess.server_min, sess.server_max);

    // ========== Step 4: Load or Create Contacts ==========
    ui_splash_set_status("Loading contacts...");
    ui_splash_set_progress(85);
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
    ui_splash_set_status("Subscribing to queues...");
    ui_splash_set_progress(90);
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
            ui_splash_set_status(msg);
        } else if (vault) {
            char msg[64];
            snprintf(msg, sizeof(msg), "eFuse sealed. %d layers active.", layers);
            ui_splash_set_status(msg);
        } else if (pq) {
            char msg[64];
            snprintf(msg, sizeof(msg), "%d layers active. Quantum-ready.", layers);
            ui_splash_set_status(msg);
        } else {
            ui_splash_set_status("All systems go.");
        }
        ui_splash_set_progress(100);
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

// ============== App Main ==============

void app_main(void) {
    ESP_LOGI(TAG, "");
    ESP_LOGI(TAG, "SimpleGo v0.4.0-beta starting...");

    /* libsodium key pairs from the seeded entropy pool (smp_entropy.h) */
    if (smp_entropy_install_sodium() != 0) {
        ESP_LOGE(TAG, "libsodium RNG setup failed!");
        return;
    }
    if (sodium_init() < 0) {
        ESP_LOGE(TAG, "libsodium init failed!");
        return;
    }
    ESP_LOGI(TAG, "libsodium initialized");

    if (!x448_init()) {
        ESP_LOGE(TAG, "X448 init failed!");
        return;
    }
    ESP_LOGI(TAG, "X448 initialized (wolfSSL)");

    if (smp_tls_global_init() != SMP_TLS_OK) {
        ESP_LOGE(TAG, "TLS init failed!");
        return;
    }

    /* ========== SEC-02: NVS Initialization (Open or Vault Mode) ==========
     *
     * When CONFIG_NVS_ENCRYPTION + HMAC scheme is enabled (Vault build),
     * nvs_flash_init() automatically handles eFuse provisioning:
     *   1. Checks if HMAC key exists at BLOCK_KEY1
     *   2. If absent: generates random key, burns to eFuse, sets read-protect
     *   3. Derives XTS encryption keys via HMAC peripheral
     *   4. Initializes NVS with transparent encryption
     *
     * When CONFIG_NVS_ENCRYPTION is disabled (Open build, the default),
     * nvs_flash_init() performs standard unencrypted initialization. No
     * eFuse is touched. The key burning is done by ESP-IDF's
     * nvs_sec_provider (HMAC scheme), not by SimpleGo code. */

#if defined(CONFIG_NVS_ENCRYPTION)
    ESP_LOGI(TAG, "");
    ESP_LOGI(TAG, "SEC-02: Security Mode = VAULT (HMAC NVS Encryption)");
    ESP_LOGI(TAG, "SEC-02: NVS key protected by the HMAC key in eFuse BLOCK_KEY1");
    ESP_LOGI(TAG, "SEC-02: (ESP-IDF burns it on the first Vault boot if it is empty)");
    ESP_LOGI(TAG, "");
#else
    ESP_LOGI(TAG, "SEC-02: Security Mode = OPEN (NVS unencrypted)");
#endif

    esp_err_t ret = nvs_flash_init();
    if (ret == ESP_ERR_NVS_NO_FREE_PAGES || ret == ESP_ERR_NVS_NEW_VERSION_FOUND) {
        ESP_LOGW(TAG, "NVS format change detected, erasing for re-init");
        ESP_ERROR_CHECK(nvs_flash_erase());
        ret = nvs_flash_init();
    }
    if (ret != ESP_OK) {
        ESP_LOGE(TAG, "NVS init FAILED: %s", esp_err_to_name(ret));
        ESP_LOGE(TAG, "SEC-02: Cannot continue without NVS. Halting.");
        while (1) { vTaskDelay(pdMS_TO_TICKS(10000)); }
    }

#if defined(CONFIG_NVS_ENCRYPTION)
    /* Log eFuse status after init (key should now be provisioned) */
    ESP_LOGI(TAG, "SEC-02: NVS encrypted init OK. Verify with:");
    ESP_LOGI(TAG, "  espefuse.py -c esp32s3 -p COM6 summary");
#else
    ESP_LOGI(TAG, "NVS initialized (unencrypted mode)");
#endif

    // Storage Phase 1: NVS only (before display, no SPI conflict)
    smp_storage_init();
    smp_storage_print_info();
    storage_load_tz_offset();  /* Session 48: Before first clock display */
    // Bug #30: Boot test removed (saved ~50ms)

    // Session 33: Allocate multi-contact arrays in PSRAM
    if (!ratchet_multi_init()) {
        ESP_LOGE(TAG, "Ratchet multi-init failed!");
        return;
    }
    if (!handshake_multi_init()) {
        ESP_LOGE(TAG, "Handshake multi-init failed!");
        return;
    }
    // Session 33: Allocate contacts array in PSRAM
    if (!contacts_init_psram()) {
        ESP_LOGE(TAG, "Contacts PSRAM init failed!");
        return;
    }

    // Session 34 Phase 6: Per-contact reply queues in PSRAM
    if (!reply_queues_init()) {
        ESP_LOGE(TAG, "Reply queues PSRAM init failed!");
    }

    // Display + LVGL Init
    ESP_LOGI(TAG, "Initializing Display...");
    ret = tdeck_display_init();
    if (ret != ESP_OK) {
        ESP_LOGE(TAG, "Display init failed: %s", esp_err_to_name(ret));
    } else {
        ESP_LOGI(TAG, "Initializing LVGL...");
        ret = tdeck_lvgl_init();
        if (ret != ESP_OK) {
            ESP_LOGE(TAG, "LVGL init failed: %s", esp_err_to_name(ret));
        } else {
            ESP_LOGI(TAG, "Initializing Touch...");
            ret = tdeck_touch_init();
            if (ret == ESP_OK) {
                tdeck_touch_register_lvgl();
                ESP_LOGI(TAG, "Touch input enabled!");
            } else {
                ESP_LOGW(TAG, "Touch init failed - continuing without touch");
            }

            // Session 32: Keyboard via LVGL (replaces raw polling task)
            ESP_LOGI(TAG, "Initializing Keyboard...");
            ret = tdeck_keyboard_init();
            if (ret == ESP_OK) {
                s_keyboard_ok = true;

                lv_indev_t *kb_indev = tdeck_keyboard_register_lvgl();
                if (kb_indev) {
                    ui_chat_set_keyboard_indev(kb_indev);
                    ESP_LOGI(TAG, "Keyboard -> LVGL -> Chat linked! [KB]");
                }
            } else {
                ESP_LOGW(TAG, "Keyboard init failed - continuing without keyboard");
            }

            ESP_LOGI(TAG, "Initializing UI...");

            // Session 37c: Init RAM font copies with umlaut fallback
            memcpy(&simplego_font_14, &lv_font_montserrat_14, sizeof(lv_font_t));
            memcpy(&simplego_font_12, &lv_font_montserrat_12, sizeof(lv_font_t));
            memcpy(&simplego_font_10, &lv_font_montserrat_10, sizeof(lv_font_t));
            simplego_font_14.fallback = &simplego_umlauts_14;
            simplego_font_12.fallback = &simplego_umlauts_12;
            simplego_font_10.fallback = &simplego_umlauts_10;

            ui_manager_init();

            tdeck_lvgl_start();

            // Session 32: Wire up chat bridge
            ui_chat_set_send_callback(chat_send_cb);
            s_ui_evt_queue = xQueueCreate(8, sizeof(sg_event_t));
            simplego_core_set_event_handler(core_event_handler, NULL);
            lv_timer_create(ui_poll_timer_cb, 50, NULL);  // 50ms UI poll
            ESP_LOGI(TAG, "Chat UI bridge active (50ms poll)");

            vTaskDelay(pdMS_TO_TICKS(50));
            tdeck_backlight_set(8);            /* Session 38j: 50% = 8/16 */
        }
    }

    // Storage Phase 2: SD card (after display owns SPI bus)
    ui_splash_set_status("Mounting secure storage...");
    ui_splash_set_progress(10);
    tdeck_lvgl_lock(1000);   /* Session 48: SPI2 bus shared with display */
    smp_storage_init_sd();
    tdeck_lvgl_unlock();

    ui_splash_set_status("Connecting to WiFi...");
    ui_splash_set_progress(20);
    wifi_manager_init();

    /* Session 39k: Auto-launch WiFi setup if no credentials stored.
     * Sets flag that ui_poll_timer_cb reads on LVGL task to navigate
     * to Settings > WiFi tab. Main task keeps waiting below --
     * LVGL runs on its own task so UI stays responsive. */
    if (wifi_manager_needs_setup()) {
        ESP_LOGI(TAG, "No WiFi credentials -- launching WiFi setup UI");
        s_wifi_setup_pending = true;
    }

    ESP_LOGI(TAG, "Waiting for WiFi...");
    int wifi_wait_ticks = 0;
    while (!wifi_connected) {
        vTaskDelay(pdMS_TO_TICKS(100));
        if (++wifi_wait_ticks % 100 == 0) {
            ESP_LOGI(TAG, "WiFi: still waiting... (%ds)", wifi_wait_ticks / 10);
        }
    }
    ui_splash_set_status("WiFi connected");
    ui_splash_set_progress(40);
    vTaskDelay(pdMS_TO_TICKS(500));

    // ========== Auftrag 35g: NTP Time Sync (non-blocking) ==========
    // Bug #30: Init NTP but don't block boot waiting for sync.
    // Sync completes in background, timestamps use uptime until then.
    ESP_LOGI(TAG, "Starting NTP sync (non-blocking)...");
    esp_sntp_setoperatingmode(SNTP_OPMODE_POLL);
    esp_sntp_setservername(0, "pool.ntp.org");
    esp_sntp_set_time_sync_notification_cb(ntp_sync_callback);
    esp_sntp_init();

    // Bug #30: sntrup761 standalone test removed (saved ~2200ms)
    // PQ KEM verified in Session 46, crypto task validates on every use.

    // Session 46 Teil E: Start PQ crypto task (80 KB PSRAM, for keygen/encap/decap)
    ui_splash_set_status("Loading quantum encryption...");
    ui_splash_set_progress(50);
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
    ui_splash_set_status("Loading servers...");
    ui_splash_set_progress(55);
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
    ui_splash_set_status("Restoring encrypted session...");
    ui_splash_set_progress(60);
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
    while (1) {
        vTaskDelay(pdMS_TO_TICKS(10000));
    }
}
