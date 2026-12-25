<p align="center"><img src=".github/assets/simplego_phone_banner.png" alt="SimpleGo Phone" width="100%"></p>

<h1 align="center">SimpleGo Phone</h1>

<p align="center">
  <strong>A native C implementation of the SimpleX Messaging Protocol for microcontrollers.</strong><br>
  Encrypted messaging on dedicated hardware, without a smartphone.
</p>

<p align="center">
  <a href="LICENSE"><img src="https://img.shields.io/badge/License-AGPL--3.0-blue.svg" alt="License"></a>
  <a href="#license"><img src="https://img.shields.io/badge/Hardware-CERN--OHL--W--2.0-green.svg" alt="Hardware License"></a>
  <a href="docs/core-component.md"><img src="https://img.shields.io/badge/core-0.6.0--beta-orange.svg" alt="Core version"></a>
  <a href="#hardware"><img src="https://img.shields.io/badge/platform-ESP32--P4-lightgrey.svg" alt="Platform"></a>
  <a href="#documentation"><img src="https://img.shields.io/badge/docs-in_this_repository-blue.svg" alt="Documentation"></a>
</p>

---

## What SimpleGo Phone is

SimpleGo Phone is a native C client for the SimpleX Messaging Protocol on a microcontroller. It is beta software. The firmware is made for one device; support for a second board is in development:

| Device | Chip | Firmware |
|:-------|:-----|:---------|
| **SimpleGo Phone** (board Guition JC4880P443C_I_W, 480x800 touch screen) | ESP32-P4, Wi-Fi through an ESP32-C6 | [`devices/esp32p4_jc4880`](devices/esp32p4_jc4880) |
| Waveshare ESP32-P4-WIFI6-Touch-LCD-4.3 (the board SimpleGo Phone moves to; in development, runs since Phone 36: chat, files, Tor in test builds) | ESP32-P4, Wi-Fi through an ESP32-C6, 32 MB flash | [`devices/esp32p4_ws43`](devices/esp32p4_ws43) |

Messages are encrypted end to end, including the post-quantum key exchange. The normal builds have **no Tor**: the relay sees the device's IP address. Secure boot, flash encryption and signed updates are designed but **not active**.

There is no release of the Phone firmware yet: it is built from source.

The LilyGo T-Deck Plus is no longer supported: [v0.4.0-beta](https://github.com/IT-and-MORE-Systems/simplego-phone/releases/tag/v0.4.0-beta) was its last release and it gets no more updates.

---

## SimpleGo Phone: what it does

The Phone has its own touch interface in English and German, with an on-screen keyboard. The features below were tried on the device during development with test builds, mostly over a direct connection and against the SimpleX command line client.

**Protocol**
- SMP versions 15 to 23 and SimpleX agent version 8 (6 to 8 accepted), the fast handshake of current SimpleX apps
- Relay authentication: TLS 1.3 only, with the relay's CA certificate pinned by the key hash in its address
- Short links: joins one-time links and contact addresses, shows its own invitations as short links

**Chats**
- One-to-one chats with SimpleX, up to 128 contacts, post-quantum end-to-end encryption
- Invite with a one-time link and QR code; join through a link that a contact sends in a message (there is no camera)
- Delivery status (sending, sent, delivered, not sent), reactions, replies, edit and delete for everyone (own messages, within 24 hours)
- Forward, copy, select several messages, message info, clear history
- Contact security code with QR code and a "Verified" mark
- SimpleX text formatting is shown; a contact's disappearing messages are removed on time (the Phone cannot set a timer itself)
- One text message holds up to **12,000 bytes as sent** (quotes and line breaks count double). Longer text is refused, never cut. Long messages show their start, and a tap opens a full-screen reading view.
- A chat currently shows its **last 20 messages**; there is no scrolling further back

**Files and the Vault**
- The Vault (an App) holds received files and notes, encrypted, in areas and folders (needs a microSD card). Without it a received file stays in its chat and opens from there
- Sending works from the Vault, up to 10 files at once. The largest send tried on the device was about 20 MB. There is no camera, voice recording or computer import.
- **Metadata removal when sending is on by default** (switchable for all chats and per contact). Photos, video, MP3 and DOCX files are cleaned. PDF, HEIC and unknown types cannot be cleaned; the Phone asks before it sends them as they are.
- Cleaning of received files is **off by default**; the Vault marks them either way
- Every sent file keeps a send record: cleaned or not, and what the sent copy contained
- Long file names are kept (up to 191 bytes, longer ones are shortened and keep the extension)
- **Recovery of lost files:** after a damaged file index, and on request in Settings, the Phone brings files back into a folder "Recovered". It cannot recover files whose ledger entry is missing or unreadable, damaged file contents, or deleted messages.
- Deleting a file destroys its first block and removes it; the rest can no longer be decrypted. An SD card may keep old copies of overwritten blocks, so the real protection is the encryption.
- Pictures can be viewed. Voice, audio and video playback and opening documents are not built yet.

**Spaces, Dock and Apps**
- Spaces group chats and files (up to 12, each with a name, colour and icon)
- A Dock with a central GO button; accent colours and backgrounds (starry sky, aurora, gold dust; off until switched on)
- An **App host**: optional parts of the firmware are Apps that can be activated, deactivated and removed. Apps are compiled into the firmware; nothing is downloaded at run time. **A fresh device has none installed.** The Store on the Phone lists the Apps of this version (Vault, the calculator "Incognito", and Tor in builds that contain it; see below); "Get" installs an App and switches it on in one step; the calculator asks for your own calculation first. Each App has a page that says what it does, what it stores, what leaves the device and what its limits are, with its switch, its settings and Remove. New Apps come with a firmware update.
- Apps can exchange their own data with a contact through App payloads (no built-in App uses this yet)

**Lock and profiles**
- A fresh Phone simply opens; the setup asks nothing about a lock
- Optional PIN (4 to 12 digits) under Settings > Lock. Wrong entries wait, from 30 seconds up to 5 minutes; nothing is ever erased. A short PIN does not protect against someone who reads the memory chip
- Or the App Incognito: the Phone then opens as a working calculator. Your own calculation opens the messenger, any other one just shows its result
- Without either, Lock now makes the screen dark and a touch opens it again
- Separate profiles, each opened by its own calculation
- Automatic lock, standby and a deactivated state that stops Wi-Fi and wipes keys; the clipboard is wiped on lock
- A lock does not wait for a deletion: it stops before the next file, and what is left stays encrypted and listed
- Limits: the Phone build does not encrypt NVS (Vault Mode is not set up for it) and has no secure boot or flash encryption. Someone who takes the device and reads its flash can try PINs and calculations offline. Read [profiles and keys](docs/security/profiles-and-keys.md) before you rely on the lock.

**Not on the Phone:** groups, calls, notifications and sounds, camera or QR scanning.

**Tor:** the Phone's release-style build has no Tor. A development overlay adds a Tor transport from a prebuilt archive that is **not part of this repository**, so it cannot be built from a clone.

---

## Apps in their own repositories

These Apps are public and built. They are standalone projects and do **not** run on a SimpleGo device yet.

| App | What it does | Runs today |
|:----|:-------------|:-----------|
| [SimpleGo SOS Light](https://github.com/IT-and-MORE-Systems/simplego-app-sos-light) | Flashes SOS or your own Morse text on the whole screen. Light only, not an emergency call. | On a PC; ESP32-P4 planned |
| [SimpleGo Tradecraft](https://github.com/IT-and-MORE-Systems/simplego-app-tradecraft) | An offline signal book: tap code, ground-to-air signals, Morse and more | On a PC; ESP32-P4 planned |
| [SimpleGo Pegasus Check](https://github.com/IT-and-MORE-Systems/simplego-app-pegasus-check) | Checks iPhones and Android phones for known traces of mercenary spyware, from a laptop. Not affiliated with Amnesty International. | PC tests only, not tried on a real phone |

---

## The protocol core as a component

The protocol core (`components/simplego_core`, version **0.6.0-beta**) is an ESP-IDF component that other repositories can pull from git, pinned to a commit or tag, for ESP32-S3 and ESP32-P4. It offers App payloads, a call to use your own relay, and settings for the connection checks (SMP PING interval and TCP keep-alive). See [docs/core-component.md](docs/core-component.md).

---

## The SimpleGo security suite

SimpleGo is one suite of parts that work together. Every part is open source.

| Part | Repository | What it does |
|:-----|:-----------|:-------------|
| SimpleGo Messenger | [simplego-messenger](https://github.com/IT-and-MORE-Systems/simplego-messenger) | The messenger on the phone, today on a Pixel with GrapheneOS; the iPhone app is in preparation |
| SimpleGo Desktop | [simplego-messenger/desktop](https://github.com/IT-and-MORE-Systems/simplego-messenger/tree/main/apps/multiplatform/desktop) | The same messenger on the laptop; runs inside SimpleGo OS |
| SimpleGo OS | [simplego-os](https://github.com/IT-and-MORE-Systems/simplego-os) | The hardened laptop system; off means encrypted |
| SimpleGo Phone | [simplego-phone](https://github.com/IT-and-MORE-Systems/simplego-phone) | Our own phone with an ESP32-P4 and a touchscreen; its firmware is in this repository |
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

Versions up to v0.2.1-beta compared the key hash with the certificate the server sent, without checking that the server holds the matching key, and skipped the check for contacts without a stored key hash. A network attacker could intercept those connections. Those were T-Deck Plus releases; anyone still running one should install v0.4.0-beta. The [web installer](https://simplego.dev/installer) still installed v0.2.1-beta at the time of v0.4.0-beta, so check the version it offers. See the [security advisories](https://github.com/IT-and-MORE-Systems/simplego-phone/security/advisories).

---

## Getting Started

### Build from source

There are no release files for the Phone yet.

#### What you need

| Item | Details |
|:-----|:--------|
| **Board** | Guition JC4880P443C_I_W (ESP32-P4 chip revision 3.01 or newer, 16 MB flash) |
| **MicroSD card** | Formatted as **FAT32**. Needed for chat history and the Vault. |
| **USB-C cable** | For flashing and serial monitoring |
| **ESP-IDF 6.1.1** | Unmodified, installed with the `esp32p4` target ([documentation](https://docs.espressif.com/projects/esp-idf/en/v6.1.1/esp32p4/get-started/)) |

**No patches to ESP-IDF.** Versions up to v0.2.1-beta asked you to patch three mbedTLS files of your ESP-IDF. Those patches weaken TLS certificate checks for every project built with that installation. If you applied them, restore the files (run in that ESP-IDF folder) and delete the `.bak` copies:

```bash
git -C components/mbedtls/mbedtls checkout -- library/ssl_tls.c library/ssl_tls13_generic.c library/x509_crt.c
```

#### Clone, build, flash

In a shell with ESP-IDF 6.1.1 exported (on Windows: the ESP-IDF PowerShell of that version):

```bash
git clone --recursive --shallow-submodules https://github.com/IT-and-MORE-Systems/simplego-phone.git
cd simplego-phone
idf.py build
idf.py -p <port> flash monitor
```

The TLS library (wolfSSL 5.9.4) and the picture decoders are git submodules; `--recursive` fetches them. In an existing clone run `git submodule update --init --depth 1`.

A plain `idf.py build` builds for the Phone; no `set-target` step is needed. Replace `<port>` with your port (Windows: for example `COM6`; Linux: for example `/dev/ttyACM0`, where your user must be in the `dialout` group).

Two things are not part of this flash step:

- **Wi-Fi chip firmware.** The ESP32-C6 must run esp_hosted 3.1 to match the P4. Build it once and write it as described in [`devices/esp32p4_jc4880/c6/README.md`](devices/esp32p4_jc4880/c6/README.md). The board ships with an older version.
- **Emoji images.** They are built with `tools/gen_emoji_partition.py` and written into the `emoji` partition.

After the first start, join your Wi-Fi on the screen. Overlays and the Tor development build: [docs/BUILD_SYSTEM.md](docs/BUILD_SYSTEM.md).

---

## Security Modes

The build above is **Open**: NVS is not encrypted and no eFuse is written. Anyone who holds the device can read its flash; the lock screen and profiles protect less than that may suggest (see [profiles and keys](docs/security/profiles-and-keys.md)).

**Vault Mode** (NVS encryption with an HMAC key in eFuse `BLOCK_KEY1`) is planned for the Phone. The overlay `sdkconfig.defaults.vault` exists, but it **has not been set up or tested on the Phone**. Do not add it to a Phone build.

> **Warning:** the first boot of a Vault build burns a random HMAC key into eFuse `BLOCK_KEY1`. This is irreversible.

---

## Multi-Server Infrastructure

SimpleGo ships with 21 preset SMP relay servers from three operators:

| Operator | Servers | Purpose |
|:---------|:-------:|:--------|
| SimpleX Chat | 14 | Global relay network |
| Flux | 6 | Decentralized hosting |
| SimpleGo | 1 | Project relay |

Each preset relay also has an onion address in the firmware (`components/simplego_core/protocol/smp_presets.c`). It is used in the Tor development build only: over Tor, a relay with a known onion address is reached by that address and never by its public name, also not when the onion address does not answer. Without Tor the public name is used. Invitations the Phone makes name both addresses, so a contact who uses Tor reaches the relay without an exit.

The Phone's settings list the relays and whether they can be reached. Over Tor a check waits up to 20 seconds per relay, because the first connection to an onion address takes longer. The protocol core can switch the own server, which starts a queue rotation; this path has not been tested since the move to agent version 8.

The device does not use SimpleX private routing itself: it connects straight to a contact's relay. A contact who uses private routing needs their forwarding server to be able to reach your relay.

---

## Hardware

| | SimpleGo Phone |
|:--|:--|
| MCU | ESP32-P4, RISC-V dual-core 400 MHz, 32 MB PSRAM |
| Display | 480x800 touch |
| Input | Touch, on-screen keyboard |
| Connectivity | Wi-Fi through an ESP32-C6 |
| Storage | MicroSD |

The protocol core is a component of its own that a device uses through one header; see [docs/ADDING_NEW_DEVICE.md](docs/ADDING_NEW_DEVICE.md). Custom PCB designs with secure elements, LoRa, physical kill switches and optional LTE are planned. They are not part of the current firmware.

---

## Architecture

```
+---------------------------------------------------------------+
|  Phone UI (LVGL), 480x800 touch                               |
+---------------------------------------------------------------+
|  App host, Vault files, profiles                              |
+---------------------------------------------------------------+
|  Protocol core: SMP, agent protocol, double ratchet, TLS 1.3  |
+---------------------------------------------------------------+
|  Board drivers (devices/<board>), ESP-IDF, FreeRTOS           |
+---------------------------------------------------------------+
```

## Project Structure

```
simplego-phone/
+-- main/               # device app component (build list from devices/<board>)
+-- devices/
|   +-- esp32p4_common/ # ESP32-P4 boards: shared app, apps, board, platform, UI
|   +-- esp32p4_jc4880/ # SimpleGo Phone: settings, partition table
|   +-- esp32p4_ws43/   # Waveshare 4.3 (in development)
|   +-- template/       # starting point for a new device
+-- components/
|   +-- simplego_core/  # protocol core (own component, pinnable)
|   +-- sg_apphost/     # the Phone's App host
|   +-- sg_app_sdk/     # headers an App builds against
|   +-- sg_markdown/    # message formatting
|   +-- sg_mem/         # tracked memory
|   +-- sg_image/       # picture decoding (libjpeg-turbo, LodePNG)
|   +-- sntrup761/, zstd/, wolfssl/ (submodule, pinned 5.9.4)
+-- docs/               # protocol analysis, architecture documentation
+-- tests/              # host tests
+-- tools/              # generators and source checks
+-- ost/                # SimpleGo Original Soundtrack
```

---

## Status

Beta software under active development.

| Component | Status |
|:----------|:-------|
| Encrypted one-to-one messaging | Working |
| Post-quantum key exchange (sntrup761), double ratchet with X448 | Working |
| Multi-contact management (128 slots) | Working |
| Delivery receipts, short links and fast handshake | Working |
| Relay authentication (TLS 1.3, pinned CA, session binding) | Working |
| Multi-server infrastructure (21 presets) | Working |
| Queue rotation started by a contact | Working |
| Queue rotation by switching the own server | Not tested since agent version 8 |
| Vault, sending and receiving files, metadata removal, App host, profiles and lock | Working in test builds |
| Tor | Development build only, not reproducible from this repository |
| Secure boot, flash encryption, signed updates | Designed, not active |
| Groups, calls, voice playback | Not available |
| IoT sensor channels, remote device control | Design phase |
| LoRa connectivity | Planned |

---

## Documentation

| Resource | Link |
|:---------|:-----|
| Full documentation | [wiki.simplego.dev](https://wiki.simplego.dev) |
| Architecture and security model | [wiki.simplego.dev: architecture and security](https://wiki.simplego.dev/phone/firmware/architecture-and-security/) |
| Hardware specifications | [wiki.simplego.dev/hardware](https://wiki.simplego.dev/hardware/) |
| Release notes | [docs/release-info/](docs/release-info/) |
| Core component | [docs/core-component.md](docs/core-component.md) |
| Build system | [docs/BUILD_SYSTEM.md](docs/BUILD_SYSTEM.md) |
| Profiles and keys | [docs/security/profiles-and-keys.md](docs/security/profiles-and-keys.md) |
| Third-party components and licences | [docs/LEGAL.md](docs/LEGAL.md) |
| Trademarks | [docs/TRADEMARK.md](docs/TRADEMARK.md) |
| Contributing guidelines | [CONTRIBUTING.md](CONTRIBUTING.md) |
| Protocol analysis journal | [docs/protocol-analysis/](docs/protocol-analysis/) |

Security vulnerabilities should be reported privately via GitHub's [Private Vulnerability Reporting](https://github.com/IT-and-MORE-Systems/simplego-phone/security/advisories/new). See [SECURITY.md](SECURITY.md).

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
