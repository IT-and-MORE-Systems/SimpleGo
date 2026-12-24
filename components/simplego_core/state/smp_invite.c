/**
 * SimpleGo - smp_invite.c
 * One-time invitations the device makes and short links it joins
 * (see smp_invite.h).
 *
 * Copyright (C) 2026 Sascha Dämgen, IT & MORE Systems
 * SPDX-License-Identifier: AGPL-3.0
 */

#include "smp_invite.h"

#include <stdio.h>
#include <string.h>

#include "esp_heap_caps.h"
#include "esp_log.h"
#include "sodium.h"

#include "reply_queue.h"
#include "smp_chat.h"
#include "smp_chat_rx.h"
#include "smp_cmd.h"
#include "smp_contact_hs.h"
#include "smp_contacts.h"
#include "smp_handshake.h"
#include "smp_home_relay.h"
#include "smp_peer.h"
#include "smp_ratchet.h"
#include "smp_short_link.h"
#include "smp_storage.h"
#include "smp_tasks.h"

static const char *TAG = "SMP_INVITE";

/* ============== The inviting party's keys ============== */

#define INV_MAGIC 0x49

typedef struct {
    uint8_t magic;
    x448_keypair_t key1;
    x448_keypair_t key2;
} inv_record_t;

static volatile int s_staged_slot = -1;

/* State kept in PSRAM, not in the scarce internal RAM: the keys of a new
 * invitation until the App Task saves them, and the link being joined.
 * Allocated once by invite_init(). */
typedef struct invite_mem invite_mem_t;
static invite_mem_t *s_mem;
static inv_record_t *staged(void);
#define s_staged (*staged())

static void inv_key(int slot, char *key, size_t len)
{
    snprintf(key, len, "inv_%02x", slot);
}

void invite_keys_stage(int slot, const e2e_params_t *keys)
{
    if (!s_mem) return;
    s_staged_slot = -1;
    s_staged.magic = INV_MAGIC;
    s_staged.key1 = keys->key1;
    s_staged.key2 = keys->key2;
    s_staged_slot = slot;
}

bool invite_keys_save(int slot, const e2e_params_t *keys)
{
    inv_record_t r = { .magic = INV_MAGIC, .key1 = keys->key1, .key2 = keys->key2 };
    char key[12];
    inv_key(slot, key, sizeof(key));
    bool ok = smp_storage_save_blob_sync(key, &r, sizeof(r)) == ESP_OK;
    sodium_memzero(&r, sizeof(r));
    if (!ok) ESP_LOGE(TAG, "inviter keys of contact [%d] not saved", slot);
    return ok;
}

void invite_keys_flush(void)
{
    int slot = s_staged_slot;
    if (slot < 0 || !s_mem) return;
    e2e_params_t k = { 0 };
    k.key1 = s_staged.key1;
    k.key2 = s_staged.key2;
    if (invite_keys_save(slot, &k) && s_staged_slot == slot) {
        s_staged_slot = -1;
        sodium_memzero(&s_staged, sizeof(s_staged));
    }
    sodium_memzero(&k, sizeof(k));
}

bool invite_keys_load(int slot, e2e_params_t *keys)
{
    memset(keys, 0, sizeof(*keys));
    if (s_mem && slot == s_staged_slot && s_staged.magic == INV_MAGIC) {
        keys->key1 = s_staged.key1;
        keys->key2 = s_staged.key2;
        return true;
    }
    inv_record_t r;
    size_t got = 0;
    char key[12];
    inv_key(slot, key, sizeof(key));
    bool ok = smp_storage_exists(key) &&
              smp_storage_load_blob(key, &r, sizeof(r), &got) == ESP_OK &&
              got == sizeof(r) && r.magic == INV_MAGIC;
    if (ok) {
        keys->key1 = r.key1;
        keys->key2 = r.key2;
    }
    sodium_memzero(&r, sizeof(r));
    return ok;
}

void invite_keys_delete(int slot)
{
    char key[12];
    if (s_mem && slot == s_staged_slot) {
        s_staged_slot = -1;
        sodium_memzero(&s_staged, sizeof(s_staged));
    }
    inv_key(slot, key, sizeof(key));
    smp_storage_delete(key);
}

/* ============== Inviting party: our confirmation ============== */

static bool send_inviter_confirmation(int idx, uint16_t agent_version)
{
    contact_t *c = &contacts_db.contacts[idx];
    if (!peer_connect(peer_queue_host(&pending_peer), pending_peer.port, pending_peer.key_hash, idx))
        return false;
    bool ok = peer_send_inviter_confirmation(c, idx, agent_version);
    peer_disconnect();
    if (ok) invite_keys_delete(idx);
    return ok;
}

bool invite_on_conn_info_reply(contact_t *contact, int idx, uint16_t agent_version,
                               const uint8_t *body, size_t body_len)
{
    (void)contact;
    if (body_len < 2 || body[0] != 'D' || body[1] == 0) {
        ESP_LOGW(TAG, "contact [%d]: confirmation without queue info", idx);
        return false;
    }
    /* NonEmpty SMPQueueInfo: we send to the first queue */
    smp_queue_info_t qi, first;
    memset(&first, 0, sizeof(first));
    size_t o = 2;
    for (uint8_t q = 0; q < body[1]; q++) {
        size_t used = 0;
        if (smp_cmd_parse_queue_info(body + o, body_len - o, &qi, &used) != 0) {
            ESP_LOGW(TAG, "contact [%d]: malformed queue info", idx);
            return false;
        }
        if (q == 0) first = qi;
        o += used;
    }
    if (first.mode != 'M') {
        ESP_LOGW(TAG, "contact [%d]: peer queue is not sender-securable: not supported", idx);
        return false;
    }

    /* the joining party's profile */
    if (o < body_len) chat_rx_conn_info(idx, body + o, body_len - o);

    memset(&pending_peer, 0, sizeof(pending_peer));
    peer_queue_set_hosts(&pending_peer, &first.hosts);
    pending_peer.port = first.port;
    memcpy(pending_peer.key_hash, first.key_hash, 32);
    memcpy(pending_peer.queue_id, first.snd_id, first.snd_id_len);
    pending_peer.queue_id_len = first.snd_id_len;
    memcpy(pending_peer.dh_public, first.dh_public, 32);
    pending_peer.has_dh = 1;
    pending_peer.valid = 1;
    pending_peer_snd_secure = true;
    pending_peer_agent_version = agent_version;
    peer_save_state((uint8_t)idx);
    contact_hs_set(idx, CONTACT_HS_CONF_RECEIVED, 0);

    smp_notify_ui_status("Sending confirmation...");
    if (send_inviter_confirmation(idx, agent_version)) return true;
    ESP_LOGW(TAG, "contact [%d]: our confirmation not sent, retried later", idx);
    return false;
}

bool invite_retry_confirmation(int idx)
{
    if (contact_hs_get(idx) != CONTACT_HS_CONF_RECEIVED || !peer_load_state((uint8_t)idx))
        return false;
    pending_peer_snd_secure = true;
    ratchet_set_active((uint8_t)idx);
    handshake_set_active((uint8_t)idx);
    /* The agreed version is not stored: current apps agree on our highest. */
    return send_inviter_confirmation(idx, SMP_AGENT_VERSION_MAX);
}

/* ============== Joining a short link ============== */

typedef struct {
    invite_join_stage_t stage;
    char     type;                  /* 'i' or 'a' */
    char     name[32];
    smp_hosts_t hosts;              /* the link's (and queue's) server */
    uint16_t port;
    uint8_t  key_hash[32];
    uint8_t  q_snd_id[SL_MAX_QUEUE_ID];
    uint8_t  q_snd_id_len;
    uint8_t  q_dh[32];
    uint8_t  e2e_key1[56];
    uint8_t  e2e_key2[56];
    uint16_t agent_version;
    uint8_t  auth_pub[32];          /* 'i': the key LKEY secured the queue with */
    uint8_t  auth_priv[64];
} join_t;

struct invite_mem {
    inv_record_t staged;
    join_t join;
};

static inv_record_t *staged(void) { return &s_mem->staged; }
#define s_join (s_mem->join)

bool invite_init(void)
{
    if (s_mem) return true;
    s_mem = heap_caps_calloc(1, sizeof(*s_mem), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (!s_mem) ESP_LOGE(TAG, "no memory for invitations and joins");
    return s_mem != NULL;
}

invite_join_stage_t invite_join_stage(void) { return s_mem ? s_join.stage : INVITE_JOIN_IDLE; }
char invite_join_type(void) { return s_mem && s_join.stage ? s_join.type : 0; }
const char *invite_join_name(void) { return s_mem && s_join.stage ? s_join.name : ""; }

void invite_join_set_creating(void)
{
    if (s_mem && s_join.stage == INVITE_JOIN_PREVIEW) s_join.stage = INVITE_JOIN_CREATING;
}

void invite_join_forget(void)
{
    if (s_mem) sodium_memzero(&s_join, sizeof(s_join));
}

static void set_err(char *err, size_t cap, const char *msg)
{
    if (err && cap) snprintf(err, cap, "%s", msg);
}

bool invite_link_fetch(const char *text, size_t len, char *name, size_t name_cap,
                       char *type, char *err, size_t err_cap)
{
    invite_join_forget();
    sl_link_t link;
    sl_err_t e = sl_parse(text, len, &link);
    if (e != SL_OK) {
        set_err(err, err_cap, sl_err_str(e));
        return false;
    }

    uint8_t *block = heap_caps_malloc(SMP_BLOCK_SIZE, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    uint8_t *work = heap_caps_malloc(SL_WORK_LEN, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    bool ok = false;
    if (!block || !work) {
        set_err(err, err_cap, "Out of memory");
        goto out;
    }

    const char *host = sl_use_host(&link);
    if (!host) {
        set_err(err, err_cap, "Only onion hosts: not supported");
        goto out;
    }
    smp_notify_ui_status("Fetching link...");
    if (!peer_connect(host, link.port, link.key_hash, -1)) {   /* LGET: no contact yet */
        set_err(err, err_cap, "Relay of the link not reachable");
        goto out;
    }

    /* 'i': LKEY with a new sender key (it secures the queue, as the apps
     * do when they open a one-time link); 'a': LGET */
    if (link.type == 'i') crypto_sign_keypair(s_join.auth_pub, s_join.auth_priv);
    smp_lnk_t lnk;
    int rc = peer_link_data(block, link.link_id, SL_LINK_ID_LEN,
                            link.type == 'i' ? s_join.auth_pub : NULL,
                            link.type == 'i' ? s_join.auth_priv : NULL, &lnk);
    if (rc != 0) {
        peer_disconnect();
        set_err(err, err_cap, rc == -3 ? "Link already used or deleted"
                                       : rc == -2 ? "Link refused by its relay"
                                                  : "No answer from the relay");
        goto out;
    }

    sl_data_t d;
    e = sl_decrypt(&link, lnk.snd_id, lnk.snd_id_len, lnk.enc_fixed, lnk.enc_fixed_len,
                   lnk.enc_user, lnk.enc_user_len, work, SL_WORK_LEN, &d);
    peer_disconnect();
    if (e != SL_OK) {
        ESP_LOGW(TAG, "link data refused: %s (check %d, data %u and %u bytes)", sl_err_str(e),
                 (int)e, (unsigned)lnk.enc_fixed_len, (unsigned)lnk.enc_user_len);
        set_err(err, err_cap, sl_err_str(e));
        goto out;
    }

    /* versions: agent 6..8, e2e 3, our queue modes */
    uint16_t av = d.agent_max < SMP_AGENT_VERSION_MAX ? d.agent_max : SMP_AGENT_VERSION_MAX;
    if (av < SMP_AGENT_VERSION_MIN || av < d.agent_min) {
        set_err(err, err_cap, "App too old for this device");
        goto out;
    }
    if (link.type == 'i') {
        if (d.e2e_min > 3 || d.e2e_max < 3) {
            set_err(err, err_cap, "Encryption version not supported");
            goto out;
        }
        if (d.q_mode != 'M') {
            set_err(err, err_cap, "Invitation queue not supported");
            goto out;
        }
    } else if (!d.direct) {
        set_err(err, err_cap, "Address needs a relay: not supported");
        goto out;
    }

    char nm[32];
    if (smp_chat_link_profile_name(d.user_data, d.user_data_len, nm, sizeof(nm)) <= 0)
        snprintf(nm, sizeof(nm), "%s", link.type == 'i' ? "Contact" : "Address");

    s_join.type = link.type;
    snprintf(s_join.name, sizeof(s_join.name), "%s", nm);
    memset(&s_join.hosts, 0, sizeof(s_join.hosts));
    for (int i = 0; i < link.n_hosts; i++)
        smp_hosts_add(&s_join.hosts, link.hosts[i], strlen(link.hosts[i]));
    s_join.port = link.port;
    memcpy(s_join.key_hash, link.key_hash, 32);
    memcpy(s_join.q_snd_id, d.q_snd_id, d.q_snd_id_len);
    s_join.q_snd_id_len = d.q_snd_id_len;
    memcpy(s_join.q_dh, d.q_dh_public, 32);
    memcpy(s_join.e2e_key1, d.e2e_key1, 56);
    memcpy(s_join.e2e_key2, d.e2e_key2, 56);
    s_join.agent_version = av;
    s_join.stage = INVITE_JOIN_PREVIEW;
    if (name && name_cap) snprintf(name, name_cap, "%s", nm);
    if (type) *type = link.type;
    const char *kind = link.type == 'i' ? "one-time invitation" : "contact address";
    ESP_LOGI(TAG, "link data verified (%s)", kind);
    ok = true;

out:
    if (!ok) invite_join_forget();
    sodium_memzero(&link, sizeof(link));
    if (work) {
        sodium_memzero(work, SL_WORK_LEN);
        heap_caps_free(work);
    }
    if (block) {
        sodium_memzero(block, SMP_BLOCK_SIZE);
        heap_caps_free(block);
    }
    return ok;
}

/* 'i': our confirmation to the inviting party's queue */
static bool join_invitation(int slot, char *err, size_t err_cap)
{
    reply_queue_t *rq = reply_queue_get(slot);
    if (!rq || !rq->valid) {
        set_err(err, err_cap, "Our queue was not created");
        return false;
    }
    /* we send with the key LKEY secured the queue with */
    memcpy(rq->peer_auth_public, s_join.auth_pub, 32);
    memcpy(rq->peer_auth_private, s_join.auth_priv, 64);
    rq->has_peer_auth = true;
    reply_queue_save(slot);

    memset(&pending_peer, 0, sizeof(pending_peer));
    peer_queue_set_hosts(&pending_peer, &s_join.hosts);
    pending_peer.port = s_join.port;
    memcpy(pending_peer.key_hash, s_join.key_hash, 32);
    memcpy(pending_peer.queue_id, s_join.q_snd_id, s_join.q_snd_id_len);
    pending_peer.queue_id_len = s_join.q_snd_id_len;
    memcpy(pending_peer.dh_public, s_join.q_dh, 32);
    pending_peer.has_dh = 1;
    memcpy(pending_peer.e2e_key1, s_join.e2e_key1, 56);
    memcpy(pending_peer.e2e_key2, s_join.e2e_key2, 56);
    pending_peer.has_e2e = 1;
    pending_peer.valid = 1;
    pending_peer_snd_secure = true;
    pending_peer_agent_version = s_join.agent_version;

    if (!peer_connect(peer_queue_host(&pending_peer), pending_peer.port, pending_peer.key_hash, slot)) {
        set_err(err, err_cap, "Relay of the link not reachable");
        return false;
    }
    pending_peer_secured = true;
    bool fast = false;
    bool ok = send_agent_confirmation(&contacts_db.contacts[slot], slot, &fast);
    pending_peer_secured = false;
    peer_disconnect();
    if (!ok) {
        set_err(err, err_cap, peer_confirmation_refused() ? "Link already used or deleted"
                                                          : "Confirmation not sent");
        return false;
    }
    contact_hs_set(slot, CONTACT_HS_CONF_SENT, CONTACT_HS_FAST_SENT);
    return true;
}

/* 'a': a contact request with a one-time invitation of our reply queue */
static bool join_address(int slot, char *err, size_t err_cap)
{
    reply_queue_t *rq = reply_queue_get(slot);
    if (!rq || !rq->valid || !(contact_hs_flags(slot) & CONTACT_HS_RQ_SND_SECURE)) {
        set_err(err, err_cap, "Our queue was not created");
        return false;
    }
    e2e_params_t *keys = heap_caps_calloc(1, sizeof(*keys), MALLOC_CAP_8BIT);
    char *uri = heap_caps_malloc(1024, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    uint8_t *env = heap_caps_malloc(1600, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    bool ok = false;
    if (!keys || !uri || !env) {
        set_err(err, err_cap, "Out of memory");
        goto out;
    }
    if (!e2e_generate_params(keys) || !invite_keys_save(slot, keys)) {
        set_err(err, err_cap, "Keys not created");
        goto out;
    }
    contact_hs_set(slot, CONTACT_HS_WAIT_INVITATION, CONTACT_HS_INVITER);

    int ul = sl_format_invitation_uri(home_relay.host, reply_queue_second_host(slot),
                                      home_relay.port, home_relay.key_hash, 32,
                                      rq->snd_id, (size_t)rq->snd_id_len, rq->e2e_public,
                                      keys->key1.public_key, keys->key2.public_key,
                                      uri, 1024);
    char display_name[32], conn_info[320];
    storage_get_display_name(display_name, sizeof(display_name));
    int cl = smp_chat_conn_info_json(conn_info, sizeof(conn_info), display_name);
    if (ul < 0 || cl < 0 || 3 + 2 + ul + cl > 1600) {
        set_err(err, err_cap, "Request does not fit");
        goto out;
    }

    /* AgentInvitation: agentVersion 'I' Large(connReq) connInfo */
    size_t n = 0;
    env[n++] = (uint8_t)(s_join.agent_version >> 8);
    env[n++] = (uint8_t)s_join.agent_version;
    env[n++] = 'I';
    env[n++] = (uint8_t)(ul >> 8);
    env[n++] = (uint8_t)ul;
    memcpy(env + n, uri, (size_t)ul);
    n += (size_t)ul;
    memcpy(env + n, conn_info, (size_t)cl);
    n += (size_t)cl;

    if (!peer_connect(smp_hosts_use(&s_join.hosts), s_join.port, s_join.key_hash, slot)) {
        set_err(err, err_cap, "Relay of the address not reachable");
        goto out;
    }
    ok = peer_send_invitation(s_join.q_snd_id, s_join.q_snd_id_len, s_join.q_dh, env, n);
    peer_disconnect();
    if (!ok) set_err(err, err_cap, "Contact request not sent");

out:
    if (!ok) invite_keys_delete(slot);
    if (keys) {
        sodium_memzero(keys, sizeof(*keys));
        free(keys);
    }
    if (uri) heap_caps_free(uri);
    if (env) heap_caps_free(env);
    return ok;
}

bool invite_join_continue(int slot, char *err, size_t err_cap)
{
    if (s_join.stage != INVITE_JOIN_CREATING || slot < 0 || slot >= MAX_CONTACTS ||
        !contacts_db.contacts[slot].active) {
        set_err(err, err_cap, "No link to join");
        invite_join_forget();
        return false;
    }
    ratchet_set_active((uint8_t)slot);
    handshake_set_active((uint8_t)slot);
    bool ok = s_join.type == 'i' ? join_invitation(slot, err, err_cap)
                                 : join_address(slot, err, err_cap);
    invite_join_forget();
    return ok;
}
