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
#include "esp_err.h"

#ifdef __cplusplus
extern "C" {
#endif

/*============================================================================
 * EVENTS (core -> UI)
 *==========================================================================*/

/** What happened. text and contact_idx as noted; other fields are 0. */
typedef enum {
    SG_EVT_MESSAGE = 0,     /* chat message: text, is_outgoing, msg_seq, contact_idx;
                             * Phone 27: text is the message's first 252 bytes and an
                             * ellipsis if it is longer (the history holds it whole) */
    SG_EVT_SET_CONTACT,     /* contact name for the chat header: text */
    SG_EVT_DELIVERY_STATUS, /* outgoing message msg_seq has a new status; contact_idx */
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
    SG_EVT_TEST_LINE,       /* test builds: a serial console line the core does not know: text */
    SG_EVT_CHATS_CHANGED,   /* the chat summaries were read again (sg_chat_summary) */
    SG_EVT_ENTROPY_FAILED,  /* the entropy source failed (sg_entropy.h): the system
                             * stops right after this event, on the failing task */
    SG_EVT_FILE,            /* a received file changed (description complete,
                             * cancelled, refused): contact_idx, text = its
                             * message id (sg_xftp.h) */
    SG_EVT_MSG_EXPIRED,     /* Phone 18s: a disappearing message's time is up: it is
                             * gone from the history (and its file from the vault);
                             * contact_idx, text = its message id */
    SG_EVT_FILE_OUT,        /* Phone 18f: a file being sent changed (queued, sent, failed,
                             * cancelled): contact_idx, text = its message id (sg_outfile.h) */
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
 * A device starts the core in this order (an example:
 * devices/template/app/app_main.c):
 *   simplego_core_init()            crypto, before anything else
 *   nvs_flash_init()                device: plain or encrypted NVS
 *   sg_profile_boot()               the key store (sg_profile.h); with the
 *                                   calculator on, sg_profile_unlock()
 *                                   first: nothing below runs locked
 *   simplego_core_load()            stored settings, state arrays in PSRAM
 *   (display and UI, register the event handler)
 *   simplego_core_mount_storage()   SD card through the platform (it may
 *                                   also come before sg_profile_boot())
 *   simplego_core_run()             contacts and chats at once, offline;
 *                                   connects and subscribes once the
 *                                   network is up; app loop: blocks
 *
 * A lock without a restart (the P4, CONFIG_SG_MEM_TRACK): any task calls
 * simplego_core_request_stop(), simplego_core_run() returns, and its task
 * calls simplego_core_reset(). The core is then as after a fresh boot,
 * with no key and no plain text left in its memory; the device starts it
 * again from simplego_core_init().
 *==========================================================================*/

#define SIMPLEGO_CORE_VERSION "0.6.0-beta"   /* = idf_component.yml (Phone 27c: PING interval and keep-alive, home relay call) */

/** The core's version, e.g. "0.4.0-beta". */
const char *simplego_core_version(void);

/** Entropy pool, libsodium, X448, TLS. Returns 0 or -1 (do not go on). */
int simplego_core_init(void);

/** Returned by simplego_core_init() in the entropy safe state. */
#define SIMPLEGO_CORE_SAFE_STATE  (-2)

/** True in the entropy safe state: the start-up test of the entropy
 *  source failed twice in a row (sg_entropy.h). The device shows its
 *  safe-state screen and nothing else: no network, no storage, no core
 *  calls, until power is removed. */
bool simplego_core_entropy_safe_state(void);

/** After NVS: the core's storage, the time zone, contact, ratchet,
 *  handshake and reply queue arrays in PSRAM, and the contacts. Returns 0
 *  or -1. */
int simplego_core_load(void);

/** Phone 19i: the chat state - the ratchet array (128 slots, about 710 KB),
 *  the vault's file index (about 816 KB) and the chat list's summaries -
 *  loaded once chats can be opened, not in simplego_core_load() and
 *  sg_chat_summaries_load(). For a device whose Tor start comes first
 *  (TOR_STRICT): nothing reads that state before a relay connection, and
 *  none opens before Tor is ready. Call before simplego_core_load() for
 *  each unlock; false (the default) loads it there as before. */
void simplego_core_defer_chats(bool defer);

/** Any task: the deferred chat state is loaded on the App Task's next turn
 *  (Tor ready, or the user chose to stay offline). The App Task also loads
 *  it before any relay connection, asked or not. */
void simplego_core_chats_request(void);

/** True once the chat state is loaded (right after simplego_core_load()
 *  when it is not deferred). */
bool simplego_core_chats_loaded(void);

/** Phone 19t: true if the unlocked profile's stored transport mode is
 *  TOR_STRICT. Readable before simplego_core_load() (it opens the profile's
 *  NVS as that does), so a device can start Tor and decide on
 *  simplego_core_defer_chats() first. The mode in effect changes only in
 *  simplego_core_load() (sg_platform_t.transport_mode_changed). */
bool simplego_core_stored_tor_strict(void);

/** Mount the SD card (sg_platform_sd_mount) under the storage bus lock. */
void simplego_core_mount_storage(void);

/** Post-quantum task, relays, restore the session, connect to the home
 *  relay (waiting for the network, retrying), subscribe, start the
 *  network task and run the app logic on the calling task, which needs an
 *  internal RAM stack. Returns only when the app loop ends. */
void simplego_core_run(void);

/** Ask the core to stop (any task): every relay connection is shut down,
 *  no new one opens, and simplego_core_run() returns soon after storing
 *  what waited for the app loop's next turn. */
void simplego_core_request_stop(void);

/** On the task that ran simplego_core_run(), after it returned: delete
 *  the core's tasks, close the connections, wipe the profile keys, zero
 *  and free every heap block of the core (sg_mem) and put its static
 *  state back to the loaded program's. Builds without CONFIG_SG_MEM_TRACK
 *  cannot do this: -1 at once. Returns 0, or -1 if a task did not stop
 *  (keys may be in memory: the caller restarts the system). */
int simplego_core_reset(void);

/** Self-tests that need no network, storage or screen: the core's crypto
 *  against known answers (SHA-2, HKDF, AES-GCM, X448, Ed25519), a
 *  sntrup761 round trip, link detection. One log line per case. Call after
 *  simplego_core_init(). Returns the number of failures. */
int simplego_core_selftest(void);

/*============================================================================
 * COMMANDS (UI -> core)
 *==========================================================================*/

/*----------------------------------------------------------------------------
 * LIMITS (Phone 27)
 *
 * One chat message carries one body: the JSON chat message inside the
 * agent message, which the double ratchet pads to a fixed size. With the
 * post-quantum ratchet (the default) 13618 bytes are padded; less the
 * length prefix and the agent header (43 bytes) 13573 bytes of body fit.
 * The core takes SimpleX's own limit for a body under the post-quantum
 * ratchet (simplex-chat maxEncodedMsgLengthPQ, 13380), so every body it
 * builds fits either ratchet with room to spare.
 *
 * A text message counts as sent: its UTF-8 bytes after JSON escaping (a
 * quote, a backslash and a newline take two bytes, another control
 * character six). Up to SG_TEXT_MAX; the envelope around it (message id,
 * event, a reply's quote) takes the rest of the body.
 *
 * Nothing is cut: a text over the limit is refused (SG_SEND_E_TOO_LONG)
 * before anything of it is queued, stored or encrypted.
 *--------------------------------------------------------------------------*/

#define SG_CHAT_BODY_MAX   13380    /* one chat message body (JSON), bytes */
#define SG_TEXT_MAX        12000    /* one text message, bytes as sent */

/** What a send request returns (0: queued) */
typedef enum {
    SG_SEND_OK = 0,
    SG_SEND_E_QUEUE_FULL = -1,      /* the queue to the App Task is full: try again */
    SG_SEND_E_TOO_LONG = -2,        /* over SG_TEXT_MAX as sent: nothing queued */
    SG_SEND_E_ARG = -3,             /* empty text, no such contact, a bad quote id */
    SG_SEND_E_NO_MEMORY = -4,
} sg_send_err_t;

/** The bytes text takes in a message as sent (JSON-escaped UTF-8), the
 *  figure SG_TEXT_MAX limits. Any task; text NULL: 0. */
size_t simplego_core_text_cost(const char *text);

/** Send text to the active contact. ui_seq is the UI's number of the
 *  message (SG_EVT_DELIVERY_STATUS refers to it; 0 if the UI does not
 *  track it). Copies the text; any task. Returns 0 (SG_SEND_OK) if queued,
 *  or an sg_send_err_t: SG_SEND_E_TOO_LONG if it is over SG_TEXT_MAX as
 *  sent (simplego_core_text_cost), SG_SEND_E_QUEUE_FULL, SG_SEND_E_ARG for
 *  an empty text. Nothing of a refused text is kept. */
int simplego_core_send_text(const char *text, uint32_t ui_seq);

/** Test builds (CONFIG_SIMPLEGO_TEST_LINK_PASTE): handle a serial console
 *  line "link <link>", "join", "invite" or "msg N text" as the core's own
 *  console hook does. True if it was one of these. Any task; nothing of
 *  the line is logged. */
bool simplego_core_test_line(const char *line);

/*============================================================================
 * CONTACTS
 *
 * Contacts live in slots 0..SG_MAX_CONTACTS-1. The core owns them; the UI
 * reads them through these functions (any task) and never keeps pointers.
 *==========================================================================*/

#define SG_MAX_CONTACTS 128

/** Number of active contacts. */
int sg_contact_count(void);

/** True if slot idx holds a contact. */
bool sg_contact_is_active(int idx);

/** The contact's name, "" if slot idx is empty. Valid until the contact
 *  changes; copy it to keep it. */
const char *sg_contact_name(int idx);

/** True once the contact's relay keys are agreed (shown as "connected"). */
bool sg_contact_is_connected(int idx);

/** What a chat list shows for a contact. */
typedef enum {
    SG_CONTACT_NONE = 0,    /* slot empty */
    SG_CONTACT_PENDING,     /* connection not complete: waiting for the
                             * other side to confirm (or our invitation is
                             * still open) */
    SG_CONTACT_READY,       /* connected: messages both ways */
    SG_CONTACT_DELETED,     /* the contact deleted the chat, or a queue of
                             * this contact is gone from its relay */
    SG_CONTACT_BLOCKED,     /* a queue of this contact was blocked by the relay */
    SG_CONTACT_UNUSABLE,    /* made by an old firmware: delete and add again */
} sg_contact_state_t;

/** State of contact idx for a chat list (any task). */
sg_contact_state_t sg_contact_state(int idx);

/** Delete contact idx with all its local state: keys, ratchet, reply
 *  queue, history on SD, NVS entries. Call from the UI task. */
void sg_contact_delete(int idx);

/** The contact the UI shows and sends to (the chat). */
void smp_set_active_contact(int idx);
int smp_get_active_contact(void);

/** Create an invitation for a new contact (network task). The UI gets
 *  SG_EVT_SHOW_QR, later SG_EVT_CONNECT_*. Returns 0 if queued, -1. */
int smp_request_add_contact(const char *name);

/** Slot of an invitation nobody has used yet, or -1. */
int smp_get_pending_contact_slot(void);

/** Drop the invitation nobody has used (the user left the QR screen). */
void smp_abort_pending_contact(void);

/** Copy the full invitation link (SG_EVT_SHOW_QR_FULL). Returns its
 *  length, 0 if there is none. */
size_t smp_get_qr_full(char *out, size_t cap);

/*============================================================================
 * JOINING A LINK (one-time link or contact address)
 *==========================================================================*/

/** Fetch and verify the link's data; the UI gets SG_EVT_LINK_PREVIEW or
 *  SG_EVT_LINK_ERROR. Returns -1 if a join is already running. */
int smp_request_link_fetch(const char *text);

/** The user confirmed the preview: join (SG_EVT_LINK_DONE or _ERROR). */
void smp_request_link_join(void);

/** The user left the preview: forget the link. */
void smp_request_link_cancel(void);

/** The first one-time link or address in a text (a chat message): its
 *  offset and length. False if there is none. */
bool sl_find(const char *text, size_t *off, size_t *len);

/*============================================================================
 * CHAT HISTORY
 *
 * Stored encrypted on the SD card. The UI asks for the recent messages of a
 * contact; the core loads them on its app task, fills smp_history_batch and
 * sends SG_EVT_HISTORY_BATCH. The UI reads the batch on its own task and
 * sets smp_history_batch_count to 0 when done.
 *==========================================================================*/

/* Phone 27: the whole text of any message SimpleX sends in one body (its
 * largest body, 15602 bytes, is shorter), so neither an own text up to
 * SG_TEXT_MAX nor a received one is cut when it is stored or loaded */
#define HISTORY_MAX_TEXT       16000
#define HISTORY_DISPLAY_TEXT   512   /* Max displayed chars in LVGL bubble (UI truncation) */

// Directions
#define HISTORY_DIR_SENT      0x00
#define HISTORY_DIR_RECEIVED  0x01

// Delivery status (v2 format: stored in record; v1: reconstructed from header)
#define HISTORY_STATUS_SENT       0   // single check (sent, no receipt)
#define HISTORY_STATUS_DELIVERED  1   // double check (receipt received)
#define HISTORY_STATUS_FAILED     2   // red X (send failed)
#define HISTORY_STATUS_PENDING    3   // clock icon (retry pending)

/* Message flags (record extension) */
#define HISTORY_FLAG_EDITED   0x01   /* text replaced by the sender (x.msg.update) */
#define HISTORY_FLAG_DELETED  0x02   /* deleted by the sender (x.msg.del), text removed */
#define HISTORY_FLAG_INFO     0x04   /* a line of the device (file, call, group), not a message */
#define HISTORY_FLAG_INFO_REC 0x08   /* with INFO: text is an info record (sg_info_parse), not
                                      * words; without it an INFO line is English text (older
                                      * records) and is shown as it is */
#define HISTORY_FLAG_REMOVED  0x10   /* removed from the chat on this device ("Delete from
                                      * this chat"): text and reactions wiped, never loaded */
#define HISTORY_FLAG_FORWARDED 0x20  /* Phone 23b: sent or received marked forwarded */

#define HISTORY_MSG_ID_MAX    32     /* the chat message id (base64url text) + NUL */
#define HISTORY_REACT_MAX     32     /* the peer's reactions: emoji, space separated + NUL */
#define HISTORY_QUOTE_MAX     160    /* Phone 23b: a reply's quoted text, cut at a character + NUL */

/**
 * One message, as loaded. text[] holds the full message (up to
 * HISTORY_MAX_TEXT); the UI truncates for display (HISTORY_DISPLAY_TEXT).
 */
typedef struct {
    uint8_t   direction;       // HISTORY_DIR_SENT or HISTORY_DIR_RECEIVED
    uint8_t   delivery_status; // HISTORY_STATUS_SENT/DELIVERED/FAILED/PENDING
    int64_t   timestamp;       // Unix timestamp (seconds)
    uint16_t  text_len;        // length of text in bytes
    uint8_t   flags;           // HISTORY_FLAG_*
    char      msg_id[HISTORY_MSG_ID_MAX];     // chat message id, "" if none
    char      reactions[HISTORY_REACT_MAX];   // the peer's reactions, "" if none
    int32_t   ttl;             // Phone 18s: a disappearing message's time to live (s), 0 none
    int64_t   delete_at;       // Phone 18s: when it goes (Unix s); 0 while its timer has not
                               // started (a received one starts when it is read)
    /* Phone 23b: a reply quotes quote_id ("" none): the quoted message as
     * this device sees it (quote_dir HISTORY_DIR_*) and its text, cut */
    char      quote_id[HISTORY_MSG_ID_MAX];
    uint8_t   quote_dir;
    char      quote_text[HISTORY_QUOTE_MAX];
    char      own_reactions[HISTORY_REACT_MAX];  // Phone 23b: the device's own reactions, as reactions
    char      text[HISTORY_MAX_TEXT];  // UTF-8 message text
} history_message_t;

/** Load the recent messages of a contact slot (SG_EVT_HISTORY_BATCH). */
void smp_request_load_history(int slot);

/** The batch: written by the core's app task, read by the UI task. */
extern history_message_t *smp_history_batch;       // PSRAM-allocated array
extern int                smp_history_batch_count;  // Number of messages in batch
extern int                smp_history_batch_slot;   // Contact slot this batch belongs to

/** "Delete from this chat", on this device only: the message msg_id of
 *  slot is marked HISTORY_FLAG_REMOVED, its text and reactions wiped, in
 *  place (the record keeps its index); batches and the chat summary leave
 *  it out from then on, after a restart too. The App Task does it, even
 *  offline; up to 8 wait at once. False: the queue is full or an argument
 *  is wrong (nothing done). */
bool smp_request_history_remove(int slot, const char *msg_id);

/** Message counts of a slot without loading messages. */
esp_err_t smp_history_get_counts(uint8_t slot, uint16_t *total, uint16_t *unread);

/** Batches carry the display marks: " (edited)", reactions
 *  as "[+1]" and "Message deleted" written into text (default on). A UI
 *  that shows flags and reactions itself turns them off; text is then the
 *  message as stored (empty for a deleted one). Call before the first
 *  smp_request_load_history. */
void sg_history_set_display_marks(bool on);

/** The chat open on the UI (smp_set_active_contact) gets its history as a
 *  batch as soon as a message or a change to one (a reaction, an edit) is
 *  stored for it, before the delivery receipt goes out (default off: a UI
 *  asks for it when it is told of the message, and gets it once the
 *  receipt is sent). Such a batch does not mark the messages read. */
void sg_history_set_live(bool on);

/** Phone 19j: a device that draws SimpleX's message formatting gives the
 *  chat summaries' preview itself (the text without its markup, secrets
 *  replaced): the filter returns true with out (cap bytes with the NUL)
 *  written, false to keep the core's. Set it before
 *  sg_chat_summaries_load(); it runs on that task and the App Task. */
typedef bool (*sg_preview_filter_t)(uint8_t flags, const char *text, size_t len, char *out, size_t cap);
void sg_history_set_preview_filter(sg_preview_filter_t filter);

/*============================================================================
 * MESSAGE ACTIONS (Phone 23b)
 *
 * As simplex-chat does them in a direct chat:
 * - a reply quotes a message of the chat; a forward is a new message
 *   marked forwarded, to any contact. Both wait like a typed text when the
 *   contact's relay is not reachable.
 * - an own text message the contact got can be edited and deleted for
 *   everyone for SG_MSG_EDIT_WINDOW_S after its time; a forwarded one
 *   cannot be edited.
 * - the device puts up to SG_MSG_REACT_MAX of SimpleX's eight reactions on
 *   a message and can take them back.
 * Edits, deletions and reactions are sent at once and stored only once the
 * relay took them; then the open chat is read again (SG_EVT_HISTORY_BATCH).
 *==========================================================================*/

#define SG_MSG_EDIT_WINDOW_S  86400     /* simplex-chat: 24 hours from the message's time */
#define SG_MSG_REACT_MAX      3         /* simplex-chat: reactions of one member on a message */

/** Send text to contact slot (-1: the active contact, as
 *  simplego_core_send_text) as a reply quoting quote_id (a message of that
 *  chat; NULL or "": none), or marked forwarded (not both). The quote is
 *  read from the history when the message goes; one that is gone by then is
 *  left out, and a quoted text that does not fit the body beside the new
 *  text is sent shortened (the quote is a copy of a message the contact
 *  has; the new text itself is never shortened). ui_seq as for
 *  simplego_core_send_text (0: not tracked). Returns 0 if queued, or an
 *  sg_send_err_t as simplego_core_send_text. */
int simplego_core_send_msg(int slot, const char *text, uint32_t ui_seq, const char *quote_id, bool forwarded);

/** What the menus offer for a message as a batch carries it (any task;
 *  now: Unix s, as the history's times). Phone 24b: a file's line takes
 *  reactions too (sent ones once the contact has them). */
bool sg_msg_can_edit(const history_message_t *m, int64_t now);
bool sg_msg_can_delete_for_all(const history_message_t *m, int64_t now);
bool sg_msg_can_react(const history_message_t *m);

/** Ask the App Task to change message msg_id of slot: edit an own message
 *  to text, delete an own message for everyone, or add or take back the
 *  device's reaction emoji (one of SimpleX's eight, UTF-8). The App Task
 *  checks the stored message again (sg_msg_can_*, the reaction limit). With
 *  ui_seq not 0 the result comes as SG_EVT_DELIVERY_STATUS with msg_seq
 *  ui_seq: MSG_STATUS_SENT done, MSG_STATUS_FAILED not done (no connection,
 *  refused, too late). Any task; nothing of the text is logged. False: the
 *  queue (4) is full or an argument is wrong. */
bool sg_msg_edit(int slot, const char *msg_id, const char *text, uint32_t ui_seq);
bool sg_msg_delete_for_all(int slot, const char *msg_id, uint32_t ui_seq);
bool sg_msg_react(int slot, const char *msg_id, const char *emoji, bool add, uint32_t ui_seq);

/*============================================================================
 * LOCAL CHAT FUNCTIONS (Phone 23c)
 *
 * What a chat's menu does on this device only: nothing here goes to the
 * contact. The request functions work from any task and return at once;
 * the App Task does the work on its next turn, also without a relay
 * connection, and then sends SG_EVT_CHATS_CHANGED (the summaries are
 * current: sg_chat_summary). False: slot is no active contact or the
 * queue (8) is full.
 *============================================================================*/

/** Mark a chat that has messages as unread: its badge shows (1), stored in
 *  the chat's file header, so it survives a restart. Opening the chat
 *  marks it read as before. */
bool smp_request_mark_unread(int slot);

/** Clear the history: every message of the chat is deleted on this device,
 *  the chat's sealed file and its key with them, and the messages that wait
 *  for a relay and the timers of disappearing ones. The contact, its keys,
 *  Space links and the files in the Vault stay. The contact keeps its own
 *  copy. */
bool smp_request_clear_history(int slot);

/** The connection's security code as SimpleX computes it: the SHA-256 of
 *  the ratchet's associated data as one decimal number, in groups of 5
 *  digits. */
typedef struct {
    bool verified;                  /* the contact is marked verified, and the code is still the one verified */
    char digits[80];                /* the code, digits only (the QR code carries this) */
    char text[96];                  /* the code in groups of 5, as SimpleX shows it */
} sg_security_code_t;

/** Ask for slot's security code (one at a time: a new request drops the
 *  last result). Poll sg_security_code_get. */
bool smp_request_security_code(int slot);

/** 1: the result for slot is in *out; 0: not yet (or not asked for); -1: not
 *  available (the contact has no ratchet yet). The code is never logged. */
int sg_security_code_get(int slot, sg_security_code_t *out);

/** Wipe the result (leave the page that shows the code). */
void sg_security_code_drop(void);

/** Mark slot's contact verified (the code the connection has now is
 *  stored), or remove the mark. A new ratchet changes the code and removes
 *  the mark by itself. The result shows in sg_security_code_get. */
bool smp_request_security_verified(int slot, bool on);

/** Phone 33: count the open profile's contacts that are marked verified and
 *  whose mark still fits the code they have now (a mark of another code goes,
 *  as on the code's page). Ask when a page shows the number. */
bool smp_request_verified_count(void);

/** The last count of the open profile, -1 before the first one is there */
int sg_verified_count_get(void);

/*============================================================================
 * INFO RECORDS
 *
 * The fixed notices the core writes into a chat (a file offered, a call
 * declined, a group invitation, the encryption renegotiated) are stored as
 * info records: HISTORY_FLAG_INFO | HISTORY_FLAG_INFO_REC, and text holds
 * the record's type and its parameters, not words. Each UI words them in
 * its own language. With display marks on (sg_history_set_display_marks)
 * batches carry the English line instead, and SG_EVT_MESSAGE always does.
 *
 * Record text: one type letter, then each parameter after a 0x1F byte.
 *   'F' file:  name, size in bytes (decimal), caption ("" if none), kind
 *              ("image", "voice", "video", "file"; missing in older
 *              records: a file), duration in seconds ("" if none);
 *              Phone 24d, a file the device sent, once it went: the send
 *              record, what was applied to the copy that went out: plan
 *              (one letter, SG_INFO_SENT_*), the mark of that copy (one
 *              digit, sg_files_mark_t), the details it lost (CLEANED) or
 *              kept (the others) as SG_SEND_CAT_* bits (decimal). Missing
 *              in a file's record from before (or not sent yet): "not
 *              recorded"
 *   'C' call declined (no parameters)
 *   'G' group invitation: the inviting contact's name
 *   'R' encryption renegotiated
 *   'N' encryption not renegotiated (no connection)
 *==========================================================================*/

typedef enum {
    SG_INFO_UNKNOWN = 0,    /* a type this firmware does not know */
    SG_INFO_FILE,
    SG_INFO_CALL,
    SG_INFO_GROUP_INV,
    SG_INFO_RENEGOTIATED,
    SG_INFO_RENEG_FAILED,
} sg_info_type_t;

/* Phone 24d: a file's name up to 191 bytes (the queue of files to send
 * holds 16 of them in one sealed record); longer ones lose their middle,
 * never the extension (as SG_FILES_NAME_MAX) */
#define SG_INFO_NAME_MAX    192
#define SG_INFO_CAPTION_MAX 256

/* Phone 24d: a sent file's plan as applied (sg_info_t.sent_plan) */
#define SG_INFO_SENT_NONE     0     /* no send record: a received file, one not sent yet, or
                                     * a record from before Phone 24d */
#define SG_INFO_SENT_ORIGINAL 'o'   /* "Remove metadata" off: the original as it is */
#define SG_INFO_SENT_CLEANED  'c'   /* its details removed */
#define SG_INFO_SENT_RENAMED  'r'   /* a type that carries no details: a neutral name only */
#define SG_INFO_SENT_AS_IS    'w'   /* could not be cleaned: sent as it is, the user agreed */

typedef enum {
    SG_INFO_KIND_FILE = 0,
    SG_INFO_KIND_PICTURE,
    SG_INFO_KIND_VOICE,
    SG_INFO_KIND_VIDEO,
} sg_info_kind_t;

typedef struct {
    sg_info_type_t type;
    sg_info_kind_t kind;                /* SG_INFO_FILE */
    int32_t duration;                   /* SG_INFO_FILE, voice and video: seconds; -1 */
    uint64_t size;                      /* SG_INFO_FILE: bytes */
    char name[SG_INFO_NAME_MAX];        /* SG_INFO_FILE: file name; SG_INFO_GROUP_INV: who */
    char caption[SG_INFO_CAPTION_MAX];  /* SG_INFO_FILE: the caption, "" if none */
    /* Phone 24d, SG_INFO_FILE of a sent file: its send record */
    char sent_plan;                     /* SG_INFO_SENT_*; NONE: not recorded */
    uint8_t sent_mark;                  /* sg_files_mark_t of the copy that went */
    uint8_t sent_categories;            /* SG_SEND_CAT_*: removed (CLEANED) or kept */
} sg_info_t;

/** Read an info record (the text of a message with HISTORY_FLAG_INFO_REC,
 *  or a chat summary's preview of one, which may be cut). False if text
 *  is not a record. */
bool sg_info_parse(const char *text, size_t len, sg_info_t *out);

/** The English line of an info record (what older firmware stored) */
void sg_info_format_en(const sg_info_t *info, char *out, size_t cap);

/*============================================================================
 * CHAT LIST
 *
 * The last message and the counts of every contact, kept in RAM for a chat
 * list, so it needs no SD access per row. A device that wants them calls
 * sg_chat_summaries_load() once after simplego_core_load(): it starts the
 * history engine and reads the last record of every contact's history. If
 * the engine cannot start yet (no SD card), the core reads them once it
 * has started (inside simplego_core_run) and then sends
 * SG_EVT_CHATS_CHANGED; from then on it keeps them current as messages are
 * stored, read, changed and deleted.
 *==========================================================================*/

#define SG_CHAT_PREVIEW_MAX 96

typedef struct {
    int64_t  timestamp;             /* of the last message (Unix s), 0 = none */
    uint16_t total;                 /* messages stored */
    uint16_t unread;                /* received messages not read yet */
    uint8_t  flags;                 /* HISTORY_FLAG_* of the last message */
    uint8_t  delivery_status;       /* HISTORY_STATUS_* if it is outgoing */
    bool     outgoing;              /* the last message is ours */
    char     preview[SG_CHAT_PREVIEW_MAX]; /* its text on one line, cut at a
                                     * character ("" if deleted) */
} sg_chat_summary_t;

/** Read the summaries of all contacts (SD). Once, on the task that calls
 *  simplego_core_run() (internal RAM stack), after simplego_core_load()
 *  and simplego_core_mount_storage(), before simplego_core_run(). */
void sg_chat_summaries_load(void);

/** Copy the summary of contact idx (any task). False if there is none
 *  (no message, or the summaries were not loaded). */
bool sg_chat_summary(int idx, sg_chat_summary_t *out);

/*============================================================================
 * ENCRYPTION STATUS
 *==========================================================================*/

typedef enum {
    SG_PQ_STANDARD = 0,     /* double ratchet without post-quantum KEM */
    SG_PQ_NEGOTIATING,      /* PQ KEM offered, not yet in use both ways */
    SG_PQ_ACTIVE,           /* quantum-resistant: PQ KEM in use */
} sg_pq_status_t;

/** Encryption of the active contact's chat. */
sg_pq_status_t sg_pq_status(void);

/** Encryption of contact idx's chat (any task). */
sg_pq_status_t sg_contact_pq_status(int idx);

/** Offer post-quantum encryption to new contacts: 1 (default) or 0. */
uint8_t smp_settings_get_pq_enabled(void);
void smp_settings_set_pq_enabled(uint8_t val);

/*============================================================================
 * RELAYS (SMP servers)
 *==========================================================================*/

// Operator IDs (visual grouping for UI)
#define SMP_OP_SIMPLEX   0   // SimpleX Chat Ltd
#define SMP_OP_FLUX      1   // InFlux Technologies Limited
#define SMP_OP_SIMPLEGO  2   // IT & MORE Systems
#define SMP_OP_CUSTOM    3   // User-added

typedef struct {
    char host[64];              // e.g. "smp8.simplex.im"
    uint16_t port;              // Default 5223
    uint8_t key_hash[32];       // SHA256 of TLS certificate (for SEC-07)
    uint8_t op;                 // SMP_OP_SIMPLEX / FLUX / SIMPLEGO / CUSTOM
    uint8_t roles;              // Capability bitmask: STORAGE, PROXY
    uint8_t enabled;            // 1 = visible in server list
    uint8_t preset;             // 1 = not deletable (factory preset)
} smp_server_t;

int smp_servers_count(void);
smp_server_t *smp_servers_get(int index);

/** The home relay (radio-button model: exactly one at a time). */
smp_server_t *smp_servers_get_active(void);
int smp_servers_get_active_index(void);
void smp_servers_set_active(int index);

const char *smp_operators_get_name(uint8_t op_id);

/** Short text for a status line while the home relay is not online, or
 *  NULL when online. */
const char *smp_relay_status_text(char *buf, size_t cap);

/** True while the home relay waits for the transport of the mode (Tor not
 *  ready, or TOR_STRICT without a Tor transport): the device shows its own
 *  text for it. */
bool smp_relay_transport_not_ready(void);

/** The home relay's link as a device shows it (Phone 17b: GO's rim). */
typedef enum {
    SG_RELAY_LINK_ONLINE = 0,   /* connected */
    SG_RELAY_LINK_TRYING,       /* an attempt runs, or the transport of the
                                 * mode is coming up (Tor bootstrapping, a
                                 * clock for Tor, a mode change) */
    SG_RELAY_LINK_WAITING,      /* no attempt now: the last one failed and
                                 * the next waits (back-off), or no network */
    SG_RELAY_LINK_BLOCKED,      /* the transport of the mode cannot come up
                                 * by itself (Tor failed, TOR_STRICT without
                                 * a Tor transport) */
} sg_relay_link_t;

/** The home relay's link now; any task, cheap (no network). */
sg_relay_link_t smp_relay_link(void);

typedef enum {
    SG_PROBE_REACHABLE = 0,     /* a TCP stream to the relay opened */
    SG_PROBE_UNREACHABLE,       /* it did not (name, refused, timeout) */
    SG_PROBE_NOT_READY,         /* the transport of the mode is not ready
                                 * (Tor): cannot be checked now */
} sg_probe_result_t;

/** Whether a relay answers, for the Settings page: a TCP stream through
 *  the transport of the current mode (purpose PROBE), closed at once; never
 *  a direct connection in TOR_STRICT, and there the relay's onion host if
 *  one is known for its key hash, as for every relay connection. key_hash:
 *  the relay's (NULL allowed). port 0: 5223. Blocks up to timeout_ms: not on the UI
 *  task. */
sg_probe_result_t simplego_core_probe_relay(const char *host, uint16_t port,
                                            const uint8_t key_hash[32], uint32_t timeout_ms);

/*============================================================================
 * THE HOME RELAY OF A UNIT (Phone 27c)
 *
 * An App sets the relay its device uses (its fleet relay) with an SMP
 * server address: "smp://KEYHASH@host[:port]". KEYHASH is the base64url
 * SHA-256 of the relay's CA certificate (43 characters, a trailing "="
 * allowed), host a DNS name or an IPv4 address (at most 63 characters),
 * port 1..65535 (5223 if left out). A password ("KEYHASH:PASS@") and a
 * second host (",onion") are refused. The relay is authenticated as every
 * stored server is: TLS 1.3 with its CA pinned by KEYHASH.
 *
 * It is stored as a user-added server is (the profile's server list, the
 * active server, the home relay record); nothing of it is logged. Call it
 * after simplego_core_load(), from the device's task (not from an event
 * handler). The result says when it takes effect:
 *   - before simplego_core_run(), no contacts yet: this start creates the
 *     queues there (SG_HOME_RELAY_SET);
 *   - the core runs, no contacts: from its next start (the open connection
 *     stays where it is; SG_HOME_RELAY_NEXT_START);
 *   - contacts exist and the core runs: their queues move there by queue
 *     rotation, as the server page does (SG_HOME_RELAY_ROTATING); before
 *     simplego_core_run() this is refused (SG_HOME_RELAY_ERR_STATE).
 * A build with the test relay (CONFIG_SIMPLEGO_TEST_RELAY) refuses it.
 *==========================================================================*/

typedef enum {
    SG_HOME_RELAY_SET            =   0,  /* stored; used from this start */
    SG_HOME_RELAY_UNCHANGED      =   1,  /* it is the home relay already */
    SG_HOME_RELAY_NEXT_START     =   2,  /* stored; used from the core's next start */
    SG_HOME_RELAY_ROTATING       =   3,  /* the contacts' queues move there */
    SG_HOME_RELAY_ERR_ARG        =  -1,  /* NULL, empty or over 255 characters */
    SG_HOME_RELAY_ERR_SCHEME     =  -2,  /* not "smp://" */
    SG_HOME_RELAY_ERR_KEY_HASH   =  -3,  /* missing, or not 32 bytes of base64url */
    SG_HOME_RELAY_ERR_HOST       =  -4,  /* missing, too long or bad characters */
    SG_HOME_RELAY_ERR_PORT       =  -5,  /* not 1..65535 */
    SG_HOME_RELAY_ERR_UNSUPPORTED = -6,  /* a password or a second host */
    SG_HOME_RELAY_ERR_CONFLICT   =  -7,  /* the host is stored with another key hash or port */
    SG_HOME_RELAY_ERR_FULL       =  -8,  /* the server list is full */
    SG_HOME_RELAY_ERR_BUSY       =  -9,  /* a queue rotation runs */
    SG_HOME_RELAY_ERR_STATE      = -10,  /* before simplego_core_load(), or contacts
                                          * exist and the core does not run yet */
    SG_HOME_RELAY_ERR_TEST_RELAY = -11,  /* a build with CONFIG_SIMPLEGO_TEST_RELAY */
    SG_HOME_RELAY_ERR_STORAGE    = -12,  /* the record could not be stored */
} sg_home_relay_result_t;

/** Set the home relay (see above). Returns a sg_home_relay_result_t. */
int simplego_core_set_home_relay(const char *address);

/** Short English name of a result, for logs ("SET", "ERR_HOST", ...). */
const char *sg_home_relay_result_name(int result);

/*============================================================================
 * CONNECTION HEALTH: the PING and the TCP keep-alive (Phone 27c)
 *
 * The core sends an SMP PING on the home relay connection only after
 * ping_idle_s seconds in which nothing moved on it (no command written, no
 * byte received), never right after other traffic. Every relay connection
 * of the direct transport has the TCP keep-alive: a probe after tcp_idle_s
 * seconds without a received segment, then every tcp_intvl_s seconds;
 * tcp_cnt unanswered probes end the connection, and the core reconnects.
 * A connection that answers no command for 60 s is lost as well (Kconfig
 * SIMPLEGO_RX_DEAD_SEC). With a long PING interval the TCP keep-alive finds
 * a dead path: tcp_idle_s + tcp_cnt * tcp_intvl_s after the last received
 * segment. The TCP keep-alive does not apply to the Tor transport: there
 * the PING (and the 60 s answer limit) alone finds a dead relay.
 *
 * Defaults (Kconfig): PING 30 s, TCP 30 s / 15 s / 4 (as the SimpleX apps).
 * Set from any task, before or after simplego_core_run(), also while
 * connected: the PING value from the connection's next idle period, the
 * TCP values on an open connection at its next read (within a second on
 * the home relay connection). RAM only: a restart or simplego_core_reset()
 * returns to the defaults; the App sets its values again after a start.
 *==========================================================================*/

typedef struct {
    uint32_t ping_idle_s;   /* SMP PING after this long without traffic */
    uint32_t tcp_idle_s;    /* TCP keep-alive: first probe after this long without a received segment */
    uint32_t tcp_intvl_s;   /* then one probe every tcp_intvl_s */
    uint32_t tcp_cnt;       /* unanswered probes that end the connection */
} sg_keepalive_t;

#define SG_PING_IDLE_MIN_S   10u
#define SG_PING_IDLE_MAX_S   21600u  /* 6 h: an SMP server's inactive client time */
#define SG_TCP_IDLE_MIN_S    10u
#define SG_TCP_IDLE_MAX_S    7200u
#define SG_TCP_INTVL_MIN_S   5u
#define SG_TCP_INTVL_MAX_S   600u
#define SG_TCP_CNT_MIN       1u
#define SG_TCP_CNT_MAX       20u

typedef enum {
    SG_KEEPALIVE_OK            =  0,
    SG_KEEPALIVE_ERR_ARG       = -1,  /* NULL */
    SG_KEEPALIVE_ERR_PING      = -2,  /* ping_idle_s outside SG_PING_IDLE_MIN_S..MAX_S */
    SG_KEEPALIVE_ERR_TCP_IDLE  = -3,
    SG_KEEPALIVE_ERR_TCP_INTVL = -4,
    SG_KEEPALIVE_ERR_TCP_CNT   = -5,
} sg_keepalive_result_t;

/** The Kconfig defaults. */
void simplego_core_keepalive_defaults(sg_keepalive_t *out);

/** Set all four values. A value out of its range is refused with its
 *  error and nothing changes (no value is clamped). */
int simplego_core_set_keepalive(const sg_keepalive_t *ka);

/** The values in use now. */
void simplego_core_get_keepalive(sg_keepalive_t *out);

/*============================================================================
 * SERVER SWITCH (queue rotation: contacts move to a new home relay)
 *==========================================================================*/

typedef enum {
    ROT_IDLE            = 0,   // Not migrating
    ROT_QUEUE_CREATED   = 1,   // NEW on new server done, have rcvId/sndId
    ROT_QADD_SENT       = 2,   // QADD sent to contact via Double Ratchet
    ROT_QKEY_RECEIVED   = 3,   // Contact replied with QKEY (sender key)
    ROT_KEY_SENT        = 4,   // KEY command sent on new queue
    ROT_QUSE_SENT       = 5,   // QUSE sent to contact
    ROT_QTEST_SENT      = 6,   // QTEST sent on new queue
    ROT_DONE            = 7,   // Migration complete for this contact
    ROT_ERROR           = 8,   // Migration failed for this contact
    ROT_WAITING         = 9,   // Contact offline, waiting for QKEY reply
    ROT_QEND_RECEIVED   = 10,  // Contact switched to the new queue (QEND), ready
} rotation_contact_state_t;

/** Start moving all contacts to relay target_server_idx (smp_servers_get).
 *  The caller restarts the device. True if started. */
bool rotation_start(uint8_t target_server_idx);

/** True while a rotation runs. */
bool rotation_is_active(void);

/** True if contacts of a finished rotation have not moved yet. */
bool rotation_has_pending(void);

rotation_contact_state_t rotation_get_contact_state(int contact_idx);

/*============================================================================
 * SETTINGS AND STORAGE
 *==========================================================================*/

/** The user's display name; "SimpleGo" if none is set. */
void storage_get_display_name(char *buf, size_t buf_size);

/** Max 31 chars, no quotes or backslashes. ESP_ERR_INVALID_ARG if not. */
esp_err_t storage_set_display_name(const char *name);

/** True once a display name was set (first-boot detection). */
bool storage_has_display_name(void);

/** UTC offset in hours (-12 to +14) for display; read only, set it with
 *  storage_set_tz_offset. Times inside the core stay UTC. */
extern int8_t g_tz_offset_hours;
void storage_set_tz_offset(int8_t offset);

/** The device's own settings in the core's NVS namespace ("simplego").
 *  key: max 15 chars. load: ESP_ERR_NVS_NOT_FOUND if the key is absent. */
esp_err_t smp_storage_save_blob(const char *key, const void *data, size_t len);
esp_err_t smp_storage_load_blob(const char *key, void *buf, size_t buf_len, size_t *out_len);

#ifdef __cplusplus
}
#endif

#endif /* SIMPLEGO_CORE_H */
