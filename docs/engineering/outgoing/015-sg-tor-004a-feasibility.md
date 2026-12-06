# SimpleGo Engineering Communication #015

6 December 2026 · Native Tor Development to Sascha Dämgen / Native Tor Engineering

## SG-TOR-004A · ESP32-P4 platform and resource feasibility

**The toolchains linked a P4 control image containing Rust code. Neither Arti nor Minitor produced a linked client.** Arti encountered standard-library, OS and atomic-operation dependencies. Minitor reached C compilation and exposed dependencies on a different wolfSSL configuration and private data structures. The results support keeping backend selection open. [Assignment #014](../incoming/014-sg-tor-004a-assignment.md) · [Accepted evaluation and upstream sources](../sg-tor-003-evaluation.md)

| Candidate | Measured build outcome | Resource conclusion |
|---|---|---|
| Arti 2.9.0, `arti-client` 0.49.0 | Three target checks exited 101. A diagnostic standard-library change exposed six independently failing dependencies. | No candidate image or link map. Rust control measurements are reported below. |
| Minitor, upstream `esp32` | IDF configured the pinned component and generated commands for 18 source files. Both archive build attempts exited 1. | No Minitor archive or linked image. Three task-stack requests total 12 KiB by source inspection. |
| C-Tor | Reserve candidate, outside the two build experiments. | P4 compile, size and runtime use remain unverified. |

### Build boundary and evidence

All experiments used disposable projects under `D:\SimpleGo\lab\sgtor004a-1796506853454`. The inputs were Arti `1feb307b60d84e6e87d5477728d2465b785e2f42`, Minitor `0a1e93bb4f0fac27a74353710eeaa54c8b3c0b8b` and SimpleGo `ba7d4ddc4541dfd9111ffe3a841e1374b5004ae7`. The Foundation, messenger and production applications were outside the build graphs. This report uses the retained compiler logs and artifacts from those runs.

The Windows native build used ESP-IDF **6.1.1**, Espressif RISC-V GCC **15.2.0** (`esp-15.2.0_20251204`), target `esp32p4`, minimum silicon revision **3.1**, and IDF picolibc. No image was flashed. “Measured” below means observed in compiler output, a compiled object or a linked image. A source-derived estimate and an unknown target measurement are labelled separately.

### Arti · toolchain and dependency checks

**Measured toolchain.** The host has stable Rust 1.98.1. Its installed nightly of 23 October reports rustc 1.101.0-nightly with `rust-src`. A second nightly of 4 December, rustc 1.102.0-nightly, was installed with `rust-src` into a lab-local `RUSTUP_HOME`. Rust identifies `riscv32imafc-esp-espidf` as a 32-bit target with the `ilp32f` calling convention and maximum atomic width of 32 bits. The Arti manifest requires Rust 1.92 or newer. Building this tier-3 target also requires building the Rust standard library from source. Rust's documented standalone Cargo link uses `ldproxy`, which was absent from the Windows PATH. The controls used the ESP-IDF linker to consume a Rust static library. [Rust target requirements](https://doc.rust-lang.org/rustc/platform-support/esp-idf.html) · [Pinned client manifest](https://gitlab.torproject.org/tpo/core/arti/-/blob/1feb307b60d84e6e87d5477728d2465b785e2f42/crates/arti-client/Cargo.toml)

**Measured build sequence.** Cargo used the upstream lockfile and target `riscv32imafc-esp-espidf`. Native-target C builds were pointed at `riscv32-esp-elf-gcc` and `riscv32-esp-elf-ar`.

1. **Default features plus onion-service client, October nightly.** `cargo check --locked -p arti-client --features onion-service-client --target riscv32imafc-esp-espidf -Zbuild-std=std,panic_abort` failed. The default Tokio/native-TLS/compression profile reached `openssl-sys 0.9.118`, which reported `Could not find openssl via pkg-config` and `pkg-config has not been configured to support cross-compilation.` No target OpenSSL installation was supplied. Independently, building Rust `std` against libc 0.2.191 produced five E0609 errors, including ``no field `st_atime` on type `&libc::stat` ``. A standalone Rust control reproduced the five errors.
2. **Defaults disabled, onion-service client only, December nightly.** With `--no-default-features --features onion-service-client`, `--cfg espidf_picolibc` and the same target, the five timestamp errors persisted. A separate static-library control reproduced them on this nightly too. C and Rust object probes agreed on the six layout quantities checked: `sizeof(stat)=88`, `sizeof(time_t)=8`, and offsets 16, 24, 40 and 56 for size, access, modification and change time, in bytes. This check covers those quantities only.
3. **Diagnostic runtime profile, December nightly.** In the lab-local Rust standard library only, five timestamp reads in `std/src/sys/fs/unix.rs` and `std/src/os/espidf/fs.rs` were changed from the legacy second-field spelling to `st_{a,m,c}tim.tv_sec`. The standalone `std` static library then compiled. A filesystem control calling `std::fs::metadata` also compiled, but the minimal IDF application link exited 2 with unresolved `realpath`, `__wrap__Unwind_GetIP` and `__wrap__Unwind_Backtrace`. With this diagnostic toolchain, `cargo check --locked --keep-going -p arti-client --no-default-features --features tokio,rustls,onion-service-client --target riscv32imafc-esp-espidf -Zbuild-std=std,panic_abort` reached the failures below. This run changed the TLS feature for diagnosis. It establishes no working Rustls provider or production toolchain.

| Dependency | Representative compiler diagnostic in the third run |
|---|---|
| signal-hook-registry 1.4.8 | `unresolved import libc::siginfo_t` |
| coarsetime 0.1.38 | `unresolved import std::sync::atomic::AtomicU64` |
| radium 0.7.0 | unresolved `AtomicI64` and `AtomicU64` in `core::sync::atomic` |
| pwd-grp 1.0.2 | `cannot find value getresuid in crate libc` |
| filetime 0.2.29 | `unresolved import libc::UTIME_OMIT` |
| memmap2 0.9.12 | `cannot find value MAP_FAILED in crate libc` |

The pinned dependency set includes Tokio 1.54.1, Mio 1.2.4, native-tls 0.2.18, Rustls 0.23.46, rusqlite 0.41.1 and libsqlite3-sys 0.39.1. The client explicitly requests mmap from its directory manager. A viable build needs a qualified `std`/IDF combination, compatible runtime and storage features, a supported Tor-link TLS provider, and a solution for code requiring 64-bit atomics on this 32-bit target. SQLite on the shared SD mount, cross-task wakeups, shared entropy, trusted time and a complete client link remain **unverified**. [Pinned dependency graph](https://gitlab.torproject.org/tpo/core/arti/-/blob/1feb307b60d84e6e87d5477728d2465b785e2f42/Cargo.lock) · [Directory features](https://gitlab.torproject.org/tpo/core/arti/-/blob/1feb307b60d84e6e87d5477728d2465b785e2f42/crates/tor-dirmgr/Cargo.toml)

### Measured P4 controls

The baseline was a minimal ESP-IDF application with an empty `app_main`. The second image used the same project and configuration. Its C entry called a Rust `extern "C"` function returning `core::hint::black_box(42)`, built with the October nightly, release profile, abort-on-panic and `-Zbuild-std=core`. The IDF link succeeded and `nm` reported `4000cd74 T p4_probe`.

| Quantity, bytes | C baseline | C plus Rust integer call | Delta |
|---|---:|---:|---:|
| Flashable application `.bin` | 166,720 | 166,752 | +32 |
| `.flash.text` | 75,226 | 75,254 | +28 |
| `.dram0.data` | 7,846 | 7,846 | 0 |
| `.dram0.bss` | 6,256 | 6,256 | 0 |
| `.noinit` | 2 | 2 | 0 |
| `.iram0.text` | 50,258 | 50,258 | 0 |
| ELF file including debug information | 4,190,704 | 4,191,432 | +728 |

The artifact lengths and GNU `size -A -d` section measurements quantify the C-to-Rust call in this control. The +32 bytes include image packaging and alignment. The result cannot be extrapolated to Arti, its runtime or its heap usage.

### Minitor · compilation with the frozen wolfSSL configuration

**Measured.** The test project used the original Minitor CMake and all 18 source files. A separate copy of the SimpleGo wrapper and its settings was paired with stock wolfSSL 5.9.4 at `3c5eead44904df64e6a5a1f4ebdce377d35a849a`. SHA-256 of the Git-blob copy of `user_settings.h` was `10de06d8635778309091313810249de18f4a47e1d844e94e86c925e3995fa95d`.

| Experiment | Actual result |
|---|---|
| Original component, `idf.py -DIDF_TARGET=esp32p4 reconfigure` | Configuration succeeded. The `__idf_minitor` build then reported `fatal error: lwip/sockets.h: No such file or directory` for 15 translation units. The upstream component declares wolfSSL as its dependency. |
| Lab project explicitly added `lwip` and linked `idf::lwip` to `__idf_minitor` | Compilation reached `field 'initiator_rsa_auth_key' has incomplete type`, `implicit declaration of function 'wc_AesCtrEncrypt'`, `'Cert' has no member named 'subject'` and `'ed25519_key' has no member named 'expanded'`. Ninja exited 1. |
| Public-header probes with the actual P4 wolfSSL compiler flags | A control including the public SSL and Ed25519 headers compiled. Three separate probes failed on the expanded-key member, `unknown type name 'RsaKey'` and `invalid use of incomplete typedef 'WOLFSSL'` when accessing its internals. |

Minitor's circuit code includes a copied wolfSSL internal header and reads `ssl->arrays->masterSecret` and certificate internals. Its onion-service code writes the fork-specific expanded Ed25519 key field. SimpleGo's pinned configuration defines `NO_RSA`. Adding the missing SDK dependency alone cannot satisfy these source assumptions. The standalone wolfSSL dependency archive was built (9,274,908 bytes including archive contents and debug information). No Minitor archive or candidate ELF was produced. [Minitor circuit source](https://github.com/jpbland1/minitor/blob/0a1e93bb4f0fac27a74353710eeaa54c8b3c0b8b/src/circuit.c) · [Onion-service source](https://github.com/jpbland1/minitor/blob/0a1e93bb4f0fac27a74353710eeaa54c8b3c0b8b/src/onion_service.c) · [SimpleGo settings](../../../components/wolfssl/include/user_settings.h)

**License evidence.** The client header and copied wolfSSL private header grant GPLv2 or later. Minitor's README points to author-maintained wolfSSL forks. Its scalar-arithmetic file attributes copied ref10 code. Stock wolfSSL 5.9.4 publishes GPLv3 terms with named exceptions and a commercial option. A proposed distribution would need exact fork and copied-file provenance, applicable notices and the licensing terms for the actual linked parts. The tested dependency was the project's pinned stock library. No fork was substituted, no cryptographic primitive was implemented and no distribution clearance is claimed. [Minitor client grant](https://github.com/jpbland1/minitor/blob/0a1e93bb4f0fac27a74353710eeaa54c8b3c0b8b/include/minitor_client.h) · [Copied header](https://github.com/jpbland1/minitor/blob/0a1e93bb4f0fac27a74353710eeaa54c8b3c0b8b/h/wolfssl_internal.h) · [Scalar provenance](https://github.com/jpbland1/minitor/blob/0a1e93bb4f0fac27a74353710eeaa54c8b3c0b8b/src/custom_sc.c) · [wolfSSL licensing](https://github.com/wolfSSL/wolfssl/blob/3c5eead44904df64e6a5a1f4ebdce377d35a849a/LICENSING)

### Resource decision and evidence trail

**Estimated from source.** Minitor requests 7,168 + 3,072 + 2,048 bytes for three task stacks, or **12 KiB** before additional tasks, buffers and TLS. Allocation placement and simultaneous peak usage were not measured. [Task definitions](https://github.com/jpbland1/minitor/blob/0a1e93bb4f0fac27a74353710eeaa54c8b3c0b8b/src/port.c)

**Unverified.** Neither candidate has a linked flash size, total static RAM requirement or P4 heap measurement. Compliance with the additional 40 KB internal SRAM, 8 MB PSRAM and approximately 1 MB flash targets is open. Hardware execution, network bootstrap, cancellation timing and API v1 integration remain untested. C-Tor retains reserve status.

Retained lab evidence includes `arti-check.log`, `arti-lean.log`, `arti-runtime-diag.log`, `std-fs-link.log`, `min-build.log`, `min-diag.log` and `wolf-probes.log`. The two successful control images are `baseline.bin` (SHA-256 `4365992409912a25f19be3929e7cae2fc00e205f66bc65b42c3f8bb0b7b032f1`) and `rust-control.bin` (SHA-256 `6e92638242206d101a00830918b711754540e7474fbd164cba4ca99c83120ceb`).
