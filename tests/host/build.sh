#!/usr/bin/env bash
# Build the host tests (Windows: Git Bash with MinGW gcc).
#
#   IDF_PATH=/path/to/esp-idf ./build.sh [outdir]
#
# test_pq_commit  ratchet PQ state is committed only after the body AEAD
#                 check (Mbed TLS from ESP-IDF, built here for the host, is
#                 only the independent reference inside the crypto tests)
# tls_client      components/simplego_core/net/smp_tls.c over the direct transport against a
#                 relay or the MITM proxy: tls_client HOST PORT KEYHASH_B64URL [flip] [split]
#                 (split: one byte per stream call and a timeout every third call)
# test_transport_direct  components/simplego_core/net/sg_transport_direct.c against
#                 local sockets: arguments and limits, partial reads, timeouts after
#                 progress, buffered data then closure, shutdown() from another
#                 thread, cancel_opens(), and shutdown() against close() raced with
#                 a poisoning allocator
# test_sg_markdown  the SimpleX message format (components/sg_markdown): the
#                 client's own cases, the block syntax, the preview line,
#                 hostile input (cut, repeated marks, random)
# test_ui_preview the P4's preview and caption text: no markup, never a secret
# test_ui_prefs  Phone 33: the stored values of the automatic lock and what a
#                 stored appearance record means
# test_app_host   the App host core (Phone 26): lifecycle, hooks, grants,
#                 lock order, conflicts, the Dock's keys, Erase all
# test_rx_watch   a connection that answers nothing for 60 s after a command
#                 is lost; a slow one that answers within the limit is not
# test_keepalive  Phone 27c: the PING only after an idle period, its bounds,
#                 a new value while connected, a cut path found by the TCP
#                 keep-alive (direct) or the PING (Tor)
# test_relay_host Phone 34: the preset relays and their onion hosts, which
#                 host of a relay is used (every combination of address,
#                 list and mode), the second host of our own addresses
# test_relay_addr Phone 27c: the home relay address an App gives (valid and
#                 refused forms) and what setting it does (state by state)
# test_sub_batch  SUBs of 1 to 256 queues batched into blocks, answers in any
#                 order, ERR and MSG answers, a missing answer and its retry
# test_timed      disappearing messages: timers start when read, only what
#                 is due goes, a restart, no clock, a full list (Phone 18s)
# test_outbox     a message sent without a connection waits (PENDING) and
#                 goes out once, in order, also after a restart; the 33rd
#                 waiting one is refused; Phone 27: long texts wait whole,
#                 at most 64 KB of waiting text, a longer one refused
# test_smp_cmd    SMP command encoding by version (NEW, IDS, SKEY, LKEY, LGET, LNK, authorised
#                 SEND, private header, queue info, queue URI mode, retry)
# test_app_payload  Phone 27: a text's cost as sent, every body of a text up
#                 to SG_TEXT_MAX within SG_CHAT_BODY_MAX (a reply's quote
#                 shortened), App payload bodies at SG_APP_PAYLOAD_MAX, base64,
#                 App IDs, the decoder, the routes (one App per ID)
# test_smp_chat   chat message bodies: JSON, JSON batch, compressed batch
#                 ('X', zstd), the events the device handles, limits
# test_ratchet_sync  ratchet resync: AgentRatchetKey and EREADY encoding,
#                 the role rule, and a resync end to end with the device's
#                 receiving ratchet against its sending ratchet
# test_seccode   the security code (Phone 23c): SHA-256 as one decimal
#                 number in groups of 5, against Python's hashlib
# test_sg_crypto  the core's crypto interface (SHA-2, HKDF, AES-256-GCM)
#                 against known answers and Mbed TLS
# test_short_link  short links: link strings (upstream vectors), preset
#                 servers, link data decryption and verification, the
#                 device's own invitation link data, tampering, owners
# test_xftp       the XFTP client: HPACK (RFC 7541), HTTP/2 against a
#                 scripted peer, XFTP blocks, descriptions, received files,
#                 server policy
# xftp_lab        lab only: the same XFTP sources against real XFTP servers
#                 (--decode: the pictures through sg_image)
# test_sg_image   picture decoding (components/sg_image): JPEG and PNG
#                 into a box, orientations, pixel formats, refusals, every
#                 cut, damaged copies, cancel (vectors: gen_image_vectors.py)
# test_sg_info    Phone 24d: file info records (old ones, the send record), file names
# test_sg_files   the encrypted file store and the vault's index: blocks,
#                 tampering, references, folders, contacts, reopening; the
#                 send path (Phone 18s): rule, names, cleaned stream
#                 (content identical), nothing written to the card; Phone
#                 24e: the ledger and recovery (two profile keys, a damaged
#                 index, files.nam missing, names twice, stop and lock)
# test_entropy_sources  sntrup761, libsodium X25519 and wolfCrypt (X448,
#                 X25519, TLS random) draw only from the installed source
#
# test_short_link needs libsodium sources: SODIUM, the espressif__libsodium
# component (default: the one idf.py downloads into managed_components/).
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

# wolfSSL, same file list as components/wolfssl/CMakeLists.txt
SRCS="$W/src/ssl.c $W/src/internal.c $W/src/tls.c $W/src/tls13.c $W/src/keys.c $W/src/wolfio.c"
for f in aes asn hash sha sha256 sha512 sha3 chacha poly1305 chacha20_poly1305 \
         hmac kdf random memory error logging wc_port wc_encrypt coding \
         signature curve25519 fe_operations ge_operations fe_low_mem ge_low_mem \
         ed25519 curve448 fe_448 ge_448 ed448 wolfmath sp_int misc; do
    SRCS="$SRCS $W/wolfcrypt/src/$f.c"
done
# shellcheck disable=SC2086
gcc -O1 -w -DNOMINMAX -DWIN32_LEAN_AND_MEAN -DWOLFSSL_USER_SETTINGS \
    -I "$R/components/wolfssl/include" -I "$W" -I "$R/components/simplego_core/include" -I "$R/components/simplego_core/private_include" \
    $SRCS "$R/components/simplego_core/net/smp_tls.c" "$R/components/simplego_core/core/sg_time.c" "$R/components/simplego_core/net/sg_transport_direct.c" "$HERE/host_port.c" "$HERE/tls_client.c" \
    -o "$OUT/tls_client" -lws2_32 -lcrypt32 -ladvapi32

gcc -O1 -Wall -Wextra -I "$R/components/simplego_core/include" -I "$R/components/simplego_core/private_include" "$R/components/simplego_core/protocol/smp_cmd.c"     "$HERE/test_smp_cmd.c" -o "$OUT/test_smp_cmd"
gcc -O1 -Wall -Wextra -I "$R/components/simplego_core/include" -I "$R/components/simplego_core/private_include" "$R/components/simplego_core/protocol/smp_presets.c" \
    "$R/components/simplego_core/protocol/smp_cmd.c" -idirafter "$HERE/stub" "$HERE/test_relay_host.c" -o "$OUT/test_relay_host"

# Phone 19j: the message format (components/sg_markdown)
gcc -O1 -Wall -Wextra -I "$R/components/sg_markdown/include" \
    "$R/components/sg_markdown/sg_markdown.c" "$HERE/test_sg_markdown.c" -o "$OUT/test_sg_markdown"
# Phone 19j: the P4's one-line plain text of a formatted message
gcc -O1 -Wall -Wextra -I "$HERE/stub" -I "$R/components/sg_markdown/include" -I "$R/components/simplego_core/include" \
    -I "$R/devices/esp32p4_common/ui" "$R/components/sg_markdown/sg_markdown.c" \
    "$R/devices/esp32p4_common/ui/ui_preview.c" "$HERE/test_ui_preview.c" -o "$OUT/test_ui_preview"

# the Phone's stored settings (Phone 33: the automatic lock, the appearance record)
gcc -O1 -Wall -Wextra -I "$R/devices/esp32p4_common/ui" "$HERE/test_ui_prefs.c" -o "$OUT/test_ui_prefs"
# Phone 26: the App host core (components/sg_apphost) with a stand-in host
gcc -O1 -Wall -Wextra -I "$R/components/sg_app_sdk/include" -I "$R/components/sg_apphost/include" \
    "$R/components/sg_apphost/sg_apphost.c" "$HERE/test_app_host.c" -o "$OUT/test_app_host"

# a connection whose receive direction died (smp_rx_watch.h), on a virtual clock
gcc -O1 -Wall -Wextra -I "$R/components/simplego_core/private_include" "$HERE/test_rx_watch.c" -o "$OUT/test_rx_watch"
# Phone 27c: the PING after an idle period and the TCP keep-alive, on a virtual clock
gcc -O1 -Wall -Wextra -I "$R/components/simplego_core/include" -I "$R/components/simplego_core/private_include" \
    -I "$HERE/stub" "$HERE/test_keepalive.c" -o "$OUT/test_keepalive"
# Phone 27c: the home relay address and what setting it does
gcc -O1 -Wall -Wextra -I "$R/components/simplego_core/include" -I "$R/components/simplego_core/private_include" \
    -I "$HERE/stub" "$HERE/test_relay_addr.c" "$R/components/simplego_core/util/sg_relay_addr.c" \
    -o "$OUT/test_relay_addr"
# Phone 19b: batched SUB (protocol/smp_sub_batch.c) against a stand-in relay
gcc -O1 -Wall -Wextra -I "$R/components/simplego_core/include" -I "$R/components/simplego_core/private_include" \
    "$R/components/simplego_core/protocol/smp_cmd.c" "$R/components/simplego_core/protocol/smp_sub_batch.c" \
    "$HERE/test_sub_batch.c" -o "$OUT/test_sub_batch"
# Phone 18s: disappearing messages (state/smp_timed.c), history and records in memory
gcc -O1 -Wall -Wextra -DSMP_TIMED_TEST_HOOKS -I "$R/components/simplego_core/include" \
    -I "$R/components/simplego_core/private_include" -idirafter "$HERE/stub" \
    "$R/components/simplego_core/state/smp_timed.c" "$HERE/test_timed.c" -o "$OUT/test_timed"

# messages that wait for their contact's relay (smp_outbox.c), store and peer in memory
gcc -O1 -Wall -Wextra -idirafter "$HERE/stub" -I "$R/components/simplego_core/include" -I "$R/components/simplego_core/private_include" \
    "$R/components/simplego_core/state/smp_outbox.c" "$HERE/test_outbox.c" -o "$OUT/test_outbox"

J="$IDF_PATH/components/json/cJSON"
gcc -c -O2 -w -I "$R/components/zstd/include" "$R/components/zstd/zstd.c" -o "$OUT/zstd.o"
gcc -c -O1 -w "$J/cJSON.c" -o "$OUT/cJSON.o"
gcc -O1 -Wall -Wextra -I "$R/components/simplego_core/include" -I "$R/components/simplego_core/private_include" -I "$R/components/zstd/include" -I "$J"     "$R/components/simplego_core/protocol/smp_chat.c" "$HERE/test_smp_chat.c" "$OUT/zstd.o" "$OUT/cJSON.o"     -o "$OUT/test_smp_chat"
# Phone 27: limits and App payloads (smp_chat.c, util/sg_app_route.c)
gcc -O1 -Wall -Wextra -idirafter "$HERE/stub" -I "$R/components/simplego_core/include" -I "$R/components/simplego_core/private_include" \
    -I "$R/components/zstd/include" -I "$J" "$R/components/simplego_core/protocol/smp_chat.c" \
    "$R/components/simplego_core/util/sg_app_route.c" "$HERE/test_app_payload.c" "$OUT/zstd.o" "$OUT/cJSON.o" \
    -o "$OUT/test_app_payload"

# libsodium for the host: the parts the short link code uses
SODIUM="${SODIUM:-$R/managed_components/espressif__libsodium}"
SS="$SODIUM/libsodium/src/libsodium"
# only version.h from the component's port headers (its hash headers are
# for the ESP32 hardware)
mkdir -p "$OUT/sodium" "$OUT/sodium_inc/sodium"
cp "$SODIUM/port_include/sodium/version.h" "$OUT/sodium_inc/sodium/"
SI="-I $OUT/sodium_inc -I $SS/include/sodium -I $SS/include"
for f in crypto_auth/hmacsha512/auth_hmacsha512 crypto_auth/hmacsha256/auth_hmacsha256 \
         crypto_kdf/hkdf/kdf_hkdf_sha256 crypto_core/ed25519/ref10/ed25519_ref10 \
         crypto_core/hsalsa20/core_hsalsa20 crypto_core/hsalsa20/ref2/core_hsalsa20_ref2 \
         crypto_core/salsa/ref/core_salsa_ref crypto_hash/sha256/hash_sha256 \
         crypto_hash/sha512/hash_sha512 crypto_hash/sha256/cp/hash_sha256_cp \
         crypto_hash/sha512/cp/hash_sha512_cp crypto_kdf/hkdf/kdf_hkdf_sha512 \
         crypto_stream/chacha20/stream_chacha20 crypto_stream/chacha20/ref/chacha20_ref \
         randombytes/sysrandom/randombytes_sysrandom crypto_scalarmult/crypto_scalarmult \
         crypto_scalarmult/curve25519/scalarmult_curve25519 \
         crypto_scalarmult/curve25519/ref10/x25519_ref10 \
         crypto_onetimeauth/crypto_onetimeauth crypto_onetimeauth/poly1305/donna/poly1305_donna \
         crypto_onetimeauth/poly1305/onetimeauth_poly1305 crypto_secretbox/crypto_secretbox \
         crypto_secretbox/crypto_secretbox_easy crypto_box/crypto_box crypto_box/crypto_box_easy \
         crypto_box/curve25519xsalsa20poly1305/box_curve25519xsalsa20poly1305 \
         crypto_secretbox/xsalsa20poly1305/secretbox_xsalsa20poly1305 \
         crypto_sign/crypto_sign crypto_sign/ed25519/sign_ed25519 \
         crypto_sign/ed25519/ref10/keypair crypto_sign/ed25519/ref10/open \
         crypto_sign/ed25519/ref10/sign crypto_stream/salsa20/ref/salsa20_ref \
         crypto_stream/salsa20/stream_salsa20 crypto_stream/xsalsa20/stream_xsalsa20 \
         crypto_verify/verify randombytes/internal/randombytes_internal_random \
         randombytes/randombytes sodium/codecs sodium/core sodium/runtime sodium/utils \
         crypto_secretstream/xchacha20poly1305/secretstream_xchacha20poly1305 \
         crypto_aead/xchacha20poly1305/aead_xchacha20poly1305 crypto_core/hchacha20/core_hchacha20; do
    # shellcheck disable=SC2086
    gcc -c -O1 -w -DSODIUM_STATIC -DCONFIGURED -DNATIVE_LITTLE_ENDIAN -DHAVE_INLINE_ASM=0 \
        $SI "$SS/$f.c" -o "$OUT/sodium/$(echo "$f" | tr / _).o"
done
rm -f "$OUT/libsodium_host.a"
ar rcs "$OUT/libsodium_host.a" "$OUT"/sodium/*.o

WF="-DNOMINMAX -DWIN32_LEAN_AND_MEAN -DWOLFSSL_USER_SETTINGS -I $R/components/wolfssl/include -I $W"
# shellcheck disable=SC2086
gcc -c -O1 -w $WF "$W/wolfcrypt/src/sha3.c" -o "$OUT/sha3.o"
gcc -c -O1 -w "$HERE/host_port.c" -o "$OUT/host_port.o"
# shellcheck disable=SC2086
gcc -O1 -Wall -Wextra -DSODIUM_STATIC $WF $SI -I "$R/components/simplego_core/include" -I "$R/components/simplego_core/private_include" -idirafter "$HERE/stub" \
    -I "$R/components/zstd/include" -I "$J" \
    "$R/components/simplego_core/protocol/smp_short_link.c" "$R/components/simplego_core/protocol/smp_presets.c" "$R/components/simplego_core/protocol/smp_cmd.c" "$R/components/simplego_core/protocol/smp_chat.c" "$HERE/test_short_link.c" \
    "$OUT/sha3.o" "$OUT/host_port.o" "$OUT/zstd.o" "$OUT/cJSON.o" "$HERE/sodium_host_stub.c" \
    "$OUT/libsodium_host.a" -o "$OUT/test_short_link" -ladvapi32

# The core's crypto interface: libsodium (SHA-2, HKDF) and wolfCrypt
# (AES-256-GCM), checked against known answers and against Mbed TLS
# shellcheck disable=SC2086
gcc -c -O1 -w $WF "$W/wolfcrypt/src/aes.c" -o "$OUT/aes.o"
# shellcheck disable=SC2086
gcc -O1 -Wall -Wextra -DSODIUM_STATIC $WF $SI -I "$R/components/simplego_core/include" -I "$R/components/simplego_core/private_include" -I "$MB/include" \
    "$R/components/simplego_core/crypto/sg_crypto.c" "$HERE/test_sg_crypto.c" "$OUT/aes.o" "$OUT/host_port.o" \
    "$HERE/sodium_host_stub.c" "$HERE/wolf_rng_stub.c" "$OUT/libsodium_host.a" "$OUT/libmb.a" \
    -o "$OUT/test_sg_crypto" -ladvapi32

# The security code (Phone 23c): SHA-256 as one decimal number, groups of 5
# shellcheck disable=SC2086
gcc -O1 -Wall -Wextra -DSODIUM_STATIC $WF $SI -I "$R/components/simplego_core/include" -I "$R/components/simplego_core/private_include" -I "$MB/include" \
    "$R/components/simplego_core/util/sg_seccode.c" "$R/components/simplego_core/crypto/sg_crypto.c" "$HERE/test_seccode.c" "$OUT/aes.o" "$OUT/host_port.o" \
    "$HERE/sodium_host_stub.c" "$HERE/wolf_rng_stub.c" "$OUT/libsodium_host.a" "$OUT/libmb.a" \
    -o "$OUT/test_seccode" -ladvapi32

# The ratchet with the crypto interface (sg_crypto.c: libsodium, wolfCrypt
# AES); Mbed TLS only as the independent reference inside the tests
# shellcheck disable=SC2086
gcc -c -O1 -w -DSODIUM_STATIC $WF $SI -I "$R/components/simplego_core/include" -I "$R/components/simplego_core/private_include" "$R/components/simplego_core/crypto/sg_crypto.c" \
    -o "$OUT/sg_crypto.o"
CORE_CRYPTO="$OUT/sg_crypto.o $OUT/aes.o $OUT/host_port.o $HERE/sodium_host_stub.c $HERE/wolf_rng_stub.c
    $OUT/libsodium_host.a"
# shellcheck disable=SC2086
gcc -O1 -w -I "$HERE/stub" -I "$R/components/simplego_core/include" -I "$R/components/simplego_core/private_include" -I "$R/components/sntrup761/include" \
    -I "$MB/include" "-DRATCHET_SRC=\"$R/components/simplego_core/protocol/smp_ratchet.c\"" \
    "$HERE/test_pq_commit.c" $CORE_CRYPTO "$OUT/libmb.a" -o "$OUT/test_pq_commit" -ladvapi32
# Phone 19u: the ratchets' PSRAM slots per contact
# shellcheck disable=SC2086
gcc -O1 -w -I "$HERE/stub" -I "$R/components/simplego_core/include" -I "$R/components/simplego_core/private_include" -I "$R/components/sntrup761/include" \
    -I "$MB/include" "-DRATCHET_SRC=\"$R/components/simplego_core/protocol/smp_ratchet.c\"" \
    "$HERE/test_ratchet_slots.c" $CORE_CRYPTO "$OUT/libmb.a" -o "$OUT/test_ratchet_slots" -ladvapi32
# shellcheck disable=SC2086
gcc -O1 -w -I "$HERE/stub" -I "$R/components/simplego_core/include" -I "$R/components/simplego_core/private_include" -I "$R/components/sntrup761/include" \
    -I "$MB/include" "-DRATCHET_SRC=\"$R/components/simplego_core/protocol/smp_ratchet.c\"" \
    "$HERE/test_ratchet_sync.c" "$R/components/simplego_core/protocol/smp_ratchet_sync.c" $CORE_CRYPTO \
    "$OUT/libmb.a" -o "$OUT/test_ratchet_sync" -ladvapi32

# Every key generator draws only from the installed random source:
# sntrup761 and libsodium X25519 through randombytes, wolfCrypt's DRBG
# (X448, X25519, TLS random) through smp_wolfssl_seed
PQ="$R/components/sntrup761"
WCS=""
for f in random sha sha256 sha512 sha3 hash curve448 fe_448 ge_448 curve25519 \
         fe_operations ge_operations fe_low_mem ge_low_mem memory error logging \
         wc_port misc wolfmath; do
    WCS="$WCS $W/wolfcrypt/src/$f.c"
done
# shellcheck disable=SC2086
gcc -O1 -w -DSODIUM_STATIC $WF $SI -I "$PQ/include" -I "$PQ/pqclean" -I "$PQ/platform" \
    "$HERE/test_entropy_sources.c" "$PQ"/pqclean/*.c "$PQ/sntrup761.c" "$PQ/platform/sha2_esp32.c" \
    "$PQ/platform/randombytes_sodium.c" $WCS "$HERE/sodium_host_stub.c" "$OUT/libsodium_host.a" \
    -o "$OUT/test_entropy_sources" -ladvapi32

# the direct transport, with a poisoning allocator (calloc/free renamed)
gcc -c -O1 -Wall -Wextra -DSG_DIRECT_HOST_SNDBUF=8192 -Dcalloc=hx_calloc -Dfree=hx_free     -I "$R/components/simplego_core/include" -I "$R/components/simplego_core/private_include"     "$R/components/simplego_core/net/sg_transport_direct.c" -o "$OUT/direct_poison.o"
gcc -O1 -Wall -Wextra -pthread -I "$R/components/simplego_core/include" -I "$R/components/simplego_core/private_include"     "$HERE/test_transport_direct.c" "$OUT/direct_poison.o" -o "$OUT/test_transport_direct" -lws2_32

# The P4 calculator against its reference (calc_ref.py writes the cases;
# run: test_calc "$OUT/calc_cases.txt"). MinGW's own printf: correctly
# rounded as newlib and Python are.
P4W="$R/devices/esp32p4_common/ui/widgets"
gcc -O1 -Wall -Wextra -D__USE_MINGW_ANSI_STDIO=1 -I "$P4W" "$P4W/ui_calc_engine.c" "$HERE/test_calc.c" -o "$OUT/test_calc" -lm
python "$HERE/calc_ref.py" "$OUT/calc_cases.txt"

# wolfSSL for the host as a library (the XFTP client's TLS)
mkdir -p "$OUT/wolf"
for s in $SRCS; do
    # shellcheck disable=SC2086
    gcc -c -O1 -w $WF "$s" -o "$OUT/wolf/$(basename "$s" .c).o"
done
rm -f "$OUT/libwolf_host.a"
ar rcs "$OUT/libwolf_host.a" "$OUT"/wolf/*.o

# The XFTP client (components/simplego_core/xftp): HPACK, HTTP/2, blocks,
# descriptions, received files, server policy; every heap block counted
SC="$R/components/simplego_core"
XFTP_SRC="$SC/xftp/xftp_hpack.c $SC/xftp/xftp_h2.c $SC/xftp/xftp_proto.c $SC/xftp/xftp_descr.c
    $SC/xftp/xftp_policy.c $SC/xftp/xftp_rx.c $SC/xftp/xftp_client.c $SC/protocol/smp_chat.c $SC/util/sg_name.c"
XFTP_INC="-DSODIUM_STATIC -DXFTP_HOST_MEM_HOOK $WF $SI -I $SC/include -I $SC/private_include -I $R/components/zstd/include -I $J"
# the TLS layer and the direct transport below it (wolfSSL headers: -w)
for f in net/smp_tls core/sg_time net/sg_transport_direct; do
    # shellcheck disable=SC2086
    gcc -c -O1 -w $XFTP_INC "$SC/$f.c" -o "$OUT/xftp_$(basename "$f").o"
done
XFTP_TLS="$OUT/xftp_smp_tls.o $OUT/xftp_sg_time.o $OUT/xftp_sg_transport_direct.o"
# shellcheck disable=SC2086
gcc -O1 -Wall -Wextra $XFTP_INC $XFTP_SRC "$HERE/test_xftp.c" $XFTP_TLS "$OUT/zstd.o" "$OUT/cJSON.o" "$OUT/host_port.o" \
    "$HERE/sodium_host_stub.c" "$OUT/libsodium_host.a" "$OUT/libwolf_host.a" \
    -o "$OUT/test_xftp" -lws2_32 -lcrypt32 -ladvapi32

# The file store and the vault's index (state/sg_store.c, state/sg_files.c)
# on a host directory; the profile's keys are stubbed in the test
mkdir -p "$OUT/store"
# Phone 37: the key store with a calculation, a PIN or neither (sg_profile.c is
# included by the test), on a flash whose power can be cut; the parts of
# libsodium it needs beyond the list above: Argon2id and XChaCha20-Poly1305
PW=""
for f in crypto_pwhash/crypto_pwhash crypto_pwhash/argon2/argon2 crypto_pwhash/argon2/argon2-core \
         crypto_pwhash/argon2/argon2-encoding crypto_pwhash/argon2/argon2-fill-block-ref \
         crypto_pwhash/argon2/blake2b-long crypto_pwhash/argon2/pwhash_argon2i crypto_pwhash/argon2/pwhash_argon2id \
         crypto_generichash/blake2b/ref/blake2b-ref crypto_generichash/blake2b/ref/blake2b-compress-ref \
         crypto_generichash/blake2b/ref/generichash_blake2b crypto_core/hchacha20/core_hchacha20 \
         crypto_aead/chacha20poly1305/aead_chacha20poly1305 crypto_aead/xchacha20poly1305/aead_xchacha20poly1305; do
    o="$OUT/sodium/$(echo "$f" | tr '/' '_').o"
    # shellcheck disable=SC2086
    [ -f "$SS/$f.c" ] && gcc -c -O2 -w -DSODIUM_STATIC -DCONFIGURED -DNATIVE_LITTLE_ENDIAN -DHAVE_INLINE_ASM=0 \
        $SI -I "$SS/$(dirname "$f")" "$SS/$f.c" -o "$o" && PW="$PW $o"
done
# shellcheck disable=SC2086
gcc -O1 -Wall -Wextra -DHOST_ARGON2 -DSODIUM_STATIC $SI -I "$SC/include" -I "$SC/private_include" -I "$R/components/sg_mem/include" \
    -idirafter "$HERE/stub_profile" -idirafter "$HERE/stub" "$HERE/test_profile.c" "$HERE/sodium_host_stub.c" \
    $PW "$OUT/libsodium_host.a" -o "$OUT/test_profile" -ladvapi32
# shellcheck disable=SC2086
# Phone 18s: also the send path (util/sg_send.c, the stream in sg_files.c)
# against the samples of vectors/send (gen_send_vectors.py); every heap call
# of these sources counted (test_mem_count.h) for the peak of a stream
gcc -c -O1 -Wall -Wextra "$HERE/test_mem_count.c" -o "$OUT/test_mem_count.o"
gcc -O1 -Wall -Wextra -DSODIUM_STATIC $SI -I "$SC/include" -I "$SC/private_include" -idirafter "$HERE/stub" \
    -include "$HERE/test_mem_count.h" -DSG_STORE_DIR="\"$OUT/store\"" -DSG_SEND_VECTORS="\"$HERE/vectors/send\"" \
    -DSG_FILES_TEST_HOOKS "$SC/state/sg_store.c" "$SC/state/sg_files.c" "$SC/util/sg_ftype.c" "$SC/util/sg_meta.c" \
    "$SC/util/sg_meta_mp4.c" "$SC/util/sg_meta_zip.c" "$SC/util/sg_inflate.c" "$SC/util/sg_send.c" \
    "$SC/util/sg_name.c" "$HERE/test_sg_files.c" "$HERE/sodium_host_stub.c" "$OUT/test_mem_count.o" "$OUT/libsodium_host.a" \
    -o "$OUT/test_sg_files" -ladvapi32
# test_sg_meta    a file's details read, cleaned, read again (addendum 4)
M="$SC/util"
gcc -O1 -Wall -Wextra -DSODIUM_STATIC $SI -I "$SC/include" -I "$SC/private_include" -idirafter "$HERE/stub" "$M/sg_meta.c" "$M/sg_meta_mp4.c" "$M/sg_meta_zip.c" "$M/sg_inflate.c" "$M/sg_ftype.c" "$HERE/test_sg_meta.c" "$HERE/sodium_host_stub.c" "$OUT/libsodium_host.a" -o "$OUT/test_sg_meta" -ladvapi32
# test_sg_info    Phone 24d: a file's info record (older records, a sent
#                 file's send record) and its name (kept whole up to the
#                 limit, else its middle goes, never its extension)
gcc -O1 -Wall -Wextra -I "$SC/include" -I "$SC/private_include" -idirafter "$HERE/stub" "$SC/core/sg_info.c" \
    "$SC/util/sg_name.c" "$HERE/test_sg_info.c" -o "$OUT/test_sg_info"
# test_sg_ftype   a file's type and vault area from its first bytes (addendum 4)
gcc -O1 -Wall -Wextra -I "$SC/include" -idirafter "$HERE/stub" "$SC/util/sg_ftype.c" "$HERE/test_sg_ftype.c" -o "$OUT/test_sg_ftype"

# Picture decoding (components/sg_image): the libjpeg-turbo decoder in 8 bits,
# LodePNG's decoder, sg_image; every heap block counted (sg_image_host_alloc)
IMG="$R/components/sg_image"
IJ="$IMG/libjpeg-turbo/src"
IMG_INC="-DSG_IMAGE_HOST_MEM_HOOK -I $IMG/port -I $IJ -I $IMG/lodepng -I $IMG -I $IMG/include"
mkdir -p "$OUT/img"
IMG_OBJ=""
for f in jdapimin wrapper/jdapistd-8 jdatasrc wrapper/jdcolor-8 wrapper/jddctmgr-8 jdhuff \
         jdinput wrapper/jdmainct-8 jdmarker jdmaster wrapper/jdmerge-8 jdphuff wrapper/jdpostct-8 \
         wrapper/jdsample-8 jerror wrapper/jidctint-8 wrapper/jidctred-8 jmemmgr jcomapi wrapper/jutils-8; do
    o="$OUT/img/$(basename "$f").o"
    # shellcheck disable=SC2086
    gcc -c -O2 -w $IMG_INC "$IJ/$f.c" -o "$o"
    IMG_OBJ="$IMG_OBJ $o"
done
for f in sg_image sg_image_mem sg_jmem sg_jstubs sg_lodepng sg_jdcoefct; do
    o="$OUT/img/$f.o"
    warn="-Wall -Wextra"
    { [ "$f" = sg_lodepng ] || [ "$f" = sg_jdcoefct ]; } && warn="-w"
    # shellcheck disable=SC2086
    gcc -c -O2 $warn $IMG_INC "$IMG/$f.c" -o "$o"
    IMG_OBJ="$IMG_OBJ $o"
done
# shellcheck disable=SC2086
gcc -O1 -Wall -Wextra -D__USE_MINGW_ANSI_STDIO=1 -pthread -I "$IMG/include" "$HERE/test_sg_image.c" $IMG_OBJ \
    -o "$OUT/test_sg_image"

# the lab program: the same sources against a real XFTP server, the
# pictures decoded with sg_image (--decode)
# shellcheck disable=SC2086
gcc -O1 -Wall -Wextra $XFTP_INC $XFTP_SRC "$HERE/xftp_lab.c" $XFTP_TLS "$OUT/zstd.o" "$OUT/cJSON.o" "$OUT/host_port.o" \
    "$HERE/sodium_host_stub.c" "$OUT/libsodium_host.a" "$OUT/libwolf_host.a" -DXFTP_LAB_IMAGE -I "$IMG/include" $IMG_OBJ \
    -D__USE_MINGW_ANSI_STDIO=1 -o "$OUT/xftp_lab" -lws2_32 -lcrypt32 -ladvapi32 -pthread

echo "built: $OUT/test_keepalive $OUT/test_relay_host $OUT/test_relay_addr $OUT/test_app_host $OUT/test_sub_batch $OUT/test_timed $OUT/test_outbox $OUT/test_rx_watch $OUT/test_sg_files $OUT/test_sg_ftype $OUT/test_sg_meta $OUT/test_sg_image $OUT/xftp_lab $OUT/test_xftp $OUT/test_calc $OUT/test_transport_direct $OUT/test_entropy_sources $OUT/test_pq_commit $OUT/test_ratchet_slots $OUT/test_ratchet_sync $OUT/tls_client $OUT/test_smp_cmd $OUT/test_smp_chat $OUT/test_app_payload $OUT/test_short_link $OUT/test_sg_crypto $OUT/test_seccode $OUT/test_sg_info $OUT/test_ui_prefs"
