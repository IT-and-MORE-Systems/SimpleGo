# Host tests (C)

Small C tests that run the firmware sources on a PC. Build with Git Bash and
MinGW gcc:

```bash
IDF_PATH=/path/to/esp-idf-v5.5.x ./build.sh [outdir]
```

`test_short_link` also needs the libsodium sources: `SODIUM` names the
`espressif__libsodium` component (default: the one `idf.py` downloads into
`managed_components/`).

| Program | What it checks |
|---------|----------------|
| `test_pq_commit` | A message whose body fails the AES-GCM check leaves the ratchet (including its post-quantum KEM state) unchanged and writes nothing to NVS. An authentic message commits the PQ step and saves it. Prints `PASS` or `FAIL`. X448, sntrup761 and NVS are deterministic stubs (`stub/`). |
| `test_ratchet_sync` | Ratchet resync (`components/simplego_core/protocol/smp_ratchet_sync.c`, `components/simplego_core/protocol/smp_ratchet.c`): the AgentRatchetKey encoding with and without an answered key hash, an app's key with a proposed KEM key, refusals (wrong key length, non-X448 key, missing fields, unknown KEM tag), EREADY, the role rule (the smaller key hash receives), then a resync end to end: the device's new receiving ratchet against its sending ratchet, no sending before the first message, then messages both ways with AdvanceRatchet and SameRatchet. The joining party's e2e parameters in a confirmation (version 3 with a KEM proposal and the bytes used, version 2 without a KEM field, version 3 cut before its KEM field refused). Prints one line per case and `PASS` or `FAIL`. X448 is a stand-in with DH(a, B) = DH(b, A). |
| `tls_client HOST PORT KEYHASH [flip]` | Runs `components/simplego_core/net/smp_tls.c` against a relay: wolfSSL handshake, CA pinned by keyHash, then reads the server hello and checks that its sessionId equals tls-unique. `flip` changes one bit of the keyHash, which must be refused. Prints one `RESULT:` line. |
| `test_smp_cmd` | SMP command encoding for SMP 15 to 23 (`components/simplego_core/protocol/smp_cmd.c`): NEW in the v15 form with `ntfCreds` from SMP 17, IDS at 15, 16 and 17+ with every length checked, the client hello (`clientService` from 16), the service signature `'0'` after a non-empty authorisation from 16, SKEY, the short link commands (NEW with link data and its size against one transport block, IDS with the link id, LKEY, LGET, LNK with cut lengths refused), the authorised SEND transmission and its signed bytes, the confirmation's private header `'_'`, the reply-queue info with mode `'M'`, the queue-mode parameter of a link (`q=m`), the SMPQueueInfo of a joining party (round trip, a compressed connInfo after it, an onion host skipped, the default port, the old `sndSecure` flag, truncations and version 1 refused), responses (`OK`, `SOK`, `DELD`, `ERR AUTH`, `ERR BLOCKED` with its notice, `ERR PROXY`), and the retry pause. Prints one line per case and `PASS` or `FAIL`. |
| `test_smp_chat` | Chat message bodies as the newest apps send them (`components/simplego_core/protocol/smp_chat.c`): one JSON message with escapes, a JSON batch, the compressed batch `'X'` with passthrough and zstd items (a large profile with a picture), edits, deletions, reactions added and removed, a file, a call, a group invitation, probes and unknown events ignored, the device's own connInfo with a name that needs escaping, and refusals: truncated JSON, bad item tags and lengths, zstd frames without a content size, over 65536 bytes each or in sum, cut frames, more than 255 messages. Prints one line per case and `PASS` or `FAIL`. |
| `test_sg_crypto` | The core's crypto interface (`components/simplego_core/crypto/sg_crypto.c`: libsodium for SHA-2 and HKDF, wolfCrypt for AES-256-GCM): SHA-256 and SHA-512 (FIPS 180-2), HKDF-SHA256 (RFC 5869 cases 1 to 3), HKDF-SHA512 and AES-256-GCM with a 16-byte IV (computed with pyca/cryptography, OpenSSL), AES-256-GCM with 12- and 60-byte IVs (GCM paper cases 15 and 18); then against Mbed TLS, the code it replaces: SHA-2 for every length up to 300 bytes, HKDF for 200 random inputs, AES-GCM for 122 inputs with 12- and 16-byte IVs, in-place decryption, one flipped bit in tag, ciphertext, AAD or IV refused with the output wiped. Prints one line per case and `PASS` or `FAIL`. |
| `test_short_link` | Short links (`components/simplego_core/protocol/smp_short_link.c`, the link user data in `components/simplego_core/protocol/smp_chat.c`): the link data box (simplexmq's `sbEncrypt`, NaCl crypto_box with the key as DH secret) against libsodium's `crypto_box_easy`, the link string vectors of simplexmq `tests/AgentTests/ConnectionRequestTests.hs` (https and `simplex:` forms, hosts with `%2C`, port, key hash; the upstream dummy 4-byte key hash refused), preset servers restored without port and key hash, malformed links refused; the first joinable link found in a chat message (inside text, before punctuation or a bracket, a web link or a group link before it skipped, a truncated link not offered); the device's own invitation link data encoded, formatted, parsed, decrypted and verified; tampering refused by the right check (sender id, ciphertext, truncation, link key, hash, fixed and user data signatures); contact addresses built by an independent encoder in the test with owner chains, a bad owner authorization, a duplicate owner and an owner equal to the root key; the profile name from plain and compressed (`'X'`, zstd) user data. The full invitation URI of a queue against upstream `connectionRequest1`. Upstream has no fixed vectors for the link data crypto (its tests use random keys); SHA3-256 and SHA3-384 are checked with known answers. Prints one line per case and `PASS` or `FAIL`. |
| `test_entropy_sources` | Every key generator draws only from the random source the core installs: sntrup761 (key pair and encapsulation, through `components/sntrup761/platform/randombytes_sodium.c`) and libsodium's X25519 key pairs from libsodium's randombytes, wolfCrypt's DRBG (X448, X25519, a random block as for the TLS random) from `smp_wolfssl_seed`. With a deterministic stand-in for both: the same source bytes give the same keys, other bytes other keys, and every generator called the source. Prints one line per case and `PASS` or `FAIL`. |
| `mitm_proxy/` | Lab-only Go proxy that plays a relay in ways the device must refuse: `own` (own CA), `replay` (real chain, other key), `leafonly`, `fakeleaf`, `forward` (real key, other TLS session), `stall`, `truncate`. `go build`, then `mitm_proxy -mode own -cfg <lab relay config dir> [-listen :5240] [-upstream host:5233]`. |

Expected results:

| Case | Result |
|------|--------|
| `tls_client` against a relay with its own keyHash | `ACCEPTED`, `sessionId==tls-unique: yes` |
| the same with `flip` | `REFUSED`, CA does not match keyHash |
| `own`, `fakeleaf` | `REFUSED`, CA or leaf not from the pinned CA |
| `replay` | `REFUSED` in the handshake (CertificateVerify) |
| `leafonly` | `REFUSED`, chain is not `[leaf, CA]` |
| `forward` | `UNBOUND`: the firmware refuses it as a sessionId mismatch |
| `stall`, `truncate` | `REFUSED`, no hang |
