# SimpleGo Build System

The SimpleGo Phone firmware for the ESP32-P4 builds with an unchanged ESP-IDF 6.1.1; see [ESP32-P4 and ESP-IDF 6](#esp32-p4-and-esp-idf-6). The protocol core also builds for the ESP32-S3 with ESP-IDF 5.5.x (tested with 5.5.6), see [core-component.md](core-component.md).

## Project Layout

```
CMakeLists.txt                  # project; picks the Phone defaults if none are given
sdkconfig.defaults.vault        # edition overlay: encrypted NVS (burns an eFuse key)
sdkconfig.defaults.test         # edition overlay: heap poisoning for tests
sdkconfig.defaults.open         # edition overlay: the default (kept for old commands)
main/
    CMakeLists.txt              # the device app component: loads devices/<board>/device.cmake
    Kconfig.projbuild           # the device choice SIMPLEGO_DEVICE, Wi-Fi defaults
components/
    simplego_core/              # the protocol core (own Kconfig: task placement, test switches)
    wolfssl/                    # wolfSSL 5.9.4 (submodule) + user_settings.h
    sntrup761/                  # post-quantum KEM
    zstd/
    sg_mem/                     # the tracked allocator (the P4 locks a profile without a restart)
    sg_image/                   # received pictures: libjpeg-turbo 3.2.1 and LodePNG (submodules), decoders only
    sg_markdown/                # message formatting (Phone)
    sg_apphost/                 # the Phone's App host
    sg_app_sdk/                 # the headers an App builds against
devices/
    esp32p4_common/             # the ESP32-P4 boards' shared app, apps, board, platform, UI, dependencies.lock
    esp32p4_jc4880/             # SimpleGo Phone: settings, partition table, C6 notes
    esp32p4_ws43/               # Waveshare 4.3, in development: the same for this board
    template/                   # starting point for a new device
```

The root `CMakeLists.txt` only sets the default defaults file and calls `project()`. Each folder under `components/` and `main/` is an ESP-IDF component with its own `idf_component_register()`.

## Device Selection

The device is the Kconfig choice `SIMPLEGO_DEVICE` (`main/Kconfig.projbuild`). Each board's `devices/<board>/sdkconfig.defaults` sets the choice, the target (`CONFIG_IDF_TARGET`) and the board's partition table. Choosing the defaults file therefore chooses the device; no `set-target` step is needed for a new build directory. `main/CMakeLists.txt` then includes `devices/<board>/device.cmake`, which lists the board's source folders, include folders and the ESP-IDF components its code uses.

Without `SDKCONFIG_DEFAULTS`, the build is for the SimpleGo Phone. A chip without a device in the list stops the build with a message. Use one build directory per device: target and device are fixed in a build directory's `sdkconfig`.

> **Updating an existing build directory:** until Phone 10 the defaults and the partition table were in the project root. An `sdkconfig` made then still names `partitions.csv` in the root, which is gone. Delete the build directory's `sdkconfig` (or run `idf.py fullclean`) once and build with the new defaults path.

How to add a device: [ADDING_NEW_DEVICE.md](ADDING_NEW_DEVICE.md).

## Application Size Warning

After each build, `tools/check_app_fill.py` prints a warning when the application fills more than 85 % of its partition. It does not stop the build; the ESP-IDF size check does that once the image no longer fits.

`tools/app_sizes.py` then measures in the linker's map file what each App takes of the image and prints a warning when the sizes the Store shows (`devices/esp32p4_common/apps/p4_app_sizes.h`) no longer match. `python tools/app_sizes.py --map build/simplex_client.map --write` updates them, from a build that contains Tor. The pictures on an App's page are screenshots of the device, prepared by `tools/gen_app_previews.py`.

Pictures are embedded only for an App that is in the image: those of Tor only in a build with the Tor overlay (`devices/esp32p4_common/p4.cmake`).

## ESP32-P4 and ESP-IDF 6

`devices/esp32p4_jc4880` is the firmware of the SimpleGo Phone on the Guition JC4880P443C_I_W board (ESP32-P4, chip revision 3.01 or newer, 16 MB flash, ESP32-C6 for Wi-Fi), built with ESP-IDF 6.1.1: the protocol core, the screen and touch interface, the App host, Vault files and profiles. Flash and console settings started from those tested in Phone 09.

```bash
# with ESP-IDF 6.1.1 exported
idf.py build
idf.py -p <port> flash monitor

# with an overlay, in its own build directory
idf.py -B build-xip -DSDKCONFIG_DEFAULTS="devices/esp32p4_jc4880/sdkconfig.defaults;devices/esp32p4_jc4880/sdkconfig.defaults.xip" build
```

Before a board's `sdkconfig.defaults` the root `CMakeLists.txt` puts `devices/esp32p4_common/sdkconfig.defaults` (and the same for `.devtor`), so a board's file holds only what differs.

**Waveshare 4.3 (in development).** `devices/esp32p4_ws43` builds with ESP-IDF 6.1.1 for the Waveshare ESP32-P4-WIFI6-Touch-LCD-4.3 (32 MB flash):

```bash
idf.py -B build-ws43 -DSDKCONFIG_DEFAULTS="devices/esp32p4_ws43/sdkconfig.defaults" build
```

Its console is UART0 behind the board's USB bridge; `devices/esp32p4_ws43/sdkconfig.defaults.lab` sets it to 2000000 baud for test builds (then `tools/p4_screenshot.py` takes `--baud 2000000`). Its second application slot and its emoji partition lie above 16 MB, where running code is an experimental ESP-IDF option for quad flash. The C6 ships with an older firmware: [`devices/esp32p4_ws43/c6/README.md`](../devices/esp32p4_ws43/c6/README.md). Its partition table is at 0x20000, so its addresses differ from the Phone's: `c6_fw` at `0xe00000`, `emoji` at `0x1c00000`. Do not flash an image of one board onto the other.

Optional overlays, appended with `;` after the board's defaults:

| Overlay | What it does |
|---|---|
| `sdkconfig.defaults.vault` | encrypted NVS; burns an eFuse key, see [Editions](#editions-open-default-and-vault) |
| `devices/esp32p4_jc4880/sdkconfig.defaults.xip` | code and constants in PSRAM; costs about 4.3 MB of PSRAM, gains a few frames per second |
| `devices/esp32p4_jc4880/sdkconfig.defaults.devtor` | development only: the Tor transport, see below |

Two steps are not part of `idf.py flash`:

- **ESP32-C6 firmware.** The P4 talks to the C6 through esp_hosted 3.1; the C6 has to run the matching co-processor firmware. Build it once and write it into the `c6_fw` partition; the P4 then updates the C6 at its next start. Steps: [`devices/esp32p4_jc4880/c6/README.md`](../devices/esp32p4_jc4880/c6/README.md).
- **Emoji images.** The `emoji` partition (offset `0xd22000`) is built from Fluent Emoji and flag-icons with `tools/gen_emoji_partition.py` (the commands are in its header) and written with `esptool`; the images are not in the repository.

**Tor overlay.** It links a prebuilt archive of the Tor transport (`devices/esp32p4_common/components/simplego_tor/SOURCE.md`) that is **not in this repository**, so a clean clone cannot build it. It uses its own partition table with one large application slot (`partitions_dev_tor.csv`). The archive in use is 0.161.0; its SHA-256 is in `prebuilt/archive.cmake`, and the build stops if the file does not match. Tor works in one region of 8,000,000 bytes of PSRAM, reserved at boot while Tor is active, and keeps its directory on the SD card. A lock does not wait for Tor to stop: the stop ends in the background, and the region is zeroed after it. Take a full flash backup before flashing it, and use it on the 16 MB development board only. One image serves both modes: over Tor the relays are reached by the onion addresses in the preset list, without Tor by their public names; `CONFIG_SIMPLEGO_TEST_RELAY` is for tests against a lab relay only. The other builds contain no Tor code.

The partition table sits at 0x10000 (`CONFIG_PARTITION_TABLE_OFFSET`): the 6.1.1 bootloader leaves only 2 % free below the default 0x8000, and the table cannot move later by OTA. Component versions are locked in `devices/esp32p4_common/dependencies.lock` (the root `CMakeLists.txt` selects it for the ESP32-P4).

What ESP-IDF 6 changes for SimpleGo:

| Change in ESP-IDF 6 | What SimpleGo does |
|---|---|
| The `json` component was removed | The core takes `espressif/cjson` from the registry on ESP-IDF 6 (`components/simplego_core/idf_component.yml`), `json` on ESP-IDF 5 |
| picolibc is the C library | `components/zstd`: the C11 Annex K request is set for the whole file on ESP-IDF 6 |
| Mbed TLS 4 (PSA) | The core uses no Mbed TLS API (crypto interface on libsodium and wolfCrypt); libsodium's SHA-2 backend builds against it |
| The legacy `driver` component was removed | Not used; the Phone uses the `esp_driver_*` components |

The core needs from ESP-IDF: FreeRTOS (tasks, semaphores, queues), `esp_ringbuf`, `nvs_flash`, `esp_timer`, `esp_random` and `bootloader_random` (SAR ADC entropy), `esp_mac` (device-bound history key), lwIP sockets, the VFS (`/sdcard` through stdio) and, in test builds only, `esp_driver_usb_serial_jtag`.

## TLS (wolfSSL) and Crypto

All connections to SMP relays use wolfSSL (`components/simplego_core/net/smp_tls.c`), not Mbed TLS. SimpleX relays authenticate with Ed25519 or Ed448 certificates, and the Mbed TLS in ESP-IDF can neither verify EdDSA nor offer it in TLS 1.3. wolfSSL checks the chain [leaf, CA], compares the SHA-256 of the CA certificate with the keyHash of the server address and checks CertificateVerify.

wolfSSL is a git submodule in `components/wolfssl/wolfssl`, pinned to the tag `v5.9.4-stable` (commit `3c5eead4`). The component registry only offers 5.8.2 and the wolfSSL repository has no `idf_component.yml`, so it does not come through the component manager. Configuration: `components/wolfssl/include/user_settings.h` (TLS 1.3 client, ChaCha20-Poly1305, X25519/X448, Ed25519/Ed448, AES-256-GCM encryption for the core).

```bash
# New clone
git clone --recursive --shallow-submodules https://github.com/IT-and-MORE-Systems/simplego-phone.git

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
# (planned for the Phone; not set up or tested yet)
idf.py -DSDKCONFIG_DEFAULTS="devices/esp32p4_jc4880/sdkconfig.defaults;sdkconfig.defaults.vault" build
```

> **Warning:** on the first boot of a Vault firmware, ESP-IDF burns a random HMAC key into eFuse `BLOCK_KEY1`. This **cannot be undone**: the key block can never be changed or erased, and the encrypted NVS data can only be read with it. Flash Vault only on a device that is to stay Vault.

> **Changing the edition:** defaults files only set options that are not yet in `sdkconfig`. Delete `sdkconfig` in the build directory (or `idf.py fullclean`) before building the other edition.

## Test Builds: Heap Poisoning

Normal builds (Open and Vault) have **no** heap poisoning: it costs internal RAM (about 7.8 KB as measured in Phone 02a on an ESP32-S3: free internal heap before the app tasks 8.9 KB instead of 16.7 KB), and a device needs internal RAM for Wi-Fi and TLS. The stack protector (`CONFIG_COMPILER_STACK_CHECK_MODE_NORM`) stays on in all builds.

Test builds get heap poisoning through `sdkconfig.defaults.test` (`CONFIG_HEAP_POISONING_COMPREHENSIVE`: finds overruns and use after `free`):

```bash
# Test build (Open)
idf.py -DSDKCONFIG_DEFAULTS="devices/esp32p4_jc4880/sdkconfig.defaults;sdkconfig.defaults.test" build

# Test build on Vault
idf.py -DSDKCONFIG_DEFAULTS="devices/esp32p4_jc4880/sdkconfig.defaults;sdkconfig.defaults.vault;sdkconfig.defaults.test" build
```

The core's test switches (`CONFIG_SIMPLEGO_TEST_*`, in `components/simplego_core/Kconfig`) are set additionally for their tests. For measurements, `CONFIG_SIMPLEGO_TEST_RX_LOAD` adds the serial console lines `rxload N` (up to three further receiving relay connections beside the main one) and `storewrites` (the file store's writes to the SD card); `mon read` lists the CPU share per task in a build with `CONFIG_FREERTOS_GENERATE_RUN_TIME_STATS`. A test firmware is never given to anyone.

## Build Commands

```bash
# SimpleGo Phone, Open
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
