# SimpleGo Build System

SimpleGo builds with an unchanged ESP-IDF 5.5.x (tested with 5.5.6) for the T-Deck Plus. The protocol core also builds with ESP-IDF 6.1 (tested with 6.1.1) for the ESP32-P4; see [ESP32-P4 and ESP-IDF 6](#esp32-p4-and-esp-idf-6).

## Project Layout

```
CMakeLists.txt                  # project; picks the T-Deck defaults if none are given
sdkconfig.defaults.vault        # edition overlay: encrypted NVS (burns an eFuse key)
sdkconfig.defaults.test         # edition overlay: heap poisoning for tests
sdkconfig.defaults.open         # edition overlay: the default (kept for old commands)
dependencies.lock               # resolved component versions (committed)
main/
    CMakeLists.txt              # the device app component: loads devices/<board>/device.cmake
    Kconfig.projbuild           # the device choice SIMPLEGO_DEVICE, Wi-Fi defaults
    main.c, ui/                 # the T-Deck's app and UI
components/
    simplego_core/              # the protocol core (own Kconfig: task placement, test switches)
    wolfssl/                    # wolfSSL 5.9.4 (submodule) + user_settings.h
    sntrup761/                  # post-quantum KEM
    zstd/
    sg_mem/                     # the tracked allocator (the P4 locks a profile without a restart)
    sg_image/                   # received pictures: libjpeg-turbo 3.2.1 and LodePNG (submodules), decoders only
devices/
    t_deck_plus/                # sdkconfig.defaults, partitions.csv, device.cmake, drivers, platform
    esp32p4_jc4880/             # ESP32-P4 bring-up: core self-test, own dependencies.lock
    template/                   # starting point for a new device
```

The root `CMakeLists.txt` only sets the default defaults file and calls `project()`. Each folder under `components/` and `main/` is an ESP-IDF component with its own `idf_component_register()`.

## Device Selection

The device is the Kconfig choice `SIMPLEGO_DEVICE` (`main/Kconfig.projbuild`). Each board's `devices/<board>/sdkconfig.defaults` sets the choice, the target (`CONFIG_IDF_TARGET`) and the board's partition table. Choosing the defaults file therefore chooses the device; no `set-target` step is needed for a new build directory. `main/CMakeLists.txt` then includes `devices/<board>/device.cmake`, which lists the board's source folders, include folders and the ESP-IDF components its code uses.

Without `SDKCONFIG_DEFAULTS`, the build is for the LilyGo T-Deck Plus. Use one build directory per device: target and device are fixed in a build directory's `sdkconfig`.

> **Updating an existing build directory:** until Phone 10 the defaults and the partition table were in the project root. An `sdkconfig` made then still names `partitions.csv` in the root, which is gone. Delete the build directory's `sdkconfig` (or run `idf.py fullclean`) once and build with the new defaults path.

How to add a device: [ADDING_NEW_DEVICE.md](ADDING_NEW_DEVICE.md).

## ESP32-P4 and ESP-IDF 6

`devices/esp32p4_jc4880` builds the protocol core for the ESP32-P4 (SimpleGo Phone board, chip revision 3.x) with ESP-IDF 6.1.1 and runs `simplego_core_selftest()` at boot: version, crypto known answers, X448, Ed25519, sntrup761, link detection. It has no UI, no network and no storage yet; chip, flash, PSRAM, cache and console settings are those tested in Phone 09.

```bash
# with ESP-IDF 6.1.1 exported
idf.py -B build-p4 -DSDKCONFIG_DEFAULTS="devices/esp32p4_jc4880/sdkconfig.defaults" build
idf.py -B build-p4 -p <port> flash monitor
```

The partition table sits at 0x10000 (`CONFIG_PARTITION_TABLE_OFFSET`): the 6.1.1 bootloader leaves only 2 % free below the default 0x8000, and the table cannot move later by OTA. Component versions are locked in `devices/esp32p4_jc4880/dependencies.lock` (the root `CMakeLists.txt` selects it for the ESP32-P4), so a P4 build does not rewrite the T-Deck's `dependencies.lock`.

What ESP-IDF 6 changes for SimpleGo:

| Change in ESP-IDF 6 | What SimpleGo does |
|---|---|
| The `json` component was removed | The core takes `espressif/cjson` from the registry on ESP-IDF 6 (`components/simplego_core/idf_component.yml`), `json` on ESP-IDF 5 |
| picolibc is the C library | `components/zstd`: the C11 Annex K request is set for the whole file on ESP-IDF 6 |
| Mbed TLS 4 (PSA) | The core uses no Mbed TLS API (crypto interface on libsodium and wolfCrypt); libsodium's SHA-2 backend builds against it |
| The legacy `driver` component was removed | Not used by the core; the T-Deck's code (ESP-IDF 5) still uses it and moves to the `esp_driver_*` components when it changes IDF |

The core needs from ESP-IDF: FreeRTOS (tasks, semaphores, queues), `esp_ringbuf`, `nvs_flash`, `esp_timer`, `esp_random` and `bootloader_random` (SAR ADC entropy), `esp_mac` (device-bound history key), lwIP sockets, the VFS (`/sdcard` through stdio) and, in test builds only, `esp_driver_usb_serial_jtag`.

## TLS (wolfSSL) and Crypto

All connections to SMP relays use wolfSSL (`components/simplego_core/net/smp_tls.c`), not Mbed TLS. SimpleX relays authenticate with Ed25519 or Ed448 certificates, and the Mbed TLS in ESP-IDF can neither verify EdDSA nor offer it in TLS 1.3. wolfSSL checks the chain [leaf, CA], compares the SHA-256 of the CA certificate with the keyHash of the server address and checks CertificateVerify.

wolfSSL is a git submodule in `components/wolfssl/wolfssl`, pinned to the tag `v5.9.4-stable` (commit `3c5eead4`). The component registry only offers 5.8.2 and the wolfSSL repository has no `idf_component.yml`, so it does not come through the component manager. Configuration: `components/wolfssl/include/user_settings.h` (TLS 1.3 client, ChaCha20-Poly1305, X25519/X448, Ed25519/Ed448, AES-256-GCM encryption for the core).

```bash
# New clone
git clone --recursive --shallow-submodules https://github.com/IT-and-MORE-Systems/SimpleGo.git

# Existing clone
git submodule update --init --depth 1
```

Without the submodule, CMake stops with a message that contains this command.

The core uses no Mbed TLS API: hashes, HKDF and AES-256-GCM go through its crypto interface (`components/simplego_core/crypto/sg_crypto.c`, libsodium and wolfCrypt). Mbed TLS stays in the image for ESP-IDF itself (the Wi-Fi supplicant) and as libsodium's SHA-2 backend (`CONFIG_LIBSODIUM_USE_MBEDTLS_SHA`).

## Editions: Open (default) and Vault

A build without an edition overlay is **Open**: NVS is not encrypted and no eFuse is changed. **Vault** is built with its overlay after the device's defaults:

```bash
# Open (default)
idf.py build

# Vault: NVS encryption with an HMAC key in eFuse BLOCK_KEY1
idf.py -DSDKCONFIG_DEFAULTS="devices/t_deck_plus/sdkconfig.defaults;sdkconfig.defaults.vault" build
```

> **Warning:** on the first boot of a Vault firmware, ESP-IDF burns a random HMAC key into eFuse `BLOCK_KEY1`. This **cannot be undone**: the key block can never be changed or erased, and the encrypted NVS data can only be read with it. Flash Vault only on a device that is to stay Vault.

> **Changing the edition:** defaults files only set options that are not yet in `sdkconfig`. Delete `sdkconfig` in the build directory (or `idf.py fullclean`) before building the other edition.

## Test Builds: Heap Poisoning

Normal builds (Open and Vault) have **no** heap poisoning: on the T-Deck it costs about 7.8 KB of internal RAM (measured in Phone 02a: free internal heap before the app tasks 8.9 KB instead of 16.7 KB), and the device needs internal RAM for Wi-Fi and TLS. The stack protector (`CONFIG_COMPILER_STACK_CHECK_MODE_NORM`) stays on in all builds.

Test builds get heap poisoning through `sdkconfig.defaults.test` (`CONFIG_HEAP_POISONING_COMPREHENSIVE`: finds overruns and use after `free`):

```bash
# Test build (Open)
idf.py -DSDKCONFIG_DEFAULTS="devices/t_deck_plus/sdkconfig.defaults;sdkconfig.defaults.test" build

# Test build on Vault
idf.py -DSDKCONFIG_DEFAULTS="devices/t_deck_plus/sdkconfig.defaults;sdkconfig.defaults.vault;sdkconfig.defaults.test" build
```

The core's test switches (`CONFIG_SIMPLEGO_TEST_*`, in `components/simplego_core/Kconfig`) are set additionally for their tests. A test firmware is never given to anyone.

## Build Commands

```bash
# T-Deck Plus, Open
idf.py build

# Flash and monitor
idf.py -p COM6 flash monitor

# Another device, in its own build directory
idf.py -B build-<board> -DSDKCONFIG_DEFAULTS="devices/<board>/sdkconfig.defaults" build
```

## Common Errors

| Error | Cause and fix |
|---|---|
| `Called idf_component_register from a non-component directory` | `idf_component_register()` only belongs in a component's `CMakeLists.txt` (`main/`, `components/*/`), not in the root. |
| `SDKCONFIG_DEFAULTS '...sdkconfig.defaults' does not exist` | An old command with the root `sdkconfig.defaults`: use `devices/<board>/sdkconfig.defaults`. |
| `partitions.csv` not found | An `sdkconfig` from before Phone 10: delete it once (see Device Selection). |
| `Component xyz not found` | A name in REQUIRES that is not in the build: check `components/`, `managed_components/` and `device.cmake`. |
| A core header not found in UI code | The UI only sees `simplego_core.h`; what it needs from the core belongs in that header. |

## References

- [ESP-IDF Build System](https://docs.espressif.com/projects/esp-idf/en/latest/esp32/api-guides/build-system.html)
- [ESP-IDF Kconfig](https://docs.espressif.com/projects/esp-idf/en/latest/esp32/api-reference/kconfig.html)
