# SimpleGo Architecture

This document describes the software architecture of SimpleGo, an implementation of the SimpleX Messaging Protocol for dedicated secure communication devices.

> **Status:** the protocol core is its own ESP-IDF component, `components/simplego_core`, with no screen or device code. A device uses it through one public header (`simplego_core.h`) and provides a small platform interface (`sg_platform.h`). Two devices are built on it: the SimpleGo Phone (ESP32-P4, `devices/esp32p4_jc4880`) and the LilyGo T-Deck Plus, the development and reference device; `devices/template` is the starting point for a new one. Other repositories can build against the core as a pinned component ([core-component.md](core-component.md)). The earlier HAL design (`main/hal/*.h`, never implemented) was removed. The devices, tiers and hardware further down in this document are plans unless marked otherwise.

---

## Table of Contents

1. [Design Philosophy](#design-philosophy)
2. [System Overview](#system-overview)
3. [Layer Architecture](#layer-architecture)
4. [Protocol Core and Platform Interface](#protocol-core-and-platform-interface)
5. [Protocol Implementation](#protocol-implementation)
6. [Cryptographic Architecture](#cryptographic-architecture)
7. [User Interface Layer](#user-interface-layer)
8. [Device Implementations](#device-implementations)
9. [Memory Architecture](#memory-architecture)
10. [Build System](#build-system)
11. [Security Architecture](#security-architecture)

---

## Design Philosophy

SimpleGo is built on three core principles:

### Single Codebase, Multiple Devices

Design goal: the protocol implementation and user interface are written once and shared across hardware platforms, and only the hardware-specific code differs between devices. This approach aims to ensure:

- Protocol bugs are fixed once for all devices
- Security updates propagate automatically
- New features benefit all platforms simultaneously
- Development effort is maximized

### Minimal Trusted Computing Base

Security increases as code size decreases. SimpleGo targets approximately 50,000 lines of code compared to approximately 50,000,000 in a typical smartphone operating system. Every line of code is a potential vulnerability. By minimizing the codebase, we minimize the attack surface.

### Hardware-Enforced Security

Software security alone is insufficient against physical attacks. Planned for later hardware tiers, not in the current firmware:

- Secure Elements for key storage
- Hardware cryptographic acceleration
- Tamper detection circuits
- Secure boot chains
- Flash encryption

---

## System Overview

```
+---------------------------------------------------------------------+
|  DEVICE (devices/<board>/, for the T-Deck also main/)               |
|                                                                     |
|   app_main: start order        UI (T-Deck: main/ui, LVGL)           |
|   drivers (display, keyboard)  Wi-Fi, SNTP                          |
|   platform functions (sg_platform_t): SD card, bus lock, network   |
+----------------------------|----------------------^-----------------+
         simplego_core.h     |  calls               |  events
         sg_platform.h       v                      |  (sg_event_t)
+---------------------------------------------------------------------+
|  PROTOCOL CORE (components/simplego_core)                           |
|                                                                     |
|   core/      start, network task, app task, events, accessors       |
|   protocol/  SMP commands, agent protocol, ratchet, chat, links     |
|   state/     contacts, history (SD), storage (NVS), relays          |
|   net/       TCP and TLS 1.3 (wolfSSL) to SMP relays                |
|   crypto/    sg_crypto (SHA-2, HKDF, AES-GCM), X448, entropy        |
+----------------------------|----------------------------------------+
                             v
+---------------------------------------------------------------------+
|  LIBRARIES: libsodium, wolfSSL (submodule), sntrup761, zstd, cJSON  |
|  ESP-IDF: FreeRTOS, NVS, lwIP, VFS                                  |
+---------------------------------------------------------------------+
```

---

## Layer Architecture

### Layer Independence

| Layer | Depends On | Provides To |
|-------|------------|-------------|
| Device app and UI | `simplego_core.h`, its own drivers | The user |
| Platform functions | Device drivers | The core (`sg_platform_t`) |
| Protocol core | Libraries, ESP-IDF, the registered platform functions | The device (`simplego_core.h`) |
| Libraries | ESP-IDF | The core |

The core does not include a UI, LVGL or device header, and it does not link against device code: the device registers its platform functions at run time. The UI includes no core header but `simplego_core.h`.

---

## Protocol Core and Platform Interface

### Component layout

```
components/simplego_core/
+-- include/
|   +-- simplego_core.h     # the API (the only header a UI includes)
|   +-- sg_platform.h       # what a device provides
+-- private_include/        # everything else: core and host tests only
+-- core/                   # start, tasks, events, accessors, platform calls
+-- protocol/  state/  net/  crypto/  util/
+-- Kconfig                 # task placement, test build switches
+-- idf_component.yml       # libsodium, cJSON on ESP-IDF 6, core version
```

### The API (`simplego_core.h`)

**Start.** A device starts the core in this order:

| Call | What it does |
|---|---|
| `simplego_core_set_platform(&table)` | the device's platform functions (before anything else) |
| `simplego_core_init()` | entropy pool, libsodium, X448, TLS |
| `nvs_flash_init()` | the device: plain or encrypted NVS |
| `simplego_core_load()` | stored settings, contact, ratchet and handshake arrays in PSRAM |
| UI up, `simplego_core_set_event_handler()` | |
| `simplego_core_mount_storage()` | SD card through the platform, under the bus lock |
| network up, clock set | the device (Wi-Fi, SNTP) |
| `simplego_core_run()` | PQ task, relays, session restore, connect, subscribe, network task, app loop: blocks |

**Events (core to UI).** One handler, called on the core's tasks: `sg_event_t` with a type (`SG_EVT_MESSAGE`, `SG_EVT_DELIVERY_STATUS`, `SG_EVT_SHOW_QR`, `SG_EVT_CONNECT_*`, `SG_EVT_LINK_*`, `SG_EVT_HISTORY_BATCH`, `SG_EVT_BOOT_STATUS` and others), a contact index, a sequence number and up to 255 bytes of text. The handler must not block and must not call the UI toolkit unless that call is safe from any task: the T-Deck copies the event into a queue that an LVGL timer empties (`main/main.c`). Boot progress (`SG_EVT_BOOT_STATUS`) goes to the splash screen's thread-safe setters directly.

**Commands and queries (UI to core).** All callable from the UI task:

| Area | Functions |
|---|---|
| Sending | `simplego_core_send_text(text, ui_seq)`: the UI's sequence number comes back in `SG_EVT_DELIVERY_STATUS` |
| Contacts | `sg_contact_count/_is_active/_name/_is_connected/_delete`, `smp_set/get_active_contact`, `smp_request_add_contact`, `smp_get_pending_contact_slot`, `smp_abort_pending_contact`, `smp_get_qr_full` |
| Joining a link | `smp_request_link_fetch/_join/_cancel`, `sl_find` |
| History | `smp_request_load_history`, the batch `smp_history_batch*`, `smp_history_get_counts`, `history_message_t` |
| Encryption | `sg_pq_status()` of the active chat, `smp_settings_get/set_pq_enabled` |
| Relays | `smp_server_t`, `smp_servers_count/get/get_active/get_active_index/set_active`, `smp_operators_get_name`, `smp_relay_status_text` |
| Server switch | `rotation_start/_is_active/_has_pending/_get_contact_state` |
| Settings | display name, time zone (`g_tz_offset_hours`, read only), `smp_storage_save/load_blob` for the device's own settings in the core's NVS namespace |

Names with the `smp_`, `storage_` and `rotation_` prefixes are the functions the T-Deck UI already used; they keep their names and stored formats, so the update from v0.4.0-beta changes nothing on a device.

### The platform interface (`sg_platform.h`)

A device fills an `sg_platform_t` and registers it before `simplego_core_init()`. A member left NULL keeps the default.

| Member | Default | T-Deck Plus |
|---|---|---|
| `sd_mount`, `sd_unmount` | no card (no history) | SPI SD card at `/sdcard` on the display's bus |
| `storage_lock`, `storage_unlock` | no lock | the LVGL mutex (display and SD share SPI2) |
| `network_up` | always up | Wi-Fi has an IP address |

Beyond the table: the device initialises NVS (the core's namespace is `simplego`), sets the clock (the core reads `time()`), brings the network up (the core opens TCP sockets through lwIP) and tells the entropy pool when its own radio starts (`smp_entropy_rf_starting/_started`; not on a chip without radio, such as the ESP32-P4). Task placement is Kconfig: `SIMPLEGO_CORE_NET_TASK_CORE`, `SIMPLEGO_CORE_NET_TASK_STACK_PSRAM`; the app logic runs on the task that calls `simplego_core_run()`, which needs an internal RAM stack (NVS writes).

### Crypto inside the core

Hashes, HKDF and AES-256-GCM go through `crypto/sg_crypto.c` (libsodium for SHA-2 and HKDF, wolfCrypt for AES-GCM), proved against known-answer vectors and against Mbed TLS in `tests/host/test_sg_crypto.c`. The core uses no Mbed TLS API; see [CRYPTO.md](CRYPTO.md) for the algorithms.

---

## Protocol Implementation

### SimpleX Messaging Protocol (SMP)

SimpleGo implements the SMP client protocol for one-to-one chats:

```
+-----------------------------------------------------------------------+
|                        SMP PROTOCOL STACK                             |
+-----------------------------------------------------------------------+
|                                                                       |
|  +---------------------------+    +-----------------------------+     |
|  |      Agent Protocol       |    |      Connection Manager     |     |
|  |                           |    |                             |     |
|  |  - Message routing        |    |  - Server connections       |     |
|  |  - Delivery confirmation  |    |  - Reconnection logic       |     |
|  |  - Error handling         |    |  - Multi-server support     |     |
|  +---------------------------+    +-----------------------------+     |
|                |                              |                       |
|  +---------------------------+    +-----------------------------+     |
|  |      Queue Manager        |    |      Message Encoder        |     |
|  |                           |    |                             |     |
|  |  - Queue creation         |    |  - Wire format encoding     |     |
|  |  - Subscription           |    |  - Length prefixes          |     |
|  |  - Message retrieval      |    |  - Padding                  |     |
|  +---------------------------+    +-----------------------------+     |
|                |                              |                       |
|  +---------------------------------------------------------------+   |
|  |                     SMP Commands                               |   |
|  |                                                                 |   |
|  |  NEW    - Create new queue                                     |   |
|  |  KEY    - Provide sender key                                   |   |
|  |  SUB    - Subscribe to queue                                   |   |
|  |  SEND   - Send message to queue                                |   |
|  |  ACK    - Acknowledge message receipt                          |   |
|  |  OFF    - Suspend queue                                        |   |
|  |  DEL    - Delete queue                                         |   |
|  +---------------------------------------------------------------+   |
|                |                              |                       |
|  +---------------------------------------------------------------+   |
|  |                     TLS 1.3 Transport                          |   |
|  |                                                                 |   |
|  |  - ALPN: "smp/1"                                               |   |
|  |  - Server certificate verification                             |   |
|  |  - Session resumption                                          |   |
|  +---------------------------------------------------------------+   |
|                                                                       |
+-----------------------------------------------------------------------+
```

### Message Flow

Sending a message:

```
1. Application creates message
           |
           v
2. Double Ratchet encrypts message body
           |
           v
3. Message header encrypted with header key
           |
           v
4. Agent protocol wraps encrypted message
           |
           v
5. SMP SEND command with encrypted payload
           |
           v
6. TLS 1.3 encrypts entire transmission
           |
           v
7. TCP to SMP server
```

Receiving a message:

```
1. TCP from SMP server
           |
           v
2. TLS 1.3 decrypts transmission
           |
           v
3. SMP response parsed
           |
           v
4. Agent protocol unwraps message
           |
           v
5. Message header decrypted
           |
           v
6. Double Ratchet decrypts message body
           |
           v
7. Application receives plaintext
```

---

## Cryptographic Architecture

### Algorithm Selection

| Purpose | Algorithm | Key Size | Library |
|---------|-----------|----------|---------|
| Ratchet Key Agreement | X448 | 448 bits | wolfSSL |
| Initial Key Agreement | X25519 | 256 bits | libsodium |
| Signing | Ed25519 | 256 bits | libsodium |
| Symmetric Encryption | AES-256-GCM | 256 bits | wolfCrypt |
| Key Derivation | HKDF-SHA512 | 512 bits | libsodium |
| Hashing | SHA-512 | 512 bits | libsodium |

### Key Hierarchy

```
+-----------------------------------------------------------------------+
|                         KEY HIERARCHY                                 |
+-----------------------------------------------------------------------+
|                                                                       |
|  IDENTITY LAYER (Long-term, stored in Secure Element)                 |
|  +-------------------------------------------------------------------+|
|  |  +-------------------+    +-------------------+                   ||
|  |  | Identity Key      |    | Identity Key      |                   ||
|  |  | (Ed25519)         |    | (Ed25519)         |                   ||
|  |  | Signing           |    | Verification      |                   ||
|  |  +-------------------+    +-------------------+                   ||
|  +-------------------------------------------------------------------+|
|                              |                                        |
|  X3DH KEY AGREEMENT                                                   |
|  +-------------------------------------------------------------------+|
|  |  +-------------------+    +-------------------+                   ||
|  |  | Signed Pre-Key    |    | One-Time Pre-Key  |                   ||
|  |  | (X25519)          |    | (X25519)          |                   ||
|  |  +-------------------+    +-------------------+                   ||
|  |                              |                                    ||
|  |                              v                                    ||
|  |  +-----------------------------------------------------------+   ||
|  |  |              Shared Secret (from X3DH)                     |   ||
|  |  +-----------------------------------------------------------+   ||
|  +-------------------------------------------------------------------+|
|                              |                                        |
|  DOUBLE RATCHET (Per-message keys, ephemeral)                         |
|  +-------------------------------------------------------------------+|
|  |                              v                                    ||
|  |  +-------------------+    +-------------------+                   ||
|  |  | Root Key          |--->| Chain Key         |                   ||
|  |  | (256 bits)        |    | (256 bits)        |                   ||
|  |  +-------------------+    +-------------------+                   ||
|  |                              |                                    ||
|  |         +--------------------+--------------------+               ||
|  |         |                    |                    |               ||
|  |         v                    v                    v               ||
|  |  +-------------+      +-------------+      +-------------+        ||
|  |  | Message Key |      | Message Key |      | Message Key |        ||
|  |  | (Msg 1)     |      | (Msg 2)     |      | (Msg N)     |        ||
|  |  +-------------+      +-------------+      +-------------+        ||
|  +-------------------------------------------------------------------+|
|                                                                       |
+-----------------------------------------------------------------------+
```

### Forward Secrecy

The Double Ratchet protocol provides forward secrecy through two mechanisms:

1. **Diffie-Hellman Ratchet**: New X448 key pair generated periodically. Compromise of current keys does not reveal past session keys.

2. **Symmetric Ratchet**: Chain key advanced with each message using HKDF. Previous message keys cannot be derived from current state.

### Post-Compromise Security

If an attacker compromises the current session state, security is restored after the next Diffie-Hellman ratchet step. The attacker cannot decrypt future messages once new key material is exchanged.

---

## User Interface Layer

### LVGL Integration

SimpleGo uses LVGL (Light and Versatile Graphics Library) for the user interface:

| Component | Purpose |
|-----------|---------|
| Screens | Full-screen views (chat, contacts, settings) |
| Widgets | Reusable UI components (message bubbles, status bar) |
| Themes | Visual styling (colors, fonts, spacing) |
| Input Drivers | HAL integration for touch, keyboard, encoder |

### Screen Architecture

```
+-----------------------------------------------------------------------+
|                         SCREEN MANAGER                                |
+-----------------------------------------------------------------------+
|                                                                       |
|  +-------------+  +-------------+  +-------------+  +-------------+   |
|  |   Splash    |  |    Main     |  |    Chat     |  |  Contacts   |   |
|  |   Screen    |  |   Screen    |  |   Screen    |  |   Screen    |   |
|  +-------------+  +-------------+  +-------------+  +-------------+   |
|                                                                       |
|  +-------------+  +-------------+  +-------------+  +-------------+   |
|  |  Settings   |  |   Connect   |  |   QR Code   |  |   About     |   |
|  |   Screen    |  |   Screen    |  |   Screen    |  |   Screen    |   |
|  +-------------+  +-------------+  +-------------+  +-------------+   |
|                                                                       |
+-----------------------------------------------------------------------+
```

### Adaptive Layout

The UI adapts to device capabilities:

| Capability | Adaptation |
|------------|------------|
| Small display (< 200px width) | Compact layout, smaller fonts |
| No touch | Keyboard/encoder navigation highlighted |
| No keyboard | On-screen keyboard activated |
| Low memory | Reduced animation, simpler themes |

---

## Device Implementations

### Directory Structure

```
devices/
+-- t_deck_plus/                # LilyGo T-Deck Plus (ESP32-S3), supported
|   +-- sdkconfig.defaults      # target, device choice, the full configuration
|   +-- partitions.csv
|   +-- device.cmake            # sources, include dirs, requirements
|   +-- config/device_config.h  # hardware constants and pins
|   +-- hal_impl/               # display, LVGL port, touch, keyboard, backlight
|   +-- platform/               # sg_platform_t (SD, bus lock, network), wifi_manager
+-- esp32p4_jc4880/             # SimpleGo Phone (ESP32-P4), ESP-IDF 6.1.1
|   +-- sdkconfig.defaults, partitions.csv, device.cmake, dependencies.lock
|   +-- app/                    # app_main, events, files and sending, memory broker
|   +-- apps/                   # the built-in Apps of the App host
|   +-- board/, platform/       # drivers, sg_platform_t, Wi-Fi through the C6
|   +-- ui/                     # LVGL screens, theme, fonts, strings
|   +-- c6/                     # notes on the C6 co-processor firmware
+-- template/                   # starting point for a new device
```

The T-Deck's app (`main/main.c`) and UI (`main/ui/`) live in `main/`; `device.cmake` of the T-Deck adds them. A new device keeps its app in its own folder (see `devices/template/app/`). How to add one: [ADDING_NEW_DEVICE.md](ADDING_NEW_DEVICE.md).

### SimpleGo Phone: App host and App payloads

On the Phone, chats, lock, profiles, Settings and Dock belong to the host firmware. Optional parts are **Apps**, registered with the App host (`components/sg_apphost`, portable C) and written against `components/sg_app_sdk/include/sg_app.h`. Apps are compiled into the firmware; nothing is downloaded or loaded at run time. The host installs, activates, deactivates and removes them, checks conflicts and memory, and undoes a failed activation. An App can register a route for App payloads (`sg_app_payload.h`); limits are in [core-component.md](core-component.md).

### Device Comparison

The table compares the T-Deck Plus with devices that are planned, not built. The built devices are the T-Deck Plus and the SimpleGo Phone (ESP32-P4, 480x800 touch screen, Wi-Fi through an ESP32-C6).

| Feature | T-Deck Plus | T-Deck Pro | T-Lora Pager | SimpleGo Secure |
|---------|-------------|------------|--------------|-----------------|
| MCU | ESP32-S3 | ESP32-S3 | ESP32-S3 | STM32U585 |
| Display | 320x240 IPS | 320x240 IPS | 128x64 OLED | 320x240 IPS |
| Input | KB + Trackball + Touch | KB + Trackball + Touch | Encoder + Buttons | KB + Touch |
| Audio | I2S Speaker | I2S Speaker | Buzzer | I2S Speaker |
| Secure Element | None | None | None | Dual (ATECC + OPTIGA) |
| Radio | WiFi + LoRa (opt) | WiFi + LoRa (opt) | WiFi + LoRa | WiFi + LTE + LoRa |
| Power | AXP2101 PMU | AXP2101 PMU | Battery ADC | Full PMU |
| Target | Tier 1 Dev | Tier 1 Dev | Tier 1 Compact | Tier 2 Production |

---

## Memory Architecture

### ESP32-S3 Memory Map

```
+-----------------------------------------------------------------------+
|                      FLASH MEMORY (16 MB)                             |
+-----------------------------------------------------------------------+
| Offset      | Size    | Partition      | Contents                     |
|-------------|---------|----------------|------------------------------|
| 0x000000    | 64 KB   | Bootloader     | Second-stage bootloader      |
| 0x010000    | 8 KB    | Partition Table| Partition definitions        |
| 0x012000    | 24 KB   | NVS            | Settings, credentials        |
| 0x018000    | 8 KB    | PHY Init       | WiFi calibration data        |
| 0x01A000    | 4 MB    | Application    | Firmware                     |
| 0x41A000    | 4 MB    | OTA            | Update partition             |
| 0x81A000    | ~7.5 MB | Storage        | Messages, contacts           |
+-----------------------------------------------------------------------+

+-----------------------------------------------------------------------+
|                      INTERNAL SRAM (512 KB)                           |
+-----------------------------------------------------------------------+
| Region      | Size    | Usage                                         |
|-------------|---------|-----------------------------------------------|
| IRAM        | 128 KB  | Instruction cache, interrupt handlers         |
| DRAM        | 320 KB  | Heap, stack, static data                      |
| RTC SRAM    | 16 KB   | Deep sleep persistence                        |
+-----------------------------------------------------------------------+

+-----------------------------------------------------------------------+
|                      PSRAM (8 MB)                                     |
+-----------------------------------------------------------------------+
| Usage                           | Typical Allocation                  |
|---------------------------------|-------------------------------------|
| LVGL Display Buffers            | 150 KB (320x240x2 double buffer)    |
| LVGL Object Pool                | 256 KB                              |
| Message Cache                   | 512 KB                              |
| Cryptographic Buffers           | 64 KB                               |
| Network Buffers                 | 128 KB                              |
| Application Heap                | Remaining                           |
+-----------------------------------------------------------------------+
```

### Memory Allocation Strategy

| Type | Allocation | Reason |
|------|------------|--------|
| Display buffers | PSRAM | Large, performance not critical |
| Crypto operations | Internal SRAM | Security, speed |
| Network buffers | PSRAM | Large, DMA capable |
| UI objects | PSRAM | Numerous small allocations |
| Stack | Internal SRAM | Speed, reliability |

### Memory Safety

```c
// All sensitive memory is cleared after use
void secure_clear(void *ptr, size_t len) {
    volatile uint8_t *p = (volatile uint8_t *)ptr;
    while (len--) {
        *p++ = 0;
    }
}

// Buffer operations always bounds-checked
hal_err_t safe_copy(void *dst, size_t dst_size, 
                    const void *src, size_t src_size) {
    if (src_size > dst_size) {
        return HAL_ERR_INVALID_ARG;
    }
    memcpy(dst, src, src_size);
    return HAL_OK;
}
```

---

## Build System

### Layout

```
CMakeLists.txt                  # project; default device: the T-Deck Plus
sdkconfig.defaults.vault|.test|.open   # edition overlays
main/                           # the device app component (sources from device.cmake)
components/simplego_core/       # the protocol core
components/wolfssl, sntrup761, zstd
components/sg_apphost, sg_app_sdk # the Phone's App host and App headers
components/sg_markdown           # message formatting (Phone)
components/sg_mem                # the tracked allocator (the P4's profile lock)
components/sg_image              # received pictures: libjpeg-turbo, LodePNG
devices/<board>/                # per device: defaults, partitions, device.cmake, code
```

### Device Selection

The device is the Kconfig choice `SIMPLEGO_DEVICE` (`main/Kconfig.projbuild`). The board's defaults file sets it together with the target and the partition table, so choosing the defaults file chooses the device:

```bash
# T-Deck Plus (also the default without SDKCONFIG_DEFAULTS)
idf.py -DSDKCONFIG_DEFAULTS="devices/t_deck_plus/sdkconfig.defaults" build
# T-Deck Plus, Vault edition
idf.py -DSDKCONFIG_DEFAULTS="devices/t_deck_plus/sdkconfig.defaults;sdkconfig.defaults.vault" build
# SimpleGo Phone, ESP32-P4 (ESP-IDF 6.1.1)
idf.py -B build-p4 -DSDKCONFIG_DEFAULTS="devices/esp32p4_jc4880/sdkconfig.defaults" build
```

Use one build directory per device: the target and the device are fixed in a build directory's `sdkconfig`.

For detailed build system documentation, see [BUILD_SYSTEM.md](BUILD_SYSTEM.md).

---

## Security Architecture

### Secure Boot

```
+-----------------------------------------------------------------------+
|                       SECURE BOOT CHAIN                               |
+-----------------------------------------------------------------------+
|                                                                       |
|  +------------------+                                                 |
|  | ROM Bootloader   |  Immutable, in silicon                         |
|  | (First Stage)    |                                                 |
|  +--------+---------+                                                 |
|           |                                                           |
|           | Verify signature (RSA-3072 / ECDSA)                       |
|           v                                                           |
|  +------------------+                                                 |
|  | Second Stage     |  Public key hash in eFuse                       |
|  | Bootloader       |                                                 |
|  +--------+---------+                                                 |
|           |                                                           |
|           | Verify signature                                          |
|           v                                                           |
|  +------------------+                                                 |
|  | Application      |  Signed firmware image                          |
|  | Firmware         |                                                 |
|  +--------+---------+                                                 |
|           |                                                           |
|           | Runtime integrity checks                                  |
|           v                                                           |
|  +------------------+                                                 |
|  | Secure Element   |  Verify device identity (Tier 2+)               |
|  | Verification     |                                                 |
|  +------------------+                                                 |
|                                                                       |
+-----------------------------------------------------------------------+
```

### Flash Encryption

All flash contents are encrypted with AES-256-XTS:

| Region | Encryption | Key Storage |
|--------|------------|-------------|
| Bootloader | Yes | eFuse (read-protected) |
| Application | Yes | eFuse (read-protected) |
| NVS | Yes | eFuse (read-protected) |
| OTA Partition | Yes | eFuse (read-protected) |

### Key Storage

| Key Type | Storage Location | Protection |
|----------|------------------|------------|
| Device Identity | Secure Element | Hardware isolation |
| TLS Client Key | Secure Element | Hardware isolation |
| Ratchet Keys | Encrypted NVS | Flash encryption |
| Session Keys | RAM only | Cleared after use |

### Tamper Response (Tier 2+)

```
Tamper Event Detected
         |
         v
+------------------+
| Zeroization      |  < 1 microsecond
| - Clear SRAM     |
| - Clear SE keys  |
| - Clear NVS      |
+------------------+
         |
         v
+------------------+
| Device Brick     |  Optional, configurable
+------------------+
```

---

## References

- [SimpleX Messaging Protocol](https://github.com/simplex-chat/simplexmq)
- [Double Ratchet Algorithm](https://signal.org/docs/specifications/doubleratchet/)
- [X3DH Key Agreement](https://signal.org/docs/specifications/x3dh/)
- [ESP-IDF Programming Guide](https://docs.espressif.com/projects/esp-idf/en/latest/)
- [LVGL Documentation](https://docs.lvgl.io/)
- [wolfSSL Manual](https://www.wolfssl.com/documentation/manuals/wolfssl/)

---

## Document History

| Version | Date | Changes |
|---------|------|---------|
| core 0.6.0-beta | December 2026 | SimpleGo Phone, App host, core as a pinned component, crypto libraries corrected |
| 0.4.x | December 2026 | Phone 10: protocol core as a component, public API, platform interface, device selection |
| 0.1.16 | January 2026 | Complete rewrite for HAL architecture |
| 0.1.0 | December 2025 | Initial protocol-focused documentation |
