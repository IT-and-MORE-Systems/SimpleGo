/**
 * SimpleGo - simplego_core.h
 * The public API of the SimpleGo protocol core.
 *
 * The core speaks SimpleX (SMP relays, agent protocol, double ratchet,
 * contacts, chat history). It has no screen: a device's UI receives what
 * happens as events (simplego_core_set_event_handler) and asks the core to
 * act through the functions below. See docs/ARCHITECTURE.md.
 *
 * Copyright (C) 2026 Sascha Dämgen, IT & MORE Systems
 * SPDX-License-Identifier: AGPL-3.0
 */
#ifndef SIMPLEGO_CORE_H
#define SIMPLEGO_CORE_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/*============================================================================
 * EVENTS (core -> UI)
 *==========================================================================*/

/** What happened. text and contact_idx as noted; other fields are 0. */
typedef enum {
    SG_EVT_MESSAGE = 0,     /* chat message: text, is_outgoing, msg_seq, contact_idx */
    SG_EVT_SET_CONTACT,     /* contact name for the chat header: text */
    SG_EVT_DELIVERY_STATUS, /* outgoing message msg_seq has a new status */
    SG_EVT_SHOW_QR,         /* own invitation to show: text = link (short if made) */
    SG_EVT_UPDATE_STATUS,   /* progress or problem to show: text */
    SG_EVT_SWITCH_CONTACT,  /* the active contact changed: contact_idx, text = name */
    SG_EVT_HISTORY_BATCH,   /* history of contact_idx loaded (smp_history_batch) */
    SG_EVT_CONNECT_SCANNED, /* someone used our invitation: contact_idx */
    SG_EVT_CONNECT_NAME,    /* the new contact's name arrived: contact_idx, text */
    SG_EVT_CONNECT_DONE,    /* contact_idx is fully connected */
    SG_EVT_SHOW_QR_FULL,    /* the full invitation link is ready (smp_get_qr_full) */
    SG_EVT_LINK_PREVIEW,    /* link data fetched: text = name, contact_idx = 'i' or 'a' */
    SG_EVT_LINK_ERROR,      /* joining a link failed: text */
    SG_EVT_LINK_DONE,       /* joining a link: confirmation or request sent: text */
    SG_EVT_LINK_PASTE,      /* test builds: a link from the serial console: text */
    SG_EVT_LINK_CONFIRM,    /* test builds: confirm the preview from the serial console */
    SG_EVT_BOOT_STATUS,     /* start-up progress: text (empty: unchanged), progress */
} sg_event_type_t;

/** Delivery status of an outgoing message */
typedef enum {
    MSG_STATUS_SENDING = 0, /* queued, not yet sent */
    MSG_STATUS_SENT,        /* the relay accepted it */
    MSG_STATUS_DELIVERED,   /* the contact received it (receipt) */
    MSG_STATUS_FAILED,      /* sending failed */
} msg_delivery_status_t;

typedef struct {
    sg_event_type_t type;
    bool is_outgoing;               /* SG_EVT_MESSAGE: true = ours */
    msg_delivery_status_t status;   /* SG_EVT_MESSAGE, SG_EVT_DELIVERY_STATUS */
    int contact_idx;
    uint32_t msg_seq;               /* the UI's sequence number of a message */
    int progress;                   /* SG_EVT_BOOT_STATUS: 0..100, -1 = unchanged */
    char text[256];
} sg_event_t;

/**
 * Receives the core's events. Called from the core's tasks (network task,
 * app task, any core), so it must not block for long and must not call
 * into the UI toolkit unless that call is safe from any task: copy the
 * event to the UI's own queue. The event is only valid during the call.
 */
typedef void (*sg_event_handler_t)(const sg_event_t *evt, void *ctx);

/** Register the event handler (one; NULL removes it). SG_EVT_BOOT_STATUS
 *  is delivered at once; the other events from the start of the app tasks
 *  on (inside simplego_core_run), earlier ones are dropped. */
void simplego_core_set_event_handler(sg_event_handler_t handler, void *ctx);

/*============================================================================
 * START
 *
 * A device starts the core in this order (the T-Deck: devices/t_deck_plus,
 * main/main.c):
 *   simplego_core_init()            crypto, before anything else
 *   nvs_flash_init()                device: plain or encrypted NVS
 *   simplego_core_load()            stored settings, state arrays in PSRAM
 *   (display and UI, register the event handler)
 *   simplego_core_mount_storage()   SD card through the platform
 *   (network up: sg_platform_network_up() true, clock set when possible)
 *   simplego_core_run()             connect, subscribe, app loop: blocks
 *==========================================================================*/

#define SIMPLEGO_CORE_VERSION "0.4.0-beta"

/** The core's version, e.g. "0.4.0-beta". */
const char *simplego_core_version(void);

/** Entropy pool, libsodium, X448, TLS. Returns 0 or -1 (do not go on). */
int simplego_core_init(void);

/** After NVS: the core's storage, the time zone, contact, ratchet,
 *  handshake and reply queue arrays in PSRAM. Returns 0 or -1. */
int simplego_core_load(void);

/** Mount the SD card (sg_platform_sd_mount) under the storage bus lock. */
void simplego_core_mount_storage(void);

/** Post-quantum task, relays, restore the session, connect to the home
 *  relay (waiting for the network, retrying), subscribe, start the
 *  network task and run the app logic on the calling task, which needs an
 *  internal RAM stack. Returns only when the app loop ends. */
void simplego_core_run(void);

/*============================================================================
 * COMMANDS (UI -> core)
 *==========================================================================*/

/** Send text to the active contact. ui_seq is the UI's number of the
 *  message (SG_EVT_DELIVERY_STATUS refers to it; 0 if the UI does not
 *  track it). Copies the text; any task. Returns 0 if queued, -1 if the
 *  queue is full or the text is empty. */
int simplego_core_send_text(const char *text, uint32_t ui_seq);

#ifdef __cplusplus
}
#endif

#endif /* SIMPLEGO_CORE_H */
