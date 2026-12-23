/**
 * SimpleGo - sg_test_rxload.c
 * Phone 32, test builds only (CONFIG_SIMPLEGO_TEST_RX_LOAD): what several
 * receiving relay connections cost. Up to three connections beside the
 * main one, each as a chat profile of its own would have it: a TLS
 * connection of its own to the home relay (over Tor on a circuit of its
 * own), a queue of its own, SUB, MSG and ACK, the PING by the main
 * connection's rule, the watch for a dead connection, reconnect with a new
 * SUB. Console:
 *
 *   rxload N          N (0 to 3) further connections, opened together;
 *                     fewer than now: the surplus deletes its queue (DEL)
 *                     and ends
 *   rxload N seq      one after the other
 *   rxload status     per connection: numbers only
 *   rxload msg        one message of random bytes into the queue of every
 *                     connection, sent as a contact sends it: over a
 *                     connection of its own, closed afterwards
 *
 * and for the file download measured beside them:
 *
 *   storewrites [reset]   the file store's block writes to the card: how
 *                         many, their time together, the longest
 *
 * The isolation tuple is SG_PURPOSE_PEER with contact slots from the top
 * that hold no contact (127, 126, 125; the sender: 124): SG_PURPOSE_MAIN
 * has no slot, so several main streams to one relay would share a circuit.
 *
 * Keys and queue ids live in RAM only. A lock closes the connections with
 * every other stream and does not wait for a DEL: the queues stay on the
 * relay, their number is logged.
 *
 * Part of the test, not of a connection: one task per connection (its
 * stack, NETWORK_TASK_STACK, and its task block) and one 16 KB block
 * buffer per task. "rxload" logs the free heap before and after each step.
 *
 * Copyright (C) 2026 Sascha Dämgen, IT & MORE Systems
 * SPDX-License-Identifier: AGPL-3.0
 */
#include "sdkconfig.h"
#if CONFIG_SIMPLEGO_TEST_RX_LOAD

#include "sg_test_rxload.h"

#include <stdio.h>
#include <string.h>

#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "sodium.h"

#include "core_platform.h"
#include "sg_entropy.h"
#include "sg_store.h"
#include "sg_transport_core.h"
#include "smp_ack.h"
#include "smp_cmd.h"
#include "smp_contacts.h"
#include "smp_home_relay.h"
#include "smp_keepalive.h"
#include "smp_network.h"
#include "smp_rx_watch.h"
#include "smp_servers.h"
#include "smp_tasks.h"
#include "smp_types.h"

static const char *TAG = "RXLOAD";

#define RX_MAX          3
#define RX_SLOT_TOP     (MAX_CONTACTS - 1)      /* 127, 126, 125 */
#define RX_SLOT_SENDER  (MAX_CONTACTS - 1 - RX_MAX)
#define RX_READ_MS      1000u                   /* as the network task */
#define RX_ANSWER_MS    30000
#define RX_BODY_MAX     512
#define RX_MSG_BYTES    256

typedef struct {
    int no;                         /* 1 to 3 */
    TaskHandle_t task;
    volatile bool stop;             /* rxload with a smaller N: DEL and end */
    volatile bool done;             /* the task may be deleted */
    volatile bool subscribed;
    bool seq;                       /* waits for the connection before it */
    smp_session_t s;
    bool have_queue;
    uint8_t auth_pk[crypto_sign_PUBLICKEYBYTES];
    uint8_t auth_sk[crypto_sign_SECRETKEYBYTES];
    uint8_t dh_pk[32], dh_sk[32];
    uint8_t rcv_id[SMP_QUEUE_ID_MAX], snd_id[SMP_QUEUE_ID_MAX];
    volatile uint8_t rcv_len, snd_len;
    uint32_t t_asked;               /* when the console asked for it */
    uint32_t t_lost;                /* when the connection was lost */
    uint32_t t_up;
    volatile uint32_t t_sent;       /* the test message left, 0: none waits */
    uint32_t t_ping;                /* the PING left, 0: none waits */
    /* the figures */
    uint32_t ms_connect, ms_subscribed, ms_msg, ms_pong;
    uint32_t msgs, pings, pongs, reconnects, failed, queues, errs;
    uint32_t stack_free;
} conn_t;

static conn_t *s_c[RX_MAX];
static volatile bool s_ctl;                     /* a console line works on s_c */
static TaskHandle_t s_sender;
static volatile bool s_sender_done;
static uint32_t s_t_asked, s_asked_n;

/* what one received block held for the connection */
typedef struct {
    bool ok, ids, err, gone, msg;
    uint8_t msg_id[SMP_MSG_ID_MAX];
    int msg_id_len;
    smp_ids_t q;
} got_t;

static uint32_t now_ms(void)
{
    uint32_t t = (uint32_t)(esp_timer_get_time() / 1000);
    return t ? t : 1;
}

static bool leaving(const conn_t *c)
{
    return c->stop || smp_tasks_stopping();
}

static void heap_line(const char *what, int no)
{
    ESP_LOGI(TAG, "mem %s %d: internal free %u largest %u lowest %u, PSRAM free %u largest %u lowest %u", what, no,
             (unsigned)heap_caps_get_free_size(MALLOC_CAP_INTERNAL),
             (unsigned)heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL),
             (unsigned)heap_caps_get_minimum_free_size(MALLOC_CAP_INTERNAL),
             (unsigned)heap_caps_get_free_size(MALLOC_CAP_SPIRAM),
             (unsigned)heap_caps_get_largest_free_block(MALLOC_CAP_SPIRAM),
             (unsigned)heap_caps_get_minimum_free_size(MALLOC_CAP_SPIRAM));
}

/* The relay the main connection uses (app_do_reconnect). */
static bool relay_of_main(const char **host, int *port, uint8_t key_hash[32])
{
    if (smp_servers_test_relay_set()) {
        const smp_server_t *t = smp_servers_get_active();
        if (!t) return false;
        *host = t->host;
        *port = t->port;
        memcpy(key_hash, t->key_hash, 32);
        return true;
    }
    *host = home_relay.host;
    *port = home_relay.port;
    if (!sodium_is_zero(home_relay.key_hash, 32)) {
        memcpy(key_hash, home_relay.key_hash, 32);
        return true;
    }
    const smp_server_t *srv = smp_servers_find_by_host(home_relay.host);
    if (!srv) return false;
    memcpy(key_hash, srv->key_hash, 32);
    return true;
}

static int connect_to(int slot, uint8_t *block, smp_session_t *out)
{
    const char *host;
    int port;
    uint8_t key_hash[32];
    if (!relay_of_main(&host, &port, key_hash)) return SMP_CONN_ERR_NO_KEYHASH;
    return smp_server_connect(host, port, key_hash, SG_PURPOSE_PEER, slot, block, out);
}

/* sign the body (sk NULL: not signed) and write it as one command block */
static int command(const smp_session_t *s, uint8_t *block, const uint8_t *body, int body_len, const uint8_t *sk)
{
    if (body_len < 0) return -1;
    uint8_t sig[crypto_sign_BYTES];
    uint8_t to_sign[1 + 32 + RX_BODY_MAX];
    uint8_t trans[1 + crypto_sign_BYTES + RX_BODY_MAX];
    if (sk) {
        int n = smp_cmd_authorized(to_sign, sizeof(to_sign), s->session_id, body, (size_t)body_len);
        if (n < 0) return -1;
        crypto_sign_detached(sig, NULL, to_sign, (unsigned long long)n, sk);
    }
    int n = smp_cmd_transmission(trans, sizeof(trans), sk ? sig : NULL, sk ? crypto_sign_BYTES : 0, body,
                                 (size_t)body_len);
    return n < 0 ? -1 : smp_write_command_block(s->tls, block, trans, (size_t)n);
}

/* a command without arguments on the connection's own queue: SUB, DEL */
static int queue_command(conn_t *c, uint8_t *block, const char *cmd)
{
    uint8_t body[1 + SMP_CORR_ID_LEN + 1 + SMP_QUEUE_ID_MAX + 8];
    int p = 0;
    body[p++] = SMP_CORR_ID_LEN;
    if (sg_entropy_fill(&body[p], SMP_CORR_ID_LEN) != SG_ENTROPY_OK) return -1;
    p += SMP_CORR_ID_LEN;
    body[p++] = c->rcv_len;
    memcpy(&body[p], c->rcv_id, c->rcv_len);
    p += c->rcv_len;
    size_t n = strlen(cmd);
    memcpy(&body[p], cmd, n);
    return command(&c->s, block, body, p + (int)n, c->auth_sk);
}

/* Every transmission of a received block. A MSG's id is kept: the ACK is
 * built in the same buffer, so it goes once the block has been read. */
static void take_block(conn_t *c, const uint8_t *content, int len, uint16_t version, got_t *g)
{
    memset(g, 0, sizeof(*g));
    int count = len > 0 ? content[0] : 0, off = 1;
    for (int i = 0; i < count && off + 2 <= len; i++) {
        int tl = (content[off] << 8) | content[off + 1];
        const uint8_t *t = content + off + 2;
        off += 2 + tl;
        if (off > len) return;
        int p = 0;
        bool good = true;
        for (int f = 0; f < 3 && good; f++) {           /* authorisation, corrId, entity */
            good = p < tl && p + 1 + t[p] <= tl;
            if (good) p += 1 + t[p];
        }
        if (!good) return;
        const uint8_t *cmd = t + p;
        int n = tl - p;
        switch (smp_cmd_resp_kind(cmd, n)) {
        case SMP_RESP_OK:
        case SMP_RESP_SOK:
            g->ok = true;
            break;
        case SMP_RESP_IDS:
            g->ids = smp_cmd_parse_ids(cmd, n, version, &g->q) == 0;
            g->err = !g->ids;
            break;
        case SMP_RESP_PONG:
            if (c) {
                c->pongs++;
                if (c->t_ping) c->ms_pong = now_ms() - c->t_ping;
                c->t_ping = 0;
            }
            break;
        case SMP_RESP_MSG:
            if (n > 5 && cmd[4] > 0 && cmd[4] <= SMP_MSG_ID_MAX && 5 + cmd[4] <= n) {
                g->msg = true;
                g->msg_id_len = cmd[4];
                memcpy(g->msg_id, cmd + 5, cmd[4]);
            }
            break;
        case SMP_RESP_END:
        case SMP_RESP_DELD:
            g->gone = true;
            break;
        case SMP_RESP_ERR: {
            smp_err_t e;
            g->err = true;
            if (smp_cmd_parse_err(cmd, n, &e) == 0) {
                ESP_LOGW(TAG, "conn %d: ERR %s", c ? c->no : 0, e.code);
                if (e.kind == SMP_ERR_AUTH) g->gone = true;
            }
            break;
        }
        default:
            break;
        }
    }
}

static void take_msg(conn_t *c, uint8_t *block, const got_t *g)
{
    if (!g->msg) return;
    c->msgs++;
    uint32_t sent = c->t_sent;
    c->t_sent = 0;
    if (sent) {
        c->ms_msg = now_ms() - sent;
        ESP_LOGI(TAG, "conn %d: message %lu arrived after %lu ms", c->no, (unsigned long)c->msgs,
                 (unsigned long)c->ms_msg);
    } else {
        ESP_LOGI(TAG, "conn %d: message %lu arrived", c->no, (unsigned long)c->msgs);
    }
    if (!smp_send_ack(c->s.tls, block, c->s.session_id, c->rcv_id, c->rcv_len, g->msg_id, g->msg_id_len, c->auth_sk))
        ESP_LOGW(TAG, "conn %d: the ACK was not sent", c->no);
}

/* Reads until the answer to a command came; a MSG meanwhile is taken. A
 * SUB is answered by OK, or by the message that waits. 0, -1 error. */
static int await(conn_t *c, uint8_t *block, bool msg_is_answer, got_t *g)
{
    uint32_t t0 = now_ms();
    while (now_ms() - t0 < RX_ANSWER_MS) {
        int len = smp_read_block(c->s.tls, block, RX_READ_MS);
        if (len == -2) {
            if (smp_tasks_stopping()) return -1;
            continue;
        }
        if (len < 0) return -1;
        take_block(c, block + 2, len, c->s.version, g);
        take_msg(c, block, g);
        if (g->err || g->gone) return -1;
        if (g->ok || g->ids || (msg_is_answer && g->msg)) return 0;
    }
    return -1;
}

static int queue_new(conn_t *c, uint8_t *block)
{
    uint8_t seed[32], corr[SMP_CORR_ID_LEN], body[256];
    if (sg_entropy_fill(seed, sizeof(seed)) != SG_ENTROPY_OK ||
        sg_entropy_fill(c->dh_sk, sizeof(c->dh_sk)) != SG_ENTROPY_OK ||
        sg_entropy_fill(corr, sizeof(corr)) != SG_ENTROPY_OK) return -1;
    crypto_sign_seed_keypair(c->auth_pk, c->auth_sk, seed);
    sodium_memzero(seed, sizeof(seed));
    crypto_scalarmult_base(c->dh_pk, c->dh_sk);
    /* no queue mode: a sender writes to it without securing it */
    int n = smp_cmd_new_body(body, sizeof(body), corr, c->auth_pk, c->dh_pk, c->s.version, false);
    if (command(&c->s, block, body, n, c->auth_sk) != 0) return -1;
    got_t g;
    if (await(c, block, false, &g) != 0 || !g.ids) return -1;
    memcpy(c->rcv_id, g.q.rcv_id, g.q.rcv_id_len);
    c->rcv_len = g.q.rcv_id_len;
    memcpy(c->snd_id, g.q.snd_id, g.q.snd_id_len);
    c->snd_len = g.q.snd_id_len;
    c->have_queue = true;
    c->queues++;
    return 0;
}

static void all_subscribed(void)
{
    int n = 0;
    for (int i = 0; i < RX_MAX; i++) n += s_c[i] && s_c[i]->subscribed;
    if (s_t_asked && n >= (int)s_asked_n) {
        ESP_LOGI(TAG, "all %d subscribed %lu ms after the line", n, (unsigned long)(now_ms() - s_t_asked));
        s_t_asked = 0;
    }
}

/* one attempt: connect, then NEW (the first time) or SUB */
static int conn_open(conn_t *c, uint8_t *block)
{
    uint32_t t0 = now_ms();
    int rc = connect_to(RX_SLOT_TOP - (c->no - 1), block, &c->s);
    if (rc != SMP_CONN_OK) {
        ESP_LOGW(TAG, "conn %d: %s after %lu ms", c->no, smp_conn_strerror(rc), (unsigned long)(now_ms() - t0));
        return rc;
    }
    uint32_t t1 = now_ms();
    c->ms_connect = t1 - t0;
    heap_line("connected", c->no);
    smp_tls_set_read_timeout(c->s.tls, RX_READ_MS);
    got_t g;
    memset(&g, 0, sizeof(g));
    int r = c->have_queue ? (queue_command(c, block, "SUB") != 0 ? -1 : await(c, block, true, &g))
                          : queue_new(c, block);
    if (r != 0) {
        ESP_LOGW(TAG, "conn %d: not subscribed", c->no);
        c->errs++;
        if (g.gone) c->have_queue = false;      /* the relay does not know it any more */
        smp_server_disconnect(&c->s);
        return SMP_CONN_ERR_IO;
    }
    uint32_t t2 = now_ms();
    c->t_up = t2;
    c->ms_subscribed = t2 - t0;
    if (c->t_lost) {
        c->reconnects++;
        ESP_LOGI(TAG, "conn %d: subscribed again %lu ms after the loss (connect %lu ms, SUB %lu ms)", c->no,
                 (unsigned long)(t2 - c->t_lost), (unsigned long)c->ms_connect, (unsigned long)(t2 - t1));
    } else {
        ESP_LOGI(TAG, "conn %d: subscribed %lu ms after the line (connect %lu ms, NEW %lu ms)", c->no,
                 (unsigned long)(t2 - c->t_asked), (unsigned long)c->ms_connect, (unsigned long)(t2 - t1));
    }
    c->t_lost = 0;
    c->t_ping = 0;
    c->subscribed = true;
    all_subscribed();
    return SMP_CONN_OK;
}

static void ping(conn_t *c, uint8_t *block)
{
    /* no authorisation, corrId, no entity, "PING" (network_task) */
    uint8_t t[1 + 1 + SMP_CORR_ID_LEN + 1 + 4] = { 0, SMP_CORR_ID_LEN };
    if (sg_entropy_fill(&t[2], SMP_CORR_ID_LEN) != SG_ENTROPY_OK) return;
    memcpy(&t[2 + SMP_CORR_ID_LEN + 1], "PING", 4);
    uint32_t idle = smp_tls_idle_ms(c->s.tls);
    if (smp_write_command_block(c->s.tls, block, t, sizeof(t)) != 0) return;    /* the read finds the loss */
    c->pings++;
    c->t_ping = now_ms();
    ESP_LOGI(TAG, "conn %d: PING sent (idle %lu ms)", c->no, (unsigned long)idle);
}

/* one turn of a connection that is up; false: it is lost */
static bool conn_turn(conn_t *c, uint8_t *block)
{
    int len = smp_read_block(c->s.tls, block, RX_READ_MS);
    if (len == -2 && smp_tls_unanswered_ms(c->s.tls) >= SMP_RX_DEAD_MS) {
        ESP_LOGW(TAG, "conn %d: no answer for %lu ms after a command", c->no,
                 (unsigned long)smp_tls_unanswered_ms(c->s.tls));
        return false;
    }
    if (len < 0 && len != -2) return false;
    if (len > 0) {
        got_t g;
        take_block(c, block + 2, len, c->s.version, &g);
        take_msg(c, block, &g);
        if (g.gone) {
            c->have_queue = false;
            return false;
        }
    }
    if (smp_ping_due(smp_tls_idle_ms(c->s.tls), smp_tasks_ping_idle())) ping(c, block);
    return true;
}

static void conn_task(void *arg)
{
    conn_t *c = arg;
    heap_line("task runs", c->no);
    uint8_t *block = heap_caps_malloc(SMP_BLOCK_SIZE, MALLOC_CAP_SPIRAM);
    uint32_t pause = 0, wait_from = now_ms(), wait = 0;
    while (block && !leaving(c)) {
        if (c->subscribed) {
            if (conn_turn(c, block)) continue;
            c->subscribed = false;
            c->t_lost = now_ms();
            ESP_LOGW(TAG, "conn %d: lost after %lu s", c->no, (unsigned long)((c->t_lost - c->t_up) / 1000));
            smp_server_disconnect(&c->s);
            wait = pause = 0;
            continue;
        }
        const conn_t *before = c->seq && c->no > 1 ? s_c[c->no - 2] : NULL;
        if ((before && !before->subscribed) || !sg_platform_network_up() || now_ms() - wait_from < wait ||
            !sg_core_transport_ready(NULL)) {
            vTaskDelay(pdMS_TO_TICKS(100));
            continue;
        }
        c->seq = false;                         /* the order counts for the first time only */
        int rc = conn_open(c, block);
        c->stack_free = uxTaskGetStackHighWaterMark(NULL);
        wait_from = now_ms();
        if (rc == SMP_CONN_OK) {
            wait = pause = 0;
        } else if (rc == SMP_CONN_ERR_NOT_READY || rc == SMP_CONN_ERR_CANCELLED) {
            wait = 1000;                        /* no failed attempt, as the main connection */
        } else {
            c->failed++;
            wait = pause = smp_retry_next_ms(pause, rc == SMP_CONN_ERR_VERSION);
        }
    }
    if (!block) ESP_LOGE(TAG, "conn %d: no memory", c->no);
    if (c->subscribed && !smp_tasks_stopping()) {
        got_t g;
        bool gone = queue_command(c, block, "DEL") == 0 && await(c, block, false, &g) == 0;
        if (gone) c->have_queue = false;
        ESP_LOGI(TAG, "conn %d: queue %s", c->no, gone ? "deleted" : "NOT deleted");
    }
    c->subscribed = false;
    smp_server_disconnect(&c->s);
    c->stack_free = uxTaskGetStackHighWaterMark(NULL);
    heap_caps_free(block);
    c->done = true;                             /* deleted by reap() */
    for (;;) vTaskSuspend(NULL);
}

/* The sender: a connection of its own, so nothing leaves on the receiving
 * ones before the message arrives; one message of random bytes into every
 * subscribed queue. */
static void sender_task(void *arg)
{
    (void)arg;
    uint8_t *block = heap_caps_malloc(SMP_BLOCK_SIZE, MALLOC_CAP_SPIRAM);
    smp_session_t s;
    memset(&s, 0, sizeof(s));
    uint32_t t0 = now_ms();
    int rc = block ? connect_to(RX_SLOT_SENDER, block, &s) : SMP_CONN_ERR_IO;
    ESP_LOGI(TAG, "sender: %s after %lu ms", smp_conn_strerror(rc), (unsigned long)(now_ms() - t0));
    for (int i = 0; rc == SMP_CONN_OK && i < RX_MAX && !smp_tasks_stopping(); i++) {
        conn_t *c = s_c[i];
        if (!c || !c->subscribed || !c->have_queue) continue;
        uint8_t corr[SMP_CORR_ID_LEN], body[RX_BODY_MAX];
        if (sg_entropy_fill(corr, sizeof(corr)) != SG_ENTROPY_OK) break;
        int n = smp_cmd_send_head(body, sizeof(body), corr, c->snd_id, c->snd_len, false);
        if (n < 0 || n + RX_MSG_BYTES > RX_BODY_MAX ||
            sg_entropy_fill(&body[n], RX_MSG_BYTES) != SG_ENTROPY_OK) break;
        c->t_sent = now_ms();
        got_t g;
        int len = command(&s, block, body, n + RX_MSG_BYTES, NULL) == 0
                      ? smp_read_block(s.tls, block, RX_ANSWER_MS) : -1;
        if (len > 0) take_block(NULL, block + 2, len, s.version, &g);
        if (len <= 0 || !g.ok) {
            c->t_sent = 0;
            ESP_LOGW(TAG, "sender: the message to conn %d was not taken (%d)", c->no, len);
            if (len <= 0) break;
        }
    }
    smp_server_disconnect(&s);
    heap_caps_free(block);
    ESP_LOGI(TAG, "sender: done");
    s_sender_done = true;
    for (;;) vTaskSuspend(NULL);
}

static BaseType_t task_new(TaskFunction_t fn, const char *name, void *arg, TaskHandle_t *out)
{
    /* as the network task: core, priority, stack */
    return xTaskCreatePinnedToCoreWithCaps(fn, name, NETWORK_TASK_STACK, arg, NETWORK_TASK_PRIO, out,
                                           CONFIG_SIMPLEGO_CORE_NET_TASK_CORE, MALLOC_CAP_SPIRAM);
}

static bool wait_flag(const volatile bool *f, uint32_t ms)
{
    uint32_t t0 = now_ms();
    while (!*f && now_ms() - t0 < ms) vTaskDelay(pdMS_TO_TICKS(20));
    return *f;
}

static bool reap(int i, uint32_t ms)
{
    conn_t *c = s_c[i];
    if (!c) return true;
    if (!wait_flag(&c->done, ms)) return false;
    vTaskDeleteWithCaps(c->task);
    s_c[i] = NULL;
    sodium_memzero(c, sizeof(*c));
    heap_caps_free(c);
    return true;
}

static bool reap_sender(uint32_t ms)
{
    if (!s_sender) return true;
    if (!wait_flag(&s_sender_done, ms)) return false;
    vTaskDeleteWithCaps(s_sender);
    s_sender = NULL;
    return true;
}

int sg_rxload_stop(void)
{
    uint32_t t0 = now_ms();
    while (s_ctl && now_ms() - t0 < 5000) vTaskDelay(pdMS_TO_TICKS(20));
    bool ok = !s_ctl && reap_sender(5000);
    int n = 0, left = 0;
    for (int i = RX_MAX - 1; ok && i >= 0; i--) {       /* from the top: a task looks at the one below */
        if (!s_c[i]) continue;
        ok = wait_flag(&s_c[i]->done, 5000);
        n++;
        left += s_c[i]->have_queue;
        ok = ok && reap(i, 0);
    }
    if (n) ESP_LOGI(TAG, "stopped with the core: %d connection(s) in %lu ms, %d queue(s) stay on the relay", n,
                    (unsigned long)(now_ms() - t0), left);
    if (!ok) ESP_LOGE(TAG, "a task did not stop");
    return ok ? 0 : -1;
}

static void set_count(int want, bool seq)
{
    int have = 0;
    for (int i = 0; i < RX_MAX; i++) have += s_c[i] != NULL;
    if (want < have) {
        while (!smp_tasks_stopping() && !reap_sender(1000)) { }     /* it reads s_c */
    }
    for (int i = want; i < RX_MAX; i++) {
        if (s_c[i]) s_c[i]->stop = true;
    }
    for (int i = RX_MAX - 1; i >= want; i--) {
        while (!smp_tasks_stopping() && !reap(i, 1000)) { }
        if (smp_tasks_stopping()) return;       /* sg_rxload_stop() goes on */
    }
    s_asked_n = (uint32_t)want;
    s_t_asked = want > have ? now_ms() : 0;
    for (int i = have; i < want; i++) {
        if (contacts_db.contacts[RX_SLOT_TOP - i].active) {
            ESP_LOGW(TAG, "slot %d holds a contact: not used", RX_SLOT_TOP - i);
            return;
        }
        heap_line("before the task", i + 1);
        conn_t *c = heap_caps_calloc(1, sizeof(*c), MALLOC_CAP_SPIRAM);
        if (!c) return;
        c->no = i + 1;
        c->seq = seq;
        c->t_asked = now_ms();
        s_c[i] = c;
        char name[16];
        snprintf(name, sizeof(name), "rxl%d", i + 1);
        if (task_new(conn_task, name, c, &c->task) != pdPASS) {
            ESP_LOGE(TAG, "conn %d: no task", i + 1);
            s_c[i] = NULL;
            heap_caps_free(c);
            return;
        }
    }
    if (want < have) heap_line("closed down to", want);
    ESP_LOGI(TAG, "%d further connection(s) asked for%s", want, seq ? ", one after the other" : "");
}

static void status(void)
{
    int n = 0;
    for (int i = 0; i < RX_MAX; i++) {
        const conn_t *c = s_c[i];
        if (!c) continue;
        n++;
        ESP_LOGI(TAG, "conn %d: %s, up %lu s, connect %lu ms, subscribed after %lu ms, messages %lu (last %lu ms), "
                 "PINGs %lu (answers %lu, last %lu ms), reconnects %lu, failed %lu, not subscribed %lu, queues made %lu, "
                 "stack never used %lu of %u", c->no, c->subscribed ? "subscribed" : "NOT connected",
                 c->subscribed ? (unsigned long)((now_ms() - c->t_up) / 1000) : 0, (unsigned long)c->ms_connect,
                 (unsigned long)c->ms_subscribed, (unsigned long)c->msgs, (unsigned long)c->ms_msg,
                 (unsigned long)c->pings, (unsigned long)c->pongs, (unsigned long)c->ms_pong,
                 (unsigned long)c->reconnects, (unsigned long)c->failed, (unsigned long)c->errs,
                 (unsigned long)c->queues, (unsigned long)c->stack_free, (unsigned)NETWORK_TASK_STACK);
    }
    int streams = 0, opens = 0;
    sg_core_transport_counts(&streams, &opens);
    ESP_LOGI(TAG, "status: %d further connection(s), main %s, its PINGs %lu, %d stream(s), %d open(s) running", n,
             smp_relay_get_state(NULL) == SMP_RELAY_ONLINE ? "online" : "NOT online",
             (unsigned long)smp_tasks_pings_sent(), streams, opens);
    heap_line("status", n);
}

static void store_writes(bool reset)
{
    sg_store_writes_t w;
    sg_store_test_writes(&w, reset);
    ESP_LOGI(TAG, "storewrites%s: %lu block(s) of %u B, %llu us in all, longest %lu us; waited for the card %llu us, "
             "longest %lu us", reset ? " (now cleared)" : "", (unsigned long)w.n, (unsigned)SG_STORE_BLOCK,
             (unsigned long long)w.us, (unsigned long)w.us_max, (unsigned long long)w.us_waited,
             (unsigned long)w.us_waited_max);
}

bool sg_rxload_line(const char *line)
{
    if (!line) return false;
    if (strcmp(line, "storewrites") == 0 || strcmp(line, "storewrites reset") == 0) {
        store_writes(line[11] != '\0');
        return true;
    }
    if (strncmp(line, "rxload ", 7) != 0) return false;
    const char *a = line + 7;
    bool seq = a[0] >= '0' && a[0] <= '0' + RX_MAX && strcmp(a + 1, " seq") == 0;
    bool num = a[0] >= '0' && a[0] <= '0' + RX_MAX && (a[1] == '\0' || seq);
    bool msg = strcmp(a, "msg") == 0;
    if (!num && !msg && strcmp(a, "status") != 0) return false;
    s_ctl = true;
    /* checked after s_ctl is set: a stop from here on waits for this line */
    if (smp_tasks_stopping() || !network_task_handle || !contacts_db.contacts) {
        ESP_LOGW(TAG, "no profile is open");
    } else if (num) {
        set_count(a[0] - '0', seq);
    } else if (msg) {
        if (!reap_sender(0)) ESP_LOGW(TAG, "the sender still runs");
        else {
            s_sender_done = false;
            if (task_new(sender_task, "rxl_send", NULL, &s_sender) != pdPASS) ESP_LOGE(TAG, "sender: no task");
        }
    } else {
        status();
    }
    s_ctl = false;
    return true;
}

#endif /* CONFIG_SIMPLEGO_TEST_RX_LOAD */
