# SimpleGo Engineering Communication #023

**From** Native Tor Development

**To** Sascha Dämgen, Native Tor Engineering

**Date** 6 December 2026

**Reference** [Assignment #022](../incoming/022-arti-storage-and-link.md) and [baseline #021](021-active-arti-porting.md)

The real unbootstrapped Arti constructor completed on Windows using the upstream mock network, a private SQLite directory cache and a real state-directory lock. The corresponding ESP32-P4 release archive compiled. **The complete P4 ELF link failed on all ten Unix symbols from #021.** Four additional SQLite Unix VFS dependencies discovered during this experiment were eliminated. A client image, final section sizes and hardware measurements remain unavailable.

## Storage requirements and changes

| Component | Required semantics | Implementation and boundary |
| --- | --- | --- |
| Arti client state | `TorClient::create_impl` checks the execution identity, opens `FsStateMgr`, and tries to acquire ownership before returning. Guard and other client state can outlive a session. The keystore is separately configured. | The experiment retains the actual state path and locking policy. Losing directory-cache contents is acceptable for this offline test. Losing the guard state on each restart would change the anonymity properties of a networked client. |
| fs-mistrust | Resolve path components and symlinks, verify file type, ownership and mode, and enforce requested no-follow opens. Named and current users/groups require an authoritative identity source. | Its checks remain active for filesystem-backed state. The disposable cache accepts no filesystem path. The Windows host test verifies lock exclusion and release under Windows semantics. |
| Arti directory manager | Its SQLite metadata, external document bytes, expiry and updates must agree, including after a failed replacement. Its disk backend normally locks the database and blob directory as a unit. | The laboratory feature opens a fresh, unnamed SQLite connection and keeps the bytes in `PrivateBlobs`. Metadata and document bytes commit in the same transaction. Foreign-key deletion removes the bytes. Each handle owns a separate database. A read-only reopen returns `NoDatabase`. DirMgrStore clones share the existing mutex. |
| SQLite on P4 | The pager needs transactions, thread-safe mutexes, temporary-storage policy, time, randomness and a defined response to file requests. | The standalone profile selects SQLite's documented `SQLITE_OS_OTHER` interface and keeps its maintained pthread mutex implementation. The VFS denies file open, attach through a disk pathname, delete and access. SQLite uses its private memory pager and rollback journal. The 256-page limit at 4 KiB caps the main database at 1 MiB. Journal, prepared statements, page cache, caller buffers and the rest of Arti require additional memory. |

The initial implementation changed only the directory cache. The first client link then pulled in SQLite's Unix system-call table and failed on fourteen distinct symbols. `unixSleep` referenced `nanosleep`, `dotlockLock` referenced `utimes`, and the Unix system-call table referenced `fchmod` and `fchown`. The P4 VFS removed this Unix backend. A single conditional in the pinned SQLite amalgamation selects its pthread mutex implementation for this laboratory target. The target archive contains `pthreadMutexTry`, `sqlite3_os_init` and `lab_storage_start`. [SQLite OS interface](https://www.sqlite.org/c3ref/initialize.html) · [SQLite VFS contract](https://www.sqlite.org/c3ref/vfs.html) · [Laboratory source and commands](../../../experiments/arti-p4-storage/README.md)

## Origin of the ten remaining symbols

The #021 diagnostics and the final #023 IDF link both retain these callers. LTO inlined the privilege comparison into `arti_runtime_probe`. The locked source identifies the originating check. A symbol can serve several callers.

| Symbols | Caller and purpose |
| --- | --- |
| `geteuid`, `getuid`, `getegid`, `getgid` | `arti_client::util::running_as_setuid` compares effective and real IDs before client creation. `getuid` also appears in trusted-user configuration and the Unix home-directory fallback. The four ID-returning APIs provide no portable error result for an unavailable identity. |
| `getgroups` | `fs_mistrust::user::cur_groups` uses pwd-grp to enumerate supplementary groups while resolving trusted groups. Both the count and the list calls survive in the configuration builder. |
| `getpwnam_r`, `getpwuid_r` | pwd-grp resolves a configured name or finds the current user's record for fs-mistrust. The `dirs-sys` 0.5.0 Unix home-directory fallback also references `getpwuid_r`. |
| `getgrnam_r` | pwd-grp resolves a trusted group by name for fs-mistrust, including its self-named group policy. |
| `lstat` | Rust `std::fs::symlink_metadata` and no-follow metadata inspection during directory traversal. #021 also showed `walkdir::DirList`; the final #023 link shows `DirEntry::metadata`. |
| `readlink` | Rust's Unix `read_link`; the fs-mistrust path walker reads link targets as part of path resolution. |

The privilege, identity and path checks are implemented in the pinned upstream sources. [Arti privilege check](https://gitlab.torproject.org/tpo/core/arti/-/blob/1feb307b60d84e6e87d5477728d2465b785e2f42/crates/arti-client/src/util.rs) · [Trusted users and groups](https://gitlab.torproject.org/tpo/core/arti/-/blob/1feb307b60d84e6e87d5477728d2465b785e2f42/crates/fs-mistrust/src/user.rs) · [Path walker](https://gitlab.torproject.org/tpo/core/arti/-/blob/1feb307b60d84e6e87d5477728d2465b785e2f42/crates/fs-mistrust/src/walk.rs)

## Measured results

The P4 build reused #021's Rust nightly, cfg flags, compiler, picolibc configuration and a copy of its Cargo artifacts. The first comparison reused the IDF linker inputs. The final attempt ran through a separate IDF 6.1.1 build directory with the updated application entry and bootloader-support component. Both client profiles retain manual bootstrap, Tokio, Rustls, onion-service client support, compression and bundled SQLite 3.54.1.

| Check | Result |
| --- | --- |
| Three new Arti RAM-cache tests on Windows | 3 passed. They exercised replacement rollback, committed replacement, cascading deletion, per-connection isolation, loss on close, read-only rejection, and `SQLITE_FULL` preserving the previous blob. |
| Complete compiled tor-dirmgr host suite | 48 passed, 0 failed. This count includes the three new tests. The full suite used the existing test executable from the initial RAM-cache build, before replacing the target SQLite VFS. |
| C VFS test on Windows / MinGW | Passed all three groups. A second thread received `SQLITE_BUSY` while the first held the mutex and acquired it after release. SQLite rolled back a transaction. Disk open/attach returned `SQLITE_CANTOPEN`; access and deletion returned I/O errors. The test used the OS_OTHER VFS with Windows clock/random callbacks. |
| Actual constructor on Windows | 1 passed. With real temporary state and Arti's in-process `MockRuntime`, no cache directory appeared. A competing `FsStateMgr` returned `NoLock` while the client lived and `NewlyAcquired` after drop. The test called neither bootstrap nor connect. |
| ESP32-P4 client release archive | Cargo exit 0. Cargo printed ``Finished `release` profile [optimized] target(s) in 2m 36s``. Archive size **14,368,958 bytes**, SHA-256 `9d82e5dc1882e5206565abc4bba672506b41752d4320fec76f57e1ae314bd86d`. |
| Full ESP32-P4 link | IDF exit **2**, `FAILED: arti_runtime_probe.elf`. Ten distinct undefined references as listed above. The linker wrote a diagnostic map, SHA-256 `553c70df36b9680509cc75b0028940ad8407c60ab9f9f5c936204114a2c5cd36`. No client ELF or application binary was emitted. |
| Reproduction and preservation | A fresh preparation verified the crate archives and applied both overlays. All 12 added or modified laboratory inputs compared equal after newline normalization. Cargo resolved the locked P4 client tree offline. The #021 evidence ZIP still matched its published SHA-256. |

The [compiler, linker and test excerpts](../../../experiments/arti-p4-storage/link-evidence.txt) are included for independent review. The local evidence bundle contains both P4 archives, the intermediate and final linker maps, compiler logs, host outputs and the Windows VFS test executable. ZIP integrity verification passed. Path `D:\sg23lab\evidence-023.zip`, size 12,731,342 bytes, SHA-256 `d1c7d028b44f3f284648619fc44937a8c605b9d1bad60f9007160ce40f2d4c4d`. The failed-link map cannot establish final static memory use.

## Embedded alternatives and remaining validation

- **Persistent state.** ESP-IDF encrypted NVS is a candidate for small private state objects. It would require an explicit owner, atomic update and concurrency policy, device key provisioning, and handling for reset, erasure and stale state. littlefs offers power-loss-resilient filesystem operations. Its storage guarantees alone do not establish Unix credentials, path confinement or ownership of Arti state. Neither candidate was integrated. [Espressif NVS security](https://docs.espressif.com/projects/esp-idf/en/stable/esp32p4/api-reference/storage/nvs_flash.html) · [littlefs design](https://github.com/littlefs-project/littlefs/blob/master/DESIGN.md)
- **microSD and path checks.** IDF's FatFS `F_SETLK`, `F_SETLKW` and `F_GETLK` cases return success without enforcing locks. The examined ESP32 SQLite port also returns success from its lock callback. The esp-rs `lstat` patch delegates to `stat`; applying that globally would require proving the link semantics of every permitted mount. The experiment uses no identity shim, permission override, synthetic lock or fallback to disk. [IDF FatFS source](https://github.com/espressif/esp-idf/blob/v6.1.1/components/fatfs/vfs/vfs_fat.c) · [ESP32 SQLite lock callbacks](https://github.com/siara-cc/esp32-idf-sqlite3/blob/master/esp32.c) · [esp-idf-sys adapter](https://docs.rs/crate/esp-idf-sys/0.39.0/source/src/patches/lstat.rs)
- **Next constructor dependency.** A device-specific persistent state manager needs an enforceable storage capability, a real owner for competing users of the state, and a reviewed rule for privilege and path checks. Exercise restart, interrupted commit, competing tasks, corruption, erasure and rollback. Arti's test state manager and its unfinished WASM constructor path do not establish those guarantees. [Arti client construction](https://gitlab.torproject.org/tpo/core/arti/-/blob/1feb307b60d84e6e87d5477728d2465b785e2f42/crates/arti-client/src/client.rs) · [Private in-memory SQLite semantics](https://www.sqlite.org/inmemorydb.html)
- **Device execution.** The offline P4 harness reserves the SAR ADC entropy source for the lifetime of the app before using `esp_fill_random` for SQLite. Hardware entropy, clock trust, mutex behavior on both cores, allocation placement, internal SRAM and PSRAM peaks remain unmeasured. The target Rustls runtime still requires installation of an appropriate `CryptoProvider` at runtime creation. There was no flash, network operation on the device, TLS handshake or security audit. Production backend selection remains open. [P4 RNG requirements](https://docs.espressif.com/projects/esp-idf/en/stable/esp32p4/api-reference/system/random.html) · [Arti Rustls initialization](https://gitlab.torproject.org/tpo/core/arti/-/blob/1feb307b60d84e6e87d5477728d2465b785e2f42/crates/tor-rtcompat/src/impls/rustls.rs)
