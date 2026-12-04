<p align="center"><img src=".github/assets/simplego_hardware_banner.png" alt="SimpleGo Hardware" width="100%"></p>

<h1 align="center">SimpleGo</h1>

<p align="center">
  <strong>The world's first native C implementation of the SimpleX Messaging Protocol.</strong><br>
  Encrypted communication and IoT on dedicated hardware. No smartphone, no cloud, no compromises.
</p>

<p align="center">
  <a href="LICENSE"><img src="https://img.shields.io/badge/License-AGPL--3.0-blue.svg" alt="License"></a>
  <a href="#license"><img src="https://img.shields.io/badge/Hardware-CERN--OHL--W--2.0-green.svg" alt="Hardware License"></a>
  <a href="#status"><img src="https://img.shields.io/badge/version-0.2.0--beta-orange.svg" alt="Version"></a>
  <a href="#getting-started"><img src="https://img.shields.io/badge/platform-ESP32--S3-lightgrey.svg" alt="Platform"></a>
  <a href="https://wiki.simplego.dev"><img src="https://img.shields.io/badge/docs-wiki.simplego.dev-blue.svg" alt="Documentation"></a>
  <a href="https://simplego.dev/installer"><img src="https://img.shields.io/badge/flash-Web%20Installer-brightgreen.svg" alt="Web Installer"></a>
</p>

---

SimpleGo is an open-source platform for encrypted communication and secure data transmission on dedicated microcontroller hardware. It combines private messaging with IoT sensor monitoring and remote device control in a single, auditable firmware stack.

Sensitive data belongs on hardware you control, transmitted through channels nobody else can read. Whether that data is a text message, a temperature reading from a medical sensor, or a command to a remote access system.

Built entirely in C. Runs on affordable off-the-shelf hardware. Operates its own relay infrastructure. Small enough to audit.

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

Every message passes through five independent cryptographic layers before it leaves the device.

| Layer | Algorithm | What it protects against |
|:------|:----------|:------------------------|
| **End-to-End** | X3DH (X448) + Double Ratchet + AES-256-GCM | Interception. Every message has its own key. Perfect forward secrecy + post-compromise security. |
| **Post-Quantum** | sntrup761 KEM hybrid with X448 | Future quantum computers. Key exchange is quantum-resistant from the first message. |
| **Per-Queue** | X25519 + XSalsa20 + Poly1305 | Traffic correlation between message queues. Knowledge of Queue A reveals nothing about Queue B. |
| **Server-to-Recipient** | NaCl cryptobox (X25519) | Correlation of incoming and outgoing server traffic, even with full server access. |
| **Transport** | TLS 1.3 (mbedTLS) | Network-level attackers. No downgrade possible. Server identity verified via SHA-256 key hash pinning. |

All messages are padded to a fixed 16 KB block size at every layer. A network observer sees only equal-sized packets.

---

## Use Cases

**Private Messaging** - Turn on the device, connect to WiFi, scan a QR code, start chatting. No accounts, no phone numbers, no usernames. Your keys never leave your device.

**Medical and Health Monitoring** - Transmit patient data and sensor readings in compliance with data protection regulations. End-to-end encryption ensures sensitive health information cannot be intercepted during transmission.

**Industrial Sensor Networks** - Collect and transmit data from environmental sensors, production equipment, or infrastructure monitoring. Encrypted channels prevent data manipulation and protect operational intelligence. Relevant for water treatment, energy infrastructure, manufacturing, and SCADA environments.

**Building Security and Access Control** - Manage door locks, alarm systems, and surveillance through encrypted channels. Commands and sensor states cannot be intercepted or spoofed.

**Emergency Communication** - Communicate over WiFi and local networks without centralized infrastructure. Planned LoRa support will extend this to long-range off-grid scenarios.

**Agriculture and Environmental Monitoring** - Transmit soil moisture, weather data, and irrigation commands across remote locations. Protect operational data from competitors and unauthorized access.

**Fleet and Asset Tracking** - Monitor location, temperature, and status of sensitive shipments. Prevent third parties from building movement profiles.

**Journalism and Human Rights** - Deploy sensors or communication relays in regions where monitoring is dangerous. Anonymized data transmission protects both source and operator.

---

## Getting Started

### Option 1: Web Installer (Recommended)

Flash SimpleGo directly from your browser. No tools, no command line, no drivers (on most systems).

1. Open [simplego.dev/installer](https://simplego.dev/installer) in **Chrome 89+** or **Edge 89+**
2. Choose **Open Mode** (development) or **Vault Mode** (hardware-secured)
3. Connect your T-Deck Plus via USB-C
4. Click **Install Firmware**

The web installer downloads the correct merged binary, erases the flash, writes the firmware at 921,600 baud, and reboots the device. Total time: approximately 60-90 seconds.

### Option 2: Build from Source

#### What you need

| Item | Details |
|:-----|:--------|
| **LilyGo T-Deck Plus** | Available for $50-70 from [lilygo.cc](https://www.lilygo.cc/products/t-deck-plus) or AliExpress |
| **MicroSD card** | Any size, formatted as **FAT32**. Required for encrypted chat history storage. |
| **USB-C cable** | For flashing and serial monitoring |
| **ESP-IDF 5.5.x** | Espressif IoT Development Framework, unmodified (tested with 5.5.6, [download](https://docs.espressif.com/projects/esp-idf/en/v5.5.6/esp32s3/get-started/)) |

---

#### Installation on Windows

**1. Install ESP-IDF**

Download and run the [ESP-IDF Offline Installer](https://dl.espressif.com/dl/esp-idf/) for version 5.5.6 (any 5.5.x release works; no changes to ESP-IDF are needed). After installation, open **"ESP-IDF 5.5 PowerShell"** from the Start menu. All following commands are entered there.

**2. Clone the repository**

```powershell
cd C:\Espressif\projects
git clone --recursive --shallow-submodules https://github.com/saschadaemgen/SimpleGo.git
cd SimpleGo
```

The TLS library (wolfSSL 5.9.4) is a git submodule; `--recursive` fetches it. In an existing clone run `git submodule update --init --depth 1`.

**3. Build**

A plain `idf.py build` builds **Open Mode**: NVS is not encrypted and no eFuse is touched. **Vault Mode** must be selected explicitly:

```powershell
# Default build: Open Mode (no NVS encryption, no eFuse change, unlimited reflash)
idf.py build

# Vault Mode (NVS encryption, burns eFuse BLOCK_KEY1 on first boot, IRREVERSIBLE)
idf.py -DSDKCONFIG_DEFAULTS="sdkconfig.defaults;sdkconfig.defaults.vault" build
```

> **Warning:** The first boot of a Vault build burns a random HMAC key into eFuse `BLOCK_KEY1` of the ESP32-S3. This is irreversible: the key block can never be changed or erased, and the encrypted NVS data can only be read with it. Use Vault only on a device you intend to keep in Vault mode.

> **Switching modes:** `sdkconfig.defaults` only fills options that are not yet in `sdkconfig`. Delete `sdkconfig` in your build directory (or run `idf.py fullclean`) before you build the other mode.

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
git clone --recursive --shallow-submodules https://github.com/saschadaemgen/SimpleGo.git
cd SimpleGo
```

The TLS library (wolfSSL 5.9.4) is a git submodule; `--recursive` fetches it. In an existing clone run `git submodule update --init --depth 1`.

**3. Build**

```bash
# Default build: Open Mode (no NVS encryption, no eFuse change)
idf.py build

# Vault Mode (burns eFuse BLOCK_KEY1 on first boot, IRREVERSIBLE)
idf.py -DSDKCONFIG_DEFAULTS="sdkconfig.defaults;sdkconfig.defaults.vault" build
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

To create merged binary images for distribution or the web installer:

```bash
# Build first (any mode), then merge with correct app offset 0x110000:
python -m esptool --chip esp32s3 merge_bin \
  -o simplego-tdeck-plus-v0.2.0-beta-open.bin \
  --flash_mode dio --flash_freq 80m --flash_size 16MB \
  0x0 build/bootloader/bootloader.bin \
  0x8000 build/partition_table/partition-table.bin \
  0x110000 build/simplex_client.bin
```

The app offset is `0x110000` (not `0x10000`). This is determined by the custom partition table. Verify with `cat build/flash_args`.

---

## Security Modes

SimpleGo supports two security configurations using ESP32-S3 hardware security features. The base configuration (`sdkconfig.defaults`) is Open; `sdkconfig.defaults.vault` is the overlay for Vault.

| Mode | What it does |
|:-----|:-------------|
| **Open** (default) | NVS is not encrypted, no eFuse is touched. For development and debugging where you need unlimited reflash and NVS access. |
| **Vault** | NVS encryption with HMAC-based eFuse key protection (`BLOCK_KEY1`). The strongest hardware-backed configuration. Must be selected explicitly. |

| Feature | Open | Vault |
|:--------|:----:|:-----:|
| Encrypted messaging (5 layers) | Yes | Yes |
| SD card encryption (AES-256-GCM) | Yes | Yes |
| Post-quantum key exchange (sntrup761) | Yes | Yes |
| NVS encryption | No | Yes (HMAC) |
| eFuse key burned on first boot | No | Yes (`BLOCK_KEY1`) |
| Reflash | Unlimited | Limited |
| Estimated physical attack cost | ~$15 | ~$30,000+ |

> **Warning:** The first boot of a Vault build permanently burns a random HMAC key into eFuse `BLOCK_KEY1` on the ESP32-S3. This is irreversible. A wrong configuration will brick the device. Read the full documentation at [wiki.simplego.dev/security](https://wiki.simplego.dev/security) before using Vault mode.

---

## Multi-Server Infrastructure

SimpleGo ships with 21 preset SMP relay servers from three operators:

| Operator | Servers | Purpose |
|:---------|:-------:|:--------|
| SimpleX Chat | 14 | Global relay network |
| Flux | 6 | Decentralized hosting |
| SimpleGo | 1 | Project relay at smp.simplego.dev |

Single active server model with radio-button selection. Server switching triggers live Queue Rotation - contacts are migrated to the new server without disconnection or message loss. No reboot required.

Every relay connection (main server, contact servers, reconnect, queue rotation) goes through one routine that authenticates the server before any SMP command is sent: TLS 1.3 only, the certificate chain must be [leaf, CA] with the SHA-256 of the CA certificate equal to the key hash in the server address, the leaf must be signed by that CA, the server must prove its key (CertificateVerify), and the SMP session must be bound to that TLS connection. A server without a known key hash is not contacted.

Versions up to v0.2.1-beta compared the key hash with the certificate the server sent, without checking that the server holds the matching key, and skipped the check for contacts without a stored key hash. A network attacker could intercept those connections. See the release notes of the next version.

---

## Hardware

SimpleGo is built around a Hardware Abstraction Layer. The entire protocol stack and application logic are device-independent. Adding a new platform means implementing five interface files. Everything above the HAL comes for free.

**Current platform:**

| | |
|:--|:--|
| Device | LilyGo T-Deck Plus |
| MCU | ESP32-S3, dual-core 240 MHz, 8 MB PSRAM |
| Display | 320x240 LCD with touch |
| Input | Physical QWERTY keyboard, trackball |
| Connectivity | WiFi 802.11 b/g/n, WPA3 |
| Storage | MicroSD (AES-256-GCM encrypted) |

Custom PCB designs with triple-vendor hardware secure elements (Microchip ATECC608B + Infineon OPTIGA Trust M + NXP SE050), LoRa connectivity, physical kill switches, and optional LTE are in development for professional and industrial deployments.

---

## Architecture

```
+---------------------------------------------------------------+
|                     APPLICATION LAYER                         |
|          Messaging  /  IoT Sensors  /  Remote Control         |
+---------------------------------------------------------------+
|                      PROTOCOL LAYER                           |
|     5-Layer Encryption  /  Key Management  /  Data Channels   |
+---------------------------------------------------------------+
|               HARDWARE ABSTRACTION LAYER                      |
|       hal_display / hal_input / hal_network / hal_storage     |
+---------------+---------------+---------------+---------------+
|  T-Deck Plus  |  T-Deck Pro   |  Custom PCB   |   Desktop     |
|  ESP32-S3     |  ESP32-S3     |  STM32 + SE   |   SDL2 Test   |
+---------------+---------------+---------------+---------------+
```

## Project Structure

```
SimpleGo/
+-- main/
|   +-- core/           # FreeRTOS task architecture, frame pool
|   +-- crypto/         # X448, AES-256-GCM, NaCl, sntrup761 PQ-KEM
|   +-- include/        # Shared header files
|   +-- net/            # TLS 1.3 transport, WiFi manager
|   +-- protocol/       # SMP protocol, Double Ratchet, handshake
|   +-- state/          # Contact management, history, peer connections,
|   |                   # queue rotation, server management
|   +-- ui/             # LVGL screens, themes, custom fonts
|   +-- util/           # Shared utilities
+-- devices/
|   +-- t_deck_plus/    # LilyGo T-Deck Plus HAL implementation
|   +-- template/       # Template for new device ports
+-- components/         # sntrup761, zstd, wolfssl (submodule, pinned 5.9.4)
+-- docs/               # Protocol analysis, architecture documentation
+-- wiki/               # Docusaurus wiki source (wiki.simplego.dev)
+-- ost/                # SimpleGo Original Soundtrack (5 tracks)
```

---

## Status

Beta software under active development. Core messaging is functional and tested with multiple simultaneous contacts across devices. Queue Rotation verified with four consecutive server migrations.

| Component | Status |
|:----------|:-------|
| Encrypted messaging (5-layer) | Working |
| Post-quantum key exchange (sntrup761) | Working |
| Double Ratchet with X448 | Working |
| Multi-contact management (128 slots) | Working |
| Delivery receipts (two checkmarks) | Working |
| Multi-server infrastructure (21 presets) | Working |
| Queue Rotation (live server migration) | Working |
| WiFi manager (multi-network, WPA3) | Working |
| Encrypted SD card storage (AES-256-GCM) | Working |
| Screen lock (configurable timeout) | Working |
| NVS encryption (eFuse HMAC, Vault mode) | Working |
| Relay authentication (TLS 1.3, pinned CA, session binding) | Working |
| Cross-platform build (Windows + Linux) | Working |
| Web Serial Installer | Working |
| IoT sensor channels | Design phase |
| Remote device control | Design phase |
| LoRa connectivity | Planned |
| Desktop terminal (10" touchscreen) | Planned |

---

## Documentation

| Resource | Link |
|:---------|:-----|
| Full documentation | [wiki.simplego.dev](https://wiki.simplego.dev) |
| Architecture and security model | [wiki.simplego.dev/architecture](https://wiki.simplego.dev/architecture) |
| Hardware specifications | [wiki.simplego.dev/hardware](https://wiki.simplego.dev/hardware) |
| Web Serial Installer | [simplego.dev/installer](https://simplego.dev/installer) |
| Coding rules | [CODING_RULES.md](CODING_RULES.md) |
| Contributing guidelines | [CONTRIBUTING.md](CONTRIBUTING.md) |
| Protocol analysis journal | [docs/protocol-analysis/](docs/protocol-analysis/) |

Security vulnerabilities should be reported privately via GitHub's [vulnerability reporting](https://github.com/saschadaemgen/SimpleGo/security) feature.

---

## License

| Component | License |
|:----------|:--------|
| Software | [AGPL-3.0](LICENSE) |
| Hardware designs | CERN-OHL-W-2.0 |

## Acknowledgments

[Espressif](https://www.espressif.com/) (ESP-IDF and ESP32 platform) - [LVGL](https://lvgl.io/) (embedded graphics) - [mbedTLS](https://github.com/Mbed-TLS/mbedtls) (TLS and cryptography) - [wolfSSL](https://www.wolfssl.com/) (X448 key agreement) - [libsodium](https://doc.libsodium.org/) (NaCl cryptographic operations) - [PQClean](https://github.com/PQClean/PQClean) (sntrup761 post-quantum cryptography)

---

<p align="center">
  <i>SimpleGo is an independent open-source project by IT and More Systems, Recklinghausen, Germany.</i><br>
  <i>SimpleGo uses the open-source SimpleX Messaging Protocol (AGPL-3.0) for interoperable message delivery.</i><br>
  <i>It is not affiliated with or endorsed by any third party. See <a href="docs/DISCLAIMER.md">docs/DISCLAIMER.md</a> for full legal notices.</i>
</p>

<p align="center">
  <strong>SimpleGo - Encrypted communication and IoT on dedicated hardware.</strong>
</p>
