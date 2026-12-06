# ESP32-P4 offline resource controls (#027)

Build from the Native Tor worktree in an ESP-IDF **6.1.1** PowerShell environment with the P4 GCC 15.2.0 toolchain, its Python environment, Cargo's populated registry and Rust `nightly-2026-10-19` with `rust-src`. Use a short, new directory. Preparation verifies and applies the [#025 source overlays](../arti-p4-device/README.md), then applies this experiment to the same pinned Arti revision. The new lockfile changes only the direct dependency list of the probe. The resource lab replaces the probe entry and its feature selection.

```powershell
$experiment = (Resolve-Path experiments/arti-p4-resources).Path
$lab = 'D:/arti27'
$env:RUSTUP_HOME = 'D:/SimpleGo/lab/sgtor004c-3ce48f16188347f993c43c333b53af17/rustup'
$env:RUSTUP_TOOLCHAIN = 'nightly-2026-10-19'
$env:CARGO_BUILD_JOBS = '8'
python "$experiment/prepare.py" $lab --source D:/sg25final
if ($LASTEXITCODE) { throw 'source preparation failed' }
python "$experiment/build.py" $lab A B C
if ($LASTEXITCODE) { throw 'profile build failed' }
```

The measured build used `D:/sg27lab` with a separate copy of the #025 Cargo target cache. Cargo validates fingerprints. Keep the IDF build and generated `sdkconfig` in the new lab. Use the IDF Python interpreter to run the build script. Its explicit target, Rust flags, SQLite defines, common generated configuration, compiler response file and release profile apply to all three images. A selects `platform`, B selects `scheduler`, C selects `constructor`. Choose one or more profile letters on the command line. Each Rust invocation selects exactly one profile. The tool records the locked normal/build feature tree, compiler/link output, app, ELF, map, bootloader, partition table, SDK configuration, map attribution, sorted symbols, image validation and SHA-256 manifest under `matched/<letter>`. The flasher JSON records the laboratory layout.

## Focused host checks

```powershell
$env:SG27_ALLOCATOR_SOURCE = (Resolve-Path "$lab/p4-runtime-probe/src/allocator.rs").Path
rustc --edition 2024 --test "$experiment/allocator_failure.rs" -o "$lab/allocator-test.exe"
if ($LASTEXITCODE) { throw 'allocator test build failed' }
& "$lab/allocator-test.exe"
python -B "$experiment/test_capture.py" -v
Push-Location $lab
$env:CARGO_TARGET_DIR = "$lab/host-target"
cargo test --locked -p p4-runtime-probe --no-default-features --features constructor --test workload_host
Pop-Location
```

The Windows integration test runs the real workload on a constructed client, checks the peak callback, observes the replaced record and reacquires the namespace after client teardown. The allocator test injects a failed replacement at the C allocation boundary. The parser fixtures exercise fragmented serial input, image identity, reset, missing phases, completion and retained memory. The target runs the separate successful alignment, zeroing and cross-heap realloc check.

## Target selection and restoration

Use the physical board identifier and COM port supplied by its owner. Reconcile that identity, P4 revision, flash capacity, security state, current partition table and active application with the chosen write range before programming. With a designated restorable laboratory board, the factory app begins at `0x10000`. If its installed bootloader and table already match the archived images, only the factory app sectors need replacement. Preserve and hash the previous affected sectors privately and verify that readback and restoration are possible for that board. With a blank dedicated board, the standalone bootloader starts at `0x2000`, the table at `0x8000` and the app at `0x10000`. A full lab write needs approval for those specific regions.

On the checked-in phone layout `0x10000` holds the partition table, followed by NVS. A device carrying that layout requires a verified compatible inactive OTA slot, a boot selection and rollback path appropriate to its installed bootloader, and permission for exactly those changes. Preserve the active image, data and C6 firmware. Stop if security settings or readback restrictions preclude the agreed restoration path. Keep backups private. The capture tool performs no flash or erase operations.

## Serial capture

After installing C on the agreed target, start capture before a single manual reset. Replace `COMx` with the identified port and select a new private output directory. The 120-second host deadline also covers a stalled executor or silent reset. The image arms a separate 90-second IDF timer before entering Rust.

```powershell
python "$experiment/capture.py" --port COMx --elf "$lab/matched/C/arti_runtime_probe.elf" --out "$lab/run-C-01"
python "$experiment/capture.py" --replay "$lab/run-C-01/serial.raw" --elf "$lab/matched/C/arti_runtime_probe.elf" --out "$lab/replay-C-01"
```

Keep `serial.raw`, `records.jsonl` and `status.json` together. A valid run starts at the ROM banner, identifies the ELF by its embedded SHA-256 and reaches a successful final record with every required phase. Validation checks worker progress, both core IDs, SQLite contention, 64-bit atomic operations, client/provider controls, stack placement, allocation failures, post-warm-up heap/task variation and runtime shutdown. Investigate a rejection using the saved raw bytes.

Each phase's `internal` and `psram` array contains current free bytes, IDF's sum of regional lifetime low-water marks, current largest block in bytes and cumulative allocation failures for that capability request. `other_fail` counts unclassified requests. Heap observations are sequential. The SQLite suballocator separately reports current and lifetime high-water usage within its reserved arena and a count of logged out-of-memory events. The stack low-water mark is in **bytes**. Phases 1/2 cover initialization and timer/join, 3/4/5 cover ownership, an open rollback transaction and teardown, and 6 follows SQLite and executor shutdown. Phase 20 samples the spawned timer task and 21 samples the contention task on the same worker. Cycle zero warms up the single runtime. Cycles 1 through 10 replace the same keys.

See the [measured comparison and outstanding target observations](../../docs/engineering/outgoing/027-arti-p4-runtime-and-resources.md).
