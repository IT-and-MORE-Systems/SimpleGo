# Offline Arti constructor storage laboratory

This opt-in experiment builds on [the #021 laboratory](../arti-p4/README.md). It exercises a private, disposable directory cache through Arti's real constructor. Persistent state continues to use Arti's normal permission checks and lock acquisition. The ESP32-P4 application uses manual bootstrap and has no connect or bootstrap request. [Measurements and limitations](../../docs/engineering/outgoing/023-arti-storage-and-link.md)

## Prepare a separate checkout

Start in the Native Tor worktree with Python 3.12+, Git, the #019 Rust nightly with rust-src, and an activated ESP-IDF 6.1.1 PowerShell environment. Preparation requires a **new destination**. It verifies all source archives, including libsqlite3-sys, using the original lockfile checksums. The resulting overlay has a separate, locked dependency graph.

```powershell
$experiment = (Resolve-Path experiments/arti-p4-storage).Path
python "$experiment/prepare.py" D:/arti23
Set-Location D:/arti23
$env:RUSTUP_TOOLCHAIN = 'nightly-2026-10-19'
$env:CARGO_BUILD_JOBS = '8'
```

Pass `--source <local Arti mirror>` to reuse an upstream checkout. Use a short, space-free build path on Windows. The measured build reused a copy of #021's Cargo cache and kept all new native artifacts outside its build tree.

## Windows host tests

The Rust storage tests exercise Arti and rusqlite. The constructor test uses the upstream `MockRuntime` with an in-process network and real temporary filesystem state. The C executable independently exercises the SQLite OS interface compiled with the P4 laboratory options and MinGW pthreads.

```powershell
cargo test --locked -p tor-dirmgr --no-default-features --features static,lab-private-cache --lib
cargo test --locked -p p4-runtime-probe --features client --test private_constructor
$src = 'p4-deps/libsqlite3-sys-0.39.1/sqlite3'
gcc -O1 -DSQLITE_THREADSAFE=1 -DSQLITE_OS_OTHER=1 -DSIMPLEGO_LAB_PTHREAD_MUTEX=1 -DSQLITE_TEMP_STORE=3 -DSQLITE_OMIT_DESERIALIZE=1 -DSQLITE_OMIT_WAL -DSQLITE_MAX_MMAP_SIZE=0 -DSQLITE_OMIT_LOAD_EXTENSION "-I$src" "$src/sqlite3.c" "$src/memory_vfs.c" "$experiment/vfs_test.c" -pthread -lbcrypt -o vfs-test.exe
if ($LASTEXITCODE -eq 0) { ./vfs-test.exe }
```

## P4 client link

Use the client profile in this checkout. The C entry establishes exclusive use of the SAR ADC entropy source for this standalone application before Rust starts. This setup is specific to the offline P4 harness. The port uses the public ESP-IDF RNG and wall-clock APIs for SQLite. It has no firmware registration.

```powershell
$lab = (Get-Location).Path.Replace('\','/')
$build = "$lab/idf023"
$target = 'riscv32imafc-esp-espidf'
$env:CARGO_TARGET_RISCV32IMAFC_ESP_ESPIDF_RUSTFLAGS = '--cfg espidf_time64 --cfg espidf_picolibc'
$env:CC_riscv32imafc_esp_espidf = 'riscv32-esp-elf-gcc'
$env:AR_riscv32imafc_esp_espidf = 'riscv32-esp-elf-ar'
idf.py -C "$lab/p4-image" -B $build -D IDF_TARGET=esp32p4 -D "PROBE_ARCHIVE=$lab/client-final.a" reconfigure
$idfRoot = $env:IDF_PATH.Replace('\','/')
$env:CFLAGS_riscv32imafc_esp_espidf = "@$build/toolchain/cflags -DESP_PLATFORM -D_GNU_SOURCE -I$build/config -I$idfRoot/components/esp_libc/platform_include"
$env:LIBSQLITE3_FLAGS = '-DSQLITE_OMIT_WAL -DSQLITE_MAX_MMAP_SIZE=0 -DSQLITE_OMIT_LOAD_EXTENSION'
cargo build --locked --release -p p4-runtime-probe --features client --target $target '-Zbuild-std=std,panic_abort'
if ($LASTEXITCODE -ne 0) { throw 'Cargo client archive build failed' }
Copy-Item "target/$target/release/libp4_runtime_probe.a" "$lab/client-final.a"
idf.py -C "$lab/p4-image" -B $build build
```

The measured final IDF command exited 2. The report lists the remaining link symbols. On hardware, the standalone entropy setup would require exclusive ADC access and verification against the device revision. [ESP32-P4 RNG prerequisites](https://docs.espressif.com/projects/esp-idf/en/stable/esp32p4/api-reference/system/random.html)
