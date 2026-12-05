# devices/template

A starting point for a new device. Copy this folder to `devices/<board>/`
and follow [docs/ADDING_NEW_DEVICE.md](../../docs/ADDING_NEW_DEVICE.md).

| File | What to change |
|---|---|
| `sdkconfig.defaults` | Target, the device's Kconfig choice, flash, PSRAM, console, partition table path |
| `partitions.csv` | The device's flash layout (the core needs NVS; an app partition) |
| `device.cmake` | Source and include folders, the ESP-IDF components the device code uses |
| `app/app_main.c` | Start order: platform, core, NVS, UI, storage, network, `simplego_core_run()` |
| `platform/template_platform.c` | The core's platform functions (`sg_platform.h`): SD card, bus lock, network state |

The template is not built: it has no entry in the `SIMPLEGO_DEVICE` choice
(`main/Kconfig.projbuild`) until a device is made from it.
