/**
 * SimpleGo - p4_events.c
 * The core's events on the ESP32-P4 board: a queue and a task that write
 * them to the serial log and hand them to the UI (ui_core_event, under
 * the LVGL lock). In test builds a link pasted on the console is fetched
 * and joined here as well.
 *
 * Nothing secret is logged: no message text, no contact name, no link.
 * A message shows its length and, in test builds, the first 4 bytes of
 * its SHA-256 so a test can match it with what it sent.
 *
 * Copyright (C) 2026 Sascha Dämgen, IT & MORE Systems
 * SPDX-License-Identifier: AGPL-3.0
 */
#include "p4_events.h"
#include "p4_files.h"
#include "p4_send.h"
#include "p4_memwatch.h"
#include "p4_wifi.h"
#include "simplego_core.h"
#include "ui_main.h"
#include "widgets/ui_statusbar.h"

#include <string.h>
#include <stdio.h>
#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "esp_log.h"
#include "esp_heap_caps.h"
#include "esp_timer.h"
#include "sodium.h"

static const char *TAG = "P4_EVT";

#define QUEUE_LEN       8
#define MEM_PERIOD_US   (60LL * 1000 * 1000)
#define MSG_STATE_US    (3LL * 1000 * 1000)    /* "message": this long after one */

static int64_t s_msg_until;
static volatile bool s_run;
static TaskHandle_t s_task;
static SemaphoreHandle_t s_gone;        /* the task has left its loop */
static p4_mem_state_t s_mem_state = P4_MEM_START;

/* what the device does, for the lowest RAM per state (test builds) */
static void mem_state(p4_mem_state_t s)
{
    s_mem_state = s;
    p4_mem_state(s);
}

static QueueHandle_t s_queue;

static const char *status_name(msg_delivery_status_t s)
{
    switch (s) {
    case MSG_STATUS_SENDING:   return "sending";
    case MSG_STATUS_SENT:      return "sent";
    case MSG_STATUS_DELIVERED: return "delivered";
    case MSG_STATUS_FAILED:    return "failed";
    }
    return "?";
}

static const char *pq_name(sg_pq_status_t s)
{
    switch (s) {
    case SG_PQ_STANDARD:    return "standard";
    case SG_PQ_NEGOTIATING: return "negotiating";
    case SG_PQ_ACTIVE:      return "quantum-resistant";
    }
    return "?";
}

static void mem_log(const char *why)
{
    ESP_LOGI(TAG, "MEM [%s]: internal free %u KB (largest block %u KB, minimum ever %u KB), PSRAM free %u KB, "
             "%lu allocation(s) failed",
             why,
             (unsigned)(heap_caps_get_free_size(MALLOC_CAP_INTERNAL) / 1024),
             (unsigned)(heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL) / 1024),
             (unsigned)(heap_caps_get_minimum_free_size(MALLOC_CAP_INTERNAL) / 1024),
             (unsigned)(heap_caps_get_free_size(MALLOC_CAP_SPIRAM) / 1024),
             (unsigned long)p4_mem_failures(NULL));
}

static void log_message(const sg_event_t *e)
{
    size_t len = strnlen(e->text, sizeof(e->text));
#if CONFIG_SIMPLEGO_TEST_LINK_PASTE
    uint8_t h[crypto_hash_sha256_BYTES];
    crypto_hash_sha256(h, (const uint8_t *)e->text, len);
    ESP_LOGI(TAG, "message %s contact [%d]: %u bytes, sha256 %02x%02x%02x%02x, seq %lu, %s, encryption %s",
             e->is_outgoing ? "to" : "from", e->contact_idx, (unsigned)len, h[0], h[1], h[2], h[3],
             (unsigned long)e->msg_seq, status_name(e->status), pq_name(sg_pq_status()));
#else
    ESP_LOGI(TAG, "message %s contact [%d]: %u bytes, seq %lu, %s, encryption %s",
             e->is_outgoing ? "to" : "from", e->contact_idx, (unsigned)len,
             (unsigned long)e->msg_seq, status_name(e->status), pq_name(sg_pq_status()));
#endif
}

static void handle(const sg_event_t *e)
{
    switch (e->type) {
    case SG_EVT_MESSAGE:
        log_message(e);
        if (s_mem_state == P4_MEM_IDLE || s_mem_state == P4_MEM_MESSAGE) {
            mem_state(P4_MEM_MESSAGE);
            s_msg_until = esp_timer_get_time() + MSG_STATE_US;
        }
        break;
    case SG_EVT_DELIVERY_STATUS:
        ESP_LOGI(TAG, "message seq %lu of contact [%d]: %s", (unsigned long)e->msg_seq,
                 e->contact_idx, status_name(e->status));
        break;
    case SG_EVT_SET_CONTACT:
        // log-ok: the length only
        ESP_LOGI(TAG, "chat header: contact name of %u characters", (unsigned)strlen(e->text));
        break;
    case SG_EVT_SWITCH_CONTACT:
        ESP_LOGI(TAG, "active contact [%d]", e->contact_idx);
        break;
    case SG_EVT_SHOW_QR:
        /* the link itself: CONFIG_SIMPLEGO_TEST_LOG_INVITE prints it */
        // log-ok: the length only
        ESP_LOGI(TAG, "invitation ready (%u characters)", (unsigned)strlen(e->text));
        break;
    case SG_EVT_SHOW_QR_FULL:
        ESP_LOGI(TAG, "full invitation link ready");
        if (s_mem_state == P4_MEM_INVITATION) mem_state(P4_MEM_IDLE);
        break;
    case SG_EVT_UPDATE_STATUS:
    {
        /* a status text can name a contact: the relay state instead */
        char buf[48];
        const char *relay = smp_relay_status_text(buf, sizeof(buf));
        ESP_LOGI(TAG, "status changed, relay %s", relay ? relay : "online");
        if (!relay && s_mem_state == P4_MEM_START) mem_state(P4_MEM_IDLE);
        break;
    }
    case SG_EVT_HISTORY_BATCH:
        /* the UI reads the batch and hands it back (count 0) */
        ESP_LOGI(TAG, "history of contact [%d]: %d message(s)", e->contact_idx, smp_history_batch_count);
        break;
    case SG_EVT_CONNECT_SCANNED:
        ESP_LOGI(TAG, "contact [%d] used our invitation", e->contact_idx);
        mem_state(P4_MEM_HANDSHAKE);
        break;
    case SG_EVT_CONNECT_NAME:
        // log-ok: the length only
        ESP_LOGI(TAG, "contact [%d] sent a name of %u characters", e->contact_idx, (unsigned)strlen(e->text));
        break;
    case SG_EVT_CONNECT_DONE:
        ESP_LOGI(TAG, "contact [%d] connected, %d contact(s)", e->contact_idx, sg_contact_count());
        mem_log("contact connected");
        mem_state(P4_MEM_IDLE);
        break;
    case SG_EVT_LINK_PASTE:
        ESP_LOGI(TAG, "link from the console: fetching");
        if (smp_request_link_fetch(e->text) != 0) ESP_LOGW(TAG, "a link is already being joined");
        break;
    case SG_EVT_LINK_PREVIEW:
        // log-ok: the length only
        ESP_LOGI(TAG, "link preview: %s, name of %u characters (\"join\" to connect)",
                 e->contact_idx == 'a' ? "contact address" : "one-time link", (unsigned)strlen(e->text));
        break;
    case SG_EVT_LINK_CONFIRM:
        ESP_LOGI(TAG, "joining the link");
        smp_request_link_join();
        break;
    case SG_EVT_LINK_DONE:
        /* the text names the contact: not logged */
        ESP_LOGI(TAG, "link joined: contact [%d]", e->contact_idx);
        break;
    case SG_EVT_LINK_ERROR:
        // log-ok: the core's fixed error texts
        ESP_LOGW(TAG, "link: %s", e->text);
        break;
    case SG_EVT_TEST_LINE:
        if (strcmp(e->text, "wifi-drop") == 0) {
            p4_wifi_force_disconnect();
        } else if (strcmp(e->text, "mem") == 0) {
            mem_log("asked");
            p4_mem_report();
        } else {
            // log-ok: the length only
            ESP_LOGW(TAG, "unknown console line (%u characters)", (unsigned)strlen(e->text));
        }
        break;
    case SG_EVT_BOOT_STATUS:
        break;                          /* logged in the handler */
    case SG_EVT_CHATS_CHANGED:
        ESP_LOGI(TAG, "chat summaries read");
        break;
    case SG_EVT_ENTROPY_FAILED:
        break;                          /* handled on the core's task */
    case SG_EVT_FILE:
        /* the message id is not logged */
        ESP_LOGI(TAG, "file of contact [%d]: description complete or cancelled", e->contact_idx);
        p4_files_on_event(e);
        break;
    case SG_EVT_FILE_OUT:
        /* Phone 18f: a file being sent changed (the message id is not logged) */
        ESP_LOGI(TAG, "a file for contact [%d] changed", e->contact_idx);
        p4_send_wake();
        break;
    case SG_EVT_MSG_EXPIRED:
        /* Phone 18s: the message id is not logged */
        ESP_LOGI(TAG, "a disappearing message of contact [%d] went", e->contact_idx);
        p4_files_on_expired(e->contact_idx, e->text);
        break;
    }
}

static void event_task(void *arg)
{
    (void)arg;
    static sg_event_t e;
    int64_t next_mem = esp_timer_get_time() + MEM_PERIOD_US;
    while (s_run) {
        if (xQueueReceive(s_queue, &e, pdMS_TO_TICKS(1000)) == pdTRUE) {
            if (!s_run) break;          /* p4_events_stop's wake-up */
            handle(&e);
            ui_core_event(&e);
            sodium_memzero(&e, sizeof(e));
        }
        if (s_mem_state == P4_MEM_MESSAGE && esp_timer_get_time() >= s_msg_until) mem_state(P4_MEM_IDLE);
        if (s_mem_state == P4_MEM_START && p4_wifi_is_up()) {
            char rb[48];
            if (!smp_relay_status_text(rb, sizeof(rb))) mem_state(P4_MEM_IDLE);
        }
        if (esp_timer_get_time() >= next_mem) {
            next_mem += MEM_PERIOD_US;
            char buf[48];
            const char *relay = smp_relay_status_text(buf, sizeof(buf));
            mem_log(relay ? relay : (p4_wifi_is_up() ? "relay online" : "no network"));
        }
    }
    /* the lock (p4_events_stop): the pages this task built leave text on
     * its stack */
    sodium_memzero(&e, sizeof(e));
    ui_stack_wipe();
    xSemaphoreGive(s_gone);
    vTaskDelete(NULL);
}

/* Called on the core's tasks: copy and go. */
static void on_core_event(const sg_event_t *evt, void *ctx)
{
    (void)ctx;
    /* Phone 19 addendum 1: every status line to the status bar, in order
     * (it shows only the lines of its step table) */
    if (evt->type == SG_EVT_BOOT_STATUS || evt->type == SG_EVT_UPDATE_STATUS) ui_statusbar_core(evt->text);
    if (evt->type == SG_EVT_BOOT_STATUS) {
        /* the core repeats a waiting text twice a second: log changes */
        static char last[64];
        if (evt->text[0] && strncmp(last, evt->text, sizeof(last) - 1) != 0) {
            snprintf(last, sizeof(last), "%.*s", (int)sizeof(last) - 1, evt->text);
            // log-ok: the core's fixed start-up texts
            ESP_LOGI(TAG, "start: %s (%d %%)", evt->text, evt->progress);
        }
        return;
    }
    if (evt->type == SG_EVT_ENTROPY_FAILED) {
        /* the core stops the system right after this: no queueing */
        ESP_LOGE(TAG, "entropy source failed: the system stops");
        return;
    }
    bool link = evt->type == SG_EVT_LINK_PREVIEW || evt->type == SG_EVT_LINK_ERROR ||
                evt->type == SG_EVT_LINK_DONE || evt->type == SG_EVT_LINK_PASTE ||
                evt->type == SG_EVT_LINK_CONFIRM;
    QueueHandle_t q = s_queue;
    if (!q || !s_run) return;
    if (xQueueSend(q, evt, link ? pdMS_TO_TICKS(100) : 0) != pdTRUE)
        ESP_LOGW(TAG, "event %d dropped (queue full)", evt->type);
}

void p4_events_start(void)
{
    if (!s_gone) s_gone = xSemaphoreCreateBinary();
    s_queue = xQueueCreate(QUEUE_LEN, sizeof(sg_event_t));
    s_run = true;
    /* the UI builds pages in this task (a conversation's history): a
     * larger stack, in internal RAM. Phone 19y: 7.9 KB used at most, sized
     * for that plus 25 % */
    xTaskCreatePinnedToCore(event_task, "p4_events", 10240, NULL, 3, &s_task, 1);
    simplego_core_set_event_handler(on_core_event, NULL);
}

void p4_events_stop(void)
{
    if (!s_task) return;
    simplego_core_set_event_handler(NULL, NULL);
    s_run = false;
    /* an empty event wakes the loop (else it wakes within a second) */
    static const sg_event_t wake;
    xQueueSendToFront(s_queue, &wake, 0);
    if (xSemaphoreTake(s_gone, pdMS_TO_TICKS(5000)) != pdTRUE) ESP_LOGE(TAG, "the event task did not stop");
    s_task = NULL;
    /* events not handled: their text zeroed with the queue */
    QueueHandle_t q = s_queue;
    s_queue = NULL;
    static sg_event_t e;
    int n = 0;
    while (xQueueReceive(q, &e, 0) == pdTRUE) n++;
    sodium_memzero(&e, sizeof(e));
    vQueueDelete(q);
    ESP_LOGI(TAG, "events stopped (%d not handled)", n);
}
