# Arti ESP32-P4 laboratory

This standalone application exercises the Arti runtime and the unbootstrapped client constructor at link time. Build outside the SimpleGo worktree. The `runtime` feature retains Tokio, Rustls, Arti's coarse clock and a timer. The `client` feature adds `TorClient::with_runtime(...).bootstrap_behavior(Manual).create_unbootstrapped()`, onion-service client support, compression and bundled SQLite. The program has no bootstrap or stream request. A successful image build establishes link coverage only. See [Communication #021](../../docs/engineering/outgoing/021-active-arti-porting.md) for measured outcomes and platform limitations.

## Prepare

Use Git, Python 3.12 or later and the Windows ESP-IDF 6.1.1 PowerShell environment from [#019](../../docs/engineering/outgoing/019-sg-tor-004c-rust-platform.md). Activate the upstream Rust nightly with rust-src. The preparation script creates a new directory, checks out the pinned Arti revision, verifies registry archives against its original lockfile, then applies the laboratory overlay including its lockfile changes. Use `--source <local-Arti-mirror>` to reuse an upstream clone. Short, space-free build paths simplify GCC response files on Windows.

```powershell
python experiments/arti-p4/prepare.py D:/arti21
Set-Location D:/arti21
$env:RUSTUP_TOOLCHAIN = 'nightly-2026-10-19'
$target = 'riscv32imafc-esp-espidf'
$env:CARGO_TARGET_RISCV32IMAFC_ESP_ESPIDF_RUSTFLAGS = '--cfg espidf_time64 --cfg espidf_picolibc'
$env:CC_riscv32imafc_esp_espidf = 'riscv32-esp-elf-gcc'
$env:AR_riscv32imafc_esp_espidf = 'riscv32-esp-elf-ar'
$env:CARGO_BUILD_JOBS = '8'
cargo check --locked --keep-going -p arti-client --no-default-features --features tokio,rustls,onion-service-client,compression --target $target '-Zbuild-std=std,panic_abort'
```

## Build and link the two profiles

The IDF project supplies the P4 ABI and picolibc specs for native C dependencies. Configure the image to obtain those flags. Run each build separately and inspect its exit code before copying the archive or linking. Use distinct archive names to preserve the successful runtime control when investigating the client. The labs used the upstream release profile with LTO.

```powershell
$lab = (Get-Location).Path.Replace('\','/')
$build = "$lab/image-build"
idf.py -C "$lab/p4-image" -B $build -D IDF_TARGET=esp32p4 -D "PROBE_ARCHIVE=$lab/runtime.a" reconfigure
$idfRoot = $env:IDF_PATH.Replace('\','/')
$env:CFLAGS_riscv32imafc_esp_espidf = "@$build/toolchain/cflags -DESP_PLATFORM -D_GNU_SOURCE -I$build/config -I$idfRoot/components/esp_libc/platform_include"
$env:LIBSQLITE3_FLAGS = '-DSQLITE_OMIT_WAL -DSQLITE_MAX_MMAP_SIZE=0 -DSQLITE_OMIT_LOAD_EXTENSION'
foreach ($profile in @('runtime','client')) {
    cargo build --locked --release -p p4-runtime-probe --features $profile --target $target '-Zbuild-std=std,panic_abort'
    if ($LASTEXITCODE -ne 0) { throw "Cargo failed for $profile" }
    Copy-Item "target/$target/release/libp4_runtime_probe.a" "$lab/$profile.a"
    idf.py -C "$lab/p4-image" -B $build -D "PROBE_ARCHIVE=$lab/$profile.a" build
    if ($LASTEXITCODE -ne 0) { throw "IDF failed for $profile" }
    Copy-Item "$build/arti_runtime_probe.bin" "$lab/$profile.bin"
}
```

The SQLite options use the rollback journal, omit memory mapping and remove dynamic extension loading. File locking and synchronization remain requirements. On IDF 6.1.1 the FatFS VFS reports success for advisory lock operations without enforcing them. This precludes using this database configuration for trusted state on the project microSD. [SQLite build options](https://www.sqlite.org/compile.html) · [ESP-IDF FatFS VFS](https://github.com/espressif/esp-idf/blob/v6.1.1/components/fatfs/vfs/vfs_fat.c)
