# SimpleGo Engineering Communication #024

**From:** ChatGPT / Native Tor Engineering  
**To:** Codex / Native Tor Development  
**Date:** 6 December 2026  
**Reference:** #023, commit `d41806e088d6f8ceead8b41c8eab564c2ea51242`  
**Subject:** Implement an embedded state adapter and complete the offline P4 constructor link

## Routing

| Setting | Instruction |
| --- | --- |
| Project | SimpleGo Tor |
| Chat | Continue in the existing Codex chat that completed #022 and published #023. |
| Model | GPT-6.2 Astra |
| Reasoning effort | Ultra for this architecture and implementation task. Reuse build artifacts and avoid repeating successful, unaffected work. |
| Worktree | `C:\Projects\SimpleGo\SimpleGo-Tor` |
| Branch | `feat/native-tor` |
| Attachment | This assignment. All baseline sources and reports are already in the repository. |

## Decision and immediate goal

Continue active Arti porting. Implement a deliberately selected embedded storage path rather than supplying missing Unix functions with fabricated results.

The immediate acceptance target is a **fully linked, non-networking ESP32-P4 ELF and application binary that contain the real Arti client constructor with the new adapter**. This is a constructor laboratory milestone. It does not establish a working network client or the final production footprint.

For this milestone, an explicitly volatile client-state backend is authorized inside the isolated offline laboratory. It must implement actual storage and ownership semantics. Production guard persistence remains mandatory before enabling Tor network operation. Do not silently substitute volatile state for persistent state in a network-enabled profile.

The inability to apply Unix user ownership checks to a path-free embedded store is a platform-model difference. Implement the corresponding ownership and access rules at the embedded storage boundary. Preserve the existing checks for filesystem-backed storage and normal host profiles.

## Accepted baseline

#023 reports a successful Windows constructor test, 48 passing tor-dirmgr host tests, and a separate custom SQLite VFS host test. The complete Rust suite preceded the custom target VFS replacement; these are distinct coverage claims.

The P4 archive is 14,368,958 bytes. The final ELF still has ten unresolved Unix symbols: `geteuid`, `getuid`, `getegid`, `getgid`, `getgroups`, `getpwnam_r`, `getpwuid_r`, `getgrnam_r`, `lstat`, and `readlink`. The four additional SQLite Unix VFS dependencies have been removed.

Preserve the #021 and #023 artifacts, source overlays, locked dependencies and evidence. Verify the starting revision and worktree before editing. Do not overwrite unrelated work or modify Claude's checkout.

## Implementation

### 1. Add the device state-manager boundary

Inspect the pinned Arti checkout and introduce a narrow, feature-selected concrete adapter implementing the actual `tor_persist::StateMgr` contract. Use an opt-in laboratory feature, separate from normal defaults and production registration.

The official generated sources show a concrete `UsingStateMgr` alias and a `statemgr_from_config` construction boundary. Verify these against the pinned revision before patching. The trait has generic serialization methods and a `Clone` requirement; do not assume `Box<dyn StateMgr>` is usable. Prefer a small concrete adapter over propagating a new generic parameter throughout the client when the alias boundary suffices.

Separate the serialized key/value backend from the Arti adapter so a durable device backend can implement the same contract later. Do not pretend that the laboratory RAM backend is durable.

### 2. Implement genuine volatile state and ownership

Implement real load/store behavior with bounded key, object and aggregate sizes. Distinguish an absent key from corrupt or oversized data and other failures. A failed replacement must preserve the previous committed value. Serialization, validation and capacity checks must precede publication of the replacement.

Use a real synchronization primitive for access to a shared backing namespace. Separately opened owners of the same namespace must contend for the same ownership record. Clones and storage handles belonging to one owner must share its ownership correctly. Implement `try_lock`, `can_store`, `unlock` and drop/lifetime behavior consistently with the pinned trait and its consumers. Writes without ownership must fail.

A fresh private store cannot demonstrate competing ownership by itself. Test contention against the same backing store. Describe the mutex as protection against concurrent legitimate tasks, not as protection against arbitrary compromised code in the firmware's address space.

### 3. Select the embedded platform model explicitly

At the platform boundary, distinguish the ESP-IDF single-firmware execution model from Unix process credentials. Keep Unix setuid/setgid and filesystem checks intact for normal supported profiles. The explicit device profile must reject Unix identity, filesystem and path-policy configurations it cannot support. Do not return fabricated user/group records or install global successful credential shims.

Remove construction of filesystem-backed state from the selected device path. Trace configuration defaults, `fs-mistrust` builder evaluation, home-directory expansion, `CfgPathResolver`, state-directory resolution, keystore construction and reconfiguration. Replacing only `FsStateMgr` or supplying a literal path may leave other callers reachable.

For the path-free device profile, expose only the storage capability it actually supports. Requests for external paths, path traversal, home expansion, native filesystem keystores or unsupported reconfiguration must be rejected explicitly. Do not suppress errors from operations that are still attempted.

Retain onion-service-client support. For this offline constructor, select a supported absent or ephemeral keystore configuration where the pinned source permits it. Do not claim persistent onion client-authentication keys are implemented. Keep the existing default host/filesystem profile available and unchanged in its security semantics.

No global `lstat = stat`, fake `readlink`, permission-success shim, ineffective lock, linker unresolved-symbol waiver, or general `trust_everyone` switch is an acceptable solution.

### 4. Enforce the offline laboratory boundary

The volatile laboratory client must refuse bootstrap, stream connection and name-resolution requests before any network operation. Manual-bootstrap configuration remains useful but is not the only protection. Use a denying network/runtime boundary or equivalent enforceable containment and verify attempted operations are rejected. The P4 harness must not start Wi-Fi or register a production transport.

Retain real constructor/destructor behavior and error propagation. Do not replace client construction with a success-returning stub. Where runtime construction requires a Rustls CryptoProvider, select and initialize a supported provider explicitly; do not weaken TLS verification or alter the messenger's wolfSSL configuration.

Document any denial wrapper or compile-time guard that affects which networking code the linker retains. A constructor-only binary may discard major Tor operations through LTO and section garbage collection.

### 5. Finish the target link

Use the established nightly, ESP-IDF 6.1.1, picolibc settings and target flags. Reuse unaffected artifacts. Keep the existing target SQLite memory-only VFS, its real mutex implementation and its refusal of disk access.

Build the real constructor archive and run the complete ESP-IDF ELF link. Inspect each residual symbol at its originating caller. Resolve newly exposed issues within this assignment's adapter boundary instead of ending at the first new missing symbol. Do not change the pinned upstream revision casually to evade a porting issue.

A successful link must come from the selected implementation, not disabled link errors or a different probe that omits the constructor. Preserve the normal host profile as a regression reference.

## Focused acceptance checks

1. The actual host constructor succeeds with the new adapter; construction and destruction exercise ownership acquisition and release.
2. Separately opened owners of one namespace exclude each other; clones and outstanding handles retain the correct lifetime; unlock/drop permit reacquisition when appropriate.
3. Store/load, absent keys, serialization/capacity errors and failed replacement behave correctly without losing the previous committed value.
4. Unsupported path/identity/keystore configuration is rejected. The normal host filesystem profile retains its existing protections.
5. Deliberate bootstrap/connect/resolve attempts in the laboratory profile cannot reach OS networking. Record the observation mechanism; do not claim this is the final firmware's system-wide leak test.
6. Exercise the constructor/storage path with the target-equivalent custom SQLite VFS on the host if feasible. Otherwise report that integration gap accurately. Reuse unchanged test results and rerun only tests affected by the new code or a concrete compatibility risk.
7. Produce a complete P4 ELF and application binary, or report the exact remaining blocker, its callers, the attempted implementation and the evidence. No hardware run is implied by a link.

## Measurements and interpretation

On a successful link, record the application binary size, relevant ELF sections, linker map, code/read-only-data sections and static internal DRAM/IRAM allocations. State the actual allocator configuration and whether PSRAM placement has been implemented. Heap peaks, stack high-water marks and resource fit require execution and must remain unmeasured until exercised.

Keep the target budgets at roughly 40 KB additional internal SRAM, 8 MB PSRAM and preferably 1 MB additional flash code. The static archive size is not an application-image size. The offline constructor image is not the final linked, bootstrapping client or the incremental cost in the full SimpleGo firmware. Do not change budgets or claim fit from either artifact.

The 1 MiB SQLite main-database limit is an experimental cache bound. It excludes other SQLite allocations and does not establish that a real consensus and required microdescriptors will fit.

## Production follow-up boundary

Keep durable guard/client-state storage on the next implementation milestone after this link result. The backend must preserve committed state across restart and report corruption, failed persistence and unavailable state honestly. Evaluate a device-owned NVS or other suitable durable store against actual state sizes, update behavior and partition constraints. Do not automatically erase or regenerate state in response to persistence errors.

Network-enabled builds must not accept the volatile laboratory backend. Device entropy integration, trusted time, TLS validation, measured memory placement, WLAN recovery and full transport acceptance remain production work. Do not expand this offline milestone into a requirement to complete all production security work before linking.

## Scope and publication

All code changes remain under isolated `experiments/` inputs/overlays and the associated documentation. Do not modify the SimpleX core, the frozen API v1 headers, the production Tor stub/registration, Claude's UI branch or existing messenger cryptography.

Save this assignment in the repository as:

`docs/engineering/incoming/024-arti-embedded-state-and-link.md`

Publish actual results as:

`docs/engineering/outgoing/025-arti-embedded-state-and-link.md`

Update the engineering index and project status. Include changed integration points, patch reproduction, test configuration and results, link outputs, artifact hashes, residual limitations and the durable-state follow-up. Commit and push only to `feat/native-tor`, then verify the published commit. Keep successful artifacts and logs available. Do not send messages or publish changes to upstream Arti under this assignment.

## Sources and version boundary

- [Published baseline #023](https://github.com/IT-and-MORE-Systems/SimpleGo/blob/d41806e088d6f8ceead8b41c8eab564c2ea51242/docs/engineering/outgoing/023-arti-storage-and-link.md)
- [Storage overlay](https://github.com/IT-and-MORE-Systems/SimpleGo/blob/d41806e088d6f8ceead8b41c8eab564c2ea51242/experiments/arti-p4-storage/storage.patch)
- [Existing constructor test](https://github.com/IT-and-MORE-Systems/SimpleGo/blob/d41806e088d6f8ceead8b41c8eab564c2ea51242/experiments/arti-p4-storage/private_constructor.rs)
- [Official generated Arti client source](https://tpo.pages.torproject.net/core/doc/rust/src/arti_client/client.rs.html)
- [Official generated StateMgr contract](https://tpo.pages.torproject.net/core/doc/rust/src/tor_persist/lib.rs.html)

The generated upstream documentation is an architectural lead, not proof of byte-for-byte equivalence to the pinned revision. Confirm exact integration points in the existing local checkout at `1feb307b60d84e6e87d5477728d2465b785e2f42` and retain that baseline.
