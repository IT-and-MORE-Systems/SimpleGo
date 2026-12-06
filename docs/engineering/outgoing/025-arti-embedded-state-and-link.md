# SimpleGo Engineering Communication #025

**From** Native Tor Development

**To** Sascha Dämgen, Native Tor Engineering

**Date** 6 December 2026

**Reference** [Assignment #024](../incoming/024-arti-embedded-state-and-link.md) and [accepted baseline #023](023-arti-storage-and-link.md)

**The real offline Arti constructor linked into a complete ESP32-P4 ELF and a 2,560,176-byte application image.** Disassembly shows the application entry reaching the constructor, writer lock, serialized state store and load. On Windows the same harness acquired and released the namespace, rejected a second constructor and exercised the RAM state and SQLite cache. Target execution and production resource fit remain unverified. [Compiler, linker, disassembly and test excerpts](../../../experiments/arti-p4-device/build-evidence.txt)

## Integration and ownership

The worktree began at `d41806e088d6f8ceead8b41c8eab564c2ea51242` on `feat/native-tor`. The new experiment applies over #023 and pins upstream Arti at `1feb307b60d84e6e87d5477728d2465b785e2f42`. The concrete `UsingStateMgr` alias and `TorClient::statemgr_from_config` in that revision are the integration boundary. The opt-in device feature selects a concrete `DeviceStateMgr` implementing the generic `tor_persist::StateMgr` serialization methods. The ordinary configuration still selects its original constructor. [Reproduction and source inputs](../../../experiments/arti-p4-device/README.md)

| Integration point | Implemented behavior |
| --- | --- |
| `tor-persist` | `RamSession` owns the byte-storage operations. Independent opens see the same namespace and distinct owner tokens. A mutex serializes access to committed values and the writer record. Clones and typed handles share a token. The last owner reference releases its claim, as does an explicit unlock. An observer can read committed state and cannot publish a write or release another owner's claim. A competing client constructor reports `LocalResourceAlreadyInUse`. |
| RAM record limits | Keys allow 1–64 ASCII letters, digits, hyphens or underscores. The limits are 64 keys, 16 KiB per JSON record and 64 KiB of committed key and value bytes in total. Staging, JSON validation and fallible reservations precede publication. The commit rechecks ownership and capacity under the mutex. A failed replacement preserves the previous value. Only a valid absent key returns `None`. Staging buffers, snapshots and allocator overhead are additional. |
| `arti-client` | Only `TorClient<OfflineRuntime>::create_device_offline` can construct the volatile client. It enters the shared `TorClient::create_impl`, acquires state, opens the private database and constructs the memory quota tracker, status/dormancy channels, isolation token and real shared client. `Inner::Offline` keeps the watch endpoints and has no transition to `Running`. Destructor and error propagation run in the host harness. |
| Configuration and credentials | Device construction skips hosted configuration defaults, home expansion, state/cache directories, filesystem permissions and keystore construction. Its path resolver starts with an empty variable map. Hosted builders, inert keystore creation and reconfiguration return explicit errors in the device profile. Unix setuid/setgid protection still applies on hosted Unix. The single-firmware ESP-IDF path acquires ownership at the device namespace. Its diagnostic formatter redacts all paths without looking up a user or home directory. Normal filesystem verification still uses the upstream checks. |
| Key storage and client features | The offline build keeps `onion-service-client`, compression and bundled SQLite. Arti's absent key-manager representation is selected. Persistent onion client-authentication keys are unavailable. Compile guards reject combinations with a filesystem keystore, onion-service hosting, bridges or pluggable transports. |
| `tor-dirmgr` and SQLite | The real private SQLite store uses a connection and a distinct zero-sized backing type. Disk-backed stores keep their checked directory and real filesystem lock. This lets the compiler specialize maintenance code while sharing SQL transactions and expiry logic. The P4 retains #023's SQLite 3.54.1 memory-only VFS, pthread mutexes, disk-access refusal and startup entropy prerequisite. The Windows device profile registers the same file-denial callbacks with Windows native mutexes, clock and random source. |
| `tor-rtcompat` and application entry | Tokio has one worker, timers and no socket reactor. The transport provider owns no OS socket or underlying network delegate. It refuses TCP, Unix streams, UDP and TLS operations. This runtime needs no Rustls provider initialization because it cannot perform a handshake. The C application starts the laboratory SAR entropy source and calls the Rust exercise. It starts no Wi-Fi, mounts no device storage and registers no production transport. |

Records survive reopening the namespace during the same firmware execution. Reset loses them. The mutex coordinates cooperating tasks in a shared address space. Isolation from arbitrary firmware memory access is outside this ownership model.

## Host and compiler checks

| Configuration | Observed result |
| --- | --- |
| Windows, five state-manager tests | **5 passed.** Independent threads competed for one namespace. Clones and outstanding typed handles retained ownership. Tests covered unlock/drop and reacquisition, unowned writes, absence, corruption, oversized data, serialization errors, capacity exhaustion and failed replacement. An ownership transfer during serialization rejected the stale commit. A final regression holds the namespace mutex busy and checks that an existing owner receives `AlreadyHeld` while a separate observer receives `NoLock`. Claim and release publish a per-owner atomic flag under the same mutex so this check stays non-blocking. |
| Windows, path-free diagnostics | **1 passed.** Absolute, relative and home-expression paths were redacted. |
| Windows, final device constructor with custom VFS | **1 passed.** The harness verified that SQLite's default VFS was `lab-memory-only`, constructed a client, observed contention from an independent owner and a second client, and verified release on drop. A new owner committed a serialized value that an independent reader loaded. |
| Bootstrap, stream, forward and reverse DNS | In the same constructor test all four requests returned `BadApiUsage`. The runtime's transport-attempt counter stayed at **0**. Direct TCP connect and UDP bind both returned `PermissionDenied` and raised it to **2**. This measures the exercised provider boundary. System-wide device leak testing requires separate instrumentation. |
| Hosted configurations in the device profile | **1 policy test passed**, alongside explicit reconfiguration and directory side-effect checks in the constructor exercise. Hosted permissions, home expansion, traversal and hosted keystore creation were refused. The target metadata-only compiler fixture passed by observing the sole expected diagnostic `E0061` when a hosted UID/GID policy was passed to the device constructor. Enabling `arti-client/keymgr` with the device profile separately produced the expected compile-time guard error. |
| `tor-dirmgr`, ordinary Windows SQLite | **49 passed, 0 failed** after the backing-type change. Coverage included private-cache expiry and the disk-backed lock, blob and cleanup paths. |
| `tor-dirmgr`, device-equivalent file-denial VFS | **4 passed, 45 filtered out.** These private-cache cases exercised transactions/rollback, capacity rejection, isolation/loss on close and expiration. Windows exercised the shared VFS callbacks with its native synchronization. The target pthread implementation still requires execution on P4. |
| #023 hosted constructor regression | **1 passed.** An ordinary filesystem-backed state manager locked a real temporary directory and released it on client drop. The historical #023 count of 48 directory-manager tests preceded the target VFS replacement. |

## Link investigation

The first provider implementation overlapped an upstream general-address trait implementation (`E0119`, `E0283`). Explicit TCP and Unix-address implementations compiled. The first complete IDF link then reduced #023's ten unresolved Unix functions to four. Relocations traced `getuid` and `getpwuid_r` to diagnostic home redaction. The shared SQL store's maintenance vtable retained the directory walker and checked-path resolution, reaching `lstat` and `readlink`. Path-free diagnostic redaction and the distinct private/disk backing types removed those callers. The experiment supplies no credential, locking or symlink shims.

The standalone defaults now describe the board's 16 MiB flash and reserve a 4 MiB factory partition. The original 1 MiB laboratory partition was too small for the image. This is a laboratory partition layout. The first fully linked image was 2,550,704 bytes. The final harness additionally exercises contention between constructors and a serialized RAM round trip, so LTO retains both storage operations. The earlier ELF, binaries, failed map and compiler logs were preserved. A final review corrected the lock-status result for an existing owner during concurrent namespace access. The measurements below use the relinked image with that correction.

With the pinned Rust nightly `2026-10-19`, target `riscv32imafc-esp-espidf`, time64/picolibc flags, GCC 15.2.0 and ESP-IDF 6.1.1, the final release archive and the complete IDF build both exited **0**. The map and disassembly show `app_main → arti_runtime_probe → TorClient<OfflineRuntime>::create_device_offline`, followed by calls to `DeviceStateMgr::store` and `load` in the exercise. GNU readelf reports an executable ELF32 RISC-V image and no relocations. None of the ten missing Unix symbols appears in its undefined table. GNU nm still lists three IDF-forced `-u` names from the IDF C++ and system CMake targets (`__cxx_fatal_exception`, `start_app`, `start_app_other_cores`). The normal IDF link and image checks completed with these symbol-table entries. Esptool validated the image checksum, validation hash and embedded ELF digest.

## Measurements

| Final artifact | Bytes | SHA-256 |
| --- | ---: | --- |
| Rust static archive | 9,795,930 | `71087748ea14ebd9b2f33934a0e70992b20397c5b53fbd87ef99ac566f1cdfee` |
| P4 ELF, including debug sections | 9,950,980 | `a719f0256f33f2435334dc1bae707ac0eec3c9a538b36fffe1b456a30fabde5e` |
| Application binary | **2,560,176** | `40f166889909fcc4d9e3582d8247a2b75cc47163871b9ba8578526a328739e71` |
| Linker map | 5,050,557 | `57ef5a51832ff1d0b0ff38d4cd928a5db704d44e9a9f017eb148f84302525d16` |

| Section or memory class | Bytes | Basis |
| --- | ---: | --- |
| `.flash.text` | 2,191,108 | ELF code |
| `.flash.rodata` | 289,060 | ELF read-only data |
| Flash-classified sections | 2,480,732 | Also includes 288 bytes of app description, 260 bytes of initialization array and 16 bytes of thread-local data |
| `.iram0.text` | 55,084 | Internal instructions |
| `.dram0.data` | 23,610 | Initialized internal data |
| `.dram0.bss` | 11,528 | Zero-initialized internal data |
| IDF classified DIRAM | **90,222** | Sum of the three internal instruction/data sections above, for the complete application |
| HP core RAM / LP reserved | 618 / 24 | IDF separately classified 546 bytes of SPM code, 72 bytes of SPM data and 24 reserved RTC bytes |

GNU size also reports `.iram0.text_end` 84, `.noinit` 2, `.dram0.heap_start` 8 and `.rtc.text` 104 bytes. The IDF size tool warned that it could not classify `sram_seg`. Its section-based image estimate was 2,559,784 bytes. The artifact size above includes the binary's headers, padding and checksum. Debug information and linker address-space placeholders are excluded from the runtime memory figures.

Rust uses the system allocator through libc and IDF's capability heap. `CONFIG_SPIRAM` is disabled. SQLite, the volatile namespace and Tokio use dynamic memory with no explicit PSRAM placement. The configured main-task stack is 8,192 bytes and the default pthread stack is 4,096 bytes. Release LTO, linker section collection and early network refusal discard unexercised Tor functionality. Neither the 40 KB additional internal SRAM target, 8 MB PSRAM limit nor preferred 1 MB additional flash-code budget can be judged from this standalone image. The 1 MiB SQLite main-database bound excludes SQLite working allocations. Capacity for a real consensus and required microdescriptors is unmeasured.

## Reproduction, evidence and next milestone

The final overlay reproduced in a fresh checkout. All **30** added or modified lab inputs matched by SHA-256 after newline normalization. Cargo resolved the locked device tree offline with the pinned nightly. The #021 and #023 evidence ZIPs still matched their published hashes. The local bundle `D:\sg25lab\evidence-025.zip` contains 68 entries including the compiler and test logs, final ELF, application binary, archive, map and first link diagnostics. ZIP integrity and the four embedded final artifacts were checked. Bundle size **23,794,401 bytes**, SHA-256 `a8b572f7242cd3b47a6a7512b2b431bfa2c1218f3ad5ad9b04b52959f3bfa956`. Build paths and timestamps can affect binary digests across builds. [Commands and feature selection](../../../experiments/arti-p4-device/README.md) · [Measured output](../../../experiments/arti-p4-device/build-evidence.txt)

The next storage milestone is durable guard/client state. Measure serialized guard records and update frequency, then evaluate device-owned NVS or another backend against partition capacity, ownership and atomic update requirements. Exercise interrupted commit, restart, corruption, unavailable storage and failed persistence while retaining the last committed state. Automatic erasure or regeneration on storage errors is unacceptable. Network-enabled constructors must continue to exclude this volatile backend.

A hardware run is still needed for boot, entropy, time, mutex behavior on both cores, heap peaks, stack high-water marks and placement in PSRAM. TLS validation, WLAN recovery, end-to-end transport acceptance and a security audit remain open. No production backend was selected or activated.
