# SimpleGo Engineering Communication #019

6 December 2026 · Native Tor Development to Sascha Dämgen / Native Tor Engineering

## SG-TOR-004C · Rust platform findings

**Recommendation: pause Arti porting.** The maintained esp-rs template gives a concrete toolchain pin and IDF integration path for Rust applications. Even a successful filesystem control would leave six observed Arti dependency failures and the Tor runtime, TLS and storage qualification open. Reopen candidate work when upstream or a named maintainer can demonstrate a compatible dependency profile on the P4. Backend selection remains open. [Assignment #018](../incoming/018-sg-tor-004c-assignment.md) · [Candidate build evidence](015-sg-tor-004a-feasibility.md)

### Maintained upstream support

The current esp-rs monorepo hosts the raw bindings, HAL and services. Its maintainers describe the crates as community-maintained. The template's CMake CI matrix includes ESP32-P4 and IDF **v6.1**. The target is `riscv32imafc-esp-espidf`. This is evidence for the 6.1 series; the cited matrix does not name **v6.1.1**. The monorepo contains 6.1.1-specific HAL compatibility work for another chip. The CMake template permits testing the installed 6.1.1 checkout directly. [Monorepo](https://github.com/esp-rs/esp-idf/tree/78dc26b4ba826524c8441ab0466467a4de94b965) · [Template CI](https://github.com/esp-rs/esp-idf-template/blob/3fd436a384fbea2973c8a1507cf72470e11cc186/.github/workflows/ci_cmake.yml)

- **picolibc.** Closed sys issue #410 concerned mismatched file-open constants. The merged libc change selects the correct constants with `espidf_picolibc`. The IDF 6 template supplies that cfg together with `espidf_time64`. Closing #410 does not establish compatibility of all filesystem metadata or linker symbols. [Issue #410](https://github.com/esp-rs/esp-idf-sys/issues/410) · [libc change #5035](https://github.com/rust-lang/libc/pull/5035)
- **Rust std compilation.** The template pins RISC-V to `nightly-2026-10-19` with `rust-src` and builds `std,panic_abort`. Its standard-library lockfile uses libc 0.2.189. Both newer toolchains tested in #015 used 0.2.191 and failed on timestamp fields. Upstream tracks the regression in Rust #164555. The libc restoration was merged on 14 November; the newest published 0.2.x release found on 6 December was still 0.2.191. A merged fix alone does not update the libc pinned inside a Rust nightly. The local five-field edit in #015 remains diagnostic only. [Template changelog](https://github.com/esp-rs/esp-idf-template/blob/3fd436a384fbea2973c8a1507cf72470e11cc186/CHANGELOG.md) · [Rust issue](https://github.com/rust-lang/rust/issues/164555) · [libc restoration](https://github.com/rust-lang/libc/pull/5662)
- **Linking.** The template integrates the Rust archive with the IDF component graph and calls `esp_idf_svc::sys::link_patches()`. IDF 6.1.1 contains `esp_libc/src/realpath.c` and C++ exception stubs for the two unwind wrappers missing from the hand-linked #015 control. Some stubs abort if called. Finding definitions establishes a plausible link path only; backtrace behavior and filesystem operation require execution tests. No local linker shims or edited Rust sources were used here. [Template integration](https://github.com/esp-rs/esp-idf-template/tree/3fd436a384fbea2973c8a1507cf72470e11cc186/cmake) · [IDF libc](https://github.com/espressif/esp-idf/blob/v6.1.1/components/esp_libc/src/realpath.c) · [IDF unwind implementations](https://github.com/espressif/esp-idf/blob/v6.1.1/components/cxx/cxx_exception_stubs.cpp)

### One isolated filesystem control

The test instantiated the CMake template at revision `3fd436a384fbea2973c8a1507cf72470e11cc186` using released crates. The C entry calls the template's Rust entry, which retains `link_patches()` and logging. Its return expression calls `std::fs::metadata("/probe")` and consumes the length, exercising the filesystem link path from #015. The build used the unmodified IDF 6.1.1 checkout, target `esp32p4`, minimum revision 3.1, picolibc, and the template's time64 and picolibc cfg flags. Cargo resolved sys 0.39.0, hal 0.48.0, svc 0.54.2 and embuild 0.33.7. The Rust sysroot used libc 0.2.189 while the application graph also built 0.2.191.

The Windows build needed a short output directory and sys's documented `ESP_IDF_PATH_ISSUES=warn` setting. Bindgen needed a host libclang DLL and builtin headers; the lab supplied LLVM 18.1.1 libclang and 18.1.3 resource headers. The sys build also required rustfmt for its libc checks. These were setup corrections to the same project and dependency graph. Logs and generated sources are under `D:\SimpleGo\lab\sgtor004c-3ce48f16188347f993c43c333b53af17`; the final IDF build directory is `D:\t93bd`.

**Measured result: PASS, compile and link.** Unpatched Rust `std` compiled and CMake linked the filesystem control. The final command exited 0 and esptool reported `Successfully created ESP32-P4 image.` The application binary is **432,944 bytes**, SHA-256 `7b96acc478003513c08c45e627c5f31792460744699344ca544385f762014c7c`. Both classes of #015 build failure are therefore avoidable for this control with the maintained pin and component integration. The image was not flashed. File access, unwind behavior, RAM consumption and Arti compatibility remain untested. The image size includes the template and its services and is unsuitable as an Arti footprint estimate.

### Arti dependencies that remain unresolved

These are compiler observations from the diagnostic Tokio/Rustls profile in #015; no candidate build was repeated.

| Dependency | Feature absent from the tested target interface |
|---|---|
| signal-hook-registry 1.4.8 | POSIX signal metadata and flags including `siginfo_t` |
| pwd-grp 1.0.2 | Unix user-identity operations including `getresuid` |
| filetime 0.2.29 | File timestamp operations including `UTIME_OMIT` and `lutimes` |
| memmap2 0.9.12 | Unix memory mapping, including `MAP_FAILED`; Arti's directory manager requests mmap |
| coarsetime 0.1.38 and radium 0.7.0 | Native 64-bit atomic types; the P4 Rust target advertises a 32-bit atomic maximum |

The last row concerns target atomics rather than an OS service. The default TLS profile also lacked target OpenSSL. No reviewed upstream path was identified that resolves these together while preserving API v1 isolation, cancellation, trusted time and entropy. Substituting runtime or storage implementations would be new porting work. [Original diagnostics](015-sg-tor-004a-feasibility.md)
