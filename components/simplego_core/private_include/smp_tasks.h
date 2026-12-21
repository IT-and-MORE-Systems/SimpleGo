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
#ifdef CONFIG_SIMPLEGO_CORE_NET_TASK_STACK
#define NETWORK_TASK_STACK  CONFIG_SIMPLEGO_CORE_NET_TASK_STACK  // Phone 19d: Kconfig (the P4 16 KB)
#else
#define NETWORK_TASK_STACK  (32 * 1024)  // Session 34: reply_queue_create + add_contact + subscribe
#endif
// App logic runs on main task (64KB Internal SRAM stack, needed for NVS writes)

// Task priorities (higher = more important)
#define NETWORK_TASK_PRIO   7
// App logic: main task priority (not configurable here)

// Ring buffer sizes
// Phase 3: net->app carries full SMP blocks (SMP_BLOCK_SIZE = 16384), in
// PSRAM. The App Task takes seconds per message (decrypt, receipt, history),
// so a burst from several contacts waits here: room for 8 full frames with
// the NOSPLIT headers and alignment. A frame that still finds no room is
// dropped and its queue subscribed again (sub_note_dropped).
#define NET_TO_APP_BUF_SIZE (8 * (16384 + 2 + 16) + 4096)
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
 * Ask the tasks to end (any task): the Network Task leaves its loop, the
 * app loop (smp_app_run) returns at its next turn.
 */
void smp_tasks_request_stop(void);

/** True once smp_tasks_request_stop() was called. */
bool smp_tasks_stopping(void);

/**
 * After smp_app_run() returned (on its task): delete the Network Task,
 * close every relay connection, delete the ring buffers, the send queue
 * and the frame pool.
 * @return 0, or -1 if the Network Task did not end (it is left running)
 */
int smp_tasks_stop(void);

/*============================================================================
 * MAIN RELAY STATE (for the screen)
 *==========================================================================*/

typedef enum {
    SMP_RELAY_ONLINE = 0,
    SMP_RELAY_CONNECTING,   /* attempt running */
    SMP_RELAY_WAITING,      /* failed or refused, next attempt pending */
    SMP_RELAY_NOT_READY,    /* the transport (Tor) is not ready: no attempt,
                             * no back-off; tried again once it is */
} smp_relay_state_t;

/** Set by the connection code (boot connect, reconnect). retry_in_ms
 *  is the pause before the next attempt (WAITING only). */
void smp_relay_set_state(smp_relay_state_t st, uint32_t retry_in_ms);

/** ESP32-P4: the last PING's round trip in ms, -1 none yet (Phone 19e). */
int32_t smp_relay_answer_ms(void);

/** Phone 27c: seconds without traffic before the PING on the home relay
 *  connection (checked by simplego_core_set_keepalive); any task. */
void smp_tasks_set_ping_idle(uint32_t seconds);
uint32_t smp_tasks_ping_idle(void);

/** PINGs the network task sent since start (test console). */
uint32_t smp_tasks_pings_sent(void);

/** Read from any task; *retry_in_s (may be NULL) gets the seconds left. */
smp_relay_state_t smp_relay_get_state(uint32_t *retry_in_s);

// smp_relay_status_text: simplego_core.h

/**
 * Run app logic (ring buffer read, parse, decrypt, ACK, text queued by
 * simplego_core_send_text).
 * MUST be called from main task (needs Internal SRAM stack for NVS writes).
 * Returns when the core stops (smp_tasks_request_stop), after the pending
 * state is stored.
 */
void smp_app_run(void);

/*============================================================================
 * UI EVENT BRIDGE (Session 32: Demonstration Mode)
 *==========================================================================*/

/** Push functions (safe to call from any task on any core) */
void smp_notify_ui_message(const char *text, bool is_outgoing, uint32_t msg_seq, int contact_idx);
void smp_notify_ui_contact(const char *name);
void smp_notify_ui_delivery_status(uint32_t msg_seq, msg_delivery_status_t status,
                                   int contact_idx);

/** Show QR code on connect screen */
void smp_notify_ui_show_qr(const char *invite_link);

/** The full contact link of the invitation shown, as the alternative to
 *  its short link (kept in PSRAM: longer than a UI event's text). */
void smp_notify_ui_show_qr_full(const char *link);

// smp_get_qr_full, smp_request_link_fetch/_join/_cancel: simplego_core.h

/** Update status text on connect screen */
void smp_notify_ui_status(const char *status_text);

/** Boot progress (SG_EVT_BOOT_STATUS), delivered even before
 *  smp_tasks_init. text NULL or progress -1: unchanged. */
void smp_notify_boot_status(const char *text, int progress);

/** SG_EVT_FILE for the device (xftp_rx.c), any task. */
void smp_notify_file(int slot, const char *msg_id);
/** Phone 18f: a file being sent changed (SG_EVT_FILE_OUT): its chat line
 *  was written, it was sent, it failed or it was cancelled. */
void smp_notify_file_out(int slot, const char *msg_id);
/** Phone 18f: the App Task runs its next turn now (any task). */
void smp_app_wake(void);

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
 * @brief Register mapping between UI sequence and a contact's protocol msg_id
 * Called after successful send to enable receipt matching (agent msg ids
 * count per contact, so the contact is part of the key)
 */
void smp_register_msg_mapping(int contact, uint32_t ui_seq, uint64_t protocol_msg_id);

/**
 * @brief Notify UI that a delivery receipt was received
 * Looks up the seq by contact and msg_id and pushes DELIVERED status
 */
void smp_notify_receipt_received(int contact, uint64_t protocol_msg_id);

/* smp_set_active_contact, smp_get_active_contact (index into
 * contacts_db.contacts[], 0 if none set), smp_request_add_contact (thread
 * safe, via ring buffer): simplego_core.h */

/**
 * @brief Reset the rotation completion guard (s_complete_logged).
 * Must be called at the start of each new rotation so the live-switch
 * block in app_rotation_step() can fire again.
 */
void smp_tasks_reset_rotation_guard(void);

/* smp_get_pending_contact_slot, smp_abort_pending_contact (sets a deferred
 * delete flag for the App Task, NVS-safe): simplego_core.h */

/*============================================================================
 * Session 37: History Load (App Task -> UI via shared buffer)
 *
 * Flow:
 *   1. UI calls smp_request_load_history(slot)     -- sets volatile flag
 *   2. App Task polls flag, calls smp_history_load_recent()
 *   3. App Task fills shared buffer, sends SG_EVT_HISTORY_BATCH
 *   4. UI timer reads shared buffer, creates bubbles, clears buffer
 *==========================================================================*/

/* The shared batch smp_history_batch/_count/_slot and
 * smp_request_load_history (sets a volatile flag polled by the App Task):
 * simplego_core.h */

/* App Task: a message or a change to one was stored for slot. With
 * sg_history_set_live on and slot the chat open on the UI, its history
 * goes to the UI at once (not marked read): true */
bool smp_history_show_new(int slot);

/** Phone 18s: the wall clock (Unix s) if it is set (sg_time.h), else 0. */
int64_t sg_wall_now(void);

/** Phone 18s: the disappearing messages that were due go (boot and unlock,
 *  before the chat summaries are read). */
void sg_timed_boot_run(void);

/** Phone 19i: the ratchet array and the file index (simplego_core_load(),
 *  or the deferred chat state); 0 or -1 (the ratchet array) */
int sg_core_chats_core_load(void);
/** Phone 19i: simplego_core_defer_chats(true) for this unlock */
bool sg_core_chats_deferred(void);
#include "smp_history.h"

#endif // SMP_TASKS_H
