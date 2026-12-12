/**
 * SimpleGo - smp_contacts.h
 * Contact management and NVS persistence interface
 *
 * Copyright (C) 2026 Sascha Dämgen, IT & MORE Systems
 * SPDX-License-Identifier: AGPL-3.0
 */

#ifndef SMP_CONTACTS_H
#define SMP_CONTACTS_H

#include <stdbool.h>
#include "smp_types.h"
#include "smp_tls.h"

// ============== Global Declarations ==============

extern const uint8_t ED25519_SPKI_HEADER[12];
extern const uint8_t X25519_SPKI_HEADER[12];
extern contacts_db_t contacts_db;

// NVS operations
bool load_contacts_from_nvs(void);
bool save_contacts_to_nvs(void);

/** Remove every local trace of a contact slot: NVS keys, ratchet and reply
 *  queue in PSRAM, SD history and history salt. Internal-RAM stack only. */
void contact_delete_local_state(int idx);

/** Set true before calling add_contact from PSRAM-stack tasks.
 *  NVS write will be skipped; caller must save from Internal SRAM task. */
extern volatile bool contacts_nvs_deferred;

// Session 33: PSRAM allocation (call before any contact operations)
bool contacts_init_psram(void);

// Session 33: Save single contact (faster for runtime updates)
bool save_contact_single(int idx);

// Contact lookup
int find_contact_by_recipient_id(const uint8_t *recipient_id, uint8_t len);

// Contact display
void list_contacts(void);
void print_invitation_links(const uint8_t *ca_hash, const char *host, int port);

// Contact operations (require server connection)
/* NEW for the contact address at the negotiated SMP version. */
int add_contact(smp_tls_t *ssl, uint8_t *block,
                const uint8_t *session_id, uint16_t version, const char *name);
bool remove_contact(smp_tls_t *ssl, uint8_t *block,
                    const uint8_t *session_id, int index);

// Get invite link for UI
bool get_invite_link(const uint8_t *ca_hash, const char *host, int port, char *out_link, size_t out_len);

// Session 34: Get invite link for a specific contact slot
bool get_invite_link_for_slot(int slot, const uint8_t *ca_hash,
                               const char *host, int port,
                               char *out_link, size_t out_len);

// True once after a delivered message was dropped (it came with a SUB reply
// before the ring buffer existed, or the ring buffer was full); the caller
// subscribes again so that the relay delivers it again.
bool smp_contacts_take_lost_msgs(void);

// Subscribe to all contacts (Phone 19b: every SUB batched, all in flight).
// Skips a queue whose delivered message is not yet ACKed (a SUB would make
// the relay deliver it again). show_progress: "Subscribing... n of m" to
// the status bar while it runs. Logs "subscribed m queues in X ms".
void subscribe_all_contacts(smp_tls_t *ssl, uint8_t *block,
                            const uint8_t *session_id, bool show_progress);

// Queues that got no answer are retried on their own after a pause:
// sub_retry_due() (App Task) is true once when it is over; then
// subscribe_retry() on the task that owns the connection.
bool sub_retry_due(void);
void subscribe_retry(smp_tls_t *ssl, uint8_t *block, const uint8_t *session_id);

// Network Task: hand every transmission of a received block to the App
// Task as a block of its own (it reads only the first). PONGs are not
// handed on; returns how many there were. Rewrites block.
int sub_forward_block(uint8_t *block, int content_len);

// Subscribe the queue and the reply queue of one contact (same skip rule).
void subscribe_contact(smp_tls_t *ssl, uint8_t *block,
                       const uint8_t *session_id, int idx);

// Network Task: a received frame (a MSG marks its queue as pending), a
// frame that could not be handed on (a MSG asks for a new SUB), an ACK sent
// (clears it), a new connection (clears all).
void sub_note_frame(const uint8_t *resp, int content_len);
void sub_note_dropped(const uint8_t *resp, int content_len);
void sub_note_ack(const uint8_t *id, uint8_t len);
void sub_clear_pending(void);

// ESP32-P4: queues subscribed now, -1 before the first batch (Phone 19e)
int smp_sub_live_count(void);

#endif // SMP_CONTACTS_H
