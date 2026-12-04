# Host tests (C)

Small C tests that run the firmware sources on a PC. Build with Git Bash and
MinGW gcc:

```bash
IDF_PATH=/path/to/esp-idf-v5.5.x ./build.sh [outdir]
```

| Program | What it checks |
|---------|----------------|
| `test_pq_commit` | A message whose body fails the AES-GCM check leaves the ratchet (including its post-quantum KEM state) unchanged and writes nothing to NVS. An authentic message commits the PQ step and saves it. Prints `PASS` or `FAIL`. X448, sntrup761 and NVS are deterministic stubs (`stub/`). |
| `tls_client HOST PORT KEYHASH [flip]` | Runs `main/net/smp_tls.c` against a relay: wolfSSL handshake, CA pinned by keyHash, then reads the server hello and checks that its sessionId equals tls-unique. `flip` changes one bit of the keyHash, which must be refused. Prints one `RESULT:` line. |
| `test_smp_cmd` | SMP command encoding by negotiated version (`main/protocol/smp_cmd.c`): NEW below and from SMP 9 (`'0' 'S' 'T'/'F'`), IDS with and without `sndSecure` and with every length checked, SKEY, the authorised SEND transmission and its signed bytes, the confirmation's private header (`'_'` or `'K'` + key), the reply-queue info with mode `'M'`, the queue-mode parameter of a link (`q=m`, `k=s`), and the retry pause. Prints one line per case and `PASS` or `FAIL`. |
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
