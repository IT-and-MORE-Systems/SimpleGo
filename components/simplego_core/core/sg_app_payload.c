/**
 * SimpleGo - sg_app_payload.c
 * Phone 27: App payloads (see sg_app_payload.h): the send queue (any task
 * -> App Task), the sending, and a received payload handed to its route
 * (util/sg_app_route.c).
 *
 * Nothing of a payload, no App ID per contact and no size per contact is
 * logged; test builds (CONFIG_SIMPLEGO_TEST_LINK_PASTE) log a SHA-256 of
 * what was sent and received, for the lab.
 *
 * Copyright (C) 2026 Sascha Dämgen, IT & MORE Systems
 * SPDX-License-Identifier: AGPL-3.0
 */
#include "sg_app_payload.h"
#include "sg_app_payload_int.h"
#include "sg_app_route.h"

#include <stdio.h>
#include <string.h>

#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "sodium.h"

#include "simplego_core.h"
#include "smp_chat.h"
#include "smp_chat_rx.h"
#include "smp_contacts.h"
#include "smp_outbox.h"         /* OUTBOX_ID_MAX */
#include "smp_peer.h"
#include "smp_tasks.h"

static const char *TAG = "APP_PAY";

_Static_assert(SG_APP_ID_MAX == CHAT_APP_ID_MAX, "App ID length");

/* ---- the routes' lock (sg_app_route.h) ---- */

static portMUX_TYPE s_route_mux = portMUX_INITIALIZER_UNLOCKED;
void app_route_lock(void) { portENTER_CRITICAL(&s_route_mux); }
void app_route_unlock(void) { portEXIT_CRITICAL(&s_route_mux); }
void app_route_yield(void) { vTaskDelay(1); }

int sg_app_route_register(const char *app_id, const sg_app_route_t *route)
{
    return app_route_add(app_id, route);
}

void sg_app_route_unregister(const char *app_id)
{
    app_route_remove(app_id);
}

bool sg_app_route_registered(const char *app_id)
{
    return app_route_has(app_id);
}

const char *sg_app_pay_err_name(int rc)
{
    switch (rc) {
    case SG_APP_PAY_OK:           return "ok";
    case SG_APP_PAY_E_TOO_LARGE:  return "too large";
    case SG_APP_PAY_E_NOT_READY:  return "contact not ready";
    case SG_APP_PAY_E_QUEUE_FULL: return "queue full";
    case SG_APP_PAY_E_ARG:        return "bad argument";
    case SG_APP_PAY_E_NO_MEMORY:  return "no memory";
    case SG_APP_PAY_E_NO_ROUTE:   return "App ID not registered";
    case SG_APP_PAY_E_TAKEN:      return "App ID taken";
    case SG_APP_PAY_E_FULL:       return "routes full";
    default:                      return "?";
    }
}

/* ---- the send queue ---- */

typedef struct {
    int16_t slot;
    uint32_t seq;
    char app_id[SG_APP_ID_MAX + 1];
    uint8_t *data;          /* PSRAM, len bytes */
    size_t len;
} pay_t;

static pay_t s_q[SG_APP_PAY_QUEUE_MAX];
static int s_n;
static uint32_t s_seq;
static portMUX_TYPE s_q_mux = portMUX_INITIALIZER_UNLOCKED;

static void pay_free(pay_t *p)
{
    if (p->data) {
        sodium_memzero(p->data, p->len);
        heap_caps_free(p->data);
    }
    memset(p, 0, sizeof(*p));
}

int sg_app_payload_send(int slot, const char *app_id, const uint8_t *data, size_t len, uint32_t *seq)
{
    if (!smp_chat_app_id_ok(app_id) || !data || len == 0) return SG_APP_PAY_E_ARG;
    if (len > SG_APP_PAYLOAD_MAX) return SG_APP_PAY_E_TOO_LARGE;
    if (slot < 0 || slot >= SG_MAX_CONTACTS || sg_contact_state(slot) != SG_CONTACT_READY)
        return SG_APP_PAY_E_NOT_READY;
    if (!app_route_has(app_id)) return SG_APP_PAY_E_NO_ROUTE;
    pay_t p = { .slot = (int16_t)slot, .len = len };
    memcpy(p.app_id, app_id, strlen(app_id) + 1);
    p.data = heap_caps_malloc(len, MALLOC_CAP_SPIRAM);
    if (!p.data) return SG_APP_PAY_E_NO_MEMORY;
    memcpy(p.data, data, len);
    int rc = SG_APP_PAY_E_QUEUE_FULL;
    portENTER_CRITICAL(&s_q_mux);
    if (s_n < SG_APP_PAY_QUEUE_MAX) {
        if (++s_seq == 0) s_seq = 1;
        p.seq = s_seq;
        s_q[s_n++] = p;
        rc = SG_APP_PAY_OK;
    }
    portEXIT_CRITICAL(&s_q_mux);
    if (rc != SG_APP_PAY_OK) {
        pay_free(&p);
        return rc;
    }
    if (seq) *seq = p.seq;
    smp_app_wake();
    return SG_APP_PAY_OK;
}

#if CONFIG_SIMPLEGO_TEST_LINK_PASTE
/* test builds: the lab compares hashes, never the bytes */
static void sha_hex(const uint8_t *d, size_t n, char out[65])
{
    uint8_t h[32];
    crypto_hash_sha256(h, d, n);
    // log-ok: test builds only; a SHA-256 of lab data for the lab to compare, never its bytes
    for (int i = 0; i < 32; i++) snprintf(out + 2 * i, 3, "%02x", h[i]);
}
#endif

static bool send_one(pay_t *p, bool offline)
{
    contact_t *c = contacts_db.contacts ? &contacts_db.contacts[p->slot] : NULL;
    if (offline || !c || !c->active) return false;
    char id[OUTBOX_ID_MAX];
    if (!chat_rx_new_msg_id(id)) return false;
    size_t cap = smp_chat_app_msg_len(strlen(p->app_id), p->len) + 1;
    if (cap > SG_CHAT_BODY_MAX + 1) return false;       /* SG_APP_PAYLOAD_MAX keeps it within */
    char *body = heap_caps_malloc(cap, MALLOC_CAP_SPIRAM);
    if (!body) return false;
    int n = smp_chat_app_msg_json(body, cap, id, p->app_id, p->data, p->len);
    peer_send_result_t r = n > 0 ? peer_send_chat_json_as(c, body, (size_t)n, id) : PEER_SEND_FAILED;
    sodium_memzero(body, cap);
    heap_caps_free(body);
    return r == PEER_SEND_OK;
}

void app_payload_process(bool offline)
{
    for (;;) {
        pay_t p;
        bool got = false;
        portENTER_CRITICAL(&s_q_mux);
        if (s_n > 0) {
            p = s_q[0];
            s_n--;
            memmove(&s_q[0], &s_q[1], (size_t)s_n * sizeof(pay_t));
            memset(&s_q[s_n], 0, sizeof(pay_t));
            got = true;
        }
        portEXIT_CRITICAL(&s_q_mux);
        if (!got) return;
        bool ok = send_one(&p, offline);
#if CONFIG_SIMPLEGO_TEST_LINK_PASTE
        char hex[65];
        sha_hex(p.data, p.len, hex);
        ESP_LOGI(TAG, "TEST: payload seq %lu to [%d] %s len %u sha256 %s", (unsigned long)p.seq, p.slot,
                 ok ? "sent" : "failed", (unsigned)p.len, hex);
#else
        if (!ok) ESP_LOGW(TAG, "an App payload was not sent");
#endif
        sg_app_route_t r;
        int h;
        if (app_route_hold(p.app_id, &r, &h)) {
            if (r.on_status) r.on_status(p.slot, p.seq, ok ? SG_APP_PAY_SENT : SG_APP_PAY_FAILED, r.ctx);
            app_route_release(h);
        }
        pay_free(&p);
    }
}

void app_payload_drop(void)
{
    portENTER_CRITICAL(&s_q_mux);
    pay_t q[SG_APP_PAY_QUEUE_MAX];
    int n = s_n;
    memcpy(q, s_q, sizeof(q));
    memset(s_q, 0, sizeof(s_q));
    s_n = 0;
    portEXIT_CRITICAL(&s_q_mux);
    for (int i = 0; i < n; i++) pay_free(&q[i]);
}

void app_payload_received(int slot, const char *app_id, const char *b64, size_t n)
{
    size_t cap = n / 4 * 3 + 3;
    if (cap > SG_APP_PAYLOAD_RX_MAX) cap = SG_APP_PAYLOAD_RX_MAX;
    uint8_t *buf = heap_caps_malloc(cap, MALLOC_CAP_SPIRAM);
    if (!buf) {
        ESP_LOGE(TAG, "no memory for an App payload");
        return;
    }
    int rc = app_route_deliver(slot, app_id, b64, n, buf, cap);
#if CONFIG_SIMPLEGO_TEST_LINK_PASTE
    if (rc == 0) {
        int len = smp_chat_b64_decode(b64, n, buf, cap);
        char hex[65];
        sha_hex(buf, len > 0 ? (size_t)len : 0, hex);
        ESP_LOGI(TAG, "TEST: payload from [%d] for %s delivered len %d sha256 %s", slot, app_id, len, hex);
    } else {
        ESP_LOGI(TAG, "TEST: payload from [%d] for %s %s", slot, app_id,
                 rc == -1 ? "dropped: no route" : "dropped: malformed or too large");
    }
#else
    if (rc == -2) ESP_LOGW(TAG, "a malformed App payload was dropped");
#endif
    sodium_memzero(buf, cap);
    heap_caps_free(buf);
}
