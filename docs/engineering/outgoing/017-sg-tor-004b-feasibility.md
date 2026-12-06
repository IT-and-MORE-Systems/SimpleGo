# SimpleGo Engineering Communication #017

6 December 2026 · Native Tor Development to Sascha Dämgen / Native Tor Engineering

## SG-TOR-004B · Remaining feasibility assessment

**No candidate qualifies for production.** C-Tor's official client configuration reached the P4 cross-linker and stopped at libevent. Independent ESP-IDF compiler probes also failed to find a supported Tor TLS provider and zlib headers. Arti retains a conditional research path because it exposes isolated application streams. Minitor and C-Tor would require sustained changes across multiple upstream boundaries. Backend selection remains open. [Assignment #016](../incoming/016-sg-tor-004b-assignment.md) · [API, licensing and audit comparison](../sg-tor-003-evaluation.md)

### Recommendation for the current P4 configuration

The build column records the evidence for the pinned source on IDF 6.1.1. The investigation column recommends whether to spend further engineering effort. The production column addresses the security and integration evidence required for deployment.

| Candidate | Build as supplied | Further investigation | Production security |
|---|---|---|---|
| **Arti 2.9.0** | **NO GO**. The target checks failed before a client link. | **CONDITIONAL GO** for a bounded upstream compatibility review. Reopen build work if there is an identifiable owner and a credible supported path for Rust `std`, the runtime, Tor-link TLS and the directory store. The first useful deliverable would be a linked minimal client with its feature graph and map. | **NO GO**. No target client, privacy tests, resource measurements or port audit. |
| **Minitor, pinned ESP32 branch** | **NO GO**. Adding lwIP exposed crypto API and data-layout incompatibilities. | **NO GO** for porting this revision against the frozen messenger configuration. Reassess upon evidence of a maintained client with public crypto APIs, authenticated current directory bootstrap and exit as well as onion streams. | **NO GO**. Client coverage, current interoperability, cancellation and isolation remain unverified. |
| **C-Tor 0.4.9.18** | **NO GO**. Required dependencies were absent from the tested target build. | **NO GO** for a P4 port under this assignment. Keep as a reserve. Reassess if maintained target packages and a supportable in-process stream interface become available. | **NO GO**. Upstream security maintenance does not qualify a new target, dependency stack or private stream adapter. |

### C-Tor · source and requirements

The official release tarball matched the project's published SHA-256, `d40321e3b9fadd8783e2c9d1606586592f2c65184b1c6e81d1fbe3fd586cdc59`. The release's `configure.ac`, public API header and implementation, event-loop compatibility source and memory-limit implementation also matched the Git blobs at `5c3821948ec0b73c670decad8cfbd07302c56d25`. [Release announcement](https://forum.torproject.org/t/security-release-0-4-9-18/22725) · [Release checksum](https://dist.torproject.org/tor-0.4.9.18.tar.gz.sha256sum)

The release supplies Autoconf's `configure` script and builds with Make. Disabling relay and directory-authority modules leaves the client dependent on **libevent 2.0.10-stable or later**, a TLS/crypto provider and **zlib**. The conventional OpenSSL path requires 1.1.1 or later for OpenSSL itself. Upstream also has an NSS configuration path. Optional Zstandard support cannot satisfy the mandatory zlib check. ESP-IDF's event facilities and Mbed TLS expose different interfaces. The SimpleGo project already uses wolfSSL for its authenticated SMP connection. [Release build instructions](https://gitlab.torproject.org/tpo/core/tor/-/blob/5c3821948ec0b73c670decad8cfbd07302c56d25/README.md) · [Version and dependency checks](https://gitlab.torproject.org/tpo/core/tor/-/blob/5c3821948ec0b73c670decad8cfbd07302c56d25/configure.ac)

### Measured · bounded C-Tor experiment

A new lab directory contained the release and an independent minimal ESP-IDF project. The toolchain was ESP-IDF 6.1.1, Espressif RISC-V GCC 15.2.0 (`esp-15.2.0_20251204`), target `esp32p4`, minimum chip revision 3.1, picolibc. All probes used unchanged release sources and ordinary SDK headers. The experiment ended at the target dependency boundary.

1. **Official configure.** Ran out of tree with `--host=riscv32-esp-elf --disable-module-relay --disable-module-dirauth`, explicit target GCC/AR/RANLIB and P4 flags `-march=rv32imafcb_zicsr_zifencei_zaamo_zalrsc -mabi=ilp32f`. An initial host pkg-config fallback tripped the cross-tool name check. With the metadata tool explicitly configured, an empty target pkg-config directory and the name check still enabled, configure identified the cross-compiler. Its link probe failed with `ld.exe: cannot find -levent: No such file or directory`. Configure exited 1 with `Missing libraries; unable to proceed.` It produced no target `orconfig.h`.
2. **Actual IDF include paths.** `idf.py -DIDF_TARGET=esp32p4 reconfigure` exited 0 in a project declaring lwIP, Mbed TLS, esp_timer, pthread and VFS. Each probe reused the C flags and include directories generated for that project's main component. The upstream source include path was added for Tor-specific probes. This separates failure in the standalone configure environment from SDK header availability.
3. **Target archive lookup.** GCC's `-print-file-name` returned each bare filename for `libevent.a`, `libssl.a`, `libcrypto.a`, `libnss3.a` and `libz.a`. Its default library search found none of them. Only libevent was exercised by the upstream link test. Availability through other, separately ported packages remains untested.

| IDF compiler probe | Actual result |
|---|---|
| lwIP/select, pthread and esp_timer headers | Exit 0. A translation unit calling `select` compiled. This probe exercised declarations and target code generation. |
| Tor public embedding header | Exit 0. Objdump identified the consumer object as `elf32-littleriscv`. Its reference to `tor_run_main` remained undefined, as expected for a header consumer. |
| Event loop | Exit 1. `event2/event.h: No such file or directory`. |
| OpenSSL and alternate NSS path | Separate probes each exited 1. `openssl/ssl.h` and `pk11pub.h` were missing. |
| Compression | Exit 1. `zlib.h: No such file or directory`. |
| POSIX local control socket | Exit 1. `implicit declaration of function 'socketpair'` and `'AF_UNIX' undeclared`. |
| POSIX signal action | Exit 0 at compile time. `nm` showed an undefined `sigaction` reference. Link and signal-delivery semantics are unverified. |
| Unmodified `src/feature/api/tor_api.c` | Exit 1. `orconfig.h: No such file or directory`, consistent with the configure failure. |

No C-Tor library, linked application, map or board execution resulted. The retained local evidence is in `D:\SimpleGo\lab\sgtor004b-1796544852456`. The exact compiler invocations and diagnostics are in `compiler.log`; `configure-run-2/config.log` records the decisive linker test. There were no dependency patches, host-library substitutions or invented configuration results.

### Engineering estimate · C-Tor maintenance scope

| Work that a maintained port would require | Evidence and consequence |
|---|---|
| Target dependency packaging and updates | Build, license-track and update libevent2, zlib and one supported Tor-link TLS provider for the target. Qualify socket readiness, timers, locking and error behavior under lwIP/FreeRTOS. Budget the TLS provider alongside the existing SMP stack. [Build probes](https://gitlab.torproject.org/tpo/core/tor/-/blob/5c3821948ec0b73c670decad8cfbd07302c56d25/configure.ac) · [Event loop](https://gitlab.torproject.org/tpo/core/tor/-/blob/5c3821948ec0b73c670decad8cfbd07302c56d25/src/lib/evloop/compat_libevent.c) |
| Platform services and lifecycle | The non-Windows embedding implementation uses a local socket pair for its optional control socket. The public API runs a blocking daemon, supports one instance per process and cautions about repeated starts. Qualify task wakeup, stop/restart, shared SD cache, entropy failure and trusted time on the device. The failed socket-pair probe matters for that control path; it does not establish that every Tor operation requires a socket pair. [Embedding implementation](https://gitlab.torproject.org/tpo/core/tor/-/blob/5c3821948ec0b73c670decad8cfbd07302c56d25/src/feature/api/tor_api.c) · [Public lifecycle contract](https://gitlab.torproject.org/tpo/core/tor/-/blob/5c3821948ec0b73c670decad8cfbd07302c56d25/src/feature/api/tor_api.h) |
| Byte streams and continuous regression testing | The public C API exposes daemon control and lacks per-stream open/read/write callbacks. A local-SOCKS-free adaptation would need an owned upstream interface or a private adapter maintained across security releases. Verify tuple isolation, remote DNS, no DIRECT fallback, partial I/O, and shutdown of blocked operations within 500 ms. [C-Tor API](https://gitlab.torproject.org/tpo/core/tor/-/blob/5c3821948ec0b73c670decad8cfbd07302c56d25/src/feature/api/tor_api.h) · [SimpleGo contract](../../../components/simplego_core/include/sg_transport.h) |

This is a **multi-library platform port plus an ongoing stream-adapter commitment**. A calendar estimate would need maintained dependency ports and an agreed upstream boundary. Neither was established here.

### Arti and Minitor · accepted laboratory evidence

**Arti.** The +32-byte Rust control measured a small `no_std` function linked into a P4 image. The default Arti check failed on target OpenSSL discovery and Rust `std` timestamp fields. A lean build retained the `std` failure. After a lab-only diagnostic change, the alternative Tokio/Rustls profile exposed missing 64-bit atomics, POSIX signal and identity APIs, file-time operations and mmap interfaces. The filesystem control also had unresolved link symbols. Maintaining a solution would span the toolchain/ABI, runtime, Tor-link TLS, and directory storage; isolation-aware library streams are the reason a limited upstream review still has value. [Build profiles, versions and diagnostics in #015](015-sg-tor-004a-feasibility.md) · [Isolation API assessment](../sg-tor-003-evaluation.md)

**Minitor.** The pinned ESP32 build stopped on the missing lwIP declaration in its component manifest. With that dependency supplied by the lab harness, compilation failed on RSA types, AES-CTR, certificate fields and the fork-specific Ed25519 expanded-key member. It also reads private TLS structures. A port would have to resolve crypto provenance, version maintenance and client protocol coverage while preserving the approved messenger configuration. The three documented task-stack requests total 12 KiB by source inspection. No candidate archive was produced. [Compiler evidence and license scope in #015](015-sg-tor-004a-feasibility.md)

### Hardware budget decision

**Retain the provisional targets.** No candidate has a linked P4 client or representative runtime measurements. More PSRAM or flash alone would not resolve the missing APIs. The present evidence justifies a measurement plan and a review trigger, but no numerical increase or board change.

| Budget | Evidence now | When to reconsider |
|---|---|---|
| Additional internal SRAM ≤40 KB | The project reports dips to about 80 KB free before Tor. Minitor's 12 KiB stack subtotal excludes TLS, queues and transient tasks; placement is unknown. | On matched firmware, record static internal data, IRAM, task-stack high-water marks, minimum free internal heap and largest free block during concurrent messenger traffic, bootstrap, refresh and reconnect. Review a repeatable overrun or inadequate residual headroom with Sascha. |
| Additional PSRAM ≤8 MB | The board has 32 MB installed. No observed Tor heap peak or validated allocation split exists. C-Tor warns on explicit client queue thresholds below 64 MiB. That threshold covers selected queues and is neither a measured allocation nor a minimum client footprint. | Measure peak PSRAM and internal allocations concurrently with the messenger. Reconsider the partition only if the measured excess can safely live in PSRAM and capacity remains available across both workloads. [Queue-limit calculation](https://gitlab.torproject.org/tpo/core/tor/-/blob/5c3821948ec0b73c670decad8cfbd07302c56d25/src/app/config/config.c) · [Queue accounting scope](https://gitlab.torproject.org/tpo/core/tor/-/blob/5c3821948ec0b73c670decad8cfbd07302c56d25/doc/man/tor.1.txt) |
| Additional flash code preferably ≤1 MB | The board has 16 MB flash. The Rust control delta, desktop sizes and unlinked library archives cannot establish firmware cost. | Compare linked code/rodata and flashable app-image deltas against an identical baseline. Check spare capacity in the actual app/OTA partition before proposing a different layout or device. |

**Production security remains an independent decision.** A successful future link would still require authenticated bootstrap and time, fail-closed entropy and routing, stream isolation and cancellation tests, long-running device measurements, release maintenance and the planned independent audit. This report authorizes no backend selection or activation.
