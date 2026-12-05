/**
 * SimpleGo - smp_tasks.h
 * FreeRTOS task management and UI event bridge interface
 *
 * Copyright (C) 2026 Sascha Dämgen, IT & MORE Systems
 * SPDX-License-Identifier: AGPL-3.0
 */
#ifndef SMP_TASKS_H
#define SMP_TASKS_H

#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "freertos/queue.h"
#include "freertos/ringbuf.h"
#include "smp_tls.h"
#include "smp_network.h"   // smp_session_t
#include "simplego_core.h" // events, msg_delivery_status_t

// Task stack sizes (all allocated in PSRAM)
#define NETWORK_TASK_STACK  (32 * 1024)  // Session 34: reply_queue_create + add_contact + subscribe
// App logic runs on main task (64KB Internal SRAM stack, needed for NVS writes)

// Task priorities (higher = more important)
#define NETWORK_TASK_PRIO   7
// App logic: main task priority (not configurable here)

// Ring buffer sizes
// Phase 3: net->app carries full SMP blocks (SMP_BLOCK_SIZE = 16384)
// NOSPLIT ring buffers have significant internal overhead (headers, alignment, free-block)
// 2x block size gives room for at least 1 frame plus management overhead
#define NET_TO_APP_BUF_SIZE (2 * 16384 + 4096)
#define APP_TO_NET_BUF_SIZE 1024

// Task handles (extern for status queries)
extern TaskHandle_t network_task_handle;

// Ring buffer handles
extern RingbufHandle_t net_to_app_buf;
extern RingbufHandle_t app_to_net_buf;

/**
 * Initialize task infrastructure (queues, ring buffers, frame pool).
 * Call BEFORE smp_tasks_start().
 *
 * @return 0 on success, -1 on error
 */
int smp_tasks_init(void);

/**
 * Start all tasks after successful smp_connect().
 * Network task on Core 0; the app logic runs on the caller (smp_app_run).
 *
 * @param session  Authenticated relay connection from smp_server_connect().
 *                 The tasks take it over; *session is cleared.
 * @return 0 on success, -1 on error
 */
int smp_tasks_start(smp_session_t *session);

/**
 * Graceful shutdown of all tasks.
 */
void smp_tasks_stop(void);

/*============================================================================
 * MAIN RELAY STATE (for the screen)
 *==========================================================================*/

typedef enum {
    SMP_RELAY_ONLINE = 0,
    SMP_RELAY_CONNECTING,   /* attempt running */
    SMP_RELAY_WAITING,      /* failed or refused, next attempt pending */
} smp_relay_state_t;

/** Set by the connection code (boot connect, reconnect). retry_in_ms
 *  is the pause before the next attempt (WAITING only). */
void smp_relay_set_state(smp_relay_state_t st, uint32_t retry_in_ms);

/** Read from any task; *retry_in_s (may be NULL) gets the seconds left. */
smp_relay_state_t smp_relay_get_state(uint32_t *retry_in_s);

/** Short text for a status line while not online, or NULL when online. */
const char *smp_relay_status_text(char *buf, size_t cap);

/**
 * Run app logic (ring buffer read, parse, decrypt, ACK, text queued by
 * simplego_core_send_text).
 * MUST be called from main task (needs Internal SRAM stack for NVS writes).
 * This function blocks (infinite loop) until connection error.
 */
void smp_app_run(void);

/*============================================================================
 * UI EVENT BRIDGE (Session 32: Demonstration Mode)
 *==========================================================================*/

/** Push functions (safe to call from any task on any core) */
void smp_notify_ui_message(const char *text, bool is_outgoing, uint32_t msg_seq, int contact_idx);
void smp_notify_ui_contact(const char *name);
void smp_notify_ui_delivery_status(uint32_t msg_seq, msg_delivery_status_t status);

/** Show QR code on connect screen */
void smp_notify_ui_show_qr(const char *invite_link);

/** The full contact link of the invitation shown, as the alternative to
 *  its short link (kept in PSRAM: longer than a UI event's text). */
void smp_notify_ui_show_qr_full(const char *link);

/** UI task: copy the full contact link (SG_EVT_SHOW_QR_FULL). Returns its
 *  length, 0 if there is none. */
size_t smp_get_qr_full(char *out, size_t cap);

/** Joining a short link (App Task): fetch and verify its link data; the
 *  UI gets SG_EVT_LINK_PREVIEW or SG_EVT_LINK_ERROR. Returns -1 if busy. */
int smp_request_link_fetch(const char *text);

/** The user confirmed the preview: join (SG_EVT_LINK_DONE or _ERROR). */
void smp_request_link_join(void);

/** The user left the preview: forget the link. */
void smp_request_link_cancel(void);

/** Update status text on connect screen */
void smp_notify_ui_status(const char *status_text);

/** Boot progress (SG_EVT_BOOT_STATUS), delivered even before
 *  smp_tasks_init. text NULL or progress -1: unchanged. */
void smp_notify_boot_status(const char *text, int progress);

/* A queue of contact idx is gone or blocked: set the flag (one of
 * CONTACT_HS_PEER_GONE, _BLOCKED, _CQ_GONE, _RQ_GONE), log it and tell the
 * user, once per flag. err may be NULL (BLOCKED: reason and ttl). Any task. */
struct smp_err_s;
void smp_contact_problem(int idx, uint8_t flag, const struct smp_err_s *err);

/** 35e: Switch chat view to different contact (thread-safe, uses UI queue) */
void smp_notify_ui_switch_contact(int contact_idx, const char *name);

/** Session 47 2d: Notify UI that someone scanned our QR code (first reply queue MSG) */
void smp_notify_ui_connect_scanned(int contact_idx);

/** Session 47 2d: Notify UI that peer display name was received */
void smp_notify_ui_connect_name(int contact_idx, const char *name);

/** Session 47 2d: Notify UI that contact handshake is fully complete */
void smp_notify_ui_connect_done(int contact_idx);

/**
 * @brief Register mapping between UI sequence and protocol msg_id
 * Called after successful send to enable receipt matching
 */
void smp_register_msg_mapping(uint32_t ui_seq, uint64_t protocol_msg_id);

/**
 * @brief Notify UI that a delivery receipt was received
 * Looks up the seq by msg_id and pushes DELIVERED status
 */
void smp_notify_receipt_received(uint64_t protocol_msg_id);

/**
 * @brief Set which contact is currently active for sending
 * Called by UI when user selects a contact from the list.
 * @param idx  Index into contacts_db.contacts[]
 */
void smp_set_active_contact(int idx);

/**
 * @brief Get currently active contact index
 * @return Index into contacts_db.contacts[], or 0 if none set
 */
int smp_get_active_contact(void);

/**
 * @brief Request creation of a new contact via Network Task
 * Thread-safe: sends command via ring buffer, can be called from any task.
 * @param name  Display name for the new contact
 * @return 0 on success (command queued), -1 on error
 */
int smp_request_add_contact(const char *name);

/**
 * @brief Reset the rotation completion guard (s_complete_logged).
 * Must be called at the start of each new rotation so the live-switch
 * block in app_rotation_step() can fire again.
 */
void smp_tasks_reset_rotation_guard(void);

/**
 * @brief Get slot index of a pending (not yet scanned) contact.
 * @return Slot index (0-127), or -1 if no pending contact
 */
int smp_get_pending_contact_slot(void);

/**
 * @brief Abort a pending contact that was never scanned.
 * Sets deferred delete flag for App Task (NVS-safe).
 * Called from UI when user goes back from Connect screen without scan.
 */
void smp_abort_pending_contact(void);

/*============================================================================
 * Session 37: History Load (App Task -> UI via shared buffer)
 *
 * Flow:
 *   1. UI calls smp_request_load_history(slot)     -- sets volatile flag
 *   2. App Task polls flag, calls smp_history_load_recent()
 *   3. App Task fills shared buffer, sends SG_EVT_HISTORY_BATCH
 *   4. UI timer reads shared buffer, creates bubbles, clears buffer
 *==========================================================================*/

/** Shared buffer for history batch (written by App Task, read by UI timer) */
#include "smp_history.h"
extern history_message_t *smp_history_batch;       // PSRAM-allocated array
extern int                smp_history_batch_count;  // Number of messages in batch
extern int                smp_history_batch_slot;   // Contact slot this batch belongs to

/**
 * @brief Request history load for a contact slot.
 * Thread-safe: sets a volatile flag polled by App Task.
 * Called from UI context (on_contact_click).
 * @param slot  Contact slot index (0-127)
 */
void smp_request_load_history(int slot);

#endif // SMP_TASKS_H
