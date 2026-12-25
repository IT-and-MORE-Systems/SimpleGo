# Adding a New Device

SimpleGo is one firmware repository for several devices. The SimpleX protocol (relays, agent protocol, double ratchet, contacts, history) is the protocol core, `components/simplego_core`, and is the same on every device. A device adds its start-up code, its UI and a few platform functions. This guide shows how, using `devices/template` as the starting point.

> **Status:** one device is in use: `devices/esp32p4_jc4880`, the SimpleGo Phone (ESP32-P4, ESP-IDF 6.1.1) with network through a C6. A second board, the Waveshare ESP32-P4-WIFI6-Touch-LCD-4.3 (`devices/esp32p4_ws43`), is in development. Both build the code they share in `devices/esp32p4_common`; a board folder holds only what differs (pins and panel values in `board/`, settings, partition table), which is the example to follow for another ESP32-P4 board with a 480x800 screen. For another chip or screen read `devices/template` (which targets the ESP32-S3). See [ARCHITECTURE.md](ARCHITECTURE.md) for the core's API.

---

## What a device provides

| Part | Where | What |
|---|---|---|
| Build configuration | `devices/<board>/sdkconfig.defaults` | target, the Kconfig choice of the device, flash, PSRAM, console, partition table |
| Flash layout | `devices/<board>/partitions.csv` | NVS for the core (large: about 5.7 KB per contact), the app partition |
| Build list | `devices/<board>/device.cmake` | source folders, include folders, ESP-IDF components the device code uses |
| Start-up | `devices/<board>/app/` | `app_main`: platform, core, NVS, UI, storage, network, `simplego_core_run()` |
| Platform functions | `devices/<board>/platform/` | an `sg_platform_t` for the core: SD card, bus lock, network state |
| UI | the device's own folder | uses `simplego_core.h` only: events in, function calls out |

The core needs from the chip: FreeRTOS, NVS, lwIP sockets, PSRAM for its contact, ratchet and handshake arrays (128 slots each), and an internal RAM stack for the task that runs `simplego_core_run()`.

---

## Step by step

### 1. Copy the template

```bash
cp -r devices/template devices/my_board
```

Rename `template_platform.[ch]` and `template_platform_register()` to your board's name.

### 2. Add the board to the device choice

In `main/Kconfig.projbuild`, add an entry to the `SIMPLEGO_DEVICE` choice and its folder name to `SIMPLEGO_DEVICE_DIR`:

```kconfig
    config SIMPLEGO_DEVICE_MY_BOARD
        bool "My Board (ESP32-S3)"
        depends on IDF_TARGET_ESP32S3
```

```kconfig
    default "my_board" if SIMPLEGO_DEVICE_MY_BOARD
```

If the board is not an ESP32-P4, add a default for its target to the choice (`default SIMPLEGO_DEVICE_MY_BOARD if IDF_TARGET_...`). Without a device for the chip, `main/CMakeLists.txt` stops the build. For the first build pass (requirements are read before any `sdkconfig` exists) it takes the template's requirements for any chip but the ESP32-P4; if your board needs more components, map its target to your folder there.

### 3. Build configuration

In `devices/my_board/sdkconfig.defaults` set at least:

```
CONFIG_IDF_TARGET="esp32s3"
CONFIG_SIMPLEGO_DEVICE_MY_BOARD=y
CONFIG_PARTITION_TABLE_CUSTOM=y
CONFIG_PARTITION_TABLE_CUSTOM_FILENAME="devices/my_board/partitions.csv"
CONFIG_PARTITION_TABLE_FILENAME="devices/my_board/partitions.csv"
CONFIG_SPIRAM=y
```

and the flash, PSRAM and console settings of the board. `devices/esp32p4_jc4880/sdkconfig.defaults` is a complete, working configuration to compare with (TLS, libsodium, task stacks).

### 4. Platform functions

Fill the table in `platform/`:

```c
static const sg_platform_t s_platform = {
    .sd_mount       = board_sd_mount,      /* FAT at SG_PLATFORM_SD_MOUNT_POINT */
    .sd_unmount     = board_sd_unmount,
    .storage_lock   = board_bus_lock,      /* only if the SD card shares a bus */
    .storage_unlock = board_bus_unlock,
    .network_up     = board_network_up,    /* true once there is an IP address */
};
```

Leave a member NULL for the default: no SD card (no history), no lock, network always up. If the board's own chip starts a radio (Wi-Fi on the ESP32-S3; not on the ESP32-P4, whose radio is the C6), call `smp_entropy_rf_starting()` before `esp_wifi_start()` and `smp_entropy_rf_started(ok)` after it.

### 5. Start-up and UI

`app/app_main.c` in the template has the order the core needs. Register the event handler before `simplego_core_mount_storage()`; the handler runs on the core's tasks, so copy each event to the UI's own task (the Phone: `devices/esp32p4_common/app/`).

### 6. Build

Use a build directory of its own for each device:

```bash
idf.py -B build-my_board -DSDKCONFIG_DEFAULTS="devices/my_board/sdkconfig.defaults" build
```

The target comes from the defaults file. Edition overlays go after it, e.g. `;sdkconfig.defaults.vault` for encrypted NVS (read [BUILD_SYSTEM.md](BUILD_SYSTEM.md) first: Vault burns an eFuse key).

---

## Checklist

- [ ] `devices/<board>/` with `sdkconfig.defaults`, `partitions.csv`, `device.cmake`, `app/`, `platform/`
- [ ] entry in the `SIMPLEGO_DEVICE` choice and in `SIMPLEGO_DEVICE_DIR`
- [ ] the UI includes `simplego_core.h` and no other core header
- [ ] builds from a clean build directory; the size of the app image against its partition
- [ ] on the device: boot, connect to a relay, a message both ways, a delivery receipt, a reconnect after the network drops
