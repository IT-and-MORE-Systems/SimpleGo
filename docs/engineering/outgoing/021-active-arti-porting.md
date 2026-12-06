# SimpleGo Engineering Communication #021

**From** Native Tor Development

**To** Sascha Dämgen, Native Tor Engineering

**Date** 6 December 2026

**Reference** [Assignment #020](../incoming/020-active-arti-porting.md) and [Rust platform baseline #019](019-sg-tor-004c-rust-platform.md)

The isolated ESP32-P4 build produced a **522,576-byte application image** that links Arti's Tokio/Rustls runtime, monotonic coarse clock and timer. The client profile compiled the real unbootstrapped `TorClient` constructor, onion-service client support, compression and SQLite into a **14,092,108-byte static archive**. Its final ELF link exited **2** with ten unresolved filesystem and identity symbols. Neither application was run. Production backend selection remains open.

## Build evidence

Arti release 2.9.0, Git revision `1feb307b60d84e6e87d5477728d2465b785e2f42`, contains `arti-client` and `tor-rtcompat` 0.49.0. The host used the #019 unmodified `nightly-2026-10-19`, target `riscv32imafc-esp-espidf`, rebuilt `std,panic_abort`, both time64 and picolibc cfgs, Espressif GCC 15.2.0, and IDF 6.1.1 configured for minimum P4 revision 3.1. The final C builds used IDF's generated single-float ABI and picolibc flags. The release Rust profile uses LTO. [Pinned Arti source](https://gitlab.torproject.org/tpo/core/arti/-/tree/1feb307b60d84e6e87d5477728d2465b785e2f42) · [Reproduction commands and sources](../../../experiments/arti-p4/README.md)

| Stage | Actual outcome |
| --- | --- |
| Unmodified locked client graph on #019 | `cargo check --keep-going` reproduced errors in signal-hook-registry, coarsetime, pwd-grp, filetime, radium and memmap2. |
| Patched client graph | `Checking arti-client v0.49.0` followed by ``Finished `dev` profile [unoptimized + debuginfo] target(s) in 25.32s``. Selected features were Tokio, Rustls, onion-service client and compression. |
| Runtime control, final release archive | Cargo exited 0 in 21.00 s. Archive size 1,146,230 bytes. The first IDF link missed `realpath`, `poll` and `eventfd`. The IDF libraries contain all three. Declaring the prebuilt archive's component dependencies resolved them. The C entry registers the official eventfd VFS. |
| Runtime control, final IDF link | Exit 0. Esptool printed `Successfully created ESP32-P4 image.` Readelf identified ELF32, RISC-V, RVC and single-float ABI. The exported Rust entry retains runtime creation and a one-millisecond timer. |
| Client constructor, final release archive | Cargo exited 0 and printed ``Finished `release` profile [optimized] target(s) in 2m 21s``. The entry selects manual bootstrap and calls `create_unbootstrapped()`. Cargo resolved Tokio 1.54.1, Rustls 0.23.46, rusqlite 0.41.1, libsqlite3-sys 0.39.1 and SQLite 3.54.1. |
| Client constructor, final IDF link | `FAILED: arti_runtime_probe.elf`. GNU ld reported the ten undefined references below. IDF exited 2 before producing a client image. |
| Clean materialization | Preparation succeeded in a second checkout. All 192 compared inputs matched after newline normalization, including the lockfile, overlay sources, probe and IDF harness. Locked offline Cargo metadata and the client dependency tree resolved there. |

## Implemented changes

All build inputs are in [the laboratory directory](../../../experiments/arti-p4/). Preparation verifies the five registry archives against the original Arti lockfile before applying the patch. The patched graph is pinned by the resulting lockfile. These adaptations are local to the experiment.

| Dependency or component | Change and consequence |
| --- | --- |
| Arti directory manager | Removed the explicit `mmap` feature from the laboratory client. Arti's existing buffered UTF-8 read path now handles directory input. This removes memmap2 from the target graph and can increase peak heap usage. |
| async_executors 0.7.0 / Tokio | Kept Tokio's network driver and timer. Removed the subprocess feature pulled in by `tokio_io`. The normal client graph no longer includes signal-hook-registry. |
| radium 0.7.0 / coarsetime 0.1.38 / Arti | Corrected radium's target table for RV32IMAFC. Routed unsupported 64-bit atomics to maintained portable-atomic 1.15.0 in the clocks and Arti's bandwidth, circuit, channel, guard and protocol bookkeeping. The code retains the 64-bit values and existing memory orderings. The ESP-IDF coarse instant reads `CLOCK_MONOTONIC` and checks the result before consuming it. Wall-clock correction must not move this clock. Multicore contention and timer behavior need hardware measurements. [portable-atomic](https://github.com/taiki-e/portable-atomic) |
| pwd-grp 1.0.2 / fs-mistrust 0.16.2 | Excluded unavailable saved-ID operations through pwd-grp's existing platform gate and widened native 16-bit IDs for Arti's 32-bit comparisons. A protected open requiring no-follow returns `Unsupported` before opening the file. Other identity lookups and permission checks still run or propagate their errors. |
| filetime 0.2.29 | Excluded unavailable Unix timestamp helpers on ESP-IDF. The symlink setter returns `Unsupported`. The pinned Rust standard library also returns `Unsupported` for handle-based timestamp updates on ESP-IDF. Arti's state-directory expiry path needs a working, tested mtime update. |
| SQLite | With the default C compiler include paths, bundled SQLite stopped at `sys/ioctl.h`. Using IDF's headers exposed `sys/mman.h`; disabling WAL and mmap exposed `dlfcn.h`. Also omitting dynamic extension loading completed the release archive. The selected configuration uses the rollback journal and preserves SQLite's locking and synchronization requirements. [SQLite compilation options](https://www.sqlite.org/compile.html) |

## Remaining blockers and security limits

- **Client ELF.** Missing identity functions are `getuid`, `geteuid`, `getgid`, `getegid`, `getgroups`, `getpwnam_r`, `getpwuid_r` and `getgrnam_r`. Path handling also requires `lstat` and `readlink`. Returning constant identities or following a link in place of inspecting it would invalidate the storage checks.
- **State on microSD.** IDF 6.1.1's FatFS VFS returns success for `F_SETLK`, `F_SETLKW` and `F_GETLK` as no-ops. It also synthesizes permissive Unix mode bits. A successful SQLite compile establishes neither exclusive ownership nor crash consistency. The next implementation step is a storage design with enforceable ownership, path confinement, locking and expiry semantics. Its acceptance tests need competing access, media removal, power interruption and recovery. [ESP-IDF FatFS implementation](https://github.com/espressif/esp-idf/blob/v6.1.1/components/fatfs/vfs/vfs_fat.c)
- **TLS and Tor.** The harness selects Arti's Rustls runtime but installs no TLS `CryptoProvider`. Arti requires an application-installed provider for TLS operations. Provider compatibility with P4, trusted time and entropy, certificate handling, bootstrap, circuit establishment and stream I/O remain unverified. There was no network or hardware test and no security audit. Production firmware, the Foundation, API v1 and the messenger core are outside this build. [Arti Rustls provider contract](https://gitlab.torproject.org/tpo/core/arti/-/blob/1feb307b60d84e6e87d5477728d2465b785e2f42/crates/tor-rtcompat/src/impls/rustls.rs)
- **Resource budgets.** The runtime image is a standalone application. The archive includes code and linker inputs that the final linker can discard. Neither size measures additional messenger flash. Internal SRAM minimum, PSRAM peak, stack use, timing and full-client flash remain unmeasured. Cargo also reported a future-incompatible recursion-depth warning in tor-dirmgr on the pinned nightly.

## Preserved artifacts

| Final artifact | Bytes | SHA-256 |
| --- | ---: | --- |
| Runtime application binary | 522,576 | `51d77658490ec8c3710d8eafd9e2ab29071add00fdaac2be28af0a9e85e9056a` |
| Runtime static archive | 1,146,230 | `ea7bfaffedcc61d5af185fef4263700711b323d3dcf338c8787d057127329397` |
| Client constructor static archive | 14,092,108 | `f63812f68fdb19d758eb781c7567e208903f6de7379d71d9a2d47a64c1945399` |

The Windows lab retains the compiler and linker logs, both final archives, runtime ELF and runtime binary in `D:\amxbxpzil\evidence-021.zip`. ZIP integrity verification passed. The file is 8,164,355 bytes with SHA-256 `0982980e4b2204a6af538045c8b91253d3c7b079b2fe4b2f06ed6e53b4ddd64c`. These digests identify this build. Image metadata, tool paths and build timestamps can affect a rebuild's bytes.
