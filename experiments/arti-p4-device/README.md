# Offline Arti device constructor laboratory

The `device-offline` feature builds the pinned Arti client with a single volatile state namespace, private SQLite directory cache and timer-only Tokio runtime. The C entry starts the laboratory entropy source and calls the Rust constructor exercise. The exercise creates and drops a real client, verifies ownership and release, and requires bootstrap, stream and DNS requests to fail before reaching a transport. Separate direct TCP and UDP calls test the denial counter. See [Communication #025](../../docs/engineering/outgoing/025-arti-embedded-state-and-link.md) for measured results.

## Prepare the workspace

Use Python 3.12+, Git, a Windows MSVC build environment, ESP-IDF 6.1.1 with the ESP32-P4 GCC toolchain, and `nightly-2026-10-19` with `rust-src` installed. Start in the Native Tor worktree with the IDF environment activated. Use a short new directory for the laboratory. The script applies the #021 and #023 overlays, checks the registry archives against Arti's pinned lockfile, then applies the device changes. It accepts `--source <local-Arti-mirror>` for checkout reuse. [Pinned Rust platform](../../docs/engineering/outgoing/019-sg-tor-004c-rust-platform.md)

```powershell
python experiments/arti-p4-device/prepare.py D:/arti25
if ($LASTEXITCODE -ne 0) { throw 'Preparation failed' }
Set-Location D:/arti25
$lab = (Get-Location).Path.Replace('\','/')
$env:RUSTUP_TOOLCHAIN = 'nightly-2026-10-19'
$env:CARGO_BUILD_JOBS = '8'
$env:LIBSQLITE3_FLAGS = '-DSQLITE_OMIT_WAL -DSQLITE_MAX_MMAP_SIZE=0 -DSQLITE_OMIT_LOAD_EXTENSION'
```

The upstream Arti revision is `1feb307b60d84e6e87d5477728d2465b785e2f42`. Use the existing Cargo registry cache through `CARGO_HOME`. A copy of the #023 target cache in the new lab's `target` directory can supply unchanged dependencies. Keep earlier archives, IDF build directories and evidence bundles in their original locations. Cargo validates fingerprints and recompiles affected units. The host examples below share a separate target directory. With a populated registry, `CARGO_NET_OFFLINE=true` also constrains Cargo itself.

## Windows host tests

Run each command as a separate test. The state suite covers ownership, concurrent acquisition, handle lifetime, bounds, corrupt data and atomic replacement. The constructor checks the actual registered `lab-memory-only` VFS before opening the client. Windows uses native SQLite mutexes, Windows randomness and clock callbacks. The P4 uses the same VFS file-denial callbacks with pthreads and P4 randomness and time. The hosted `client` regression exercises the previous filesystem-backed state and lock configuration in its own feature build.

```powershell
$env:CARGO_TARGET_DIR = "$lab/host-target"
cargo test --locked -p tor-persist --no-default-features --features lab-device-state --lib device::tests
cargo test --locked -p fs-mistrust --no-default-features --features lab-path-free-diagnostics --lib device_diagnostics_redact_all_paths
cargo test --locked -p p4-runtime-probe --no-default-features --features device-offline --lib
cargo test --locked -p p4-runtime-probe --no-default-features --features device-offline --test device_policy
cargo test --locked -p p4-runtime-probe --no-default-features --features client --test private_constructor
cargo test --locked -p tor-dirmgr --no-default-features --features static,lab-private-cache --lib
cargo test --locked -p tor-dirmgr -p p4-runtime-probe --no-default-features --features tor-dirmgr/static,tor-dirmgr/lab-private-cache,p4-runtime-probe/device-offline --lib private_cache_
```

The last command selects both packages so Cargo enables the device VFS for the four private SQL cases. The constructor runs in the separate probe test above. Its second constructor must report ownership contention. Its independent state manager must reject a write before ownership and publish a value readable by another handle after the client drops.

The following incompatible feature combination must exit with Cargo status 101 and the explicit device-profile diagnostic rejecting a filesystem keystore. A different compiler error does not verify the guard.

```powershell
cargo test --locked -p p4-runtime-probe --no-default-features --features device-offline,arti-client/keymgr --test device_policy --no-run
```

## Build the standalone ESP32-P4 application

Use a fresh IDF build tree and the supplied `p4-image/sdkconfig.defaults`. Its `partitions.csv` reserves a 4 MiB factory application partition on 16 MiB flash. An existing generated `sdkconfig` from the default 2 MiB project can override the supplied defaults. The separate `SDKCONFIG` path below ensures a new configuration. The target uses picolibc, time64, and the project's release LTO.

```powershell
$build = "$lab/idf025"
$target = 'riscv32imafc-esp-espidf'
$env:CARGO_TARGET_DIR = "$lab/target"
$env:CARGO_TARGET_RISCV32IMAFC_ESP_ESPIDF_RUSTFLAGS = '--cfg espidf_time64 --cfg espidf_picolibc'
$env:CC_riscv32imafc_esp_espidf = 'riscv32-esp-elf-gcc'
$env:AR_riscv32imafc_esp_espidf = 'riscv32-esp-elf-ar'
$idfRoot = $env:IDF_PATH.Replace('\','/')
idf.py -C "$lab/p4-image" -B $build -D "SDKCONFIG=$lab/sdkconfig025" -D IDF_TARGET=esp32p4 -D "PROBE_ARCHIVE=$lab/device.a" reconfigure
if ($LASTEXITCODE -ne 0) { throw 'IDF configuration failed' }
$env:CFLAGS_riscv32imafc_esp_espidf = "@$build/toolchain/cflags -DESP_PLATFORM -D_GNU_SOURCE -I$build/config -I$idfRoot/components/esp_libc/platform_include"
cargo build --locked --release -p p4-runtime-probe --no-default-features --features device-offline --target $target '-Zbuild-std=std,panic_abort'
if ($LASTEXITCODE -ne 0) { throw 'Rust archive build failed' }
Copy-Item "$lab/target/$target/release/libp4_runtime_probe.a" "$lab/device.a"
idf.py -C "$lab/p4-image" -B $build build
if ($LASTEXITCODE -ne 0) { throw 'IDF build failed' }
```

After the archive build, the Unix identity fixture can run against the cached P4 compiler metadata. It builds a hosted permission policy with an explicit Unix user and group, then attempts to pass it to the path-free device constructor. The script requires the compiler's E0061 at that call and fails on any other error.

```powershell
$rustc = (rustup which rustc).Trim()
python p4-runtime-probe/tests/ui/check_identity.py $rustc "$lab/target"
```

After a successful IDF build, inspect `idf025/arti_runtime_probe.elf`, the linker map and the application binary separately. The section totals and IDF size analysis describe the standalone image. They do not measure heap or stack high-water marks or the incremental size in production firmware.

```powershell
riscv32-esp-elf-size -A "$build/arti_runtime_probe.elf"
idf.py -C "$lab/p4-image" -B $build size
Get-FileHash "$build/arti_runtime_probe.elf", "$build/arti_runtime_probe.map", "$build/arti_runtime_probe.bin" -Algorithm SHA256
```
