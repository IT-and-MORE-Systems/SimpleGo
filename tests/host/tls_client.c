/* Host test client for components/simplego_core/net/smp_tls.c (Windows, MinGW; see build.sh): connect to an SMP relay (or the
 * MITM proxy) through the direct transport (sg_transport_direct.c), authenticate it against keyHash, read the server hello and
 * compare its sessionId with tls-unique. Exit 0 = accepted and bound,
 * 1 = refused or unbound, 2 = usage.
 *
 *   tls_client HOST PORT KEYHASH_B64URL [flip] [split]
 *
 * flip:  a wrong keyHash (must be refused)
 * split: every stream read and write moves one byte, and every third call
 *        returns SG_STREAM_TIMEOUT first (wolfSSL's I/O mapping under
 *        partial progress and timeouts, sg_transport.h) */
#include <winsock2.h>
#include <ws2tcpip.h>
#include <stdio.h>
#include <string.h>
#include <stdlib.h>
#include "smp_tls.h"
#include "sg_transport_direct.h"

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

/* ---- split: one byte per call, a timeout every third call ---- */
static const sg_transport_t *D;
static unsigned long s_calls, s_timeouts;
static int sp_read(sg_stream_t *s, uint8_t *b, size_t n, uint32_t to) {
    if (n && ++s_calls % 3 == 0) { s_timeouts++; return SG_STREAM_TIMEOUT; }
    return D->read(s, b, n ? 1 : 0, to);
}
static int sp_write(sg_stream_t *s, const uint8_t *b, size_t n, uint32_t to) {
    if (n && ++s_calls % 3 == 0) { s_timeouts++; return SG_STREAM_TIMEOUT; }
    return D->write(s, b, n ? 1 : 0, to);
}
static sg_transport_t s_split;

int main(int argc, char **argv) {
    if (argc < 4) { printf("usage: tls_client host port keyhash_b64url [flip] [split]\n"); return 2; }
    WSADATA w; WSAStartup(MAKEWORD(2,2), &w);
    uint8_t kh[64]; int khl = b64url_dec(argv[3], kh);
    if (khl != 32) { printf("bad keyhash\n"); return 2; }
    int split = 0;
    for (int i = 4; i < argc; i++) {
        if (!strcmp(argv[i], "flip")) kh[0] ^= 0x01;   /* wrong keyHash test */
        else if (!strcmp(argv[i], "split")) split = 1;
    }
    D = sg_transport_direct();
    const sg_transport_t *tr = D;
    if (split) {
        s_split = *D;
        s_split.read = sp_read;
        s_split.write = sp_write;
        tr = &s_split;
    }
    sg_stream_opts_t o; memset(&o, 0, sizeof(o));
    sg_stream_isolation_init(&o.isolation, kh, SG_PURPOSE_PROBE, -1, 0);
    o.connect_timeout_ms = 5000;
    sg_stream_t *st = NULL;
    int orc = tr->open(argv[1], (uint16_t)atoi(argv[2]), &o, &st);
    if (orc != SG_STREAM_OK) { printf("connect %d\n", orc); return 1; }
    DWORD t0 = GetTickCount();
    smp_tls_t *t; smp_tls_reason_t why = SMP_TLS_REASON_NONE;
    int rc = smp_tls_open(tr, st, argv[1], kh, 3000, &t, &why);   /* closes st on error */
    if (rc) {
        printf("RESULT: REFUSED rc=%d reason=%s after %lu ms\n", rc,
               why == SMP_TLS_REASON_NONE ? "handshake" : smp_tls_reason_str(why),
               (unsigned long)(GetTickCount() - t0));
        return 1;
    }
    static uint8_t blk[16384]; int got = 0, idle = 0;
    while (got < 16384) {
        int n = smp_tls_read(t, blk + got, 16384 - got);
        if (n == SMP_TLS_WANT_IO && ++idle < (split ? 100000 : 3)) continue;
        if (n <= 0) { printf("RESULT: TLS ok, no server hello (%d)\n", n); smp_tls_close(t); return 1; }
        got += n;
    }
    uint8_t *h = blk + 2; uint8_t b[32]; smp_tls_binding(t, b);
    int bound = (h[4] == 32 && !memcmp(h + 5, b, 32));
    printf("RESULT: %s range %d-%d, sessionId==tls-unique: %s", bound ? "ACCEPTED" : "UNBOUND",
           (h[0]<<8)|h[1], (h[2]<<8)|h[3], bound ? "yes" : "NO");
    if (split) printf(" (split: %lu one-byte calls, %lu timeouts)", s_calls, s_timeouts);
    printf("\n");
    smp_tls_close(t);
    return bound ? 0 : 1;
}
