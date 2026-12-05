/* Host test client for components/simplego_core/net/smp_tls.c (Windows, MinGW; see build.sh): connect to an SMP relay (or the
 * MITM proxy), authenticate it against keyHash, read the server hello and
 * compare its sessionId with tls-unique. Exit 0 = accepted and bound,
 * 1 = refused or unbound, 2 = usage. */
#include <winsock2.h>
#include <ws2tcpip.h>
#include <stdio.h>
#include <string.h>
#include <stdlib.h>
#include "smp_tls.h"

static int b64url_dec(const char *in, uint8_t *out) {
    int v = 0, bits = 0, n = 0;
    for (; *in && *in != '='; in++) {
        int c = *in, d;
        if (c >= 'A' && c <= 'Z') d = c - 'A'; else if (c >= 'a' && c <= 'z') d = c - 'a' + 26;
        else if (c >= '0' && c <= '9') d = c - '0' + 52; else if (c == '-' || c == '+') d = 62;
        else if (c == '_' || c == '/') d = 63; else return -1;
        v = (v << 6) | d; bits += 6;
        if (bits >= 8) { bits -= 8; if (n >= 64) return -1; out[n++] = (v >> bits) & 0xff; }
    }
    return n;
}

int main(int argc, char **argv) {
    if (argc < 4) { printf("usage: spike host port keyhash_b64url [flip]\n"); return 2; }
    WSADATA w; WSAStartup(MAKEWORD(2,2), &w);
    uint8_t kh[64]; int khl = b64url_dec(argv[3], kh);
    if (khl != 32) { printf("bad keyhash\n"); return 2; }
    if (argc > 4) kh[0] ^= 0x01;   /* wrong keyHash test */
    struct addrinfo hints = {0}, *res; hints.ai_family = AF_INET; hints.ai_socktype = SOCK_STREAM;
    if (getaddrinfo(argv[1], argv[2], &hints, &res)) { printf("dns\n"); return 1; }
    SOCKET s = socket(AF_INET, SOCK_STREAM, 0);
    if (connect(s, res->ai_addr, (int)res->ai_addrlen)) { printf("connect\n"); return 1; }
    DWORD to = 3000; setsockopt(s, SOL_SOCKET, SO_RCVTIMEO, (const char *)&to, sizeof(to));
    DWORD t0 = GetTickCount();
    smp_tls_t *t; smp_tls_reason_t why = SMP_TLS_REASON_NONE;
    int rc = smp_tls_open((int)s, argv[1], kh, &t, &why);
    if (rc) {
        printf("RESULT: REFUSED rc=%d reason=%s after %lu ms\n", rc,
               why == SMP_TLS_REASON_NONE ? "handshake" : smp_tls_reason_str(why),
               (unsigned long)(GetTickCount() - t0));
        return 1;
    }
    static uint8_t blk[16384]; int got = 0, idle = 0;
    while (got < 16384) {
        int n = smp_tls_read(t, blk + got, 16384 - got);
        if (n == SMP_TLS_WANT_IO && ++idle < 3) continue;
        if (n <= 0) { printf("RESULT: TLS ok, no server hello (%d)\n", n); smp_tls_close(t); return 1; }
        got += n;
    }
    uint8_t *h = blk + 2; uint8_t b[32]; smp_tls_binding(t, b);
    int bound = (h[4] == 32 && !memcmp(h + 5, b, 32));
    printf("RESULT: %s range %d-%d, sessionId==tls-unique: %s\n",
           bound ? "ACCEPTED" : "UNBOUND", (h[0]<<8)|h[1], (h[2]<<8)|h[3], bound ? "yes" : "NO");
    smp_tls_close(t);
    return bound ? 0 : 1;
}
