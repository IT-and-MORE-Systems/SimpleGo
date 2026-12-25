/**
 * SimpleGo - smp_tasks.c
 * FreeRTOS task management for multi-task architecture
 *
 * All heavy allocations use PSRAM (SPIRAM) to preserve internal
 * SRAM for TLS/WiFi operations (~40KB needed).
 */

#include "smp_tasks.h"
#include "simplego_core.h"  // Phone 19i: the deferred chat state
#include "sg_files.h"
#include "smp_frame_pool.h"
#include "smp_events.h"
#include "smp_network.h"   // smp_read_block()
#include "smp_tls.h"       // smp_tls_unanswered_ms()
#include "smp_rx_watch.h"  // SMP_RX_DEAD_MS
#include "smp_keepalive.h" // Phone 27c: the PING only after an idle period
#include "smp_types.h"     // SMP_BLOCK_SIZE
#include "smp_contacts.h"  // find_contact_by_recipient_id, contacts_db
#include "smp_storage.h"   // Session 48: smp_storage_delete for pending contact cleanup
#include "sg_profile_keys.h" // the console's "ks" test commands
#include "smp_servers.h"   // Session 49: SEC-07 fingerprint verification
#include "smp_home_relay.h" // home_relay: the relay of our queues
#include "reply_queue.h"   // per-contact reply queues
#include "smp_e2e.h"       // smp_e2e_decrypt_reply_message()
#include "smp_agent.h"     // smp_agent_process_message()
#include "smp_crypto.h"    // decrypt_smp_message()
#include "smp_parser.h"    // parse_agent_message()
#include "sodium.h"        // crypto_box_MACBYTES
#include "smp_ack.h"       // smp_send_ack()
#include "smp_peer.h"      // peer_send_chat_message()
#include "smp_outbox.h"    // messages that wait for their contact's relay
#include "smp_msg_act.h"   // Phone 23b: replies, forwards, edits, deletions, reactions
#include "sg_app_payload_int.h" // Phone 27: App payloads
#include "sg_test_payload.h"   // Phone 27: test builds' msgtest and apptest
#include "sg_test_rxload.h"    // Phone 32: test builds' further connections
#include "smp_chat_local.h"   // Phone 23c: unread, clear history, security code
#include "sg_outfile.h"    // Phone 18f: files that wait to be sent
#include "smp_handshake.h" // handshake_get_last_msg_id()
#include "smp_ratchet.h"  // ratchet_set_active()
#include "smp_history.h"  // encrypted chat history on SD
#include "smp_rotation.h" // Session 49: Queue Rotation
#include "smp_cmd.h"      // NEW/IDS at the negotiated SMP version
#include "smp_contact_hs.h" // handshake state per contact (NVS)
#include "smp_chat_rx.h"    // chat messages: display text, PSRAM parser
#include "smp_chat.h"       // link user data (profile JSON)
#include "smp_invite.h"     // our one-time invitations, joining short links
#include "smp_short_link.h" // short link strings
#include "smp_x448.h"       // X448 keys of our invitations
#include "sg_entropy.h"     // correlation ids from the fail-closed entropy pool
#include "smp_entropy.h"    // test builds: entropy failure hooks
#include "sg_time.h"        // test builds: manual time
#include "sg_transport_test.h" // test builds: fault-injecting transport
#include "sg_netcount.h"    // test builds: outgoing traffic counts
#include <string.h>
#include <stdio.h>             // Session 48: snprintf for splash status
#include <time.h>          // time(NULL) for history timestamps
#include "freertos/event_groups.h" // hand-over of the main connection
#include "smp_presets.h"
#include "esp_log.h"
#include "esp_heap_caps.h"
#include "esp_timer.h"      // Session 47: Timing analysis (us precision)
#include <inttypes.h>       // PRId64
#include "core_platform.h"       // network state of the device
#include "sg_transport_core.h"   // transport readiness, streams of a switch
#include "smp_timed.h"            // Phone 18s: disappearing messages deleted
#include "sg_time.h"


/* Phone 18t: the outbox's side in the core (defined with the send queue) */
static const outbox_ops_t s_outbox_ops;

static const char *TAG = "SMP_TASKS";
static const char *TAG_APP = "SMP_APP";  // App Task logging

// Task handles
TaskHandle_t network_task_handle = NULL;

// Ring buffer handles
RingbufHandle_t net_to_app_buf = NULL;
RingbufHandle_t app_to_net_buf = NULL;

// Main relay connection (owned here from smp_tasks_start on; replaced by
// app_do_reconnect). s_ssl and s_session_id mirror it for the network task.
static smp_session_t s_main = {0};
static smp_tls_t *s_ssl = NULL;
static uint8_t s_session_id[32];  // session ID for ACK signing

/* One wait of the network task's read: the loop also sends the app task's
 * commands and the keep-alive PING, so it must come back once a second. */
#define NET_READ_TIMEOUT_MS  1000u

/* Phone 27c: seconds without traffic before the PING on the home relay
 * connection (simplego_core_set_keepalive), and the PINGs sent since start
 * (the test console). Any task writes the first, the network task reads it
 * every turn. */
static volatile uint32_t s_ping_idle_s = SMP_KA_DEF_PING_S;
static volatile uint32_t s_pings_sent;

void smp_tasks_set_ping_idle(uint32_t seconds)
{
    __atomic_store_n(&s_ping_idle_s, seconds, __ATOMIC_RELAXED);
}

uint32_t smp_tasks_ping_idle(void)
{
    return __atomic_load_n(&s_ping_idle_s, __ATOMIC_RELAXED);
}

uint32_t smp_tasks_pings_sent(void)
{
    return __atomic_load_n(&s_pings_sent, __ATOMIC_RELAXED);
}

/* The network task's read result for a connection that answered nothing
 * for SMP_RX_DEAD_MS after a command (smp_rx_watch.h) */
#define NET_RX_DEAD  (-6)

/* Ownership of the main connection. The network task owns it while it runs
 * its loop; when the connection is lost it sets OWN_TO_APP and waits for
 * OWN_TO_NET. From OWN_TO_APP until it sets OWN_TO_NET, the app task owns
 * s_main, s_ssl and s_session_id (app_do_reconnect replaces them). An
 * event group, so the network task sleeps instead of polling, and the
 * hand-over carries the memory ordering of the kernel call. */
#define OWN_TO_APP  BIT0
#define OWN_TO_NET  BIT1
#define OWN_STOP    BIT2    /* the core stops (smp_tasks_request_stop) */
#define NET_DONE    BIT3    /* the Network Task left its loop */
static EventGroupHandle_t s_owner;
static StaticEventGroup_t s_owner_buf;

/* Phone 15b: the P4 locks a profile without a restart. The tasks end at
 * their next turn; smp_tasks_stop() then deletes them. */
static volatile bool s_stop;

/* The Network Task waits until it owns the main connection (OWN_TO_NET,
 * cleared on the way out as before) or the core stops (false). */
static bool net_wait_owned(void)
{
    for (;;) {
        EventBits_t b = xEventGroupWaitBits(s_owner, OWN_TO_NET | OWN_STOP, pdFALSE, pdFALSE,
                                            portMAX_DELAY);
        if (b & OWN_STOP) return false;
        if (b & OWN_TO_NET) {
            xEventGroupClearBits(s_owner, OWN_TO_NET);
            return true;
        }
    }
}

/* Main relay state for the screen (smp_relay_get_state) */
/* Phone 15: the core starts offline (chats before the first connection) */
static volatile smp_relay_state_t s_relay_state = SMP_RELAY_CONNECTING;
static volatile int64_t s_relay_retry_at_us = 0;
#if CONFIG_IDF_TARGET_ESP32P4
/* Phone 19e (the Relays page): the round trip of the last PING */
static int64_t s_ping_sent_us;              /* 0: none waits */
static volatile int32_t s_ping_ms = -1;

int32_t smp_relay_answer_ms(void)
{
    return s_ping_ms;
}
#endif

/* SUBSCRIBE_ALL after a completed handshake, queued after the ACK */
static bool s_resubscribe_pending = false;
static int  s_resubscribe_contact = -1;   /* one contact's queues */

/* Session 49: Queue Rotation - second connection to the target server */
static smp_session_t s_rot = {0};
static uint8_t s_rot_session_id[32] = {0};
static bool s_rot_connected = false;

/* SPKI headers (defined in smp_contacts.c) */
extern const uint8_t ED25519_SPKI_HEADER[12];
extern const uint8_t X25519_SPKI_HEADER[12];

static uint8_t s_cq_e2e_peer_public[32];   // CQ E2E peer key (after rotation)
static bool s_cq_e2e_peer_valid = false;
// Session 47 2d: Per-contact "scanned notification sent" bitmap
static uint8_t s_scanned_notified[16] = {0};

/* Handshake complete ("42d" done). The state lives per contact in NVS
 * (smp_contact_hs.c), so an interrupted handshake resumes after a reboot. */
static inline bool is_42d_done(int idx) {
    return contact_hs_get(idx) == CONTACT_HS_DONE;   // out of range: done
}
// Public API: slot freed (contact deleted)
void smp_clear_42d(int idx) {
    if (idx >= 0 && idx < MAX_CONTACTS) {
        contact_hs_forget(idx);
        s_scanned_notified[idx / 8] &= ~(1 << (idx % 8));
        ESP_LOGI("SMP_TASKS", "Handshake state + scanned bit cleared for slot [%d]", idx);
    }
}

// Events to the UI: the handler the UI registered, on from smp_tasks_init
static sg_event_handler_t s_evt_handler = NULL;
static void *s_evt_ctx = NULL;
static volatile bool s_events_on = false;

void simplego_core_set_event_handler(sg_event_handler_t handler, void *ctx)
{
    s_evt_ctx = ctx;
    s_evt_handler = handler;
}

static bool core_events_on(void)
{
    return s_events_on && s_evt_handler;
}

static void core_emit(const sg_event_t *evt)
{
    sg_event_handler_t h = s_evt_handler;
    if (s_events_on && h) h(evt, s_evt_ctx);
}

void smp_notify_file(int slot, const char *msg_id)
{
    if (!core_events_on() || !msg_id) return;
    sg_event_t evt = {0};
    evt.type = SG_EVT_FILE;
    evt.contact_idx = slot;
    snprintf(evt.text, sizeof(evt.text), "%s", msg_id);
    core_emit(&evt);
}

void smp_notify_file_out(int slot, const char *msg_id)
{
    if (!core_events_on() || !msg_id) return;
    sg_event_t evt = {0};
    evt.type = SG_EVT_FILE_OUT;
    evt.contact_idx = slot;
    snprintf(evt.text, sizeof(evt.text), "%s", msg_id);
    core_emit(&evt);
}

/* Boot progress: delivered at once, before the app tasks exist */
void smp_notify_boot_status(const char *text, int progress)
{
    sg_event_handler_t h = s_evt_handler;
    if (!h) return;
    sg_event_t evt = {0};
    evt.type = SG_EVT_BOOT_STATUS;
    evt.progress = progress;
    if (text) snprintf(evt.text, sizeof(evt.text), "%s", text);
    h(&evt, s_evt_ctx);
}

// Text to send (UI -> App Task), created on first use. Phone 27: the text
// travels as a PSRAM copy of its own length (up to SG_TEXT_MAX as sent);
// whoever takes an entry from the queue wipes and frees it.
typedef struct {
    uint32_t ui_seq;
    int16_t slot;               /* Phone 23b: the contact, -1 the active one */
    outbox_extra_t extra;       /* Phone 23b: a reply's quote, the forwarded mark */
    char *text;                 /* PSRAM, NUL-terminated */
} core_outgoing_t;
static QueueHandle_t s_send_queue = NULL;
static portMUX_TYPE s_send_queue_lock = portMUX_INITIALIZER_UNLOCKED;

static QueueHandle_t send_queue(void)
{
    if (!s_send_queue) {
        QueueHandle_t q = xQueueCreate(4, sizeof(core_outgoing_t));
        taskENTER_CRITICAL(&s_send_queue_lock);
        if (!s_send_queue) { s_send_queue = q; q = NULL; }
        taskEXIT_CRITICAL(&s_send_queue_lock);
        if (q) vQueueDelete(q);
    }
    return s_send_queue;
}

static void outgoing_free(core_outgoing_t *m)
{
    if (m->text) {
        sodium_memzero(m->text, strlen(m->text));
        heap_caps_free(m->text);
    }
    sodium_memzero(m, sizeof(*m));
}

size_t simplego_core_text_cost(const char *text)
{
    return text ? smp_chat_json_escaped_len(text) : 0;
}

int simplego_core_send_text(const char *text, uint32_t ui_seq)
{
    return simplego_core_send_msg(-1, text, ui_seq, NULL, false);
}

int simplego_core_send_msg(int slot, const char *text, uint32_t ui_seq, const char *quote_id, bool forwarded)
{
    if (!text || text[0] == '\0' || slot < -1 || slot >= SG_MAX_CONTACTS) return SG_SEND_E_ARG;
    if (quote_id && (strlen(quote_id) >= OUTBOX_QUOTE_MAX || (quote_id[0] && forwarded))) return SG_SEND_E_ARG;
    /* refused whole, before anything of it is copied (Phone 27) */
    if (simplego_core_text_cost(text) > SG_TEXT_MAX) return SG_SEND_E_TOO_LONG;
    QueueHandle_t q = send_queue();
    if (!q) return SG_SEND_E_NO_MEMORY;
    size_t len = strlen(text);
    core_outgoing_t m = { .ui_seq = ui_seq, .slot = (int16_t)slot };
    m.text = heap_caps_malloc(len + 1, MALLOC_CAP_SPIRAM);
    if (!m.text) return SG_SEND_E_NO_MEMORY;
    memcpy(m.text, text, len + 1);
    if (quote_id) memcpy(m.extra.quote_id, quote_id, strlen(quote_id) + 1);
    m.extra.forwarded = forwarded;
    if (xQueueSend(q, &m, 0) != pdTRUE) {
        outgoing_free(&m);
        return SG_SEND_E_QUEUE_FULL;
    }
    sodium_memzero(&m, sizeof(m));      /* the queue owns the copy now */
    return SG_SEND_OK;
}

// seq <-> msg_id mapping for delivery receipt matching. Room for a full
// outbox going out at once (OUTBOX_MAX) and the messages around it.
#define MAX_MSG_MAPPINGS (OUTBOX_MAX + 16)

/* Agent message ids count per contact (every contact's start at 1), so a
 * receipt is matched by contact and id (Phone 18t) */
typedef struct {
    uint32_t ui_seq;
    uint64_t msg_id;
    int16_t contact;
    bool active;
} msg_mapping_t;

static msg_mapping_t msg_mappings[MAX_MSG_MAPPINGS] = {0};
static int s_msg_mapping_next;          /* the entry a full table overwrites next */

// Active contact for sending (replaces hardcoded contacts[0])
static int s_active_contact_idx = 0;

// Deferred NVS save: network task sets this, app task (Internal SRAM) writes
static volatile bool s_contacts_dirty = false;
static volatile int  s_rq_save_pending = -1;   // slot to save, -1 = none

// Bug #30: De-duplication guard - prevents subscribe_all from being queued multiple times
static volatile bool s_subscribe_all_pending = false;

// History load request flag (UI -> App Task)
static volatile int s_history_load_pending = -1;  // slot to load, -1 = none

// Session 48: Pending contact delete (UI -> App Task, NVS-safe)
static volatile int s_pending_delete_slot = -1;

// Session 50: Rotation completion guard (was function-local in app_rotation_step)
static bool s_complete_logged = false;

void smp_tasks_reset_rotation_guard(void)
{
    s_complete_logged = false;
    /* Session 50: Force reload of CQ E2E peer key from NVS after next
     * rotation completes. Without this, the stale peer key from the
     * previous rotation is used (s_cq_e2e_peer_valid stays true). */
    s_cq_e2e_peer_valid = false;
    ESP_LOGI("SMP_TASKS", "Rotation guard + CQ E2E peer cache reset");
}

// Shared buffer for history batch (App Task writes, UI timer reads)
/* sg_history_set_display_marks: the display marks written into text */
static volatile bool s_display_marks = true;

void sg_history_set_display_marks(bool on)
{
    s_display_marks = on;
}

/* sg_history_set_live: the open chat's history at once when one of its
 * messages is stored */
static volatile bool s_history_live;

void sg_history_set_live(bool on)
{
    s_history_live = on;
}

history_message_t *smp_history_batch      = NULL;
int                smp_history_batch_count = 0;
int                smp_history_batch_slot  = -1;

// Track which contact slot is currently in handshake (set by add-contact flow)
static volatile int s_handshake_contact_idx = -1;
/* invitations queued for the Network Task and not made yet, and whether
 * the UI gave up on the one being made (it left the link page before the
 * contact existed): that contact is dropped as soon as it is made */
static volatile int s_invite_queued = 0;
static volatile bool s_invite_abort = false;

/* Invitation retry (App Task, defined further down) */
static void app_invitation_retry_due(void);

// Helper: log both internal and PSRAM heap
static void log_heap(const char *label)
{
    ESP_LOGI(TAG, "  [%s] Internal: %lu, PSRAM: %lu",
             label,
             (unsigned long)heap_caps_get_free_size(MALLOC_CAP_INTERNAL),
             (unsigned long)heap_caps_get_free_size(MALLOC_CAP_SPIRAM));
}

// --- Task functions ---
// Network task: SSL read loop
// App/UI tasks: command loops

/**
 * Drain all pending frames from SSL socket before sending commands.
 * Without this, pending MSG/END/OK frames cause ERR BLOCK on writes.
 * Reads with short timeout until no more data, forwards everything to ring buffer.
 *
 * @param ssl      SSL context (sock 54 main connection)
 * @param block    Read buffer (SMP_BLOCK_SIZE, PSRAM)
 * @param max_rounds  Max frames to drain (safety limit)
 * @return Number of frames drained
 */
static int drain_pending_frames(smp_tls_t *ssl, uint8_t *block, int max_rounds)
{
    int drained = 0;
    for (int i = 0; i < max_rounds; i++) {
        int content_len = smp_read_block(ssl, block, 100);  // 100ms short timeout
        if (content_len <= 0) break;  // Timeout or error = socket is clean

        // Forward to App Task via ring buffer (same as main loop): every
        // transmission of the block, PONGs skipped (Phone 19b)
        int pongs = sub_forward_block(block, content_len);

        drained++;
        ESP_LOGD(TAG, "DRAIN: forwarded frame %d (%d bytes, pongs %d)",
                 drained, content_len, pongs);
    }
    if (drained > 0) {
        ESP_LOGD(TAG, "DRAIN: %d frames drained before command", drained);
    }
    return drained;
}

/* Joins: the slot the Network Task created for the pending join (App Task
 * continues it), -2 if creating it failed, -1 none. */
static volatile int s_join_slot = -1;

/*
 * Network Task: a new contact. Our address queue (its full contact link is
 * the fallback the apps still accept) and a sender-securable reply queue.
 * NET_ADD_INVITE: the reply queue carries the link data of our one-time
 * invitation; the QR code shows its short link. NET_ADD_JOIN: no QR code,
 * the App Task continues with the link being joined.
 */
static void net_add_contact(uint8_t *block, const net_cmd_t *cmd)
{
    bool join = cmd->add_mode == NET_ADD_JOIN;
    ESP_LOGI(TAG, "NET: Creating contact (%s)", join ? "join" : "invitation");
    contacts_nvs_deferred = true;
    int slot = add_contact(s_ssl, block, s_session_id, s_main.version, cmd->contact_name);
    contacts_nvs_deferred = false;
    if (!join && s_invite_queued > 0) s_invite_queued--;
    if (slot < 0) {
        if (!join) s_invite_abort = false;
        ESP_LOGE(TAG, "NET: Failed to create contact");
        smp_notify_ui_status("Contact creation failed");
        if (join) s_join_slot = -2;
        return;
    }
    contact_hs_begin(slot, 0);       // waiting for invitation
    if (!join) {
        s_handshake_contact_idx = slot;  // Track for 42d
        if (s_invite_abort) {
            s_invite_abort = false;
            ESP_LOGI(TAG, "NET: the invitation was given up while being made");
            smp_abort_pending_contact();
            return;
        }
    }
    // Session 47 2d: Reset scanned notification for this slot
    s_scanned_notified[slot / 8] &= ~(1 << (slot % 8));
    ESP_LOGI(TAG, "NET: Contact created in slot [%d]", slot);
    /* No SUB here: NEW with subscribe mode 'S' subscribed the new queue on
     * this connection, and the other queues are untouched. (Bug #32 added
     * a SUB of every queue here and after the reply queue: one round trip
     * per queue, about 10 s each with 23 contacts.) */

    /* Our one-time invitation: X448 keys and link data */
    e2e_params_t *keys = NULL;
    reply_queue_link_t link;
    char *user_data = NULL;
    int ud_len = -1;
    if (!join) {
        keys = heap_caps_calloc(1, sizeof(*keys), MALLOC_CAP_8BIT);
        user_data = heap_caps_malloc(512, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
        if (keys && user_data && e2e_generate_params(keys))
            ud_len = smp_chat_link_user_data_json(user_data, 512, cmd->profile_name);
        memset(&link, 0, sizeof(link));
        link.e2e_key1 = keys ? keys->key1.public_key : NULL;
        link.e2e_key2 = keys ? keys->key2.public_key : NULL;
        link.user_data = (const uint8_t *)user_data;
        link.user_data_len = ud_len > 0 ? (size_t)ud_len : 0;
    }

    // Create per-contact reply queue, sender-securable
    // (mode M): the peer secures it with SKEY.
    bool rq_snd_secure = false;
    bool has_link = false;
    int rq_ret = -1;
    if (!join && ud_len > 0) {
        rq_ret = reply_queue_create_link(s_ssl, block, s_session_id, s_main.version, slot, &link);
        has_link = rq_ret == 0;
        rq_snd_secure = has_link;
        if (!has_link)
            ESP_LOGW(TAG, "NET: reply queue with link data failed (%d): full link only", rq_ret);
    }
    if (!has_link) {
        rq_ret = reply_queue_create(s_ssl, block, s_session_id, s_main.version, slot, true,
                                    &rq_snd_secure);
    }
    if (rq_ret == 0) {
        ESP_LOGI(TAG, "NET: Reply queue created for slot [%d] (%s)", slot,
                 rq_snd_secure ? "sender-securable" : "recipient secures");
        if (rq_snd_secure)
            contact_hs_add_flags(slot, CONTACT_HS_RQ_SND_SECURE);
        contact_hs_put_flag(slot, CONTACT_HS_RQ_TWO_HOSTS,
                            smp_relay_second_host(home_relay.host, home_relay.key_hash) != NULL);
        if (has_link) {
            invite_keys_stage(slot, keys);
            contact_hs_add_flags(slot, CONTACT_HS_INVITER);
        }
        s_rq_save_pending = slot;  // deferred NVS save from app task
    } else {
        ESP_LOGE(TAG, "NET: Reply queue creation FAILED for [%d]! ret=%d", slot, rq_ret);
    }
    if (keys) {
        sodium_memzero(keys, sizeof(*keys));
        free(keys);
    }
    if (user_data) heap_caps_free(user_data);
    /* App task saves reply queue, handshake state and
     * contact list, in that order, in one pass. */
    s_contacts_dirty = true;

    if (join) {
        s_join_slot = rq_ret == 0 ? slot : -2;
        sodium_memzero(&link, sizeof(link));
        return;
    }

    // Show QR for new contact: the short link, the full contact link as
    // the alternative
    char *full = heap_caps_malloc(1024, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    char short_link[256];
    bool have_full = full && get_invite_link_for_slot(slot, home_relay.key_hash,
                                                      home_relay.host, home_relay.port,
                                                      full, 1024);
    bool have_short = has_link &&
        sl_format_invitation(home_relay.host, reply_queue_second_host(slot), home_relay.port, home_relay.key_hash,
                             link.link_id, link.link_key, short_link, sizeof(short_link)) > 0;
    sodium_memzero(&link, sizeof(link));
    if (have_short) {
        smp_notify_ui_show_qr(short_link);
        if (have_full) smp_notify_ui_show_qr_full(full);
    } else if (have_full) {
        smp_notify_ui_show_qr_full(full);   /* the only link, not cut to an event's size */
    }
    if (have_short || have_full) {
        smp_notify_ui_status("Scan to connect");
#if CONFIG_SIMPLEGO_TEST_LOG_INVITE
        // Test builds only: the link is a capability, never log it
        // in a normal build. printf (no tag) for clean copy-paste.
        printf("\n========== INVITE LINK (TEST BUILD) ==========\n");
        if (have_short) printf("%s\n", short_link);  // log-ok: CONFIG_SIMPLEGO_TEST_LOG_INVITE test builds only
        if (have_full) printf("%s\n", full);  // log-ok: CONFIG_SIMPLEGO_TEST_LOG_INVITE test builds only
        printf("==============================================\n\n");
#endif
    }
    sodium_memzero(short_link, sizeof(short_link));
    if (full) {
        sodium_memzero(full, 1024);
        heap_caps_free(full);
    }
}

static void network_task(void *arg)
{
    ESP_LOGI(TAG, "Network task running on core %d", xPortGetCoreID());
    log_heap("net_task");

    // Allocate block buffer in PSRAM (preserve internal SRAM for TLS/WiFi)
    uint8_t *block = (uint8_t *)heap_caps_malloc(SMP_BLOCK_SIZE, MALLOC_CAP_SPIRAM);
    if (!block) {
        ESP_LOGE(TAG, "Network task: Failed to allocate read buffer in PSRAM!");
        vTaskDelete(NULL);
        return;
    }

    /* Phone 15: the core starts without a relay connection; the App Task
     * makes the first one as it makes every later one (OWN_TO_APP) */
    if (!(xEventGroupGetBits(s_owner) & OWN_TO_NET)) {
        ESP_LOGI(TAG, "Network task: waiting for the first relay connection");
    }
    if (!net_wait_owned()) goto out;

    ESP_LOGI(TAG, "Network task: SSL read loop starting...");

    // Short read wait for a responsive loop (the stream's own timeout)
    smp_tls_set_read_timeout(s_ssl, NET_READ_TIMEOUT_MS);
    ESP_LOGI(TAG, "Network task: read timeout %u ms", (unsigned)NET_READ_TIMEOUT_MS);

    // PING keepalive state. A connection that answers nothing at all for
    // SMP_RX_DEAD_MS after a command (the PING on an idle one) is lost
    // (smp_rx_watch.h, Phone 18t); before, a missing PONG was only logged.
    // Phone 27c: the PING goes only after s_ping_idle_s without traffic on
    // the connection (smp_keepalive.h), not on a fixed 30 s timer.
    bool first_pong_logged = false;

    while (!s_stop) {
        // Heartbeat (every ~5 min at 1s loop)
        static int loop_count = 0;
        loop_count++;
        if (loop_count % 300 == 0) {
            ESP_LOGI(TAG, "NET: heartbeat #%d, internal free %u (min %u), DMA largest %u",
                     loop_count / 300,
                     (unsigned)heap_caps_get_free_size(MALLOC_CAP_INTERNAL),
                     (unsigned)heap_caps_get_minimum_free_size(MALLOC_CAP_INTERNAL),
                     (unsigned)heap_caps_get_largest_free_block(MALLOC_CAP_DMA | MALLOC_CAP_INTERNAL));
        }

        // === 1. SSL READ (T1, timeout reduced from 5000 to 1000 for T4c) ===
        int content_len = smp_read_block(s_ssl, block, 1000);

        /* Nothing came back for SMP_RX_DEAD_MS after a command: the receive
         * direction is dead although writes may still pass. A read error,
         * so the connection takes the "Connection lost" path below. */
        if (content_len == -2) {
            uint32_t waited = smp_tls_unanswered_ms(s_ssl);
            if (waited >= SMP_RX_DEAD_MS) {
                ESP_LOGW("PING", "No answer for %lu s after a command: receive direction dead",
                         (unsigned long)(waited / 1000));
                content_len = NET_RX_DEAD;
            }
        }

        if (content_len > 0) {
            /* Every transmission of the block to the App Task (a relay
             * batches its answers, Phone 19b); PONGs stay here */
            int pongs = sub_forward_block(block, content_len);
#if CONFIG_IDF_TARGET_ESP32P4
            if (pongs && s_ping_sent_us) {
                s_ping_ms = (int32_t)((esp_timer_get_time() - s_ping_sent_us) / 1000);
                s_ping_sent_us = 0;
            }
#endif
            if (pongs && !first_pong_logged) {
                first_pong_logged = true;
                ESP_LOGI("PING", "First PONG received");
            }
        } else if (content_len == -2) {
            // Timeout - log every 30th
            if (loop_count % 30 == 0) {
                ESP_LOGD(TAG, "NET: timeout (loop %d)", loop_count);
            }
        } else {
            /* Session 48: Connection lost - request reconnect from App Task */
            ESP_LOGW(TAG, "NET: Connection lost (error %d), requesting reconnect...", content_len);
            /* Hand the connection to the App Task and sleep until it gives
             * a new one back (the App Task closes the old stream). */
            xEventGroupClearBits(s_owner, OWN_TO_NET);
            xEventGroupSetBits(s_owner, OWN_TO_APP);
            if (!net_wait_owned()) break;

            /* Reset PING state for fresh connection */
            first_pong_logged  = false;
#if CONFIG_IDF_TARGET_ESP32P4
            s_ping_sent_us     = 0;
            s_ping_ms          = -1;
#endif
            loop_count         = 0;

            /* Short read wait on the new connection */
            smp_tls_set_read_timeout(s_ssl, NET_READ_TIMEOUT_MS);

            ESP_LOGI(TAG, "NET: Reconnected, resuming SSL read loop");
            continue;
        }

        // === 2. COMMAND CHANNEL: Process App Task commands (T4c) ===
        size_t cmd_size = 0;
        void *cmd_item = xRingbufferReceive(app_to_net_buf, &cmd_size, 0);  // Non-blocking!

        while (cmd_item) {
            // Drain pending frames BEFORE every write to prevent ERR BLOCK
            drain_pending_frames(s_ssl, block, 10);

            if (cmd_size == sizeof(net_cmd_t)) {
                net_cmd_t *cmd = (net_cmd_t *)cmd_item;

                switch (cmd->cmd) {
                    case NET_CMD_SEND_ACK:
                        ESP_LOGI(TAG, "NET: Executing ACK command");
                        smp_send_ack(s_ssl, block, s_session_id,
                                     cmd->recipient_id, cmd->recipient_id_len,
                                     cmd->msg_id, cmd->msg_id_len,
                                     cmd->rcv_auth_secret);
                        sub_note_ack(cmd->recipient_id, cmd->recipient_id_len);
                        break;

                    case NET_CMD_SUBSCRIBE_ALL:
                        ESP_LOGI(TAG, "NET: Executing SUBSCRIBE_ALL command");
                        subscribe_all_contacts(s_ssl, block, s_session_id, false);
                        s_subscribe_all_pending = false;  // Bug #30: reset dedup guard
                        break;

                    case NET_CMD_SUBSCRIBE_RETRY:
                        subscribe_retry(s_ssl, block, s_session_id);
                        break;

                    case NET_CMD_ADD_CONTACT:
                        net_add_contact(block, cmd);
                        break;

                    case NET_CMD_SUBSCRIBE_CONTACT:
                        subscribe_contact(s_ssl, block, s_session_id, cmd->contact_idx);
                        break;

                }
            } else {
                ESP_LOGW(TAG, "NET: Invalid command size %d (expected %d)",
                         (int)cmd_size, (int)sizeof(net_cmd_t));
            }
            vRingbufferReturnItem(app_to_net_buf, cmd_item);

            // Check for more commands
            cmd_item = xRingbufferReceive(app_to_net_buf, &cmd_size, 0);
        }

        // === 3. PING KEEPALIVE (Phone 27c: only after an idle period) ===
        {
            // Nothing moved on the connection either way for the PING
            // interval: every command, frame and PONG starts it again.
            const uint32_t idle_ms = smp_tls_idle_ms(s_ssl);

            // The corrId is drawn first: without random bytes this round's
            // PING is skipped (no drain, no write; tried again next turn).
            uint8_t ping_corr[24];
            if (smp_ping_due(idle_ms, smp_tasks_ping_idle()) &&
                sg_entropy_fill(ping_corr, 24) == SG_ENTROPY_OK) {
                // Drain pending frames before PING write
                drain_pending_frames(s_ssl, block, 10);

                // SMP PING: [sigLen=0][corrIdLen=24][24B random corrId][entityIdLen=0]["PING"]
                // 1 + 1 + 24 + 1 + 4 = 31 bytes
                uint8_t ping_trans[31];
                int pp = 0;
                ping_trans[pp++] = 0;     // no signature
                ping_trans[pp++] = 24;    // corrId length = 0x18
                memcpy(&ping_trans[pp], ping_corr, 24);
                pp += 24;
                ping_trans[pp++] = 0;     // no entityId
                ping_trans[pp++] = 'P';
                ping_trans[pp++] = 'I';
                ping_trans[pp++] = 'N';
                ping_trans[pp++] = 'G';

                smp_write_command_block(s_ssl, block, ping_trans, pp);
                __atomic_add_fetch(&s_pings_sent, 1, __ATOMIC_RELAXED);
#if CONFIG_IDF_TARGET_ESP32P4
                s_ping_sent_us = esp_timer_get_time();
#endif

                ESP_LOGI("PING", "PING sent (idle %lu ms, unanswered %lu ms)", (unsigned long)idle_ms,
                         (unsigned long)smp_tls_unanswered_ms(s_ssl));
            }
        }
    }

out:
    ESP_LOGI(TAG, "Network task: stopped");
    heap_caps_free(block);
    /* deleted by smp_tasks_stop() (its stack came with the task) */
    xEventGroupSetBits(s_owner, NET_DONE);
    for (;;) vTaskSuspend(NULL);
}

// === App Task command helpers ===

// Helper: Send ACK via Ring Buffer to Network Task
static void app_send_ack(const uint8_t *recipient_id, int recipient_id_len,
                         const uint8_t *msg_id, int msg_id_len,
                         const uint8_t *rcv_auth_secret)
{
    if (recipient_id_len <= 0 || recipient_id_len > (int)sizeof(((net_cmd_t *)0)->recipient_id) ||
        msg_id_len <= 0 || msg_id_len > SMP_MSG_ID_MAX) {
        ESP_LOGE(TAG_APP, "APP: ACK not sent (id lengths %d/%d)", recipient_id_len, msg_id_len);
        return;
    }
    net_cmd_t cmd = {0};
    cmd.cmd = NET_CMD_SEND_ACK;
    memcpy(cmd.recipient_id, recipient_id, recipient_id_len);
    cmd.recipient_id_len = recipient_id_len;
    memcpy(cmd.msg_id, msg_id, msg_id_len);
    cmd.msg_id_len = msg_id_len;
    memcpy(cmd.rcv_auth_secret, rcv_auth_secret, 64);

    if (xRingbufferSend(app_to_net_buf, &cmd, sizeof(cmd), pdMS_TO_TICKS(1000)) != pdTRUE) {
        ESP_LOGE(TAG_APP, "APP: Failed to send ACK command to Network Task!");
    } else {
        ESP_LOGI(TAG_APP, "APP: ACK command queued for Network Task");
    }
}

/* Session 49 Bug #32: Restored app_request_subscribe_all().
 * Removing this in Session 48 broke multi-contact handshakes.
 * Boot-subscribe stays removed (smp_connect handles it).
 * SUB on already-subscribed queue is noop (Evgeny confirmed). */
static void app_request_subscribe_all(void)
{
    net_cmd_t cmd = {0};
    cmd.cmd = NET_CMD_SUBSCRIBE_ALL;

    if (xRingbufferSend(app_to_net_buf, &cmd, sizeof(cmd), pdMS_TO_TICKS(1000)) != pdTRUE) {
        ESP_LOGE(TAG_APP, "APP: Failed to send SUBSCRIBE command!");
    } else {
        ESP_LOGI(TAG_APP, "APP: SUBSCRIBE_ALL command queued");
    }
}

/* SUB of one contact's queue and reply queue, after its handshake */
static void app_request_subscribe_contact(int idx)
{
    net_cmd_t cmd = {0};
    cmd.cmd = NET_CMD_SUBSCRIBE_CONTACT;
    cmd.contact_idx = idx;
    if (xRingbufferSend(app_to_net_buf, &cmd, sizeof(cmd), pdMS_TO_TICKS(1000)) != pdTRUE) {
        ESP_LOGE(TAG_APP, "APP: Failed to send SUBSCRIBE_CONTACT command!");
    }
}

/* Phone 19b: the queues that got no answer, SUB again on their own */
static void app_request_subscribe_retry(void)
{
    net_cmd_t cmd = {0};
    cmd.cmd = NET_CMD_SUBSCRIBE_RETRY;
    if (xRingbufferSend(app_to_net_buf, &cmd, sizeof(cmd), pdMS_TO_TICKS(1000)) != pdTRUE) {
        ESP_LOGE(TAG_APP, "APP: Failed to send SUBSCRIBE_RETRY command!");
    }
}

// Request new contact creation via Network Task
int smp_request_add_contact(const char *name)
{
    if (!name || !name[0]) {
        ESP_LOGE(TAG_APP, "APP: add_contact: empty name");
        return -1;
    }

    int free_count = 0;
    for (int i = 0; i < MAX_CONTACTS; i++) {
        if (!contacts_db.contacts[i].active) free_count++;
    }
    if (free_count == 0) {
        ESP_LOGE(TAG_APP, "APP: All %d contact slots full!", MAX_CONTACTS);
        return -1;
    }

    net_cmd_t cmd = {0};
    cmd.cmd = NET_CMD_ADD_CONTACT;
    cmd.add_mode = NET_ADD_INVITE;
    strncpy(cmd.contact_name, name, sizeof(cmd.contact_name) - 1);
    /* our name for the link data (NVS: read here, not on the Network Task) */
    storage_get_display_name(cmd.profile_name, sizeof(cmd.profile_name));

    if (!app_to_net_buf) {
        ESP_LOGE(TAG_APP, "APP: Task infrastructure not ready - cannot add contact yet");
        return -1;
    }

    if (xRingbufferSend(app_to_net_buf, &cmd, sizeof(cmd), pdMS_TO_TICKS(2000)) != pdTRUE) {
        ESP_LOGE(TAG_APP, "APP: Failed to send ADD_CONTACT command!");
        return -1;
    }

    s_invite_queued++;
    ESP_LOGI(TAG_APP, "APP: ADD_CONTACT queued (%d slots free)", free_count);
    return 0;
}

/* Session 48: Pending contact abort (back from Connect without scan) */

int smp_get_pending_contact_slot(void)
{
    int slot = s_handshake_contact_idx;
    if (slot < 0 || slot >= MAX_CONTACTS) return -1;
    if (is_42d_done(slot)) return -1;
    if ((s_scanned_notified[slot / 8] >> (slot % 8)) & 1) return -1;
    return slot;
}

void smp_abort_pending_contact(void)
{
    int slot = smp_get_pending_contact_slot();
    if (slot < 0) {
        if (s_invite_queued > 0) {
            /* still being made: dropped once it exists (net_add_contact) */
            s_invite_abort = true;
            ESP_LOGI(TAG_APP, "APP: the invitation being made will be dropped");
            return;
        }
        ESP_LOGI(TAG_APP, "APP: No pending contact to abort");
        return;
    }
    ESP_LOGI(TAG_APP, "APP: Aborting pending contact [%d]", slot);

    /* Deactivate in memory immediately so contacts list refresh
     * (triggered by go_back) never shows the dead contact. */
    contacts_db.contacts[slot].active = false;
    if (contacts_db.num_contacts > 0) contacts_db.num_contacts--;

    /* NVS cleanup deferred to App Task (Internal SRAM stack required) */
    s_pending_delete_slot = slot;
    s_handshake_contact_idx = -1;
}

// ============== UI Notification Helpers ==============

void smp_notify_ui_message(const char *text, bool is_outgoing, uint32_t msg_seq, int contact_idx)
{
    if (!core_events_on() || !text) return;
    sg_event_t evt = {0};
    evt.type = SG_EVT_MESSAGE;
    evt.is_outgoing = is_outgoing;
    evt.msg_seq = msg_seq;
    evt.contact_idx = contact_idx;
    evt.status = is_outgoing ? MSG_STATUS_SENDING : MSG_STATUS_DELIVERED;
    /* Phone 27: the event carries at most 255 bytes; a longer text is cut
     * visibly (at a character, with an ellipsis): the whole text is in the
     * history */
    size_t n = strlen(text);
    if (n < sizeof(evt.text)) {
        memcpy(evt.text, text, n + 1);
    } else {
        size_t k = sizeof(evt.text) - 4;
        while (k && ((uint8_t)text[k] & 0xC0) == 0x80) k--;
        memcpy(evt.text, text, k);
        memcpy(evt.text + k, "\xE2\x80\xA6", 4);
    }
    core_emit(&evt);
}

void smp_notify_ui_contact(const char *name)
{
    if (!core_events_on() || !name) return;
    sg_event_t evt = {0};
    evt.type = SG_EVT_SET_CONTACT;
    strncpy(evt.text, name, sizeof(evt.text) - 1);
    core_emit(&evt);
}

void smp_notify_ui_delivery_status(uint32_t msg_seq, msg_delivery_status_t status,
                                   int contact_idx)
{
    if (!core_events_on()) return;
    sg_event_t evt = {0};
    evt.type = SG_EVT_DELIVERY_STATUS;
    evt.msg_seq = msg_seq;
    evt.status = status;
    evt.contact_idx = contact_idx;  /* Phone 19b: whose message (diagnostics) */
    core_emit(&evt);
}

// Show QR code on connect screen
void smp_notify_ui_show_qr(const char *invite_link)
{
    if (!core_events_on() || !invite_link) return;
    sg_event_t evt = {0};
    evt.type = SG_EVT_SHOW_QR;
    int len = strlen(invite_link);
    if (len >= (int)sizeof(evt.text)) {
        ESP_LOGW("QR", "Invite link truncated: %d > %d", len, (int)sizeof(evt.text) - 1);  // log-ok: lengths only
        len = sizeof(evt.text) - 1;
    }
    memcpy(evt.text, invite_link, len);
    evt.text[len] = '\0';
    core_emit(&evt);
}

void smp_relay_set_state(smp_relay_state_t st, uint32_t retry_in_ms)
{
    s_relay_retry_at_us = esp_timer_get_time() + (int64_t)retry_in_ms * 1000;
    s_relay_state = st;
}

smp_relay_state_t smp_relay_get_state(uint32_t *retry_in_s)
{
    smp_relay_state_t st = s_relay_state;
    if (retry_in_s) {
        int64_t left = s_relay_retry_at_us - esp_timer_get_time();
        *retry_in_s = (st == SMP_RELAY_WAITING && left > 0)
                    ? (uint32_t)((left + 999999) / 1000000) : 0;
    }
    return st;
}

const char *smp_relay_status_text(char *buf, size_t cap)
{
    uint32_t s = 0;
    switch (smp_relay_get_state(&s)) {
    case SMP_RELAY_ONLINE:     return NULL;
    case SMP_RELAY_CONNECTING: snprintf(buf, cap, "Connecting..."); break;
    case SMP_RELAY_WAITING:    snprintf(buf, cap, "Offline, retry %lu:%02lu",
                                        (unsigned long)(s / 60), (unsigned long)(s % 60)); break;
    case SMP_RELAY_NOT_READY:  snprintf(buf, cap, "Tor not ready"); break;
    }
    return buf;
}

bool smp_relay_transport_not_ready(void)
{
    return s_relay_state == SMP_RELAY_NOT_READY;
}

sg_relay_link_t smp_relay_link(void)
{
    switch (s_relay_state) {
    case SMP_RELAY_ONLINE:     return SG_RELAY_LINK_ONLINE;
    case SMP_RELAY_CONNECTING: return SG_RELAY_LINK_TRYING;
    case SMP_RELAY_WAITING:    return SG_RELAY_LINK_WAITING;
    case SMP_RELAY_NOT_READY:  break;
    }
    /* the relay waits for the transport: why */
    sg_transport_status_t st;
    if (sg_core_transport_ready(&st)) return SG_RELAY_LINK_TRYING;     /* the next attempt within 1 s */
    switch (st.state) {
    case SG_TRANSPORT_STATE_STARTING:
    case SG_TRANSPORT_STATE_WAITING_TIME:
    case SG_TRANSPORT_STATE_READY:
        return SG_RELAY_LINK_TRYING;
    case SG_TRANSPORT_STATE_WAITING_NETWORK:
        return SG_RELAY_LINK_WAITING;
    case SG_TRANSPORT_STATE_OFF:
    case SG_TRANSPORT_STATE_FAILED:
    default:
        return SG_RELAY_LINK_BLOCKED;
    }
}

/* sg_entropy_fatal(): the UI hears of it on the failing task, right
 * before the system stops (the handler copies events and returns). */
void smp_notify_entropy_failed(void)
{
    sg_event_handler_t h = s_evt_handler;
    if (!h) return;
    sg_event_t evt = {0};
    evt.type = SG_EVT_ENTROPY_FAILED;
    h(&evt, s_evt_ctx);
}

void smp_notify_ui_status(const char *status_text)
{
    if (!core_events_on() || !status_text) return;
    sg_event_t evt = {0};
    evt.type = SG_EVT_UPDATE_STATUS;
    strncpy(evt.text, status_text, sizeof(evt.text) - 1);
    core_emit(&evt);
}

void smp_contact_problem(int idx, uint8_t flag, const struct smp_err_s *err)
{
    if (idx < 0 || idx >= MAX_CONTACTS || !contacts_db.contacts[idx].active) return;
    if (contact_hs_flags(idx) & flag) return;          /* told already */
    contact_hs_add_flags(idx, flag);                   /* saved by the next flush */

    const char *what;
    switch (flag) {
    case CONTACT_HS_PEER_GONE: what = "deleted the chat"; break;
    case CONTACT_HS_CQ_GONE:   what = "address deleted on the relay"; break;
    case CONTACT_HS_RQ_GONE:   what = "queue deleted on the relay"; break;
    case CONTACT_HS_BLOCKED:   what = (err && err->blocked_spam)
                                      ? "blocked by the relay (spam)"
                                      : "blocked by the relay"; break;
    default:                   what = "not reachable"; break;
    }
    if (flag == CONTACT_HS_BLOCKED && err && err->has_ttl)
        ESP_LOGW(TAG_APP, "APP: contact [%d] %s for %lld s", idx, what, (long long)err->ttl_s);
    else
        ESP_LOGW(TAG_APP, "APP: contact [%d] %s", idx, what);

    char text[96];
    snprintf(text, sizeof(text), "%.31s: %s", contacts_db.contacts[idx].name, what);
    smp_notify_ui_status(text);
}

// Switch chat view to a different contact (thread-safe)
void smp_notify_ui_switch_contact(int contact_idx, const char *name)
{
    if (!core_events_on()) return;
    sg_event_t evt = {0};
    evt.type = SG_EVT_SWITCH_CONTACT;
    evt.contact_idx = contact_idx;
    if (name) strncpy(evt.text, name, sizeof(evt.text) - 1);
    core_emit(&evt);
}

// Session 47 2d: Someone scanned our QR code (first reply queue MSG)
void smp_notify_ui_connect_scanned(int contact_idx)
{
    if (!core_events_on()) return;
    sg_event_t evt = {0};
    evt.type = SG_EVT_CONNECT_SCANNED;
    evt.contact_idx = contact_idx;
    core_emit(&evt);

    // TIMING: Messpunkt 1 - Event gefeuert
    int64_t t1 = esp_timer_get_time();
    ESP_LOGI("TIMING", "[1] CONNECT_SCANNED fired at %" PRId64 " us (contact [%d])", t1, contact_idx);
}

// Session 47 2d: Peer display name received during handshake
void smp_notify_ui_connect_name(int contact_idx, const char *name)
{
    if (!core_events_on() || !name) return;
    sg_event_t evt = {0};
    evt.type = SG_EVT_CONNECT_NAME;
    evt.contact_idx = contact_idx;
    strncpy(evt.text, name, sizeof(evt.text) - 1);
    core_emit(&evt);
    ESP_LOGI("CONNECT", "SG_EVT_CONNECT_NAME fired for contact [%d]", contact_idx);
}

// Session 47 2d: Contact handshake fully complete
void smp_notify_ui_connect_done(int contact_idx)
{
    if (!core_events_on()) return;
    sg_event_t evt = {0};
    evt.type = SG_EVT_CONNECT_DONE;
    evt.contact_idx = contact_idx;
    core_emit(&evt);
    ESP_LOGI("CONNECT", "SG_EVT_CONNECT_DONE fired for contact [%d]", contact_idx);
}

// ============== Message ID Mapping for Receipts ==============

void smp_register_msg_mapping(int contact, uint32_t ui_seq, uint64_t protocol_msg_id)
{
    int slot = -1;
    for (int i = 0; i < MAX_MSG_MAPPINGS; i++) {
        if (!msg_mappings[i].active) {
            slot = i;
            break;
        }
    }
    if (slot < 0) {
        /* full: the entries are overwritten in turn, the oldest first */
        slot = s_msg_mapping_next;
        ESP_LOGW("MAP", "Mapping table full, overwrote slot %d", slot);
    }
    s_msg_mapping_next = (slot + 1) % MAX_MSG_MAPPINGS;
    msg_mappings[slot].ui_seq = ui_seq;
    msg_mappings[slot].msg_id = protocol_msg_id;
    msg_mappings[slot].contact = (int16_t)contact;
    msg_mappings[slot].active = true;
    ESP_LOGI("MAP", "Registered seq=%lu -> contact [%d] msg_id=%llu",
             (unsigned long)ui_seq, contact, (unsigned long long)protocol_msg_id);
}

// Internal: lookup seq by contact and msg_id (for receipt matching, one-shot)
static uint32_t find_seq_by_msg_id(int contact, uint64_t protocol_msg_id)
{
    for (int i = 0; i < MAX_MSG_MAPPINGS; i++) {
        if (msg_mappings[i].active && msg_mappings[i].contact == contact &&
            msg_mappings[i].msg_id == protocol_msg_id) {
            uint32_t seq = msg_mappings[i].ui_seq;
            msg_mappings[i].active = false;  // One-shot: free after match
            return seq;
        }
    }
    return 0;  // Not found
}

void smp_notify_receipt_received(int contact, uint64_t protocol_msg_id)
{
    uint32_t seq = find_seq_by_msg_id(contact, protocol_msg_id);
    if (seq > 0) {
        ESP_LOGI("RCPT", "vv Receipt matched! contact [%d] msg_id=%llu -> seq=%lu", contact,
                 (unsigned long long)protocol_msg_id, (unsigned long)seq);
        smp_notify_ui_delivery_status(seq, MSG_STATUS_DELIVERED, contact);
    } else {
        ESP_LOGW("RCPT", "Receipt for unknown msg_id=%llu of contact [%d] (no mapping)",
                 (unsigned long long)protocol_msg_id, contact);
    }
}

// ============== Active Contact Management ==============

void smp_set_active_contact(int idx)
{
    if (idx >= 0 && idx < MAX_CONTACTS && contacts_db.contacts[idx].active) {
        s_active_contact_idx = idx;
        /* UI task: no ratchet or handshake switch here. The App Task
         * selects them for each operation (peer_prepare_for_contact, the
         * receive paths); a switch from here could land between that
         * selection and the encryption of a message being sent. */
        ESP_LOGI(TAG, "Active contact set to [%d]", idx);
        // Notify UI to switch chat filter
        smp_notify_ui_switch_contact(idx, contacts_db.contacts[idx].name);
    } else {
        ESP_LOGW(TAG, "Invalid contact index %d (max=%d), keeping [%d]",
                 idx, MAX_CONTACTS, s_active_contact_idx);
    }
}

int smp_get_active_contact(void)
{
    return s_active_contact_idx;
}

/* The App Task waits up to a second for a frame before it looks at its
 * deferred work. A one-byte item wakes it at once (it is no frame: real
 * frames have at least 6 bytes, the loop drops it). */
#define APP_WAKE_MARK 0xA5
static void app_wake(void)
{
    static const uint8_t mark = APP_WAKE_MARK;
    if (net_to_app_buf) xRingbufferSend(net_to_app_buf, &mark, 1, 0);
}

void smp_app_wake(void) { app_wake(); }

/* "Delete from this chat": the messages to mark removed, for the App Task */
#define HIDE_QUEUE 8
static struct {
    int slot;
    char id[HISTORY_MSG_ID_MAX];
} s_remove_q[HIDE_QUEUE];
static int s_remove_n;
static portMUX_TYPE s_remove_lock = portMUX_INITIALIZER_UNLOCKED;

bool smp_request_history_remove(int slot, const char *msg_id)
{
    if (slot < 0 || slot >= 128 || !msg_id || !msg_id[0] || strlen(msg_id) >= HISTORY_MSG_ID_MAX) return false;
    bool ok = false;
    portENTER_CRITICAL(&s_remove_lock);
    if (s_remove_n < HIDE_QUEUE) {
        s_remove_q[s_remove_n].slot = slot;
        memcpy(s_remove_q[s_remove_n].id, msg_id, strlen(msg_id) + 1);
        s_remove_n++;
        ok = true;
    }
    portEXIT_CRITICAL(&s_remove_lock);
    if (ok) app_wake();
    return ok;
}

static bool apply_remove(history_message_t *m, void *ctx)
{
    (void)ctx;
    if (m->flags & HISTORY_FLAG_REMOVED) return false;
    sodium_memzero(m->text, sizeof(m->text));
    m->text_len = 0;
    sodium_memzero(m->reactions, sizeof(m->reactions));
    m->flags = (uint8_t)(m->flags | HISTORY_FLAG_REMOVED);
    return true;
}

/* on the App Task: the queued removals, oldest first */
static void history_remove_queued(void)
{
    for (;;) {
        int slot = -1;
        char id[HISTORY_MSG_ID_MAX];
        portENTER_CRITICAL(&s_remove_lock);
        if (s_remove_n > 0) {
            slot = s_remove_q[0].slot;
            memcpy(id, s_remove_q[0].id, sizeof(id));
            s_remove_n--;
            memmove(&s_remove_q[0], &s_remove_q[1], (size_t)s_remove_n * sizeof(s_remove_q[0]));
            memset(&s_remove_q[s_remove_n], 0, sizeof(s_remove_q[0]));
        }
        portEXIT_CRITICAL(&s_remove_lock);
        if (slot < 0) return;
        esp_err_t err = smp_history_update_by_id((uint8_t)slot, id, apply_remove, NULL);
        sodium_memzero(id, sizeof(id));
        if (err == ESP_OK) ESP_LOGI(TAG_APP, "a message of contact [%d] removed from the chat", slot);
        else ESP_LOGW(TAG_APP, "removing a message of contact [%d]: %s", slot, esp_err_to_name(err));
    }
}

// Request history load from App Task (called from UI context)
void smp_request_load_history(int slot)
{
    if (slot >= 0 && slot < 128) {
        s_history_load_pending = slot;
        ESP_LOGD("HISTORY", "Load requested for slot %d", slot);
        app_wake();
    }
}

/* Phone 19u: the batch (HISTORY_MAX_LOAD messages) only until the UI has
 * read it: the UI sets the count to 0 when it is done with it, and only
 * this task (the batch's writer) sets it above 0 again, after it took the
 * batch; so with the count at 0 nobody reads it, and it goes, zeroed. */
static void history_batch_trim(void)
{
    if (!smp_history_batch || s_history_load_pending >= 0 ||
        __atomic_load_n(&smp_history_batch_count, __ATOMIC_ACQUIRE) != 0)
        return;
    sodium_memzero(smp_history_batch, HISTORY_MAX_LOAD * sizeof(history_message_t));
    heap_caps_free(smp_history_batch);
    smp_history_batch = NULL;
}

/* The recent history of slot into the shared batch, SG_EVT_HISTORY_BATCH
 * to the UI. read: the UI shows it (its request), its messages are read */
static void history_load(int slot, bool read)
{
    if (!smp_history_batch) {
        smp_history_batch = heap_caps_malloc(
            HISTORY_MAX_LOAD * sizeof(history_message_t), MALLOC_CAP_SPIRAM);
    }

    if (smp_history_batch) {
        int loaded = 0;
        esp_err_t err = smp_history_load_recent(
            (uint8_t)slot, smp_history_batch, HISTORY_MAX_LOAD, &loaded);
        for (int i = 0; err == ESP_OK && i < loaded; i++) {
            if (s_display_marks) chat_rx_display_text(&smp_history_batch[i]);
            else chat_rx_reactions_emoji(&smp_history_batch[i]);
        }

        sg_event_t evt = {0};
        evt.type = SG_EVT_HISTORY_BATCH;
        evt.contact_idx = slot;

        if (err == ESP_OK && loaded > 0) {
            smp_history_batch_count = loaded;
            smp_history_batch_slot = slot;
            if (read) {
                smp_history_mark_read((uint8_t)slot);
                /* Phone 18s: read now, the timers of its disappearing
                 * messages start (as simplex-chat's APIChatRead) */
                timed_read(slot, sg_wall_now());
            }
            ESP_LOGI(TAG_APP, "History: %d messages loaded for slot %d", loaded, slot);
        } else {
            smp_history_batch_count = 0;
            smp_history_batch_slot = -1;
            ESP_LOGD(TAG_APP, "History: no messages for slot %d", slot);
        }
        core_emit(&evt);
    } else {
        ESP_LOGE(TAG_APP, "History: PSRAM alloc failed for batch buffer");
    }
}

bool smp_history_show_new(int slot)
{
    /* the open chat shows what came in at once, before the receipt goes
     * out (that may take a reconnection to the contact's relay). Not
     * marked read here: the chat asks for its history itself, as it was
     * told of the message */
    if (!s_history_live || slot < 0 || slot != smp_get_active_contact()) return false;
    history_load(slot, false);
    return true;
}

// App logic runs on Main Task (64KB Internal SRAM stack)
// Required because NVS writes crash with PSRAM stack (SPI Flash disables cache)

// --- smp_app_run helpers (static, defined before smp_app_run) ---

static void app_init_run(uint8_t **local_block_out)
{
    ESP_LOGI(TAG_APP, "App logic running on main task, core %d", xPortGetCoreID());
    log_heap("app_run");

    invite_init();   /* invitation and join state, in PSRAM */
    chat_rx_init();
    outbox_set_ops(&s_outbox_ops);
    outbox_load();   /* Phone 18t: messages that wait for their contact's relay */
#if CONFIG_SIMPLEGO_FILES
    sg_outfile_load();   /* Phone 18f: files that wait to be sent */
#endif
    esp_err_t hist_ret = smp_history_init();
    if (hist_ret != ESP_OK)
        ESP_LOGW(TAG_APP, "History init failed -- SD not available?");
    /* read before the UI was built (sg_chat_summaries_load): no second
     * read, no event that would rebuild the chat list */
    if (hist_ret == ESP_OK && !smp_history_summaries_read() &&
        smp_history_summaries_reload() && core_events_on()) {
        sg_event_t evt = {0};
        evt.type = SG_EVT_CHATS_CHANGED;
        core_emit(&evt);
    }

    *local_block_out = (uint8_t *)heap_caps_malloc(SMP_BLOCK_SIZE + 2, MALLOC_CAP_SPIRAM);
    if (!*local_block_out) {
        ESP_LOGE(TAG_APP, "Failed to allocate parse buffer in PSRAM!");
        return;
    }

    ESP_LOGI(TAG_APP, "App logic: parse loop starting...");

    // Handshake state per contact from NVS (Bug #30 marked every contact
    // done at boot, so a handshake interrupted by a reset never finished).
    contact_hs_init();

    /* Session 48: Removed redundant re-subscribe. smp_connect() already
     * subscribed all queues on the same SSL socket that Network Task
     * now reads from. SUB on an already-subscribed queue is a noop
     * (confirmed by Evgeny). Saves ~5 seconds of boot time. */

    ESP_LOGI(TAG_APP, "APP: Boot complete, entering main loop");

    /* Session 49: Initialize rotation module (restores in-progress rotation from NVS) */
    rotation_init();
}

/* ================================================================
 * Session 48: Auto-Reconnect (runs on App Task, Internal SRAM stack)
 *
 * Called from app_process_deferred_work() while the Network Task has
 * handed over the connection (OWN_TO_APP). Does full TCP + TLS + SMP
 * handshake + subscribe. Updates s_ssl, s_session_id for the Network Task
 * to resume.
 * ================================================================ */

static int app_do_reconnect(void)
{
    ESP_LOGW(TAG_APP, "=== RECONNECT: Starting ===");

    /* Close the old connection (the server may already have reset it) */
    smp_server_disconnect(&s_main);
    s_ssl = NULL;

    /* The relay is authenticated against the keyHash stored with the home
     * relay (set on the first start and by rotation), else the one in the
     * server list. No keyHash, no connection. */
    uint8_t key_hash[32] = {0};
    const char *host = home_relay.host;
    int port = home_relay.port;
    if (smp_servers_test_relay_set()) {
        /* Test builds: back to the test relay the boot connected to. */
        smp_server_t *t = smp_servers_get_active();
        host = t->host;
        port = t->port;
        memcpy(key_hash, t->key_hash, 32);
    } else if (!sodium_is_zero(home_relay.key_hash, 32)) {
        memcpy(key_hash, home_relay.key_hash, 32);
    } else {
        smp_server_t *srv = smp_servers_find_by_host(home_relay.host);
        if (srv) memcpy(key_hash, srv->key_hash, 32);
    }

    ESP_LOGI(TAG_APP, "RECONNECT...");
    uint8_t *hblock = heap_caps_malloc(SMP_BLOCK_SIZE, MALLOC_CAP_SPIRAM);
    if (!hblock) {
        ESP_LOGE(TAG_APP, "RECONNECT: block alloc failed");
        return SMP_CONN_ERR_IO;
    }
    int rc = smp_server_connect(host, port, key_hash, SG_PURPOSE_MAIN, -1, hblock, &s_main);
    heap_caps_free(hblock);
    if (rc != SMP_CONN_OK) {
        ESP_LOGE(TAG_APP, "RECONNECT: %s", smp_conn_strerror(rc));
        return rc;
    }

    /* Update globals for Network Task */
    memcpy(s_session_id, s_main.session_id, 32);
    s_ssl = s_main.tls;

    /* Re-subscribe all contacts: a new connection, every queue gets its SUB */
    sub_clear_pending();
    {
        uint8_t *sblock = heap_caps_malloc(SMP_BLOCK_SIZE, MALLOC_CAP_SPIRAM);
        if (sblock) {
            subscribe_all_contacts(s_ssl, sblock, s_session_id, true);
            heap_caps_free(sblock);
        } else {
            ESP_LOGE(TAG_APP, "RECONNECT: subscribe block alloc failed");
        }
    }

    ESP_LOGI(TAG_APP, "=== RECONNECT: Success (SMP v%u) ===", s_main.version);
    return SMP_CONN_OK;
}

/* ================================================================
 * Session 49: Queue Rotation - Second TLS Connection
 *
 * Establishes a second SMP connection to the target server for
 * NEW/KEY commands during queue rotation. The first (main) connection
 * stays active for receiving messages and sending QADD/QUSE/QTEST.
 *
 * Pattern mirrors app_do_reconnect() but targets a different server.
 * ================================================================ */

static void app_rotation_disconnect(void)
{
    smp_server_disconnect(&s_rot);
    s_rot_connected = false;
    sodium_memzero(s_rot_session_id, 32);
    ESP_LOGI(TAG_APP, "[ROT] Second TLS connection closed");
}

/* A rotation connection that answered nothing for SMP_RX_DEAD_MS after a
 * command is lost: closed, the next step connects again. */
static void app_rotation_check_alive(void)
{
    if (s_rot_connected && s_rot.tls && smp_tls_unanswered_ms(s_rot.tls) >= SMP_RX_DEAD_MS) {
        ESP_LOGW(TAG_APP, "[ROT] no answer for %lu s after a command: connection lost",
                 (unsigned long)(smp_tls_unanswered_ms(s_rot.tls) / 1000));
        app_rotation_disconnect();
    }
}

static bool app_rotation_connect(void)
{
    const rotation_context_t *ctx = rotation_get_context();
    if (!ctx || ctx->state != ROT_GLOBAL_ACTIVE) return false;

    ESP_LOGI(TAG_APP, "[ROT] Connecting to target server...");

    /* Close a previous rotation connection if any */
    app_rotation_disconnect();

    uint8_t *hblock = heap_caps_malloc(SMP_BLOCK_SIZE, MALLOC_CAP_SPIRAM);
    if (!hblock) {
        ESP_LOGE(TAG_APP, "[ROT] block alloc failed");
        return false;
    }
    /* Authenticated against the target server's keyHash from the server
     * list (smp_rotation.c); an all-zero keyHash is refused. */
    int rc = smp_server_connect(ctx->target_host, ctx->target_port,
                                ctx->target_key_hash, SG_PURPOSE_ROTATION, -1,
                                hblock, &s_rot);
    heap_caps_free(hblock);
    if (rc != SMP_CONN_OK) {
        ESP_LOGE(TAG_APP, "[ROT] %s", smp_conn_strerror(rc));
        smp_notify_ui_status(smp_conn_ui_text(rc));
        return false;
    }

    memcpy(s_rot_session_id, s_rot.session_id, 32);
    s_rot_connected = true;
    return true;
}

/**
 * Send NEW command on second (rotation) TLS connection.
 * Parses IDS response and fills rotation data.
 *
 * @param contact_idx  Contact slot
 * @param is_rq        true = Reply Queue, false = Main Queue
 * @return true on success
 */
static bool app_rotation_send_new(int contact_idx, bool is_rq)
{
    if (!s_rot_connected || !s_rot.tls) return false;

    const rotation_contact_data_t *rd = rotation_get_contact_data(contact_idx);
    if (!rd) return false;

    /* Select correct keypair based on main/RQ */
    const uint8_t *auth_public = is_rq ? rd->rq_new_rcv_auth_public : rd->new_rcv_auth_public;
    const uint8_t *auth_private = is_rq ? rd->rq_new_rcv_auth_private : rd->new_rcv_auth_private;
    const uint8_t *dh_public = is_rq ? rd->rq_new_rcv_dh_public : rd->new_rcv_dh_public;

    ESP_LOGI(TAG_APP, "[ROT][%d] Sending NEW for %s queue...",
             contact_idx, is_rq ? "Reply" : "Main");

    /* NEW at the negotiated version (smp_cmd.c). The new reply queue is
     * sender-securable (mode M): the contact secures it with SKEY (agent
     * 8). The main queue replaces our contact queue, nobody sends to it. */
    uint8_t corr[SMP_CORR_ID_LEN];
    if (sg_entropy_fill(corr, sizeof(corr)) != SG_ENTROPY_OK) {
        ESP_LOGE(TAG_APP, "[ROT][%d] no random bytes: NEW aborted", contact_idx);
        return false;
    }
    uint8_t trans_body[256];
    int body_len = smp_cmd_new_body(trans_body, sizeof(trans_body), corr,
                                    auth_public, dh_public, s_rot.version, is_rq);
    if (body_len < 0) return false;

    /* Sign: sessionId + body */
    uint8_t to_sign[1 + 32 + 256];
    int sp = 0;
    to_sign[sp++] = 32;
    memcpy(&to_sign[sp], s_rot_session_id, 32);
    sp += 32;
    memcpy(&to_sign[sp], trans_body, body_len);
    sp += body_len;

    uint8_t signature[64];
    crypto_sign_detached(signature, NULL, to_sign, sp, auth_private);

    /* Build transmission: sigLen + sig + body
     * The sessionId is signed but not put on the wire.
     * This matches the KEY command format in network_task. */
    uint8_t transmission[256];
    int tp = 0;
    transmission[tp++] = 64;
    memcpy(&transmission[tp], signature, 64);
    tp += 64;
    memcpy(&transmission[tp], trans_body, body_len);
    tp += body_len;

    /* Send on second connection */
    uint8_t *block = heap_caps_malloc(SMP_BLOCK_SIZE, MALLOC_CAP_SPIRAM);
    if (!block) return false;

    int ret = smp_write_command_block(s_rot.tls, block, transmission, tp);
    if (ret != 0) {
        ESP_LOGE(TAG_APP, "[ROT][%d] NEW send failed!", contact_idx);
        heap_caps_free(block);
        return false;
    }

    /* Parse IDS response */
    int content_len = smp_read_block(s_rot.tls, block, 10000);
    if (content_len < 10) {
        ESP_LOGE(TAG_APP, "[ROT][%d] No IDS response (len=%d)", contact_idx, content_len);
        heap_caps_free(block);
        return false;
    }

    const uint8_t *cmd;
    int cmd_len;
    smp_ids_t ids;
    if (smp_response_command(block + 2, content_len, &cmd, &cmd_len) != 0 ||
        smp_cmd_parse_ids(cmd, cmd_len, s_rot.version, &ids) != 0) {
        ESP_LOGE(TAG_APP, "[ROT][%d] Expected IDS", contact_idx);
        heap_caps_free(block);
        return false;
    }
    const uint8_t *rcv_id = ids.rcv_id, *snd_id = ids.snd_id;
    uint8_t rcv_id_len = ids.rcv_id_len, snd_id_len = ids.snd_id_len;
    const uint8_t *srv_dh_public = ids.srv_dh_public;

    heap_caps_free(block);

    /* Complete queue creation in rotation state machine */
    bool ok;
    if (is_rq) {
        ok = rotation_complete_rq_creation(contact_idx,
                rcv_id, rcv_id_len, snd_id, snd_id_len, srv_dh_public);
    } else {
        ok = rotation_complete_queue_creation(contact_idx,
                rcv_id, rcv_id_len, snd_id, snd_id_len, srv_dh_public);
    }

    if (ok) {
        ESP_LOGI(TAG_APP, "[ROT][%d] %s queue IDS parsed: rcvId=%02x%02x sndId=%02x%02x",
                 contact_idx, is_rq ? "RQ" : "Main",
                 rcv_id[0], rcv_id[1], snd_id[0], snd_id[1]);
    }
    return ok;
}

/**
 * Phase 2: Send KEY command on new queue via second TLS connection.
 * Registers the peer's sender key (from QKEY response) on our new queue,
 * so the peer can authenticate their SEND commands after switching.
 *
 * KEY body: corrId rcvId "KEY " senderKey, signed with the queue's
 * recipient key. Uses:
 * - s_rot.tls (second TLS connection to target server)
 * - s_rot_session_id (session from second TLS handshake)
 * - new queue's rcv_id and rcv_auth_private (from rotation_contact_data_t)
 */
static bool app_rotation_send_key(int contact_idx)
{
    if (!s_rot.tls || !s_rot_connected) {
        ESP_LOGE(TAG_APP, "[ROT][%d] KEY: second TLS not connected!", contact_idx);
        return false;
    }

    const rotation_contact_data_t *rd = rotation_get_contact_data(contact_idx);
    if (!rd || !rd->has_peer_sender_key) {
        ESP_LOGE(TAG_APP, "[ROT][%d] KEY: no peer sender key!", contact_idx);
        return false;
    }

    ESP_LOGI(TAG_APP, "[ROT][%d] Sending KEY on new queue (rcvId=%02x%02x...)...",
             contact_idx, rd->new_rcv_id[0], rd->new_rcv_id[1]);

    /* Build KEY command body: corrId + entityId(rcvId) + "KEY " + [len]senderKey */
    uint8_t body[128];
    int bp = 0;

    /* corrId = 24 random bytes */
    body[bp++] = 24;
    uint8_t corr[24];
    if (sg_entropy_fill(corr, 24) != SG_ENTROPY_OK) {
        ESP_LOGE(TAG_APP, "[ROT][%d] KEY: no random bytes, aborted", contact_idx);
        return false;
    }
    memcpy(&body[bp], corr, 24);
    bp += 24;

    /* entityId = new queue rcvId */
    body[bp++] = (uint8_t)rd->new_rcv_id_len;
    memcpy(&body[bp], rd->new_rcv_id, rd->new_rcv_id_len);
    bp += rd->new_rcv_id_len;

    /* Command: "KEY " */
    body[bp++] = 'K';
    body[bp++] = 'E';
    body[bp++] = 'Y';
    body[bp++] = ' ';

    /* senderKey = length-prefixed SPKI (44 bytes) */
    body[bp++] = 44;
    memcpy(&body[bp], rd->peer_sender_key, 44);
    bp += 44;

    /* Sign: [sessIdLen=32][sessionId] + body (signed, not sent) */
    uint8_t to_sign[1 + 32 + 128];
    int sp = 0;
    to_sign[sp++] = 32;
    memcpy(&to_sign[sp], s_rot_session_id, 32);
    sp += 32;
    memcpy(&to_sign[sp], body, bp);
    sp += bp;

    uint8_t signature[64];
    crypto_sign_detached(signature, NULL, to_sign, sp, rd->new_rcv_auth_private);

    /* Build transmission: sigLen + sig + body (the sessionId is signed, not sent) */
    uint8_t transmission[256];
    int tp = 0;
    transmission[tp++] = 64;
    memcpy(&transmission[tp], signature, 64);
    tp += 64;
    memcpy(&transmission[tp], body, bp);
    tp += bp;

    /* Send on second TLS connection */
    uint8_t *block = heap_caps_malloc(SMP_BLOCK_SIZE, MALLOC_CAP_SPIRAM);
    if (!block) return false;

    int ret = smp_write_command_block(s_rot.tls, block, transmission, tp);
    if (ret != 0) {
        ESP_LOGE(TAG_APP, "[ROT][%d] KEY send failed!", contact_idx);
        heap_caps_free(block);
        return false;
    }

    /* Wait for OK response */
    int content_len = smp_read_block(s_rot.tls, block, 5000);
    if (content_len < 5) {
        ESP_LOGE(TAG_APP, "[ROT][%d] KEY: no response (len=%d)", contact_idx, content_len);
        heap_caps_free(block);
        return false;
    }

    uint8_t *resp = block + 2;
    int p = 0;
    p++;       // txCount
    p += 2;    // skip
    int authLen = resp[p++]; p += authLen;
    int corrLen = resp[p++]; p += corrLen;
    int entLen  = resp[p++]; p += entLen;

    bool ok = false;
    if (p + 1 < content_len && resp[p] == 'O' && resp[p+1] == 'K') {
        ESP_LOGI(TAG_APP, "");
        ESP_LOGI(TAG_APP, "      +----------------------------------------------+");
        ESP_LOGI(TAG_APP, "      |  [ROT][%d] KEY ACCEPTED on new queue!         |", contact_idx);
        ESP_LOGI(TAG_APP, "      +----------------------------------------------+");
        ok = true;
    } else {
        ESP_LOGE(TAG_APP, "[ROT][%d] KEY response: %c%c%c (not OK)",
                 contact_idx, resp[p], resp[p+1], resp[p+2]);
    }

    heap_caps_free(block);
    return ok;
}

/**
 * Send QADD/QUSE to contact via peer (first) connection.
 * Uses the existing Double Ratchet + NaCl encrypt pipeline.
 *
 * Declared in smp_peer.h, implemented in smp_peer.c.
 * Signature: peer_send_raw_agent_msg(contact_t*, const uint8_t*, int, const char*)
 */
extern bool peer_send_raw_agent_msg(contact_t *contact,
                                     const uint8_t *a_message, int a_message_len,
                                     const char *label);

/**
 * One rotation step per app loop iteration. Processes one contact.
 * Called from app_process_deferred_work() when rotation is active.
 */
static void app_rotation_step(void)
{
    if (!rotation_is_active()) return;

    /* NOTE: No eager "Step 0" connection here. The rotation TLS is connected
     * on demand in ROT_IDLE (for NEW) and ROT_QKEY_RECEIVED (for KEY), then
     * disconnected immediately after. This prevents 3 simultaneous TLS
     * connections (main + rotation + peer) which exhaust SRAM for sdmmc DMA. */

    /* Find next contact that needs work */
    for (int i = 0; i < 128; i++) {
        if (!contacts_db.contacts[i].active) continue;

        rotation_contact_state_t state = rotation_get_contact_state(i);

        switch (state) {
            case ROT_IDLE: {
                /* Generate keys for this contact */
                ESP_LOGI(TAG_APP, "[ROT] Phase 1 for contact [%d]", i);

                rotation_create_queue_for_contact(i);

                /* Connect rotation TLS for NEW commands */
                app_rotation_check_alive();
                if (!s_rot_connected) {
                    if (!app_rotation_connect()) {
                        ESP_LOGW(TAG_APP, "[ROT][%d] Cannot connect for NEWs, retry next loop", i);
                        return;
                    }
                }

                /* Send NEW for main queue */
                if (!app_rotation_send_new(i, false)) {
                    ESP_LOGE(TAG_APP, "[ROT][%d] Main queue NEW failed!", i);
                    return;  /* Retry next loop */
                }

                /* Send NEW for reply queue */
                if (!app_rotation_send_new(i, true)) {
                    ESP_LOGE(TAG_APP, "[ROT][%d] Reply queue NEW failed!", i);
                    return;
                }

                /* State should now be ROT_QUEUE_CREATED (both done) */
                ESP_LOGI(TAG_APP, "[ROT][%d] Both queues created! State: %s",
                         i, rotation_state_name(rotation_get_contact_state(i)));

                /* Fix 3: Close rotation TLS after NEWs to free SRAM.
                 * Will reconnect on demand for KEY command in Phase 2.
                 * This prevents 3 simultaneous TLS (main + rotation + peer). */
                app_rotation_disconnect();
                ESP_LOGI(TAG_APP, "[ROT][%d] Rotation TLS closed (SRAM reclaim after NEWs)", i);

                return;  /* One contact per loop iteration */
            }

            case ROT_QUEUE_CREATED: {
                /* Validate peer state before attempting QADD */
                if (!peer_load_state(i)) {
                    ESP_LOGW(TAG_APP, "[ROT][%d] No valid peer state - skipping contact", i);
                    rotation_mark_qadd_sent(i);
                    continue;
                }

                /* Build and send QADD via peer connection */
                uint8_t qadd_buf[512];
                int qadd_len = rotation_build_qadd_payload(i, qadd_buf, sizeof(qadd_buf));
                if (qadd_len < 0) {
                    ESP_LOGE(TAG_APP, "[ROT][%d] Failed to build QADD payload!", i);
                    return;
                }

                ESP_LOGI(TAG_APP, "[ROT][%d] QADD payload: %d bytes", i, qadd_len);

                /* Set ratchet + handshake to this contact before sending */
                ratchet_set_active(i);
                handshake_set_active(i);

                /* Send QADD via peer connection (Double Ratchet encrypted) */
                if (peer_send_raw_agent_msg(&contacts_db.contacts[i],
                                             qadd_buf, qadd_len, "QADD")) {
                    rotation_mark_qadd_sent(i);
                    ESP_LOGI(TAG_APP, "[ROT][%d] QADD sent! Waiting for QEND...", i);
                } else {
                    ESP_LOGW(TAG_APP, "[ROT][%d] QADD send failed! Will retry.", i);
                }

                /* Close peer connection - never run 3 TLS simultaneously */
                peer_disconnect();

                return;  /* One contact per loop */
            }

            case ROT_QADD_SENT:
            case ROT_WAITING:
                /* Waiting for the contact's QEND on the old reply queue
                 * (smp_agent.c): it secured and confirmed the new one */
                continue;

            case ROT_QEND_RECEIVED:
                /* Ready for the live switch */
                continue;

            case ROT_QKEY_RECEIVED: {
                /* Phase 2a: Send KEY on new queue (register peer's sender key) */
                ESP_LOGI(TAG_APP, "[ROT] Phase 2 for contact [%d]", i);

                /* Ensure second TLS is still connected (may have timed out) */
                app_rotation_check_alive();
                if (!s_rot_connected) {
                    if (!app_rotation_connect()) {
                        ESP_LOGW(TAG_APP, "[ROT][%d] Second TLS reconnect failed, retry next loop", i);
                        return;
                    }
                }

                if (!app_rotation_send_key(i)) {
                    ESP_LOGE(TAG_APP, "[ROT][%d] KEY on new queue failed!", i);
                    return;  /* Retry next loop */
                }
                rotation_mark_key_sent(i);

                /* Fix 3: Close rotation TLS after KEY - QUSE goes via peer.
                 * This ensures max 2 TLS at any time (main + peer for QUSE). */
                app_rotation_disconnect();
                ESP_LOGI(TAG_APP, "[ROT][%d] Rotation TLS closed (SRAM reclaim after KEY)", i);

                /* Phase 2b: Send QUSE via peer connection (Double Ratchet) */
                ESP_LOGI(TAG_APP, "[ROT][%d] Sending QUSE (switch to new queue)...", i);

                /* Load peer state for this contact (needed for peer_send_raw_agent_msg) */
                if (!peer_load_state(i)) {
                    ESP_LOGW(TAG_APP, "[ROT][%d] No peer state for QUSE - skipping", i);
                    rotation_mark_quse_sent(i);  /* Mark done anyway - KEY was sent */
                    continue;
                }

                uint8_t quse_buf[256];
                int quse_len = rotation_build_quse_payload(i, quse_buf, sizeof(quse_buf));
                if (quse_len < 0) {
                    ESP_LOGE(TAG_APP, "[ROT][%d] Failed to build QUSE payload!", i);
                    return;
                }

                ratchet_set_active(i);
                handshake_set_active(i);

                if (peer_send_raw_agent_msg(&contacts_db.contacts[i],
                                             quse_buf, quse_len, "QUSE")) {
                    rotation_mark_quse_sent(i);  /* -> ROT_DONE */
                    ESP_LOGI(TAG_APP, "[ROT][%d] QUSE sent! Waiting for QTEST phase.", i);
                } else {
                    ESP_LOGW(TAG_APP, "[ROT][%d] QUSE send failed! Will retry.", i);
                }

                peer_disconnect();
                ESP_LOGI(TAG_APP, "[ROT][%d] Peer disconnected (SRAM reclaim)", i);

                return;  /* One contact per loop */
            }

            case ROT_KEY_SENT: {
                /* KEY was sent but QUSE not yet - resume from here */
                ESP_LOGI(TAG_APP, "[ROT][%d] Resuming Phase 2b: sending QUSE...", i);

                if (!peer_load_state(i)) {
                    ESP_LOGW(TAG_APP, "[ROT][%d] No peer state for QUSE - skipping", i);
                    rotation_mark_quse_sent(i);
                    continue;
                }

                uint8_t quse_buf[256];
                int quse_len = rotation_build_quse_payload(i, quse_buf, sizeof(quse_buf));
                if (quse_len < 0) {
                    ESP_LOGE(TAG_APP, "[ROT][%d] Failed to build QUSE payload!", i);
                    return;
                }

                ratchet_set_active(i);
                handshake_set_active(i);

                if (peer_send_raw_agent_msg(&contacts_db.contacts[i],
                                             quse_buf, quse_len, "QUSE")) {
                    rotation_mark_quse_sent(i);
                    ESP_LOGI(TAG_APP, "[ROT][%d] QUSE sent! Waiting for QTEST phase.", i);
                } else {
                    ESP_LOGW(TAG_APP, "[ROT][%d] QUSE send failed! Will retry.", i);
                }

                peer_disconnect();
                return;
            }

            case ROT_QUSE_SENT:
                /* Waiting for QTEST from App (App sends it on the NEW queue).
                 * When QTEST arrives, smp_agent.c handles it and marks DONE. */
                continue;

            case ROT_QTEST_SENT:
                /* Legacy state - should not occur in new flow */
                continue;

            case ROT_DONE:
            case ROT_ERROR:
                continue;

            default:
                continue;
        }
    }

    /* If we get here, all contacts have been processed (or are waiting) */
    /* Check if all contacts have at least sent QUSE (ready for live-switch).
     * QTEST will arrive on the NEW server AFTER we reconnect there. */
    int ready_count = 0;
    int active_count = 0;
    for (int i = 0; i < 128; i++) {
        if (!contacts_db.contacts[i].active) continue;
        active_count++;
        rotation_contact_state_t st = rotation_get_contact_state(i);
        if (st == ROT_QEND_RECEIVED || st == ROT_QUSE_SENT || st == ROT_DONE) ready_count++;
    }

    if (ready_count == active_count && active_count > 0) {
        /* Only trigger the live-switch once (guard reset by smp_tasks_reset_rotation_guard) */
        if (!s_complete_logged) {
            s_complete_logged = true;

            /* Check if we're already on the target server (reboot after live-switch).
             * If so, credentials are already migrated - just wait for QTEST. */
            const char *target = rotation_get_target_host();
            if (target && strcmp(home_relay.host, target) == 0) {
                ESP_LOGI(TAG_APP, "[ROT] Already on target server - waiting for QTEST");
                return;
            }

            ESP_LOGI(TAG_APP, "");
            ESP_LOGI(TAG_APP, "+----------------------------------------+");
            ESP_LOGI(TAG_APP, "|  [ROT] ALL QUSE SENT - LIVE SWITCH     |");
            ESP_LOGI(TAG_APP, "+----------------------------------------+");

            app_rotation_disconnect();

            /* Credential swap + NVS save + home relay set to the new server */
            rotation_complete();

            /* Force reconnect to new server.
             * After reconnect, subscribe on new queues.
             * QTEST from the App will arrive on the new queue there. */
            ESP_LOGI(TAG_APP, "[ROT] Forcing reconnect to new server...");
            smp_tls_shutdown(s_ssl);
        }
    }
}

// ============== Short links: QR alternative, joins, inviter retries ==============

static void app_hs_connected(int hs_contact, const char *how);

#define QR_FULL_MAX   1024
#define LINK_TEXT_MAX 1024

static char *s_qr_full;               /* PSRAM: full contact link of the invitation */
static portMUX_TYPE s_qr_full_lock = portMUX_INITIALIZER_UNLOCKED;
static char *s_link_text;             /* PSRAM: the link the user entered */
static volatile bool s_link_fetch_req = false;
static volatile bool s_link_join_req = false;
static volatile bool s_link_cancel_req = false;
static int64_t s_inviter_retry_at_us = 0;

void smp_notify_ui_show_qr_full(const char *link)
{
    if (!link) return;
    if (!s_qr_full) s_qr_full = heap_caps_calloc(1, QR_FULL_MAX, MALLOC_CAP_SPIRAM);
    if (!s_qr_full) return;
    size_t n = strlen(link);
    if (n >= QR_FULL_MAX) return;
    taskENTER_CRITICAL(&s_qr_full_lock);
    memcpy(s_qr_full, link, n + 1);
    taskEXIT_CRITICAL(&s_qr_full_lock);
    if (!core_events_on()) return;
    sg_event_t evt = {0};
    evt.type = SG_EVT_SHOW_QR_FULL;
    core_emit(&evt);
}

size_t smp_get_qr_full(char *out, size_t cap)
{
    if (!out || cap == 0) return 0;
    out[0] = '\0';
    if (!s_qr_full) return 0;
    taskENTER_CRITICAL(&s_qr_full_lock);
    size_t n = strnlen(s_qr_full, QR_FULL_MAX);
    if (n < cap) memcpy(out, s_qr_full, n + 1);
    else n = 0;
    sodium_memzero(s_qr_full, QR_FULL_MAX);   /* handed over */
    taskEXIT_CRITICAL(&s_qr_full_lock);
    return n;
}

static void notify_link(sg_event_type_t type, const char *text, int arg)
{
    if (!core_events_on()) return;
    sg_event_t evt = {0};
    evt.type = type;
    evt.contact_idx = arg;
    if (text) snprintf(evt.text, sizeof(evt.text), "%s", text);
    core_emit(&evt);
}

int smp_request_link_fetch(const char *text)
{
    if (!text || s_link_fetch_req || s_link_join_req) return -1;
    if (!s_link_text) s_link_text = heap_caps_calloc(1, LINK_TEXT_MAX, MALLOC_CAP_SPIRAM);
    if (!s_link_text) return -1;
    size_t n = strlen(text);
    if (n == 0 || n >= LINK_TEXT_MAX) return -1;
    memcpy(s_link_text, text, n + 1);
    s_link_fetch_req = true;
    return 0;
}

void smp_request_link_join(void) { s_link_join_req = true; }

void smp_request_link_cancel(void) { s_link_cancel_req = true; }

/* The contact of a failed join: gone again (as an aborted invitation) */
static void app_join_drop_contact(int slot)
{
    if (slot < 0 || slot >= MAX_CONTACTS || !contacts_db.contacts[slot].active) return;
    contacts_db.contacts[slot].active = false;
    if (contacts_db.num_contacts > 0) contacts_db.num_contacts--;
    s_pending_delete_slot = slot;
}

static void app_link_work(void)
{
    if (s_link_cancel_req) {
        s_link_cancel_req = false;
        if (invite_join_stage() == INVITE_JOIN_PREVIEW) invite_join_forget();
    }

    if (s_link_fetch_req) {
        char name[32] = "", err[64] = "", type = 0;
        bool ok = invite_link_fetch(s_link_text, strnlen(s_link_text, LINK_TEXT_MAX),
                                    name, sizeof(name), &type, err, sizeof(err));
        sodium_memzero(s_link_text, LINK_TEXT_MAX);
        s_link_fetch_req = false;
        if (ok) notify_link(SG_EVT_LINK_PREVIEW, name, type);
        else notify_link(SG_EVT_LINK_ERROR, err, 0);
    }

    if (s_link_join_req) {
        s_link_join_req = false;
        if (invite_join_stage() != INVITE_JOIN_PREVIEW) {
            notify_link(SG_EVT_LINK_ERROR, "No link to join", 0);
        } else {
            net_cmd_t cmd = {0};
            cmd.cmd = NET_CMD_ADD_CONTACT;
            cmd.add_mode = NET_ADD_JOIN;
            snprintf(cmd.contact_name, sizeof(cmd.contact_name), "%s", invite_join_name());
            invite_join_set_creating();
            s_join_slot = -1;
            if (!app_to_net_buf ||
                xRingbufferSend(app_to_net_buf, &cmd, sizeof(cmd), pdMS_TO_TICKS(2000)) != pdTRUE) {
                invite_join_forget();
                notify_link(SG_EVT_LINK_ERROR, "Device busy, try again", 0);
            } else {
                smp_notify_ui_status("Creating contact...");
            }
        }
    }

    /* The Network Task created the join's contact: continue once it is saved */
    int js = s_join_slot;
    if (js != -1 && !s_contacts_dirty) {
        s_join_slot = -1;
        char err[64] = "";
        char type = invite_join_type();
        char name[32];
        snprintf(name, sizeof(name), "%s", invite_join_name());
        if (js < 0) {
            invite_join_forget();
            notify_link(SG_EVT_LINK_ERROR, "Contact not created", 0);
        } else if (invite_join_continue(js, err, sizeof(err))) {
            char msg[96];
            if (type == 'i')
                snprintf(msg, sizeof(msg), "Connecting to %s...", name);
            else
                snprintf(msg, sizeof(msg), "Request sent. %s must accept it.", name);
            notify_link(SG_EVT_LINK_DONE, msg, js);
        } else {
            app_join_drop_contact(js);
            notify_link(SG_EVT_LINK_ERROR, err, 0);
        }
    }
}

/* Inviting party: our confirmation that did not reach the joining party's
 * relay is sent again, every 30 s. */
static void app_inviter_retry_due(void)
{
    if (esp_timer_get_time() < s_inviter_retry_at_us) return;
    s_inviter_retry_at_us = esp_timer_get_time() + 30LL * 1000000;
    for (int i = contact_hs_find(CONTACT_HS_CONF_RECEIVED, 0); i >= 0;
         i = contact_hs_find(CONTACT_HS_CONF_RECEIVED, i + 1)) {
        if (!contacts_db.contacts[i].active) continue;
        if (invite_retry_confirmation(i))
            app_hs_connected(i, "fast handshake as the inviting party, retried");
    }
}

#if CONFIG_SIMPLEGO_TEST_LINK_PASTE
#if CONFIG_ESP_CONSOLE_UART
#include "driver/uart.h"
#else
#include "driver/usb_serial_jtag.h"
#endif
/* Test builds only: "link <link>", "join", "invite" and "msg N text" from
 * the serial console (simplego_core.h, simplego_core_test_line). Nothing
 * of the line is logged. */
bool simplego_core_test_line(const char *line)
{
    size_t n = line ? strlen(line) : 0;
    if (n > 5 && strncmp(line, "link ", 5) == 0) {
        ESP_LOGI(TAG_APP, "TEST: link entered over serial");
        notify_link(SG_EVT_LINK_PASTE, line + 5, 0);
        return true;
    }
    if (sg_test_payload_line(line)) return true;     /* Phone 27: msgtest, apptest */
#if CONFIG_SIMPLEGO_TEST_RX_LOAD
    if (sg_rxload_line(line)) return true;
#endif
    if (strcmp(line, "join") == 0) {
        ESP_LOGI(TAG_APP, "TEST: join confirmed over serial");
        notify_link(SG_EVT_LINK_CONFIRM, NULL, 0);
        return true;
    }
    if (strcmp(line, "invite") == 0) {
        /* as the New button: a new one-time invitation */
        ESP_LOGI(TAG_APP, "TEST: new invitation over serial");
        smp_request_add_contact("Test invite");
        return true;
    }
    if (n > 6 && strncmp(line, "msg ", 4) == 0) {
        /* "msg N text": send text to contact N, as typed in its chat.
         * Phone 33: only a slot that holds a contact (else the text went to
         * the contact that was active last) */
        char *end = NULL;
        long idx = strtol(line + 4, &end, 10);
        if (end && end != line + 4 && *end == ' ') {
            if (idx < 0 || idx >= MAX_CONTACTS || !contacts_db.contacts || !contacts_db.contacts[idx].active) {
                ESP_LOGW(TAG_APP, "TEST: no contact in slot [%ld], nothing sent", idx);
                return true;
            }
            /* a sequence number of its own range, so the receipt
             * reaches the device as SG_EVT_DELIVERY_STATUS */
            static uint32_t test_seq = 0x40000000u;
            smp_set_active_contact((int)idx);
            ESP_LOGI(TAG_APP, "TEST: message to contact [%ld] over serial, seq %lu",
                     idx, (unsigned long)(test_seq + 1));
            simplego_core_send_text(end + 1, ++test_seq);
            return true;
        }
    }
    if (strncmp(line, "transport ", 10) == 0) {
        /* "transport direct|tor [MS]": the mode switch of sg_transport.h */
        const char *m = line + 10;
        sg_transport_mode_t mode;
        if (strncmp(m, "direct", 6) == 0) mode = SG_TRANSPORT_DIRECT;
        else if (strncmp(m, "tor", 3) == 0) mode = SG_TRANSPORT_TOR_STRICT;
        else return false;
        const char *sp = strchr(m, ' ');
        uint32_t to = sp ? (uint32_t)strtoul(sp + 1, NULL, 10) : 10000;
        int64_t t0 = esp_timer_get_time();
        int rc = simplego_core_set_transport_mode(mode, to);
        ESP_LOGW(TAG_APP, "TEST: transport mode %s: result %d after %lld ms",
                 mode == SG_TRANSPORT_DIRECT ? "DIRECT" : "TOR_STRICT", rc,
                 (esp_timer_get_time() - t0) / 1000);
        return true;
    }
#if CONFIG_SIMPLEGO_TEST_TRANSPORT
    if (sg_test_transport_line(line)) return true;
#endif
    if (sg_profile_test_line(line)) return true;
#if CONFIG_SIMPLEGO_TEST_NET_COUNT
    if (sg_netcount_line(line)) return true;
#endif
#if CONFIG_SIMPLEGO_TEST_TIME_MANUAL
    if (n > 5 && strncmp(line, "time ", 5) == 0) {
        char *end = NULL;
        long long t = strtoll(line + 5, &end, 10);
        if (end && *end == '\0' && t > 0) {
            sg_time_validity_t v = sg_time_set((time_t)t, SG_TIME_SRC_MANUAL);
            ESP_LOGW(TAG_APP, "TEST: time set by hand, validity %d", (int)v);
            return true;
        }
    }
#endif
#if CONFIG_SIMPLEGO_TEST_ENTROPY_HOOKS
    /* the fail-closed paths of sg_entropy.h (Kconfig help) */
    if (strcmp(line, "entropy stuck") == 0) {
        smp_entropy_test_stuck();
        return true;
    }
    if (strcmp(line, "entropy try core") == 0) {
        uint8_t b[16];
        int rc = sg_entropy_fill(b, sizeof(b));
        bool zero = sodium_is_zero(b, sizeof(b));
        sodium_memzero(b, sizeof(b));
        ESP_LOGW(TAG_APP, "TEST: entropy core path: fill %s, buffer %s, ok() %s",
                 rc == SG_ENTROPY_OK ? "OK" : "ERR_FATAL", zero ? "zero" : "not zero",
                 sg_entropy_ok() ? "true" : "false");
        return true;
    }
    if (strcmp(line, "entropy try wolf") == 0) {
        int rc = smp_wolfssl_test_new_rng();
        ESP_LOGW(TAG_APP, "TEST: entropy wolfCrypt path: wc_InitRng %d (%s)", rc,
                 rc == 0 ? "seeded" : "refused");
        return true;
    }
    if (strcmp(line, "entropy try sodium") == 0) {
        ESP_LOGW(TAG_APP, "TEST: entropy libsodium path: randombytes_buf (expect a stop)");
        uint8_t b[16];
        randombytes_buf(b, sizeof(b));
        ESP_LOGE(TAG_APP, "TEST: randombytes_buf returned (%s)",
                 sodium_is_zero(b, sizeof(b)) ? "zero" : "not zero");
        sodium_memzero(b, sizeof(b));
        return true;
    }
#endif
    return false;
}

#if !CONFIG_SIMPLEGO_TEST_SERIAL_BY_DEVICE
/* The core reads the console itself: lines it does not know go to the
 * device as SG_EVT_TEST_LINE. */
static void app_test_serial_poll(void)
{
    static bool inited = false;
    static char line[300];
    static size_t n = 0;
    /* The console is a UART, or a board's USB port may be the chip's USB
     * Serial/JTAG (the secondary console): the driver is needed to read. */
    if (!inited) {
        inited = true;
#if CONFIG_ESP_CONSOLE_UART
        if (!uart_is_driver_installed(CONFIG_ESP_CONSOLE_UART_NUM)) {
            uart_driver_install(CONFIG_ESP_CONSOLE_UART_NUM, 4096, 0, 0, NULL, 0);
        }
#else
        if (!usb_serial_jtag_is_driver_installed()) {
            usb_serial_jtag_driver_config_t cfg = USB_SERIAL_JTAG_DRIVER_CONFIG_DEFAULT();
            usb_serial_jtag_driver_install(&cfg);
        }
#endif
    }
    uint8_t c;
#if CONFIG_ESP_CONSOLE_UART
    while (uart_read_bytes(CONFIG_ESP_CONSOLE_UART_NUM, &c, 1, 0) == 1) {
#else
    while (usb_serial_jtag_read_bytes(&c, 1, 0) == 1) {
#endif
        if (c != '\r' && c != '\n') {
            if (n < sizeof(line) - 1) line[n++] = (char)c;
            continue;
        }
        line[n] = '\0';
        bool msg = n > 6 && strncmp(line, "msg ", 4) == 0;
        if (n > 0 && !simplego_core_test_line(line)) {
            /* for the device's own test commands (not logged here) */
            notify_link(SG_EVT_TEST_LINE, line, 0);
        }
        sodium_memzero(line, sizeof(line));
        n = 0;
        /* the keyboard queue reads the active contact when it sends: no
         * second line before this one is sent */
        if (msg) return;
    }
}
#endif
#endif

/* The relay waits for the transport of the mode (Tor not ready, TOR_STRICT
 * without Tor, a mode change): tell the screen once, try again in 1 s. */
#define NOT_READY_RETRY_US  1000000

static void relay_wait_for_transport(void)
{
    if (sg_core_switch_waiting()) {
        /* a mode change, not a Tor problem: the relay comes back after it */
        if (smp_relay_get_state(NULL) != SMP_RELAY_CONNECTING) {
            smp_relay_set_state(SMP_RELAY_CONNECTING, 0);
            smp_notify_ui_status("Connecting to relay...");
        }
        return;
    }
    if (smp_relay_get_state(NULL) != SMP_RELAY_NOT_READY) {
        smp_relay_set_state(SMP_RELAY_NOT_READY, 0);
        smp_notify_ui_status(smp_conn_ui_text(SMP_CONN_ERR_NOT_READY));
        ESP_LOGW(TAG_APP, "RECONNECT: transport not ready, waiting (no back-off)");
    }
}

/* Phone 18s: the wall clock if it is set (sg_time.h), else 0 */
int64_t sg_wall_now(void)
{
    sg_time_status_t st;
    sg_time_status(&st);
    if (st.validity == SG_TIME_UNSET) return 0;
    return (int64_t)time(NULL);
}

static void timed_gone(int slot, const char *msg_id)
{
    if (!core_events_on()) return;
    sg_event_t evt = {0};
    evt.type = SG_EVT_MSG_EXPIRED;
    evt.contact_idx = slot;
    snprintf(evt.text, sizeof(evt.text), "%s", msg_id);
    core_emit(&evt);
}

/* Phone 18s: once a second, the disappearing messages whose time is up */
static void timed_tick(void)
{
    static int64_t s_last_us;
    int64_t t = esp_timer_get_time();
    if (s_last_us && t - s_last_us < 1000000) return;
    s_last_us = t;
    int64_t now = sg_wall_now();
    int64_t next = timed_next();
    if (now > 0 && next > 0 && next <= now) timed_run(now, timed_gone);
}

void sg_timed_boot_run(void)
{
    int n = timed_run(sg_wall_now(), NULL);
    if (n) ESP_LOGI(TAG_APP, "%d disappearing message(s) were overdue: gone before the chat list", n);
}

/* ---- Phone 19i: the chat state, once chats can be opened ----
 * The ratchet array and the file index are read only for a relay's
 * messages (decrypt, a file's offer) and for an open chat or the vault;
 * the summaries are the chat list's. With a Tor start first, none of it is
 * needed before Tor is ready: it is loaded when the device asks (Tor
 * ready, or offline after Cancel), and before any relay connection. */
static bool s_chats_defer;
static volatile bool s_chats_loaded, s_chats_asked;

void simplego_core_defer_chats(bool defer)
{
    s_chats_defer = defer;
    s_chats_loaded = false;
    s_chats_asked = false;
}

bool sg_core_chats_deferred(void)
{
    return s_chats_defer;
}

bool simplego_core_chats_loaded(void)
{
    return s_chats_loaded;
}

int sg_core_chats_core_load(void)
{
    if (!ratchet_multi_init()) {
        ESP_LOGE(TAG_APP, "Ratchet multi-init failed!");
        return -1;
    }
#if CONFIG_SIMPLEGO_FILES
    /* the profile's received files and vault folders (SD card) */
    int frc = sg_files_open();
    if (frc != SG_FILES_OK) ESP_LOGW(TAG_APP, "file index not opened (%d)", frc);
#endif
    /* not deferred: the device reads the summaries itself next */
    if (!s_chats_defer) s_chats_loaded = true;
    return 0;
}

/* App Task: the deferred chat state, with the summaries (whose overdue
 * disappearing messages take their files with them: the index is open) */
static void chats_load(const char *why)
{
    if (s_chats_loaded) return;
    int64_t t0 = esp_timer_get_time();
    if (sg_core_chats_core_load() != 0) return;
    sg_chat_summaries_load();
    s_chats_loaded = true;              /* the chat list may be built now */
    ESP_LOGI(TAG_APP, "chat state loaded (%s) in %lld ms", why, (long long)((esp_timer_get_time() - t0) / 1000));
    if (core_events_on()) {
        sg_event_t evt = {0};
        evt.type = SG_EVT_CHATS_CHANGED;
        core_emit(&evt);
    }
}

void simplego_core_chats_request(void)
{
    s_chats_asked = true;
    app_wake();
}

/* Work of the App Task that needs no relay connection (Phone 15: it
 * also runs while the core is offline) */
static void app_local_work(void)
{
    if (s_chats_asked) chats_load("asked");
    history_remove_queued();
    /* a disappearing message's file goes with it: not before the file
     * index is there (Phone 19i) */
    if (s_chats_loaded) timed_tick();
    if (s_history_load_pending >= 0) {
        int slot = s_history_load_pending;
        s_history_load_pending = -1;
        history_load(slot, true);
    }
    history_batch_trim();
}

/* True while the App Task has no relay connection (it owns the main
 * connection to make one) */
static bool app_offline(void)
{
    return !s_owner || (xEventGroupGetBits(s_owner) & OWN_TO_APP);
}

/* A new contact: reply queue, handshake state, then the contact list,
 * so a saved contact always has both. */
static void app_save_contacts(void)
{
    if (s_contacts_dirty) {
        s_contacts_dirty = false;
        if (s_rq_save_pending >= 0) {
            int rq_slot = s_rq_save_pending;
            s_rq_save_pending = -1;
            if (!reply_queue_save(rq_slot))
                ESP_LOGE(TAG_APP, "RQ[%d] NVS save FAILED!", rq_slot);
        }
        contact_hs_flush();
        save_contacts_to_nvs();
    }
    contact_hs_flush();
    invite_keys_flush();
}

static void app_pending_delete(void)
{
    /* Session 48: NVS cleanup for aborted pending contact.
     * Memory deactivation already happened in smp_abort_pending_contact().
     * This just cleans up the NVS keys (requires Internal SRAM stack). */
    if (s_pending_delete_slot >= 0) {
        int slot = s_pending_delete_slot;
        s_pending_delete_slot = -1;

        if (slot >= 0 && slot < MAX_CONTACTS) {
            ESP_LOGI(TAG_APP, "APP: NVS cleanup for aborted contact [%d]", slot);

            /* Phone 02a: this path deleted "ratchet_", "queue_rcv_",
             * "queue_snd_" and "rq_%02u", names no code writes, so the
             * pending contact's keys stayed in NVS. Use the shared
             * helper with the real key names (also clears 42d). */
            contact_delete_local_state(slot);

            /* Persist contact list (slot now inactive) */
            save_contacts_to_nvs();

            ESP_LOGI(TAG_APP, "APP: Pending contact [%d] NVS cleanup done (%d remaining)",
                     slot, contacts_db.num_contacts);
        }
    }
}

static void app_rq_save(void)
{
    if (s_rq_save_pending >= 0) {
        int rq_slot = s_rq_save_pending;
        s_rq_save_pending = -1;
        if (reply_queue_save(rq_slot))
            ESP_LOGI(TAG_APP, "RQ[%d] NVS save completed (deferred)", rq_slot);
        else
            ESP_LOGE(TAG_APP, "RQ[%d] NVS save FAILED!", rq_slot);
    }
}

static void app_send_queue_store(void);

/* Phone 15b: the core stops (a profile lock): what waits for the App
 * Task's next turn is stored now */
static void app_store_pending(void)
{
    app_send_queue_store();          /* Phone 18t: typed, not yet sent: pending */
    msg_act_drop();                  /* Phone 23b: edits, deletions, reactions not sent: nothing changed */
    app_payload_drop();              /* Phone 27: App payloads not sent (the Apps keep their own) */
    chat_local_drop();               /* Phone 23c: nothing of them was done, the code is wiped */
#if CONFIG_SIMPLEGO_FILES
    sg_outfile_stop();               /* Phone 18f: the queued files stored, the RAM wiped */
#endif
    app_save_contacts();
    smp_history_process_pending();
    app_pending_delete();
    app_rq_save();
}

static void app_process_deferred_work(void)
{
    if (s_stop) return;

    /* A mode change waits for every old stream (sg_transport.h step 3):
     * close the idle peer and rotation connections now; they are opened
     * again on their next use. The main connection comes back through the
     * Network Task's hand-over below. */
    if (sg_core_switch_waiting()) {
        if (s_rot.tls) app_rotation_disconnect();
        peer_disconnect();
    }

    /* Phone 15: what needs no relay runs offline too: the history a chat
     * asks for, a contact deleted while offline */
    app_local_work();

    /* Session 48: Auto-reconnect with exponential backoff */
    if (s_owner && (xEventGroupGetBits(s_owner) & OWN_TO_APP)) {
        /* Pause between attempts: 5 s doubling to 5 min (smp_retry_next_ms);
         * a version refusal waits 5 min at once. The loop keeps running
         * (keyboard, UI) while waiting; the screen shows the countdown.
         * A transport that is not ready is no failed attempt: no back-off. */
        static uint32_t backoff_ms = 0;
        static int64_t next_try_us = 0;

        /* The old stream is closed at once, so a mode change waiting for it
         * can complete (app_do_reconnect would close it only later) */
        if (s_main.tls) {
            smp_server_disconnect(&s_main);
            s_ssl = NULL;
        }

        /* Wait for the network before attempting TCP */
        if (!sg_platform_network_up()) {
            static int64_t last_log_us = 0;
            int64_t now = esp_timer_get_time();
            if (now - last_log_us > 10000000) {
                ESP_LOGW(TAG_APP, "RECONNECT: No WiFi, waiting...");
                last_log_us = now;
            }
            smp_relay_set_state(SMP_RELAY_WAITING, 0);
            return;  /* Will retry next loop iteration */
        }
        if (esp_timer_get_time() < next_try_us) return;
        if (!sg_core_transport_ready(NULL)) {
            relay_wait_for_transport();
            next_try_us = esp_timer_get_time() + NOT_READY_RETRY_US;
            return;
        }

        /* Phone 19i: messages are decrypted with the ratchets from here on */
        chats_load("before the relay");
        smp_relay_set_state(SMP_RELAY_CONNECTING, 0);
        smp_notify_ui_status("Connecting to relay...");
        int rc = app_do_reconnect();
        if (rc == SMP_CONN_OK) {
            backoff_ms = 0;
            next_try_us = 0;
            smp_relay_set_state(SMP_RELAY_ONLINE, 0);
            smp_notify_ui_status("Relay connected");
            outbox_connected();              /* waiting messages: try at once */
            ESP_LOGI(TAG_APP, "RECONNECT: Signalling Network Task to resume");
            xEventGroupClearBits(s_owner, OWN_TO_APP);
            xEventGroupSetBits(s_owner, OWN_TO_NET);       /* the Network Task owns it again */
        } else if (rc == SMP_CONN_ERR_NOT_READY || rc == SMP_CONN_ERR_CANCELLED) {
            relay_wait_for_transport();
            next_try_us = esp_timer_get_time() + NOT_READY_RETRY_US;
        } else {
            backoff_ms = smp_retry_next_ms(backoff_ms, rc == SMP_CONN_ERR_VERSION);
            next_try_us = esp_timer_get_time() + (int64_t)backoff_ms * 1000;
            smp_relay_set_state(SMP_RELAY_WAITING, backoff_ms);
            char msg[64];
            snprintf(msg, sizeof(msg), "%s. Retry in %lu s", smp_conn_ui_text(rc),
                     (unsigned long)(backoff_ms / 1000));
            smp_notify_ui_status(msg);
            ESP_LOGW(TAG_APP, "RECONNECT: Failed, next attempt in %lu s",
                     (unsigned long)(backoff_ms / 1000));
        }
        return;  /* Don't process other work during reconnect */
    }

    app_save_contacts();

    app_link_work();
    app_inviter_retry_due();
    app_invitation_retry_due();
    if (smp_contacts_take_lost_msgs()) {
        ESP_LOGW(TAG_APP, "APP: a delivered message was dropped, subscribing again");
        s_resubscribe_pending = true;
    }
    if (s_resubscribe_pending) {
        s_resubscribe_pending = false;
        s_resubscribe_contact = -1;
        app_request_subscribe_all();
    } else if (s_resubscribe_contact >= 0) {
        app_request_subscribe_contact(s_resubscribe_contact);
        s_resubscribe_contact = -1;
    }
    if (sub_retry_due()) app_request_subscribe_retry();

    /* Phone 02a: history salt for contacts created by the Network Task */
    smp_history_process_pending();

    app_pending_delete();
    app_rq_save();

    /* Session 49: Queue Rotation processing */
    if (rotation_is_active()) {
        app_rotation_step();
    }
}

/* ---- Phone 18t: messages that wait for their contact's relay ---- */

static void app_history_outgoing(int slot, const char *text, const char *msg_id,
                                 uint8_t status, int64_t ts, const outbox_extra_t *x)
{
    /* Phone 23b: in PSRAM, not on the App Task's stack */
    history_message_t *h = heap_caps_calloc(1, sizeof(*h), MALLOC_CAP_SPIRAM);
    if (!h) {
        ESP_LOGE(TAG_APP, "No memory for an own message of contact [%d]", slot);
        return;
    }
    h->direction = HISTORY_DIR_SENT;
    h->delivery_status = status;
    h->timestamp = ts;
    h->text_len = (uint16_t)strlen(text);
    if (msg_id) snprintf(h->msg_id, sizeof(h->msg_id), "%s", msg_id);
    if (h->text_len > HISTORY_MAX_TEXT - 1)
        h->text_len = HISTORY_MAX_TEXT - 1;
    memcpy(h->text, text, h->text_len);
    h->text[h->text_len] = '\0';
    msg_act_history_fields(slot, x, h);         /* a reply's quote, the forwarded mark */
    smp_history_append((uint8_t)slot, h);
    sodium_memzero(h, sizeof(*h));
    heap_caps_free(h);
}

static bool hist_set_status(history_message_t *m, void *ctx)
{
    uint8_t st = *(const uint8_t *)ctx;
    if (m->delivery_status == st) return false;
    m->delivery_status = st;
    return true;
}

/* The stored status of a message that waited; the open chat shows it */
static void app_history_set_status(int slot, const char *msg_id, uint8_t st)
{
    if (smp_history_update_by_id((uint8_t)slot, msg_id, hist_set_status, &st) == ESP_OK &&
        smp_get_active_contact() == slot && !smp_history_show_new(slot)) {
        smp_request_load_history(slot);
    }
}

static outbox_send_t ob_send(int slot, const char *text, const char *msg_id, const outbox_extra_t *x)
{
    switch (msg_act_send_text(slot, text, msg_id, x)) {
    case PEER_SEND_OK:            return OUTBOX_SEND_OK;
    case PEER_SEND_NO_CONNECTION: return OUTBOX_SEND_NO_CONNECTION;
    default:                      return OUTBOX_SEND_FAILED;
    }
}

static void ob_sent(int slot, uint32_t seq, const char *text, const char *waited_id, const outbox_extra_t *x)
{
    ESP_LOGI(TAG_APP, "   [OK] Message sent! seq=%lu", (unsigned long)seq);
    if (seq) {
        smp_notify_ui_delivery_status(seq, MSG_STATUS_SENT, slot);
        smp_register_msg_mapping(slot, seq, handshake_get_last_msg_id());
    }
    if (waited_id) {
        app_history_set_status(slot, waited_id, HISTORY_STATUS_SENT);
    } else {
        /* The chat message id: the peer's reactions refer to it */
        app_history_outgoing(slot, text, handshake_last_chat_msg_id(), HISTORY_STATUS_SENT,
                             time(NULL), x);
    }
}

static void ob_pending(int slot, uint32_t seq, const char *text, const char *msg_id, int64_t ts,
                       const outbox_extra_t *x)
{
    ESP_LOGI(TAG_APP, "   [WAIT] contact [%d]: message waits for its relay seq=%lu", slot,
             (unsigned long)seq);
    if (seq) smp_notify_ui_delivery_status(seq, MSG_STATUS_SENDING, slot);
    app_history_outgoing(slot, text, msg_id, HISTORY_STATUS_PENDING, ts, x);
}

static void ob_failed(int slot, uint32_t seq, const char *text, const char *waited_id, bool full,
                      const outbox_extra_t *x)
{
    ESP_LOGE(TAG_APP, "   Send failed! seq=%lu", (unsigned long)seq);
    if (seq) smp_notify_ui_delivery_status(seq, MSG_STATUS_FAILED, slot);
    if (full) smp_notify_ui_status("Too many messages wait to be sent: not sent");
    // Persist failed message to SD - survives restart with red X
    if (waited_id) app_history_set_status(slot, waited_id, HISTORY_STATUS_FAILED);
    else app_history_outgoing(slot, text, NULL, HISTORY_STATUS_FAILED, time(NULL), x);
}

static int64_t ob_now_ms(void) { return esp_timer_get_time() / 1000; }
static int64_t ob_unix(void) { return (int64_t)time(NULL); }
static bool ob_active(int slot)
{
    return slot >= 0 && slot < MAX_CONTACTS && contacts_db.contacts &&
           contacts_db.contacts[slot].active;
}

static const outbox_ops_t s_outbox_ops = {
    .send = ob_send,
    .sent = ob_sent,
    .pending = ob_pending,
    .failed = ob_failed,
    .new_msg_id = chat_rx_new_msg_id,
    .now_ms = ob_now_ms,
    .unix_time = ob_unix,
    .contact_active = ob_active,
};

static void app_process_send_queue(void)
{
    core_outgoing_t out;
    QueueHandle_t q = s_send_queue;
    while (q && xQueueReceive(q, &out, 0) == pdTRUE) {
        ESP_LOGD(TAG_APP, "Sending a text");
        uint32_t seq = out.ui_seq;
        /* Read once: the user may open another chat while this one sends
         * (Phone 23b: a forward names its contact) */
        int msg_idx = out.slot >= 0 ? out.slot : s_active_contact_idx;

        if (!ob_active(msg_idx)) {
            ESP_LOGE(TAG_APP, "   [FAIL] Active contact [%d] is not active!", msg_idx);
            smp_notify_ui_delivery_status(seq, MSG_STATUS_FAILED, msg_idx);
        } else {
            /* sent now, or it waits (no relay connection, nothing of it
             * encrypted), or refused (smp_outbox.h) */
            outbox_submit_ex(msg_idx, seq, out.text, &out.extra, app_offline());
        }
        outgoing_free(&out);
    }
}

/* The core stops (a profile lock): what the UI queued is stored as pending */
static void app_send_queue_store(void)
{
    core_outgoing_t out;
    QueueHandle_t q = s_send_queue;
    while (q && xQueueReceive(q, &out, 0) == pdTRUE) {
        int slot = out.slot >= 0 ? out.slot : s_active_contact_idx;
        if (ob_active(slot)) outbox_store_ex(slot, out.ui_seq, out.text, &out.extra);
        outgoing_free(&out);
    }
}

/* ===== Handshake completion =====
 * The fast handshake ends when the peer's confirmation arrives on our
 * reply queue, which the peer secured with SKEY. */

static void app_hs_connected(int hs_contact, const char *how)
{
    contact_hs_set(hs_contact, CONTACT_HS_DONE, 0);
    /* Joined over the full link: the keys for a short link join are not
     * needed any more. */
    invite_keys_delete(hs_contact);
    /* The active contact stays the chat the user has open (set by the UI):
     * a contact that connects meanwhile must not get the text typed there,
     * nor take its incoming messages off the screen. Sending switches the
     * ratchet per contact (peer_prepare_for_contact). */
    smp_notify_ui_status("Connected!");
    ESP_LOGI(TAG_APP, "APP: 42d -- Contact [%d] connected! (%s)", hs_contact, how);

    // Session 47 2d: Notify UI that handshake is fully complete
    smp_notify_ui_connect_done(hs_contact);

    // Session 49 Bug #32: Re-subscribe after handshake completion, queued
    // by the deferred work, i.e. after the ACK of the message being handled
    // (a SUB before that ACK makes the relay deliver the message again).
    // Only this contact's two queues: the others are not touched by its
    // handshake.
    s_resubscribe_contact = hs_contact;
}

/* Invitation that could not be answered (peer relay unreachable): it was
 * not acknowledged, so a new SUB makes the relay deliver it again. */
static int64_t  s_inv_retry_at_us = -1;
static uint32_t s_inv_retry_pause_ms = 0;

static void app_invitation_retry_later(void)
{
    s_inv_retry_pause_ms = smp_retry_next_ms(s_inv_retry_pause_ms, false);
    s_inv_retry_at_us = esp_timer_get_time() + (int64_t)s_inv_retry_pause_ms * 1000;
    ESP_LOGW(TAG_APP, "APP: invitation kept, asking the relay again in %lu s",
             (unsigned long)(s_inv_retry_pause_ms / 1000));
}

static void app_invitation_retry_due(void)
{
    if (s_inv_retry_at_us < 0 || esp_timer_get_time() < s_inv_retry_at_us) return;
    s_inv_retry_at_us = -1;
    app_request_subscribe_all();
}

static void app_handle_reply_queue_msg(
    int rq_contact,
    uint8_t *resp, int p, int enc_len,
    uint8_t *msg_id, uint8_t msgIdLen)
{
    ESP_LOGI(TAG_APP, "   Decrypting REPLY QUEUE message for contact [%d]...", rq_contact);
    // Session 47: Only show status during active handshake, not normal messages
    if (!is_42d_done(rq_contact))
        smp_notify_ui_status("Decrypting...");

    uint8_t *e2e_plain = NULL;
    size_t e2e_plain_len = 0;
    int e2e_ret = -99;

    reply_queue_t *rq = reply_queue_get(rq_contact);
    if (rq && rq->valid) {
        uint8_t new_peer[32];
        bool new_peer_found = false;

        e2e_ret = smp_e2e_decrypt_reply_message_ex(
            &resp[p], enc_len, msg_id, msgIdLen,
            rq->shared_secret,
            rq->e2e_private,
            rq->e2e_peer_public,
            rq->e2e_peer_valid,
            new_peer, &new_peer_found,
            &e2e_plain, &e2e_plain_len);

        if (new_peer_found) {
            memcpy(rq->e2e_peer_public, new_peer, 32);
            rq->e2e_peer_valid = true;
            reply_queue_save(rq_contact);
            ESP_LOGI(TAG_APP, "   RQ[%d] peer E2E key updated + saved", rq_contact);
        }
    }

    if (e2e_ret == 0 && e2e_plain) {
        int hs_contact = rq_contact;
        ESP_LOGI(TAG_APP, "   Reply Queue: handshake for contact [%d]", hs_contact);

        ratchet_set_active(hs_contact);
        handshake_set_active(hs_contact);
        ESP_LOGI(TAG_APP, "   35a: Active slot set to [%d] BEFORE agent_process", hs_contact);

        bool fast_conf = false;
        smp_agent_process_message(e2e_plain, e2e_plain_len,
               &contacts_db.contacts[hs_contact], &fast_conf);
        free(e2e_plain);
        if (fast_conf && !is_42d_done(hs_contact)) {
            // Fast handshake: the peer secured our reply queue with SKEY
            // and confirmed without a key. No KEY, no HELLO.
            app_hs_connected(hs_contact, "fast handshake, both queues secured by their sender");
        }
    } else {
        ESP_LOGE(TAG_APP, "   Reply Queue decrypt failed! ret=%d", e2e_ret);
    }

    // ACK Reply Queue with per-contact auth keys
    {
        reply_queue_t *ack_rq = reply_queue_get(rq_contact);
        if (ack_rq && ack_rq->valid) {
            app_send_ack(ack_rq->rcv_id, ack_rq->rcv_id_len,
                         msg_id, msgIdLen, ack_rq->rcv_auth_private);
        }
    }

    // Bug #30: removed subscribe_all after RQ MSG - subscriptions remain active
    ESP_LOGI(TAG_APP, "APP: skip subscribe_all after RQ MSG - subscriptions active");
    ESP_LOGI(TAG_APP, "APP: Reply Queue processing complete.");
}

static void app_handle_contact_queue_msg(
    contact_t *contact, bool is_reply_queue,
    uint8_t *resp, int p, int enc_len,
    uint8_t *msg_id, uint8_t msgIdLen)
{
    if (contact && contact->have_srv_dh && enc_len > crypto_box_MACBYTES) {
        int cq_contact_idx = (int)(contact - contacts_db.contacts);
        if (cq_contact_idx >= 0 && cq_contact_idx < MAX_CONTACTS) {
            ratchet_set_active(cq_contact_idx);
            handshake_set_active(cq_contact_idx);
        }

        ESP_LOGW(TAG_APP, "APP: Contact Queue decrypt for slot %d, enc_len=%d",
                 cq_contact_idx, enc_len);

        /* Session 49: During rotation QUSE_SENT, any MSG = QTEST */
        if (rotation_is_active() && cq_contact_idx >= 0 && cq_contact_idx < MAX_CONTACTS) {
            rotation_contact_state_t rs = rotation_get_contact_state(cq_contact_idx);
            if (rs == ROT_QUSE_SENT) {
                ESP_LOGI(TAG_APP, "");
                ESP_LOGI(TAG_APP, "      +----------------------------------------------+");
                ESP_LOGI(TAG_APP, "      |  [ROT] QTEST received from contact [%d]      |", cq_contact_idx);
                ESP_LOGI(TAG_APP, "      +----------------------------------------------+");
                rotation_mark_qtest_received(cq_contact_idx);
                /* ACK the QTEST message, but skip all decrypt */
                app_send_ack(contact->recipient_id, contact->recipient_id_len,
                             msg_id, msgIdLen, contact->rcv_auth_secret);
                return;
            }
        }

        /* Post-handshake messages need full pipeline: Layer 3+2+1.
         * Pre-handshake (AgentConfirmation) only need Layer 3.
         * Detection: is_42d_done means handshake completed -> full pipeline. */
        if (is_42d_done(cq_contact_idx) && home_relay.has_cq_e2e) {
            /* FULL PIPELINE: Layer 3 (Server) + Layer 2 (E2E) via smp_e2e,
             * then Layer 1 (Ratchet) via smp_agent. The E2E key is the one
             * a queue rotation handed out for this queue. */

            /* Ensure CQ E2E peer key is populated (from rotation QKEY) */
            if (!s_cq_e2e_peer_valid) {
                if (rotation_get_cq_peer_e2e(s_cq_e2e_peer_public)) {
                    s_cq_e2e_peer_valid = true;
                    ESP_LOGI(TAG_APP, "   CQ E2E peer key loaded from rotation");
                }
            }

            uint8_t cq_shared[32];
            if (crypto_box_beforenm(cq_shared, contact->srv_dh_public,
                                     contact->rcv_dh_secret) != 0) {
                ESP_LOGE(TAG_APP, "   CQ shared secret computation failed");
                goto fallback;
            }

            uint8_t *e2e_plain = NULL;
            size_t e2e_plain_len = 0;
            uint8_t new_peer[32];
            bool new_peer_found = false;

            int e2e_ret = smp_e2e_decrypt_reply_message_ex(
                &resp[p], enc_len, msg_id, msgIdLen,
                cq_shared,
                home_relay.cq_e2e_private,
                s_cq_e2e_peer_public,
                s_cq_e2e_peer_valid,
                new_peer, &new_peer_found,
                &e2e_plain, &e2e_plain_len);

            sodium_memzero(cq_shared, 32);

            if (new_peer_found) {
                memcpy(s_cq_e2e_peer_public, new_peer, 32);
                s_cq_e2e_peer_valid = true;
                ESP_LOGI(TAG_APP, "   CQ E2E peer key cached");
            }

            if (e2e_ret == 0 && e2e_plain) {
                ESP_LOGI(TAG_APP, "   CQ Full pipeline: Layer 3+2 OK (%zu bytes)", e2e_plain_len);
                smp_agent_process_message(e2e_plain, e2e_plain_len,
                    contact, NULL);
                free(e2e_plain);

                app_send_ack(contact->recipient_id, contact->recipient_id_len,
                             msg_id, msgIdLen, contact->rcv_auth_secret);
                return;
            }
            ESP_LOGW(TAG_APP, "   CQ E2E failed (ret=%d), falling back to Layer 3 only", e2e_ret);
            if (e2e_plain) free(e2e_plain);
        }

fallback:;
        /* FALLBACK: Layer 3 only (handshake messages, AgentConfirmation) */
        uint8_t *plain = heap_caps_malloc(enc_len, MALLOC_CAP_SPIRAM);
        if (plain) {
            int plain_len = 0;
            if (decrypt_smp_message(contact, &resp[p], enc_len,
                                    msg_id, msgIdLen, plain, &plain_len)) {
                ESP_LOGI(TAG_APP, "   SMP Decrypt OK! (%d bytes)", plain_len);
                if (parse_agent_message(contact, plain, plain_len) < 0) {
                    /* Invitation not answered: keep it on the relay. */
                    heap_caps_free(plain);
                    app_invitation_retry_later();
                    return;
                }
                s_inv_retry_pause_ms = 0;
            } else {
                ESP_LOGE(TAG_APP, "   Decrypt FAILED!");
            }
            heap_caps_free(plain);
        } else {
            ESP_LOGE(TAG_APP, "   Failed to allocate decrypt buffer!");
        }

        app_send_ack(contact->recipient_id, contact->recipient_id_len,
                     msg_id, msgIdLen, contact->rcv_auth_secret);
    } else if (!is_reply_queue) {
        ESP_LOGW(TAG_APP, "   Cannot decrypt - contact=[%d], have_srv_dh=%d, enc_len=%d",
                 (contact ? (int)(contact - contacts_db.contacts) : -1),
                 contact ? contact->have_srv_dh : -1,
                 enc_len);
    }
}

void smp_app_run(void)
{
    uint8_t *local_block = NULL;
    app_init_run(&local_block);
    if (!local_block) return;

    while (!s_stop) {
        app_process_deferred_work();
        /* Phone 18t: without a relay connection a message waits in the
         * outbox (stored), and is sent after the next connection */
        app_process_send_queue();
        msg_act_process(app_offline());          /* Phone 23b: edits, deletions, reactions */
        app_payload_process(app_offline());      /* Phone 27: App payloads */
        if (chat_local_process() && core_events_on()) {      /* Phone 23c: unread, clear history, security code */
            sg_event_t evt = {0};
            evt.type = SG_EVT_CHATS_CHANGED;
            core_emit(&evt);
        }
        outbox_flush(app_offline());
#if CONFIG_SIMPLEGO_FILES
        sg_outfile_app_work(app_offline());     /* Phone 18f: files being sent */
#endif
#if CONFIG_SIMPLEGO_TEST_LINK_PASTE && !CONFIG_SIMPLEGO_TEST_SERIAL_BY_DEVICE
        app_test_serial_poll();
#endif

        /* Fix 3: Restore Reply Queue subscriptions after rotation completes.
         * During rotation, RQ SUBs are skipped (SRAM conservation).
         * Trigger a clean reconnect which will subscribe everything fresh. */
        if (rotation_rq_subs_needed()) {
            ESP_LOGI(TAG_APP, "[ROT] Rotation complete - triggering reconnect for RQ subscriptions");
            smp_tls_shutdown(s_ssl);
        }

        // Read frame from ring buffer (blocking with timeout)
        size_t item_size = 0;
        void *item = xRingbufferReceive(net_to_app_buf, &item_size, pdMS_TO_TICKS(1000));
        if (!item) continue;

        // Copy to local buffer and return ring buffer item immediately
        if (item_size > SMP_BLOCK_SIZE + 2) item_size = SMP_BLOCK_SIZE + 2;
        memcpy(local_block, item, item_size);
        vRingbufferReturnItem(net_to_app_buf, item);
        if (item_size == 1 && local_block[0] == APP_WAKE_MARK) continue;   /* app_wake() */

        // Transport-Parsing
        int content_len = (int)item_size - 2;
        if (content_len < 4) { ESP_LOGW(TAG_APP, "Frame too short: %d bytes", content_len); continue; }
        uint8_t *resp = local_block + 2;
        int p = 0;

        // txCount + 2 skip bytes
        if (p + 3 > content_len) { ESP_LOGW(TAG_APP, "Frame truncated at txCount"); continue; }
        uint8_t tx_count = resp[p]; p++;
        (void)tx_count;
        p += 2;

        if (p >= content_len) { ESP_LOGW(TAG_APP, "Frame truncated at authLen"); continue; }
        int authLen = resp[p++];
        if (p + authLen > content_len) { ESP_LOGW(TAG_APP, "Frame truncated in auth"); continue; }
        p += authLen;

        if (p >= content_len) { ESP_LOGW(TAG_APP, "Frame truncated at corrLen"); continue; }
        int corrLen = resp[p++];
        if (p + corrLen > content_len) { ESP_LOGW(TAG_APP, "Frame truncated in corr"); continue; }
        p += corrLen;

        if (p >= content_len) { ESP_LOGW(TAG_APP, "Frame truncated at entLen"); continue; }
        int entLen = resp[p++];
        if (p + entLen > content_len) { ESP_LOGW(TAG_APP, "Frame truncated in entity"); continue; }
        uint8_t entity_id[24];
        if (entLen > 24) entLen = 24;
        memcpy(entity_id, &resp[p], entLen);
        p += entLen;

        // Contact + Reply Queue Lookup
        int contact_idx = find_contact_by_recipient_id(entity_id, entLen);
        contact_t *contact = (contact_idx >= 0) ? &contacts_db.contacts[contact_idx] : NULL;

        int rq_contact = find_reply_queue_by_rcv_id(entity_id, entLen);
        bool is_reply_queue = (rq_contact >= 0);

        if (is_reply_queue)
            ESP_LOGI(TAG_APP, "MSG on REPLY_Q for contact [%d]", rq_contact);

        // Session 47 2d: Notify UI at first sign of activity after QR scan.
        // Contact Queue MSG arrives ~1s after scan (invitation response).
        // Reply Queue MSG arrives ~9s later (confirmation).
        // Fire on whichever comes first, but only once per contact.
        {
            int scanned_idx = -1;
            // Path A: Contact Queue MSG for the contact being created
            if (!is_reply_queue && contact &&
                contact_idx >= 0 && s_handshake_contact_idx >= 0 &&
                contact_idx == s_handshake_contact_idx &&
                !is_42d_done(contact_idx)) {
                scanned_idx = contact_idx;
            }
            // Path B: Reply Queue MSG for any new contact (fallback)
            if (scanned_idx < 0 && is_reply_queue &&
                rq_contact >= 0 && !is_42d_done(rq_contact)) {
                scanned_idx = rq_contact;
            }
            if (scanned_idx >= 0) {
                int byte = scanned_idx / 8;
                int bit = scanned_idx % 8;
                if (!(s_scanned_notified[byte] & (1 << bit))) {
                    s_scanned_notified[byte] |= (1 << bit);
                    smp_notify_ui_connect_scanned(scanned_idx);
                }
            }
        }

        // Command dispatch
        /* The command of this (first) transmission ends with it. */
        int tx_end = 3 + ((resp[1] << 8) | resp[2]);
        if (tx_end > content_len) tx_end = content_len;
        int cmd_len = tx_end > p ? tx_end - p : 0;

        if (smp_cmd_is_ok(&resp[p], cmd_len)) {
            ESP_LOGI(TAG_APP, "APP: OK [%d]%s", (contact ? (int)(contact - contacts_db.contacts) : -1),
                     is_reply_queue ? " reply_q" : "");
        }
        else if (p + 2 < content_len && resp[p] == 'E' && resp[p+1] == 'N' && resp[p+2] == 'D') {
            ESP_LOGI(TAG_APP, "APP: END [%d]%s", (contact ? (int)(contact - contacts_db.contacts) : -1),
                     is_reply_queue ? " reply_q" : "");
        }
        else if (p + 3 < content_len && resp[p] == 'M' && resp[p+1] == 'S' && resp[p+2] == 'G' && resp[p+3] == ' ') {
            p += 4;

            if (p >= content_len) { ESP_LOGW(TAG_APP, "Frame truncated at msgIdLen"); continue; }
            uint8_t msgIdLen = resp[p++];
            uint8_t msg_id[SMP_MSG_ID_MAX];
            memset(msg_id, 0, sizeof(msg_id));
            /* The msgId goes back unchanged in ACK: a length we cannot
             * hold would be cut and the ACK refused, so the frame is
             * dropped instead (the relay delivers it again). */
            if (msgIdLen == 0 || msgIdLen > SMP_MSG_ID_MAX) {
                ESP_LOGW(TAG_APP, "MSG with msgId length %u dropped", msgIdLen);
                continue;
            }
            if (p + msgIdLen > content_len) { ESP_LOGW(TAG_APP, "Frame truncated in msgId"); continue; }
            memcpy(msg_id, &resp[p], msgIdLen);
            p += msgIdLen;

            int enc_len = content_len - p;

            ESP_LOGW(TAG_APP, "APP: MSG for [%d] reply_q=%d, enc_len=%d",
                     (contact ? (int)(contact - contacts_db.contacts) : -1), is_reply_queue, enc_len);

            if (is_reply_queue && enc_len > crypto_box_MACBYTES)
                app_handle_reply_queue_msg(rq_contact, resp, p, enc_len, msg_id, msgIdLen);

            app_handle_contact_queue_msg(contact, is_reply_queue, resp, p, enc_len, msg_id, msgIdLen);
        }
        else if (smp_cmd_resp_kind(&resp[p], cmd_len) == SMP_RESP_DELD) {
            /* One of our queues was deleted (by the relay operator or another
             * client): stop subscribing it and tell the user. */
            if (contact_idx >= 0)
                smp_contact_problem(contact_idx, CONTACT_HS_CQ_GONE, NULL);
            else if (rq_contact >= 0)
                smp_contact_problem(rq_contact, CONTACT_HS_RQ_GONE, NULL);
            else
                ESP_LOGW(TAG_APP, "APP: DELD for an unknown queue");
        }
        else if (smp_cmd_resp_kind(&resp[p], cmd_len) == SMP_RESP_ERR) {
            /* An answer to SUB or ACK on one of our queues. */
            smp_err_t err;
            smp_cmd_parse_err(&resp[p], cmd_len, &err);
            int idx = contact_idx >= 0 ? contact_idx : rq_contact;
            ESP_LOGE(TAG_APP, "APP: ERR %s [%d]%s", err.code, idx, is_reply_queue ? " reply_q" : "");
            if (idx >= 0 && err.kind == SMP_ERR_BLOCKED) {
                smp_contact_problem(idx, CONTACT_HS_BLOCKED, &err);
            } else if (idx >= 0 && err.kind == SMP_ERR_AUTH && !smp_servers_test_relay_set()) {
                /* Our signature is right, so the queue no longer exists.
                 * Not in a test relay build: there the stored queues are
                 * on the home relay, not on the relay this run talks to. */
                smp_contact_problem(idx, contact_idx >= 0 ? CONTACT_HS_CQ_GONE
                                                          : CONTACT_HS_RQ_GONE, NULL);
            }
        }
        else {
            ESP_LOGW(TAG_APP, "APP: Unknown cmd=%c%c%c",
                     (p < content_len) ? resp[p] : '?',
                     (p+1 < content_len) ? resp[p+1] : '?',
                     (p+2 < content_len) ? resp[p+2] : '?');
        }
    }

    /* the core stops: what waited for the next turn is stored now */
    app_store_pending();
    ESP_LOGI(TAG_APP, "App logic: stopped");
    heap_caps_free(local_block);
}


// --- Public API ---

int smp_tasks_init(void)
{
    ESP_LOGI(TAG, "Initializing task infrastructure...");
    log_heap("before_init");

    // Initialize frame pool (4 x 4KB = 16KB in PSRAM)
    smp_frame_pool_init();
    ESP_LOGI(TAG, "  Frame pool: %d frames available (PSRAM)",
             smp_frame_pool_available());
    log_heap("after_pool");

    // Create ring buffers in PSRAM (NOSPLIT = items not split across wrap)
    net_to_app_buf = xRingbufferCreateWithCaps(NET_TO_APP_BUF_SIZE,
                                                RINGBUF_TYPE_NOSPLIT,
                                                MALLOC_CAP_SPIRAM);
    if (!net_to_app_buf) {
        ESP_LOGE(TAG, "Failed to create net_to_app ring buffer");
        return -1;
    }

    app_to_net_buf = xRingbufferCreateWithCaps(APP_TO_NET_BUF_SIZE,
                                                RINGBUF_TYPE_NOSPLIT,
                                                MALLOC_CAP_SPIRAM);
    if (!app_to_net_buf) {
        ESP_LOGE(TAG, "Failed to create app_to_net ring buffer");
        vRingbufferDeleteWithCaps(net_to_app_buf);
        net_to_app_buf = NULL;
        return -1;
    }

    ESP_LOGI(TAG, "  Ring buffers (PSRAM): net->app %dB, app->net %dB",
             NET_TO_APP_BUF_SIZE, APP_TO_NET_BUF_SIZE);

    // Events to the UI from here on (as the UI queue did before)
    s_events_on = true;

    log_heap("after_init");

    return 0;
}

int smp_tasks_start(smp_session_t *session)
{
    s_owner = xEventGroupCreateStatic(&s_owner_buf);
    /* Phone 17b: the relay's state starts fresh with the core: after a lock
     * the last run's ONLINE would show until the first attempt */
    smp_relay_set_state(session && session->tls ? SMP_RELAY_ONLINE : SMP_RELAY_CONNECTING, 0);
    if (session && session->tls) {
        /* Take over the connection */
        s_main = *session;
        sodium_memzero(session, sizeof(*session));
        s_ssl = s_main.tls;
        memcpy(s_session_id, s_main.session_id, 32);
        xEventGroupSetBits(s_owner, OWN_TO_NET);       // network task owns s_main
    } else {
        /* Phone 15: no connection yet. The App Task owns the (empty) main
         * connection and connects as on a reconnect, while the chats, the
         * history and the vault already work. */
        s_ssl = NULL;
        xEventGroupSetBits(s_owner, OWN_TO_APP);
    }

    ESP_LOGI(TAG, "Starting tasks (all in PSRAM)...");
    log_heap("before_tasks");

    // Network task on CONFIG_SIMPLEGO_CORE_NET_TASK_CORE (default: core 0,
    // stack in PSRAM)
    BaseType_t ret = xTaskCreatePinnedToCoreWithCaps(
        network_task, "net_task",
        NETWORK_TASK_STACK, NULL,
        NETWORK_TASK_PRIO, &network_task_handle, CONFIG_SIMPLEGO_CORE_NET_TASK_CORE,
#if CONFIG_SIMPLEGO_CORE_NET_TASK_STACK_PSRAM
        MALLOC_CAP_SPIRAM);
#else
        MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
#endif
    if (ret != pdPASS) {
        ESP_LOGE(TAG, "Failed to create network task");
        return -1;
    }

    // App logic: NOT a separate task anymore!
    // Runs on main task (64KB Internal SRAM stack) because NVS writes
    // crash with PSRAM stack (SPI Flash disables cache = PSRAM inaccessible)
    // simplego_core_run() calls smp_app_run() after smp_tasks_start()

    ESP_LOGI(TAG, "Tasks started (net PSRAM, app on main task)");
    log_heap("after_tasks");

    return 0;
}

void smp_tasks_request_stop(void)
{
    s_stop = true;
    if (s_owner) xEventGroupSetBits(s_owner, OWN_STOP);
    app_wake();
}

bool smp_tasks_stopping(void)
{
    return s_stop;
}

int smp_tasks_stop(void)
{
    /* The Network Task first: it may still read the main connection.
     * Every stream is shut down already (sg_core_transport_stop), so its
     * read returns within a second. */
    if (network_task_handle) {
        EventBits_t b = s_owner ? xEventGroupWaitBits(s_owner, NET_DONE, pdFALSE, pdTRUE,
                                                      pdMS_TO_TICKS(5000)) : 0;
        if (!(b & NET_DONE)) {
            ESP_LOGE(TAG, "the Network Task did not stop");
            return -1;
        }
        vTaskDeleteWithCaps(network_task_handle);
        network_task_handle = NULL;
    }
#if CONFIG_SIMPLEGO_TEST_RX_LOAD
    if (sg_rxload_stop() != 0) return -1;
#endif

    /* every connection the App Task owns */
    s_ssl = NULL;
    smp_server_disconnect(&s_main);
    if (s_rot.tls) app_rotation_disconnect();
    peer_disconnect();

    /* their memory goes back to the heap, which the caller zeroes */
    if (net_to_app_buf) {
        vRingbufferDeleteWithCaps(net_to_app_buf);
        net_to_app_buf = NULL;
    }
    if (app_to_net_buf) {
        vRingbufferDeleteWithCaps(app_to_net_buf);
        app_to_net_buf = NULL;
    }
    if (s_send_queue) {
        core_outgoing_t out;
        while (xQueueReceive(s_send_queue, &out, 0) == pdTRUE) outgoing_free(&out);
        vQueueDelete(s_send_queue);
        s_send_queue = NULL;
    }
    smp_frame_pool_deinit();
    if (s_owner) {
        vEventGroupDelete(s_owner);
        s_owner = NULL;
    }
    ESP_LOGI(TAG, "tasks stopped, connections closed");
    return 0;
}
