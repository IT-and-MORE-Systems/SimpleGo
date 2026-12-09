<p align="center"><img src=".github/assets/simplego_hardware_banner.png" alt="SimpleGo Hardware" width="100%"></p>

<h1 align="center">SimpleGo</h1>

<p align="center">
  <strong>A native C implementation of the SimpleX Messaging Protocol for microcontrollers.</strong><br>
  Encrypted messaging on dedicated hardware, without a smartphone.
</p>

<p align="center">
  <a href="LICENSE"><img src="https://img.shields.io/badge/License-AGPL--3.0-blue.svg" alt="License"></a>
  <a href="#license"><img src="https://img.shields.io/badge/Hardware-CERN--OHL--W--2.0-green.svg" alt="Hardware License"></a>
  <a href="docs/release-info/v0.4.0-beta.md"><img src="https://img.shields.io/badge/version-0.4.0--beta-orange.svg" alt="Version"></a>
  <a href="#getting-started"><img src="https://img.shields.io/badge/platform-ESP32--S3-lightgrey.svg" alt="Platform"></a>
  <a href="https://wiki.simplego.dev"><img src="https://img.shields.io/badge/docs-wiki.simplego.dev-blue.svg" alt="Documentation"></a>
</p>

---

## What SimpleGo Hardware is and can do now

SimpleGo Hardware is a native C client for the SimpleX Messaging Protocol. It is beta software.

This firmware runs on the LilyGo T-Deck Plus, which is its development and reference device, not a supported product. The coming main device is SimpleGo Phone (ESP32-P4, repository [simplego-phone](https://github.com/IT-and-MORE-Systems/simplego-phone)), with its own user interface based on the SimpleGo design system.

Messages are encrypted end to end with the same protocol including the post-quantum key exchange; no Tor yet, the relay sees the device's IP address; secure boot, flash encryption and signed updates are designed but not active yet.

**Today it does:**

- One-to-one chats with current SimpleX apps, with delivery receipts
- SMP versions 15 to 23 and SimpleX agent version 8 (6 to 8 accepted)
- End-to-end encryption with the double ratchet, with the post-quantum key exchange (sntrup761) added once the first messages have been exchanged
- Relay authentication: TLS 1.3 only, with the relay's CA certificate pinned by the key hash in its address
- The fast handshake of current SimpleX apps
- Short links: join one-time links and contact addresses, show its own invitations as short links, and join a link that a contact sends in a message
- Shows the contact's name, edits, deletions and reactions

**It does not do yet:**

- Files, pictures and voice messages (a line says that one arrived)
- Groups and calls (calls are declined)
- Tor
- Disappearing messages (the timer is ignored)
- Secure boot, flash encryption and signed updates: designed but not active. Someone who holds the device can read or change its software.

---

## The SimpleGo security suite

SimpleGo is one suite of parts that work together. Every part is open source.

| Part | Repository | What it does |
|:-----|:-----------|:-------------|
| SimpleGo Messenger | [simplego-messenger](https://github.com/IT-and-MORE-Systems/simplego-messenger) | The messenger on the phone, today on a Pixel with GrapheneOS; the iPhone app is in preparation |
| SimpleGo Desktop | [simplego-messenger/desktop](https://github.com/IT-and-MORE-Systems/simplego-messenger/tree/main/apps/multiplatform/desktop) | The same messenger on the laptop; runs inside SimpleGo OS |
| SimpleGo OS | [simplego-os](https://github.com/IT-and-MORE-Systems/simplego-os) | The hardened laptop system; off means encrypted |
| SimpleGo Phone | [simplego-phone](https://github.com/IT-and-MORE-Systems/simplego-phone) | Our own phone with an ESP32-P4 and a touchscreen |
| SimpleGo Hardware | [SimpleGo](https://github.com/IT-and-MORE-Systems/SimpleGo) | The ESP32 messenger: dedicated secure communication devices |
| SimpleGo MCU | [simplego-mcu](https://github.com/IT-and-MORE-Systems/simplego-mcu) | Control and automation on ESP32 microcontrollers |
| SimpleGo Provisioning | [simplego-provisioning](https://github.com/IT-and-MORE-Systems/simplego-provisioning) | The admin tool: checks, prepares, activates and delivers every device of a customer, sets its options, prepares its groups and directory |
| SimpleGo Distribution | [simplego-distribution](https://github.com/IT-and-MORE-Systems/simplego-distribution) | Install images and packages, built from source |

Website: [simplego.dev](https://simplego.dev)

---

## Encryption Stack

Every message passes through four encryption layers.

| Layer | Algorithm | What it protects against |
|:------|:----------|:------------------------|
| **End-to-End** | X3DH (X448) + Double Ratchet + AES-256-GCM, with sntrup761 post-quantum key exchange | Interception. Every message has its own key. Perfect forward secrecy + post-compromise security. |
| **Per-Queue** | X25519 + XSalsa20 + Poly1305 | Traffic correlation between message queues. Knowledge of Queue A reveals nothing about Queue B. |
| **Server-to-Recipient** | NaCl cryptobox (X25519) | Correlation of incoming and outgoing server traffic, even with full server access. |
| **Transport** | TLS 1.3 (wolfSSL) | Network-level attackers. The relay must hold the key of the CA named in its address. |

All messages are padded to a fixed 16 KB block size at every layer. A network observer sees only equal-sized packets.

Every relay connection (main server, contact servers, reconnect, queue rotation) goes through one routine that authenticates the server before any SMP command is sent: TLS 1.3 only, the certificate chain must be [leaf, CA] with the SHA-256 of the CA certificate equal to the key hash in the server address, the leaf must be signed by that CA, the server must prove its key (CertificateVerify), and the SMP session must be bound to that TLS connection. A server without a known key hash is not contacted.

Versions up to v0.2.1-beta compared the key hash with the certificate the server sent, without checking that the server holds the matching key, and skipped the check for contacts without a stored key hash. A network attacker could intercept those connections. Update to v0.4.0-beta; see the [security advisories](https://github.com/IT-and-MORE-Systems/SimpleGo/security/advisories).

---

## Getting Started

### Option 1: Release files

Download from the [releases page](https://github.com/IT-and-MORE-Systems/SimpleGo/releases). Choose **Open** or **Vault** (see [Security Modes](#security-modes); read the warning before you choose Vault).

| File | Flash at | Use |
|:-----|:---------|:----|
| `simplego-v0.4.0-beta-<mode>.bin` | `0x0` | New installation. Erases settings, contacts and keys stored on the device. |
| `simplego-v0.4.0-beta-<mode>-update.bin` | `0x110000` | Update of an installed SimpleGo of the same mode. Keeps Wi-Fi settings and keys. |

Check the SHA-256 checksum against the one on the release page, then flash with [esptool](https://github.com/espressif/esptool) (`pip install esptool`), here with the Open files:

```bash
# New installation
python -m esptool --chip esp32s3 -p COM6 write_flash 0x0 simplego-v0.4.0-beta-open.bin

# Update, keeps Wi-Fi settings and keys
python -m esptool --chip esp32s3 -p COM6 write_flash 0x110000 simplego-v0.4.0-beta-open-update.bin
```

Replace `COM6` with your port (Linux: for example `/dev/ttyACM0`).

> **Web installer:** at the time of this release, [simplego.dev/installer](https://simplego.dev/installer) still installs v0.2.1-beta, which has the security problems fixed in v0.4.0-beta. Use the release files until the installer offers v0.4.0-beta or later.

### Option 2: Build from Source

#### What you need

| Item | Details |
|:-----|:--------|
| **LilyGo T-Deck Plus** | The development and reference device. Available for $50-70 from [lilygo.cc](https://www.lilygo.cc/products/t-deck-plus) or AliExpress |
| **MicroSD card** | Any size, formatted as **FAT32**. Required for encrypted chat history storage. |
| **USB-C cable** | For flashing and serial monitoring |
| **ESP-IDF 5.5.x** | Espressif IoT Development Framework, unmodified (tested with 5.5.6, [download](https://docs.espressif.com/projects/esp-idf/en/v5.5.6/esp32s3/get-started/)) |

**No patches to ESP-IDF.** Versions up to v0.2.1-beta asked you to patch three mbedTLS files of your ESP-IDF. Those patches weaken TLS certificate checks for every project built with that installation. If you applied them, restore the files (run in your ESP-IDF folder) and delete the `.bak` copies:

```bash
git -C components/mbedtls/mbedtls checkout -- library/ssl_tls.c library/ssl_tls13_generic.c library/x509_crt.c
```

---

#### Installation on Windows

**1. Install ESP-IDF**

Download and run the [ESP-IDF Offline Installer](https://dl.espressif.com/dl/esp-idf/) for version 5.5.6 (any 5.5.x release works). After installation, open **"ESP-IDF 5.5 PowerShell"** from the Start menu. All following commands are entered there.

**2. Clone the repository**

```powershell
cd C:\Espressif\projects
git clone --recursive --shallow-submodules https://github.com/IT-and-MORE-Systems/SimpleGo.git
cd SimpleGo
```

The TLS library (wolfSSL 5.9.4) is a git submodule; `--recursive` fetches it. In an existing clone run `git submodule update --init --depth 1`.

**3. Build**

A plain `idf.py build` builds **Open Mode**: NVS is not encrypted and no eFuse is touched. **Vault Mode** must be selected explicitly with its overlay:

```powershell
# Default build: Open Mode (no NVS encryption, no eFuse change)
idf.py build

# Vault Mode (NVS encryption, burns eFuse BLOCK_KEY1 on first boot, IRREVERSIBLE)
idf.py -DSDKCONFIG_DEFAULTS="devices/t_deck_plus/sdkconfig.defaults;sdkconfig.defaults.vault" build
```

> **Warning:** The first boot of a Vault build burns a random HMAC key into eFuse `BLOCK_KEY1` of the ESP32-S3. This is irreversible: the key block can never be changed or erased, and the encrypted NVS data can only be read with it. Use Vault only on a device you intend to keep in Vault mode.

> **Switching modes:** the defaults files only fill options that are not yet in `sdkconfig`. Delete `sdkconfig` in your build directory (or run `idf.py fullclean`) before you build the other mode.

**4. Flash**

Connect the T-Deck Plus via USB-C. Check which COM port it uses in the Device Manager.

```powershell
idf.py flash monitor -p COM6
```

Replace `COM6` with your actual port.

**5. First boot**

The device shows a WiFi setup screen. Select your network and enter the password using the keyboard. After connecting, the main screen appears. Insert a FAT32-formatted MicroSD card for encrypted message storage.

---

#### Installation on Linux

**1. Install ESP-IDF**

```bash
sudo apt update && sudo apt install -y git wget flex bison gperf python3 python3-pip python3-venv cmake ninja-build ccache libffi-dev libssl-dev dfu-util libusb-1.0-0
mkdir -p ~/esp && cd ~/esp
git clone -b v5.5.6 --recursive https://github.com/espressif/esp-idf.git
cd esp-idf
./install.sh esp32s3
source export.sh
```

Note: You need to run `source ~/esp/esp-idf/export.sh` in every new terminal session.

**2. Clone the repository**

```bash
cd ~
git clone --recursive --shallow-submodules https://github.com/IT-and-MORE-Systems/SimpleGo.git
cd SimpleGo
```

The TLS library (wolfSSL 5.9.4) is a git submodule; `--recursive` fetches it. In an existing clone run `git submodule update --init --depth 1`.

**3. Build**

```bash
# Default build: Open Mode (no NVS encryption, no eFuse change)
idf.py build

# Vault Mode (burns eFuse BLOCK_KEY1 on first boot, IRREVERSIBLE)
idf.py -DSDKCONFIG_DEFAULTS="devices/t_deck_plus/sdkconfig.defaults;sdkconfig.defaults.vault" build
```

See the warnings in the Windows section before building Vault Mode.

**4. Set serial port permissions**

```bash
sudo usermod -a -G dialout $USER
```

Log out and log back in for this to take effect.

**5. Flash**

Connect the T-Deck Plus via USB-C. Find the port:

```bash
ls /dev/ttyACM* /dev/ttyUSB*
```

Flash and monitor:

```bash
idf.py flash monitor -p /dev/ttyACM0
```

Replace `/dev/ttyACM0` with your actual port.

**6. First boot**

The device shows a WiFi setup screen. Select your network and enter the password using the keyboard. After connecting, the main screen appears. Insert a FAT32-formatted MicroSD card for encrypted message storage.

---

#### Creating Release Images

To create merged binary images for distribution:

```bash
# Build first (any mode), then merge with correct app offset 0x110000:
python -m esptool --chip esp32s3 merge_bin \
  -o simplego-v0.4.0-beta-open.bin \
  --flash_mode dio --flash_freq 80m --flash_size 16MB \
  0x0 build/bootloader/bootloader.bin \
  0x8000 build/partition_table/partition-table.bin \
  0x110000 build/simplex_client.bin
```

The app offset is `0x110000` (not `0x10000`). This is determined by the custom partition table. Verify with `cat build/flash_args`. The update image is `build/simplex_client.bin` alone. A merged image also covers the settings partition between `0x9000` and `0x109000` and therefore erases it.

---

## Security Modes

SimpleGo supports two configurations. The device's base configuration (`devices/t_deck_plus/sdkconfig.defaults`) is Open; `sdkconfig.defaults.vault` is the overlay for Vault.

| Mode | What it does |
|:-----|:-------------|
| **Open** (default) | NVS is not encrypted, no eFuse is touched. Keys are stored unencrypted. Anyone who holds the device can read them. |
| **Vault** | NVS encryption with an HMAC key in eFuse `BLOCK_KEY1`. Keys are stored encrypted with a key in the chip. Full protection against someone holding the device needs secure boot and flash encryption, which are not active yet. Must be selected explicitly. |

| Feature | Open | Vault |
|:--------|:----:|:-----:|
| Encrypted messaging | Yes | Yes |
| SD card encryption (AES-256-GCM, its key is in NVS) | Yes | Yes |
| Post-quantum key exchange (sntrup761) | Yes | Yes |
| NVS encryption | No | Yes (HMAC) |
| eFuse key burned on first boot | No | Yes (`BLOCK_KEY1`) |

> **Warning:** The first boot of a Vault build permanently burns a random HMAC key into eFuse `BLOCK_KEY1` on the ESP32-S3. This is irreversible. A wrong configuration will brick the device. Read the full documentation at [wiki.simplego.dev/security](https://wiki.simplego.dev/security/) before using Vault mode.

---

## Multi-Server Infrastructure

SimpleGo ships with 21 preset SMP relay servers from three operators:

| Operator | Servers | Purpose |
|:---------|:-------:|:--------|
| SimpleX Chat | 14 | Global relay network |
| Flux | 6 | Decentralized hosting |
| SimpleGo | 1 | Project relay at smp.simplego.dev |

Single active server model with radio-button selection. Switching the server starts a queue rotation that moves contacts to the new server. This path has not been tested since the move to agent version 8.

---

## Hardware

**Development and reference device:** the LilyGo T-Deck Plus, not a supported product. The coming main device is SimpleGo Phone (ESP32-P4, [simplego-phone](https://github.com/IT-and-MORE-Systems/simplego-phone)). The SimpleX protocol is a component of its own (`components/simplego_core`) that a device uses through one header; see [docs/ADDING_NEW_DEVICE.md](docs/ADDING_NEW_DEVICE.md).

| | |
|:--|:--|
| Device | LilyGo T-Deck Plus |
| MCU | ESP32-S3, dual-core 240 MHz, 8 MB PSRAM |
| Display | 320x240 LCD with touch |
| Input | Physical QWERTY keyboard, trackball |
| Connectivity | WiFi 802.11 b/g/n, WPA3 |
| Storage | MicroSD (AES-256-GCM encrypted) |

Custom PCB designs with secure elements, LoRa connectivity, physical kill switches and optional LTE are planned. They are not part of the current firmware.

---

## Architecture

```
+---------------------------------------------------------------+
|                     UI (LVGL, 320x240, keyboard)              |
+---------------------------------------------------------------+
|        Chat, contacts, history, server management             |
+---------------------------------------------------------------+
|   SMP and agent protocol, double ratchet, TLS 1.3, crypto     |
+---------------------------------------------------------------+
|   T-Deck Plus drivers (devices/t_deck_plus), ESP-IDF, FreeRTOS|
+---------------------------------------------------------------+
```

## Project Structure

```
SimpleGo/
+-- main/
|   +-- core/           # FreeRTOS task architecture, frame pool
|   +-- crypto/         # X448, AES-256-GCM, NaCl, entropy
|   +-- hal/            # Interface headers (design, not used)
|   +-- include/        # Shared header files
|   +-- net/            # TLS 1.3 transport, WiFi manager
|   +-- protocol/       # SMP protocol, Double Ratchet, handshake
|   +-- state/          # Contact management, history, peer connections,
|   |                   # queue rotation, server management
|   +-- ui/             # LVGL screens, themes, custom fonts
|   +-- util/           # Shared utilities
+-- devices/
|   +-- t_deck_plus/    # LilyGo T-Deck Plus drivers
+-- components/         # sntrup761, zstd, wolfssl (submodule, pinned 5.9.4),
|                       # sg_mem, sg_image (libjpeg-turbo, LodePNG)
+-- docs/               # Protocol analysis, architecture documentation
+-- tests/              # Host tests
+-- tools/              # Source checks
+-- ost/                # SimpleGo Original Soundtrack
```

---

## Status

Beta software under active development.

| Component | Status |
|:----------|:-------|
| Encrypted one-to-one messaging | Working |
| Post-quantum key exchange (sntrup761) | Working |
| Double Ratchet with X448 | Working |
| Multi-contact management (128 slots) | Working |
| Delivery receipts (two checkmarks) | Working |
| Short links and fast handshake | Working |
| Multi-server infrastructure (21 presets) | Working |
| Queue Rotation started by a contact | Working |
| Queue Rotation by switching the own server | Not tested since agent version 8 |
| WiFi manager (multi-network, WPA3) | Working |
| Encrypted SD card storage (AES-256-GCM) | Working |
| Screen lock (configurable timeout) | Working |
| NVS encryption (eFuse HMAC, Vault mode) | Working |
| Relay authentication (TLS 1.3, pinned CA, session binding) | Working |
| Secure boot, flash encryption, signed updates | Designed, not active |
| Files, pictures, voice, groups, Tor | Not available |
| IoT sensor channels, remote device control | Design phase |
| LoRa connectivity | Planned |
| Desktop terminal (10" touchscreen) | Planned |

---

## Documentation

| Resource | Link |
|:---------|:-----|
| Full documentation | [wiki.simplego.dev](https://wiki.simplego.dev) |
| Architecture and security model | [wiki.simplego.dev: architecture and security](https://wiki.simplego.dev/phone/firmware/architecture-and-security/) |
| Hardware specifications | [wiki.simplego.dev/hardware](https://wiki.simplego.dev/hardware/) |
| Release notes | [docs/release-info/](docs/release-info/) |
| Third-party components and licences | [docs/LEGAL.md](docs/LEGAL.md) |
| Trademarks | [docs/TRADEMARK.md](docs/TRADEMARK.md) |
| Contributing guidelines | [CONTRIBUTING.md](CONTRIBUTING.md) |
| Protocol analysis journal | [docs/protocol-analysis/](docs/protocol-analysis/) |

Security vulnerabilities should be reported privately via GitHub's [Private Vulnerability Reporting](https://github.com/IT-and-MORE-Systems/SimpleGo/security/advisories/new). See [SECURITY.md](SECURITY.md).

---

## License

| Component | License |
|:----------|:--------|
| Software | [AGPL-3.0](LICENSE) |
| Hardware designs | CERN-OHL-W-2.0 |

Copyright (C) 2026 Sascha Dämgen, IT & MORE Systems

## Acknowledgments

[Espressif](https://www.espressif.com/) (ESP-IDF and ESP32 platform) - [LVGL](https://lvgl.io/) (embedded graphics) - [wolfSSL](https://www.wolfssl.com/) (TLS 1.3 and X448) - [mbedTLS](https://github.com/Mbed-TLS/mbedtls) (cryptography) - [libsodium](https://doc.libsodium.org/) (NaCl cryptographic operations) - [PQClean](https://github.com/PQClean/PQClean) (sntrup761 post-quantum cryptography) - [zstd](https://github.com/facebook/zstd) (decompression) - [libjpeg-turbo](https://libjpeg-turbo.org/) and [LodePNG](https://lodev.org/lodepng/) (picture decoding)

---

<p align="center">
  <i>SimpleGo is an independent open-source project by IT &amp; MORE Systems, Recklinghausen, Germany.</i><br>
  <i>SimpleGo uses the open-source SimpleX Messaging Protocol (AGPL-3.0) for interoperable message delivery.</i><br>
  <i>It is not affiliated with or endorsed by any third party. See <a href="docs/DISCLAIMER.md">docs/DISCLAIMER.md</a> for full legal notices.</i>
</p>

<p align="center">
  <strong>SimpleGo - Encrypted messaging on dedicated hardware.</strong>
</p>
