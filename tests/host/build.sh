#!/usr/bin/env bash
# Build the host tests (Windows: Git Bash with MinGW gcc).
#
#   IDF_PATH=/path/to/esp-idf ./build.sh [outdir]
#
# test_pq_commit  ratchet PQ state is committed only after the body AEAD
#                 check (needs mbedTLS from ESP-IDF, built here for the host)
# tls_client      main/net/smp_tls.c against a relay or the MITM proxy:
#                 tls_client HOST PORT KEYHASH_B64URL [flip]
# test_smp_cmd    SMP command encoding by version (NEW, IDS, SKEY, authorised
#                 SEND, private header, queue info, queue URI mode, retry)
# test_smp_chat   chat message bodies: JSON, JSON batch, compressed batch
#                 ('X', zstd), the events the device handles, limits
# test_ratchet_sync  ratchet resync: AgentRatchetKey and EREADY encoding,
#                 the role rule, and a resync end to end with the device's
#                 receiving ratchet against its sending ratchet
set -euo pipefail

HERE="$(cd "$(dirname "$0")" && pwd)"
R="$(cd "$HERE/../.." && pwd)"
OUT="${1:-$HERE/out}"
: "${IDF_PATH:?set IDF_PATH to an ESP-IDF 5.5.x tree}"
MB="$IDF_PATH/components/mbedtls/mbedtls"
W="$R/components/wolfssl/wolfssl"
mkdir -p "$OUT/mb"

# mbedTLS for the host (AES-GCM, HKDF, SHA)
for f in gcm aes aesni cipher cipher_wrap hkdf md sha512 sha256 sha1 sha3 md5 \
         ripemd160 platform_util platform constant_time ccm chachapoly chacha20 \
         poly1305 camellia aria des cmac nist_kw psa_util asn1parse asn1write; do
    gcc -c -O1 -w -I "$MB/include" -I "$MB/library" "$MB/library/$f.c" -o "$OUT/mb/$f.o"
done
cat > "$OUT/mb/unused.c" <<'EOF'
/* Symbols psa_util.c and asn1*.c reference but the test never calls. */
#include <stddef.h>
int psa_generate_random(unsigned char *o, size_t n) { (void)o; (void)n; return -1; }
int mbedtls_mpi_read_binary(void *x, const unsigned char *b, size_t n) { (void)x; (void)b; (void)n; return -1; }
size_t mbedtls_mpi_size(const void *x) { (void)x; return 0; }
int mbedtls_mpi_write_binary(const void *x, unsigned char *b, size_t n) { (void)x; (void)b; (void)n; return -1; }
EOF
gcc -c -w "$OUT/mb/unused.c" -o "$OUT/mb/unused.o"
rm -f "$OUT/libmb.a"
ar rcs "$OUT/libmb.a" "$OUT"/mb/*.o

gcc -O1 -w -I "$HERE/stub" -I "$R/main/include" -I "$R/components/sntrup761/include" \
    -I "$MB/include" "-DRATCHET_SRC=\"$R/main/protocol/smp_ratchet.c\"" \
    "$HERE/test_pq_commit.c" "$OUT/libmb.a" -o "$OUT/test_pq_commit"

gcc -O1 -w -I "$HERE/stub" -I "$R/main/include" -I "$R/components/sntrup761/include"     -I "$MB/include" "-DRATCHET_SRC=\"$R/main/protocol/smp_ratchet.c\""     "$HERE/test_ratchet_sync.c" "$R/main/protocol/smp_ratchet_sync.c" "$OUT/libmb.a"     -o "$OUT/test_ratchet_sync"

# wolfSSL, same file list as components/wolfssl/CMakeLists.txt
SRCS="$W/src/ssl.c $W/src/internal.c $W/src/tls.c $W/src/tls13.c $W/src/keys.c $W/src/wolfio.c"
for f in asn hash sha sha256 sha512 sha3 chacha poly1305 chacha20_poly1305 \
         hmac kdf random memory error logging wc_port wc_encrypt coding \
         signature curve25519 fe_operations ge_operations fe_low_mem ge_low_mem \
         ed25519 curve448 fe_448 ge_448 ed448 wolfmath sp_int misc; do
    SRCS="$SRCS $W/wolfcrypt/src/$f.c"
done
# shellcheck disable=SC2086
gcc -O1 -w -DNOMINMAX -DWIN32_LEAN_AND_MEAN -DWOLFSSL_USER_SETTINGS \
    -I "$R/components/wolfssl/include" -I "$W" -I "$R/main/include" \
    $SRCS "$R/main/net/smp_tls.c" "$HERE/host_port.c" "$HERE/tls_client.c" \
    -o "$OUT/tls_client" -lws2_32 -lcrypt32 -ladvapi32

gcc -O1 -Wall -Wextra -I "$R/main/include" "$R/main/protocol/smp_cmd.c"     "$HERE/test_smp_cmd.c" -o "$OUT/test_smp_cmd"

J="$IDF_PATH/components/json/cJSON"
gcc -c -O2 -w -I "$R/components/zstd/include" "$R/components/zstd/zstd.c" -o "$OUT/zstd.o"
gcc -c -O1 -w "$J/cJSON.c" -o "$OUT/cJSON.o"
gcc -O1 -Wall -Wextra -I "$R/main/include" -I "$R/components/zstd/include" -I "$J"     "$R/main/protocol/smp_chat.c" "$HERE/test_smp_chat.c" "$OUT/zstd.o" "$OUT/cJSON.o"     -o "$OUT/test_smp_chat"

echo "built: $OUT/test_pq_commit $OUT/test_ratchet_sync $OUT/tls_client $OUT/test_smp_cmd $OUT/test_smp_chat"
