/**
 * SimpleGo - smp_network.c
 * SMP relay connections: a transport stream (sg_transport.h), TLS 1.3 in
 * it, the SMP transport handshake, block I/O
 *
 * Copyright (C) 2026 Sascha Dämgen, IT & MORE Systems
 * SPDX-License-Identifier: AGPL-3.0
 */

#include "smp_network.h"
#include "smp_types.h"
#include "smp_cmd.h"
#include "smp_presets.h"
#include "sg_transport_core.h"
#include <string.h>
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "esp_log.h"
#include "sg_crypto.h"
#include "sodium.h"

static const char *TAG = "SMP_NET";

// ============== SMP Block I/O ==============

static TickType_t get_tick_ms(void) {
    return xTaskGetTickCount() * portTICK_PERIOD_MS;
}

/* Once the first byte of a block has arrived, the rest must follow within
 * this time. A block cut short leaves the TLS stream out of sync, so it is
 * an error (-4) and the caller reconnects; it is never returned as data. */
#define SMP_BLOCK_COMPLETE_MS  15000

int read_exact(smp_tls_t *ssl, uint8_t *buf, size_t len, int timeout_ms) {
    size_t received = 0;
    TickType_t start = get_tick_ms();
    TickType_t first_byte = 0;
    
    if (!ssl) return -1;
    while (received < len) {
        int ret = smp_tls_read(ssl, buf + received, len - received);
        
        if (ret > 0) {
            if (received == 0) first_byte = get_tick_ms();
            received += ret;
        } else if (ret == SMP_TLS_WANT_IO) {
            vTaskDelay(pdMS_TO_TICKS(10));
        } else if (ret == SMP_TLS_CLOSED) {
            ESP_LOGW(TAG, "Connection closed");
            return -1;
        } else {
            ESP_LOGE(TAG, "Read error: %d", ret);
            return -1;
        }
        
        if (received >= len) break;
        TickType_t now = get_tick_ms();
        if (received == 0) {
            if ((now - start) > (TickType_t)timeout_ms) {
                return -2;  // Timeout (don't log, too frequent)
            }
        } else if ((now - first_byte) > (TickType_t)SMP_BLOCK_COMPLETE_MS) {
            ESP_LOGE(TAG, "read_exact: incomplete block %d/%d bytes, stream out of sync",
                     (int)received, (int)len);
            return -4;
        }
    }
    return (int)received;
}

int smp_read_block(smp_tls_t *ssl, uint8_t *block, int timeout_ms) {
    int ret = read_exact(ssl, block, SMP_BLOCK_SIZE, timeout_ms);
    if (ret < 0) return ret;
    if (ret != SMP_BLOCK_SIZE) return -4;   // never parse a partial block
    
    uint16_t content_len = (block[0] << 8) | block[1];
    if (content_len > SMP_BLOCK_SIZE - 2) {
        ESP_LOGE(TAG, "Invalid content length: %d", content_len);
        return -3;
    }
    return content_len;
}

int smp_response_command(const uint8_t *content, int content_len,
                         const uint8_t **cmd, int *cmd_len) {
    if (!content || content_len < 3 || !cmd || !cmd_len) return -1;
    if (content[0] < 1) return -1;
    int trans_len = (content[1] << 8) | content[2];
    if (trans_len > content_len - 3) return -1;
    const uint8_t *t = content + 3;
    int p = 0;
    for (int f = 0; f < 3; f++) {          // auth, corrId, entityId
        if (p >= trans_len) return -1;
        int flen = t[p++];
        if (flen > trans_len - p) return -1;
        p += flen;
    }
    *cmd = t + p;
    *cmd_len = trans_len - p;
    return 0;
}

bool smp_response_is_ok(const uint8_t *content, int content_len) {
    const uint8_t *cmd;
    int cmd_len;
    if (smp_response_command(content, content_len, &cmd, &cmd_len) != 0) return false;
    return smp_cmd_is_ok(cmd, cmd_len);
}

static int write_block(smp_tls_t *ssl, const uint8_t *block) {
    if (!ssl) return -1;
    int written = 0;
    while (written < SMP_BLOCK_SIZE) {
        int ret = smp_tls_write(ssl, block + written, SMP_BLOCK_SIZE - written);
        if (ret > 0) {
            written += ret;
        } else if (ret == SMP_TLS_WANT_IO) {
            vTaskDelay(pdMS_TO_TICKS(10));
        } else {
            ESP_LOGE(TAG, "Write error: %d at %d/%d", ret, written, SMP_BLOCK_SIZE);
            return ret < 0 ? ret : -1;
        }
    }
    return 0;
}

int smp_write_handshake_block(smp_tls_t *ssl, uint8_t *block,
                               const uint8_t *content, size_t content_len) {
    if (content_len > SMP_BLOCK_SIZE - 2) return -1;
    
    memset(block, '#', SMP_BLOCK_SIZE);
    block[0] = (content_len >> 8) & 0xFF;
    block[1] = content_len & 0xFF;
    memcpy(block + 2, content, content_len);
    
    return write_block(ssl, block);
}

int smp_write_command_block(smp_tls_t *ssl, uint8_t *block,
                             const uint8_t *transmission, size_t trans_len) {
    if (!transmission || trans_len > SMP_BLOCK_SIZE - 6) {
        ESP_LOGE(TAG, "Transmission does not fit a block: %d bytes", (int)trans_len);
        return -1;
    }
    memset(block, '#', SMP_BLOCK_SIZE);

    /* [contentLen:2][count=1][txLen:2][transmission], the transmission in
     * the wire form of this connection's version (service signature from
     * v16, smp_cmd.c). */
    int wire_len = smp_cmd_wire_transmission(block + 5, SMP_BLOCK_SIZE - 5,
                                             transmission, trans_len,
                                             smp_tls_smp_version(ssl));
    if (wire_len < 0) {
        ESP_LOGE(TAG, "Transmission malformed or too large: %d bytes", (int)trans_len);
        return -1;
    }
    uint16_t orig_len = (uint16_t)(1 + 2 + wire_len);
    block[0] = (orig_len >> 8) & 0xFF;
    block[1] = orig_len & 0xFF;
    block[2] = 1;
    block[3] = (wire_len >> 8) & 0xFF;
    block[4] = wire_len & 0xFF;

    ESP_LOGD(TAG, "BLOCK OUT content_len=%d, tx_len=%d", (int)orig_len, wire_len);

    int rc = write_block(ssl, block);
    if (rc == 0) smp_tls_note_command(ssl);   /* an answer is due (smp_rx_watch.h) */
    return rc;
}

int smp_write_built_block(smp_tls_t *ssl, uint8_t *block)
{
    if (!block) return -1;
    int content_len = (block[0] << 8) | block[1];
    if (content_len < 1 || content_len > SMP_BLOCK_SIZE - 2 || block[2] < 1) return -1;
    ESP_LOGD(TAG, "BLOCK OUT content_len=%d, %d transmission(s)", content_len, block[2]);
    int rc = write_block(ssl, block);
    if (rc == 0) smp_tls_note_command(ssl);   /* answers are due (smp_rx_watch.h) */
    return rc;
}

// ============== Certificate Parsing ==============

/* Find the next DER SEQUENCE with a 2-byte length (30 82 LL LL) at or
 * after start. Returns 0 and its offset and total length, -1 if there is
 * none, -2 if it would run past len. */
static int find_der_sequence(const uint8_t *data, int start, int len,
                             int *off, int *seq_len) {
    for (int i = start; i >= 0 && i + 4 <= len; i++) {
        if (data[i] == 0x30 && data[i + 1] == 0x82) {
            int l = ((data[i + 2] << 8) | data[i + 3]) + 4;
            if (l > len - i) return -2;
            *off = i;
            *seq_len = l;
            return 0;
        }
    }
    return -1;
}

/* Phone 02a: every length is checked against len, outputs are always
 * set, and a truncated certificate is an error. Before, the DER length
 * was used unchecked, so the SHA-256 could read up to 64 KB past the
 * received data, and cert1_len stayed uninitialised when no certificate
 * was found while the callers hashed it anyway. */
int parse_cert_chain(const uint8_t *data, int len,
                     int *cert1_off, int *cert1_len,
                     int *cert2_off, int *cert2_len) {
    *cert1_off = -1;
    *cert1_len = 0;
    *cert2_off = -1;
    *cert2_len = 0;
    if (!data || len < 4) return -1;

    // First certificate (0x30 0x82 = ASN.1 SEQUENCE)
    if (find_der_sequence(data, 0, len, cert1_off, cert1_len) != 0) {
        *cert1_off = -1;
        *cert1_len = 0;
        return -1;
    }

    // Second certificate (CA cert for keyHash), optional
    int r = find_der_sequence(data, *cert1_off + *cert1_len, len, cert2_off, cert2_len);
    if (r == -2) {
        *cert2_off = -1;
        *cert2_len = 0;
        return -1;      // present but truncated
    }
    if (r != 0) {
        *cert2_off = -1;
        *cert2_len = 0;
    }
    return 0;
}

int smp_server_key_hash(const uint8_t *hello, int hello_len, uint8_t key_hash[32]) {
    memset(key_hash, 0, 32);
    if (!hello || hello_len < SMP_HELLO_CERTS_START + 4 || hello_len > SMP_BLOCK_SIZE - 2) {
        ESP_LOGE(TAG, "ServerHello: bad length %d", hello_len);
        return -1;
    }

    const uint8_t *certs = hello + SMP_HELLO_CERTS_START;
    int certs_len = hello_len - SMP_HELLO_CERTS_START;
    int c1_off, c1_len, c2_off, c2_len;
    if (parse_cert_chain(certs, certs_len, &c1_off, &c1_len, &c2_off, &c2_len) != 0) {
        ESP_LOGE(TAG, "ServerHello: no complete certificate");
        return -1;
    }

    // keyHash = SHA-256 of the CA (second) certificate, else the only one
    int off = (c2_off >= 0) ? c2_off : c1_off;
    int clen = (c2_off >= 0) ? c2_len : c1_len;
    if (sg_sha256(certs + off, (size_t)clen, key_hash) != 0) {
        memset(key_hash, 0, 32);
        return -1;
    }
    return 0;
}

// ============== SMP relay connection ==============

const char *smp_conn_strerror(int err) {
    switch (err) {
    case SMP_CONN_OK:             return "ok";
    case SMP_CONN_ERR_ARG:        return "invalid arguments";
    case SMP_CONN_ERR_NO_KEYHASH: return "no key hash for this relay";
    case SMP_CONN_ERR_TCP:        return "TCP connect failed";
    case SMP_CONN_ERR_TLS:        return "TLS failed or relay not authenticated";
    case SMP_CONN_ERR_HELLO:      return "no valid server hello";
    case SMP_CONN_ERR_SESSION:    return "session not bound to this TLS connection";
    case SMP_CONN_ERR_IDENTITY:   return "server hello names another relay";
    case SMP_CONN_ERR_VERSION:    return "relay SMP version not supported";
    case SMP_CONN_ERR_IO:         return "connection lost";
    case SMP_CONN_ERR_NOT_READY:  return "transport not ready";
    case SMP_CONN_ERR_CANCELLED:  return "open cancelled by a transport mode change";
    case SMP_CONN_ERR_UNREACHABLE: return "relay not reachable with this transport";
    }
    return "unknown error";
}

const char *smp_conn_ui_text(int err) {
    switch (err) {
    case SMP_CONN_OK:             return "Connected";
    case SMP_CONN_ERR_VERSION:    return "Relay SMP version not supported";
    case SMP_CONN_ERR_NO_KEYHASH:
    case SMP_CONN_ERR_TLS:
    case SMP_CONN_ERR_SESSION:
    case SMP_CONN_ERR_IDENTITY:   return "Relay not authenticated";
    case SMP_CONN_ERR_TCP:
    case SMP_CONN_ERR_UNREACHABLE: return "Relay unreachable";
    case SMP_CONN_ERR_NOT_READY:  return "Tor not ready";
    case SMP_CONN_ERR_CANCELLED:  return "Connection cancelled";
    }
    return "Relay connection failed";
}

void smp_server_disconnect(smp_session_t *s) {
    if (!s) return;
    smp_tls_close(s->tls);
    sodium_memzero(s, sizeof(*s));
}

/* A stream result of open() as a connection result. The name could not be
 * resolved, the relay refused or did not answer: "TCP" as before. */
static int conn_result_of(int stream_rc)
{
    switch (stream_rc) {
    case SG_STREAM_NOT_READY:       return SMP_CONN_ERR_NOT_READY;
    case SG_STREAM_CANCELLED:       return SMP_CONN_ERR_CANCELLED;
    case SG_STREAM_ERR_UNREACHABLE: return SMP_CONN_ERR_UNREACHABLE;
    case SG_STREAM_ERR_ARG:         return SMP_CONN_ERR_ARG;
    default:                        return SMP_CONN_ERR_TCP;
    }
}

sg_probe_result_t simplego_core_probe_relay(const char *host, uint16_t port,
                                            const uint8_t key_hash[32], uint32_t timeout_ms)
{
    if (!host || !host[0] || timeout_ms > SG_STREAM_TIMEOUT_MAX_MS) return SG_PROBE_UNREACHABLE;
    host = smp_relay_host(host, NULL, key_hash, smp_onion_allowed());
    if (!host) return SG_PROBE_UNREACHABLE;
    const sg_transport_t *net = sg_core_net();
    sg_stream_opts_t opts;
    sg_core_isolation(&opts.isolation, key_hash, SG_PURPOSE_PROBE, -1);
    opts.connect_timeout_ms = timeout_ms;
    sg_stream_t *s = NULL;
    int rc = net->open(host, port ? port : 5223, &opts, &s);
    if (rc == SG_STREAM_OK) {
        net->close(s);
        return SG_PROBE_REACHABLE;
    }
    return rc == SG_STREAM_NOT_READY ? SG_PROBE_NOT_READY : SG_PROBE_UNREACHABLE;
}

int smp_server_connect(const char *host, int port, const uint8_t key_hash[32],
                       sg_stream_purpose_t purpose, int peer_slot,
                       uint8_t *block, smp_session_t *out) {
    if (!out) return SMP_CONN_ERR_ARG;
    memset(out, 0, sizeof(*out));
    if (!host || !host[0] || port <= 0 || port > 65535 || !block) return SMP_CONN_ERR_ARG;
    /* Every connection goes through the one host choice (smp_presets.h).
     * The caller chose among the hosts of an address; here the relay's key
     * hash adds the onion host the preset list knows. An onion name is never
     * dialled in DIRECT, the public name of a relay with a known onion host
     * never in TOR_STRICT, and a failed connection is not tried under
     * another name. */
    host = smp_relay_host(host, NULL, key_hash, smp_onion_allowed());
    if (!host) {
        ESP_LOGW(TAG, "Relay: onion host, not reachable in this transport mode");
        return SMP_CONN_ERR_UNREACHABLE;
    }
    if (!key_hash || sodium_is_zero(key_hash, 32)) {
        ESP_LOGE(TAG, "Refusing relay: no key hash for it");
        return SMP_CONN_ERR_NO_KEYHASH;
    }

    /* The host goes unresolved to the transport of the current mode; the
     * isolation tuple: the relay's keyHash, why, and for a contact's relay
     * the slot and its generation. */
    const sg_transport_t *net = sg_core_net();
    sg_stream_opts_t opts;
    sg_core_isolation(&opts.isolation, key_hash, purpose, peer_slot);
    opts.connect_timeout_ms = SMP_CONNECT_TIMEOUT_MS;
    sg_stream_t *stream = NULL;
    int orc = net->open(host, (uint16_t)port, &opts, &stream);
    if (orc != SG_STREAM_OK) {
        int err = conn_result_of(orc);
        if (err == SMP_CONN_ERR_NOT_READY || err == SMP_CONN_ERR_CANCELLED) {
            ESP_LOGW(TAG, "Relay: %s", smp_conn_strerror(err));
        } else {
            ESP_LOGE(TAG, "Relay: connect failed (transport %d)", orc);
        }
        return err;
    }

    smp_tls_reason_t why = SMP_TLS_REASON_NONE;
    int rc = smp_tls_open(net, stream, host, key_hash, SMP_TLS_IO_TIMEOUT_MS,
                          &out->tls, &why);                 // closes the stream on error
    if (rc != SMP_TLS_OK) {
        ESP_LOGE(TAG, "Relay refused: TLS error %d (%s)", rc,
                 why != SMP_TLS_REASON_NONE ? smp_tls_reason_str(why) : "handshake");
        out->tls = NULL;
        return SMP_CONN_ERR_TLS;
    }

    int err = SMP_CONN_ERR_HELLO;
    int content_len = smp_read_block(out->tls, block, 30000);
    if (content_len < SMP_HELLO_CERTS_START) {
        ESP_LOGE(TAG, "Relay: no server hello (%d)", content_len);
        err = (content_len < 0 && content_len != -2) ? SMP_CONN_ERR_IO : SMP_CONN_ERR_HELLO;
        goto fail;
    }

    const uint8_t *hello = block + 2;
    out->server_min = (uint16_t)((hello[0] << 8) | hello[1]);
    out->server_max = (uint16_t)((hello[2] << 8) | hello[3]);
    if (hello[4] != 32 || out->server_min > out->server_max) {
        ESP_LOGE(TAG, "Relay: malformed server hello");
        goto fail;
    }

    /* sessionId must be tls-unique of this connection (simplexmq checks
     * the same, TEBadSession): binds the SMP session to the TLS channel
     * whose server was authenticated above. */
    uint8_t binding[SMP_TLS_BINDING_LEN];
    if (smp_tls_binding(out->tls, binding) != SMP_TLS_OK ||
        sodium_memcmp(binding, &hello[5], 32) != 0) {
        sodium_memzero(binding, sizeof(binding));
        ESP_LOGE(TAG, "Relay refused: sessionId is not this TLS connection's channel binding");
        err = SMP_CONN_ERR_SESSION;
        goto fail;
    }
    sodium_memzero(binding, sizeof(binding));
    memcpy(out->session_id, &hello[5], 32);

    /* The hello repeats the certificate chain; its CA must be the one TLS
     * authenticated. */
    uint8_t hello_hash[32];
    if (smp_server_key_hash(hello, content_len, hello_hash) != 0 ||
        sodium_memcmp(hello_hash, key_hash, 32) != 0) {
        ESP_LOGE(TAG, "Relay refused: server hello certificate is not the pinned CA");
        err = SMP_CONN_ERR_IDENTITY;
        goto fail;
    }

    /* Highest common version, or a clear refusal: a relay closes the
     * connection silently when the client hello names a version outside
     * its range. */
    uint16_t lo = out->server_min > SMP_CLIENT_VERSION_MIN ? out->server_min : SMP_CLIENT_VERSION_MIN;
    uint16_t hi = out->server_max < SMP_CLIENT_VERSION_MAX ? out->server_max : SMP_CLIENT_VERSION_MAX;
    if (lo > hi) {
        ESP_LOGE(TAG, "Relay speaks SMP %u-%u, this device only %u-%u: not connecting",
                 out->server_min, out->server_max,
                 SMP_CLIENT_VERSION_MIN, SMP_CLIENT_VERSION_MAX);
        err = SMP_CONN_ERR_VERSION;
        goto fail;
    }
    out->version = hi;
    smp_tls_set_smp_version(out->tls, out->version);

    /* Client hello: version, keyHash, proxyServer 'F', from v16
     * clientService '0' (smp_cmd.c). Anything the server hello carries
     * after the certificate chain (server information from v21 relays)
     * is not read. */
    uint8_t client_hello[40];
    int hello_len = smp_cmd_client_hello(client_hello, sizeof(client_hello),
                                         out->version, key_hash);
    if (hello_len < 0 ||
        smp_write_handshake_block(out->tls, block, client_hello, (size_t)hello_len) != 0) {
        ESP_LOGE(TAG, "Relay: client hello not sent");
        err = SMP_CONN_ERR_IO;
        goto fail;
    }

    ESP_LOGI(TAG, "Relay: authenticated, SMP v%u (relay %u-%u), client hello sent",
             out->version, out->server_min, out->server_max);
    return SMP_CONN_OK;

fail:
    smp_server_disconnect(out);
    return err;
}
