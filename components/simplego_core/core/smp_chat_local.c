/**
 * SimpleGo - smp_chat_local.c
 * Phone 23c: chat functions that stay on the device (smp_chat_local.h):
 * mark a chat as unread, clear its history, the connection's security code
 * and the verified mark (Phone 33: and how many contacts have it).
 *
 * The requests are queued by any task and done by the App Task, which owns
 * the SD card, NVS and the ratchets. The security code is made as
 * simplex-chat makes it (sg_seccode.h) and handed to the UI as a result
 * the UI polls; it is never logged.
 *
 * The verified mark is the hash of the code that was verified, in NVS
 * "ver_XX". It counts only while the connection's code is still that one:
 * a new ratchet (a resync) changes the code, and the mark goes, as in
 * simplex-chat (connectionCode reset).
 *
 * Copyright (C) 2026 Sascha Dämgen, IT & MORE Systems
 * SPDX-License-Identifier: AGPL-3.0
 */
#include "smp_chat_local.h"

#include <stdio.h>
#include <string.h>

#include "freertos/FreeRTOS.h"
#include "esp_log.h"
#include "sodium.h"

#include "simplego_core.h"
#include "sg_seccode.h"
#include "sg_files.h"
#include "smp_history.h"
#include "smp_outbox.h"
#include "smp_ratchet.h"
#include "smp_storage.h"
#include "smp_tasks.h"
#include "smp_timed.h"

static const char *TAG = "CHAT_LOCAL";

typedef enum { OP_UNREAD = 1, OP_CLEAR, OP_CODE, OP_VERIFY_ON, OP_VERIFY_OFF, OP_VERIFY_COUNT } op_t;

#define Q_MAX 8

static struct {
    uint8_t op;
    uint8_t slot;
} s_q[Q_MAX];
static int s_n;

/* the security code result the UI polls */
static struct {
    int slot;                       /* -1: none asked for */
    int state;                      /* 0 pending, 1 ready, -1 not available */
    bool verified;
    char digits[SG_SECCODE_DIGITS_MAX + 1];
    char text[SG_SECCODE_DIGITS_MAX + 17];
} s_code = { .slot = -1 };

static int s_verified = -1;         /* Phone 33: the last count; -1: none yet */

static portMUX_TYPE s_lock = portMUX_INITIALIZER_UNLOCKED;

static bool slot_ok(int slot)
{
    return slot >= 0 && slot < SG_MAX_CONTACTS && slot < 128 && sg_contact_is_active(slot);
}

static bool push(op_t op, int slot)
{
    bool ok = true;
    portENTER_CRITICAL(&s_lock);
    bool have = false;
    for (int i = 0; i < s_n; i++) if (s_q[i].op == op && s_q[i].slot == slot) have = true;
    if (!have) {
        if (s_n < Q_MAX) {
            s_q[s_n].op = (uint8_t)op;
            s_q[s_n].slot = (uint8_t)slot;
            s_n++;
        } else {
            ok = false;
        }
    }
    portEXIT_CRITICAL(&s_lock);
    if (ok) smp_app_wake();
    return ok;
}

static bool enqueue(op_t op, int slot)
{
    return slot_ok(slot) && push(op, slot);
}

bool smp_request_mark_unread(int slot) { return enqueue(OP_UNREAD, slot); }

bool smp_request_clear_history(int slot) { return enqueue(OP_CLEAR, slot); }

bool smp_request_security_verified(int slot, bool on) { return enqueue(on ? OP_VERIFY_ON : OP_VERIFY_OFF, slot); }

bool smp_request_security_code(int slot)
{
    if (!slot_ok(slot)) return false;
    portENTER_CRITICAL(&s_lock);
    sodium_memzero(&s_code, sizeof(s_code));
    s_code.slot = slot;
    s_code.state = 0;
    portEXIT_CRITICAL(&s_lock);
    return enqueue(OP_CODE, slot);
}

bool smp_request_verified_count(void) { return push(OP_VERIFY_COUNT, 0); }

int sg_verified_count_get(void)
{
    portENTER_CRITICAL(&s_lock);
    int n = s_verified;
    portEXIT_CRITICAL(&s_lock);
    return n;
}

int sg_security_code_get(int slot, sg_security_code_t *out)
{
    int r = 0;
    portENTER_CRITICAL(&s_lock);
    if (s_code.slot == slot) {
        r = s_code.state;
        if (r == 1 && out) {
            out->verified = s_code.verified;
            memcpy(out->digits, s_code.digits, sizeof(out->digits));
            memcpy(out->text, s_code.text, sizeof(out->text));
        }
    }
    portEXIT_CRITICAL(&s_lock);
    return r;
}

void sg_security_code_drop(void)
{
    portENTER_CRITICAL(&s_lock);
    sodium_memzero(&s_code, sizeof(s_code));
    s_code.slot = -1;
    portEXIT_CRITICAL(&s_lock);
}

/* ---- on the App Task ---- */

static void ver_key(int slot, char *key, size_t cap)
{
    snprintf(key, cap, "ver_%02x", (unsigned)slot);
}

/* the hash of slot's code; false: no ratchet in memory for it */
static bool code_hash(int slot, uint8_t hash[32])
{
    uint8_t ad[112];
    bool ok = ratchet_slot_assoc((uint8_t)slot, ad) && sg_seccode_from_ad(ad, hash);
    sodium_memzero(ad, sizeof(ad));
    return ok;
}

/* the mark of slot against the hash now; a mark of another code is removed */
static bool verified_now(int slot, const uint8_t hash[32])
{
    char key[16];
    ver_key(slot, key, sizeof(key));
    uint8_t stored[32];
    size_t len = 0;
    esp_err_t err = smp_storage_load_blob(key, stored, sizeof(stored), &len);
    bool same = err == ESP_OK && len == sizeof(stored) && sodium_memcmp(stored, hash, 32) == 0;
    sodium_memzero(stored, sizeof(stored));
    if (err == ESP_OK && !same) {
        smp_storage_delete(key);
        ESP_LOGI(TAG, "contact [%d]: the connection's code changed, the verified mark is gone", slot);
    }
    return same;
}

static void code_compute(int slot)
{
    uint8_t hash[32];
    char digits[SG_SECCODE_DIGITS_MAX + 1], text[SG_SECCODE_DIGITS_MAX + 17];
    bool ok = code_hash(slot, hash) &&
              sg_seccode_format(hash, digits, sizeof(digits), text, sizeof(text)) > 0;
    bool ver = ok && verified_now(slot, hash);
    portENTER_CRITICAL(&s_lock);
    if (s_code.slot == slot) {
        if (ok) {
            memcpy(s_code.digits, digits, sizeof(digits));
            memcpy(s_code.text, text, sizeof(text));
            s_code.verified = ver;
            s_code.state = 1;
        } else {
            s_code.state = -1;
        }
    }
    portEXIT_CRITICAL(&s_lock);
    ESP_LOGI(TAG, "security code of contact [%d]: %s%s", slot, ok ? "made" : "not available",
             ok && ver ? ", verified" : "");
    sodium_memzero(hash, sizeof(hash));
    sodium_memzero(digits, sizeof(digits));
    sodium_memzero(text, sizeof(text));
}

/* the contacts whose mark fits the code they have now */
static void verified_count(void)
{
    int n = 0;
    for (int i = 0; i < SG_MAX_CONTACTS; i++) {
        if (!sg_contact_is_active(i)) continue;
        char key[16];
        ver_key(i, key, sizeof(key));
        uint8_t stored[32];
        size_t len = 0;
        bool marked = smp_storage_load_blob(key, stored, sizeof(stored), &len) == ESP_OK;
        sodium_memzero(stored, sizeof(stored));
        if (!marked) continue;      /* most have none: no ratchet switched for them */
        uint8_t hash[32];
        if (code_hash(i, hash) && verified_now(i, hash)) n++;
        sodium_memzero(hash, sizeof(hash));
    }
    portENTER_CRITICAL(&s_lock);
    s_verified = n;
    portEXIT_CRITICAL(&s_lock);
    ESP_LOGI(TAG, "verified contacts counted: %d", n);
}

static void verify_set(int slot, bool on)
{
    char key[16];
    ver_key(slot, key, sizeof(key));
    bool done = false;
    if (on) {
        uint8_t hash[32];
        if (code_hash(slot, hash)) done = smp_storage_save_blob_sync(key, hash, sizeof(hash)) == ESP_OK;
        sodium_memzero(hash, sizeof(hash));
    } else {
        smp_storage_delete(key);
        done = true;
    }
    if (done) {
        portENTER_CRITICAL(&s_lock);
        if (s_code.slot == slot && s_code.state == 1) s_code.verified = on;
        portEXIT_CRITICAL(&s_lock);
    }
    ESP_LOGI(TAG, "contact [%d]: verified mark %s%s", slot, on ? "set" : "removed", done ? "" : " FAILED");
}

bool chat_local_process(void)
{
    bool changed = false;
    for (;;) {
        op_t op = 0;
        int slot = -1;
        portENTER_CRITICAL(&s_lock);
        if (s_n > 0) {
            op = (op_t)s_q[0].op;
            slot = s_q[0].slot;
            s_n--;
            memmove(&s_q[0], &s_q[1], (size_t)s_n * sizeof(s_q[0]));
            memset(&s_q[s_n], 0, sizeof(s_q[0]));
        }
        portEXIT_CRITICAL(&s_lock);
        if (slot < 0) return changed;
        if (op == OP_VERIFY_COUNT) {
            verified_count();
            continue;
        }
        if (!sg_contact_is_active(slot)) continue;
        switch (op) {
        case OP_UNREAD:
            if (smp_history_mark_unread((uint8_t)slot) == ESP_OK) {
                ESP_LOGI(TAG, "contact [%d]: marked unread", slot);
                changed = true;
            }
            break;
        case OP_CLEAR:
            /* the messages, their sealed file and key, what waits to be
             * sent and the timers of disappearing ones; the contact, its
             * ratchet, its Space links and the files in the Vault stay; a
             * file that is only in this chat goes (Phone 37) */
            timed_slot_gone(slot);
            outbox_delete(slot);
            smp_history_delete((uint8_t)slot);
#if CONFIG_SIMPLEGO_FILES
            sg_files_chat_cleared(slot);
#endif
            ESP_LOGI(TAG, "contact [%d]: history cleared", slot);
            changed = true;
            break;
        case OP_CODE:
            code_compute(slot);
            break;
        case OP_VERIFY_ON:
            verify_set(slot, true);
            break;
        case OP_VERIFY_OFF:
            verify_set(slot, false);
            break;
        default:
            break;
        }
    }
}

void chat_local_drop(void)
{
    portENTER_CRITICAL(&s_lock);
    s_n = 0;
    memset(s_q, 0, sizeof(s_q));
    s_verified = -1;                /* the next profile's count is its own */
    portEXIT_CRITICAL(&s_lock);
    sg_security_code_drop();
}
