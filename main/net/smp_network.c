/**
 * SimpleGo - smp_network.c
 * TLS/TCP networking for SMP protocol
 *
 * Copyright (c) 2025-2026 Sascha Dämgen, IT and More Systems
 * SPDX-License-Identifier: AGPL-3.0
 */

#include "smp_network.h"
#include "smp_types.h"
#include <string.h>
#include <sys/socket.h>
#include <netinet/tcp.h>
#include <netdb.h>
#include <errno.h>
#include <unistd.h>
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "esp_log.h"
#include "mbedtls/ssl.h"
#include "mbedtls/error.h"
#include "mbedtls/sha256.h"

static const char *TAG = "SMP_NET";

const int ciphersuites[] = {
    MBEDTLS_TLS1_3_CHACHA20_POLY1305_SHA256,
    MBEDTLS_TLS1_3_AES_256_GCM_SHA384,
    MBEDTLS_TLS1_3_AES_128_GCM_SHA256,
    0
};

// ============== TCP Helpers ==============

int smp_tcp_connect(const char *host, int port) {
    struct addrinfo hints = {0}, *res;
    hints.ai_family = AF_INET;
    hints.ai_socktype = SOCK_STREAM;
    
    char port_str[6];
    snprintf(port_str, sizeof(port_str), "%d", port);
    
    int err = getaddrinfo(host, port_str, &hints, &res);
    if (err != 0 || res == NULL) {
        ESP_LOGE(TAG, "DNS failed: %d", err);
        return -1;
    }
    
    int sock = socket(res->ai_family, res->ai_socktype, 0);
    if (sock < 0) {
        ESP_LOGE(TAG, "Socket failed");
        freeaddrinfo(res);
        return -1;
    }
    
    // TCP Keep-Alive (matches Haskell client: keepIdle=30, keepIntvl=15, keepCnt=4)
    int keepalive = 1;
    setsockopt(sock, SOL_SOCKET, SO_KEEPALIVE, &keepalive, sizeof(keepalive));
    int keepidle = 30;
    setsockopt(sock, IPPROTO_TCP, TCP_KEEPIDLE, &keepidle, sizeof(keepidle));
    int keepintvl = 15;
    setsockopt(sock, IPPROTO_TCP, TCP_KEEPINTVL, &keepintvl, sizeof(keepintvl));
    int keepcnt = 4;
    setsockopt(sock, IPPROTO_TCP, TCP_KEEPCNT, &keepcnt, sizeof(keepcnt));
    ESP_LOGI(TAG, "TCP Keep-Alive set: idle=%d, intvl=%d, cnt=%d", keepidle, keepintvl, keepcnt);

    struct timeval tv;
    tv.tv_sec = 15;
    tv.tv_usec = 0;
    setsockopt(sock, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));
    
    if (connect(sock, res->ai_addr, res->ai_addrlen) != 0) {
        ESP_LOGE(TAG, "Connect failed");
        close(sock);
        freeaddrinfo(res);
        return -1;
    }
    
    freeaddrinfo(res);
    ESP_LOGI(TAG, "TCP connected: sock %d to %s:%d", sock, host, port);
    return sock;
}

// ============== mbedTLS I/O ==============

int my_send_cb(void *ctx, const unsigned char *buf, size_t len) {
    int sock = *(int *)ctx;
    int ret = send(sock, buf, len, 0);
    if (ret < 0) {
        if (errno == EAGAIN || errno == EWOULDBLOCK) return MBEDTLS_ERR_SSL_WANT_WRITE;
        return -1;
    }
    return ret;
}

int my_recv_cb(void *ctx, unsigned char *buf, size_t len) {
    int sock = *(int *)ctx;
    int ret = recv(sock, buf, len, 0);
    if (ret > 0) {
        ESP_LOGI(TAG, "RECV: %d bytes on sock %d", ret, sock);
    }
    if (ret < 0) {
        if (errno == EAGAIN || errno == EWOULDBLOCK) return MBEDTLS_ERR_SSL_WANT_READ;
        ESP_LOGE(TAG, "RECV: error errno=%d on sock %d", errno, sock);
        return -1;
    }
    return ret;
}

// ============== SMP Block I/O ==============

static TickType_t get_tick_ms(void) {
    return xTaskGetTickCount() * portTICK_PERIOD_MS;
}

/* Once the first byte of a block has arrived, the rest must follow within
 * this time. A block cut short leaves the TLS stream out of sync, so it is
 * an error (-4) and the caller reconnects; it is never returned as data. */
#define SMP_BLOCK_COMPLETE_MS  15000

int read_exact(mbedtls_ssl_context *ssl, uint8_t *buf, size_t len, int timeout_ms) {
    size_t received = 0;
    TickType_t start = get_tick_ms();
    TickType_t first_byte = 0;
    
    while (received < len) {
        int ret = mbedtls_ssl_read(ssl, buf + received, len - received);
        
        if (ret > 0) {
            if (received == 0) first_byte = get_tick_ms();
            received += ret;
        } else if (ret == MBEDTLS_ERR_SSL_WANT_READ || ret == MBEDTLS_ERR_SSL_WANT_WRITE) {
            vTaskDelay(pdMS_TO_TICKS(10));
        } else if (ret == MBEDTLS_ERR_SSL_PEER_CLOSE_NOTIFY || ret == 0) {
            ESP_LOGW(TAG, "Connection closed");
            return -1;
        } else {
            ESP_LOGE(TAG, "Read error: -0x%04X", -ret);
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

int smp_read_block(mbedtls_ssl_context *ssl, uint8_t *block, int timeout_ms) {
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

int smp_write_handshake_block(mbedtls_ssl_context *ssl, uint8_t *block,
                               const uint8_t *content, size_t content_len) {
    if (content_len > SMP_BLOCK_SIZE - 2) return -1;
    
    memset(block, '#', SMP_BLOCK_SIZE);
    block[0] = (content_len >> 8) & 0xFF;
    block[1] = content_len & 0xFF;
    memcpy(block + 2, content, content_len);
    
    int written = 0;
    while (written < SMP_BLOCK_SIZE) {
        int ret = mbedtls_ssl_write(ssl, block + written, SMP_BLOCK_SIZE - written);
        if (ret > 0) {
            written += ret;
        } else if (ret == MBEDTLS_ERR_SSL_WANT_WRITE) {
            vTaskDelay(pdMS_TO_TICKS(10));
        } else {
            ESP_LOGE(TAG, "Write error: -0x%04X", -ret);
            return ret;
        }
    }
    return 0;
}

int smp_write_command_block(mbedtls_ssl_context *ssl, uint8_t *block,
                             const uint8_t *transmission, size_t trans_len) {
    memset(block, '#', SMP_BLOCK_SIZE);
    
    int pos = 0;
    
    // originalLength = 1 (txCount) + 2 (txLen) + trans_len
    uint16_t orig_len = 1 + 2 + trans_len;
    block[pos++] = (orig_len >> 8) & 0xFF;
    block[pos++] = orig_len & 0xFF;
    
    // transmissionCount = 1
    block[pos++] = 1;
    
    // transmissionLength
    block[pos++] = (trans_len >> 8) & 0xFF;
    block[pos++] = trans_len & 0xFF;
    
    // transmission data
    memcpy(&block[pos], transmission, trans_len);
    
    ESP_LOGD("SMP_NET", "BLOCK OUT content_len=%d, tx_len=%d",
             (block[0]<<8)|block[1], (int)trans_len);
    
    int written = 0;
    while (written < SMP_BLOCK_SIZE) {
        int want = SMP_BLOCK_SIZE - written;
        int ret = mbedtls_ssl_write(ssl, block + written, want);
        if (ret > 0) {
            ESP_LOGI("BLOCK_TX", "write %d/%d -> returned %d (total %d/%d)",
                     want, SMP_BLOCK_SIZE, ret, written + ret, SMP_BLOCK_SIZE);
            written += ret;
        } else if (ret == MBEDTLS_ERR_SSL_WANT_WRITE) {
            ESP_LOGW("BLOCK_TX", "WANT_WRITE at %d/%d", written, SMP_BLOCK_SIZE);
            vTaskDelay(pdMS_TO_TICKS(10));
        } else {
            ESP_LOGE(TAG, "Write error: -0x%04X at %d/%d", -ret, written, SMP_BLOCK_SIZE);
            return ret;
        }
    }
    return 0;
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
 * was used unchecked, so mbedtls_sha256() could read up to 64 KB past the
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
    if (mbedtls_sha256(certs + off, (size_t)clen, key_hash, 0) != 0) {
        memset(key_hash, 0, 32);
        return -1;
    }
    return 0;
}
