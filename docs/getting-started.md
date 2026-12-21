---
slug: /getting-started
sidebar_position: 2
title: Getting Started
---

# Getting Started

## Option 1: Flash a Pre-Built Firmware

The fastest way to get started is the [SimpleGo Web Installer](https://simplego.dev/installer). Connect a LilyGo T-Deck Plus via USB and flash directly from your browser -- no toolchain required. Check the version it offers: it may still install v0.2.1-beta, which has security problems fixed in v0.4.0-beta. If so, use the files from the [releases page](https://github.com/IT-and-MORE-Systems/SimpleGo/releases). There is no pre-built firmware for the SimpleGo Phone.

## Option 2: Build from Source

**Prerequisites:** ESP-IDF 5.5.x (tested with 5.5.6, unmodified), Git, Python 3.8+

```bash
git clone --recursive --shallow-submodules https://github.com/IT-and-MORE-Systems/SimpleGo.git
cd SimpleGo
idf.py build flash monitor -p COM6
```

These commands build for the T-Deck Plus. For the SimpleGo Phone (ESP32-P4, ESP-IDF 6.1.1) see [ESP32-P4 and ESP-IDF 6](BUILD_SYSTEM.md#esp32-p4-and-esp-idf-6).

**Important flash rules:**

Normal build (`idf.py build flash monitor -p COM6`) for: UI changes, bug fixes, new features, layout changes.

Full erase (`idf.py erase-flash` then build) required for: new or changed NVS keys, crypto state changes, NVS encryption changes. Note that erase-flash clears NVS but Kconfig credentials survive (compiled into binary).

## Hardware

- **SimpleGo Phone:** ESP32-P4 board Guition JC4880P443C_I_W, 480x800 touch screen, Wi-Fi through an ESP32-C6
- **LilyGo T-Deck Plus** (development and reference device): ESP32-S3, 8 MB PSRAM, 320x240 ST7789V, BB Q20 QWERTY keyboard

See [Hardware](https://wiki.simplego.dev/hardware/) for details on all three device tiers.

## Next Steps

- [Architecture Overview](https://wiki.simplego.dev/phone/firmware/architecture-and-security/) -- understand the system design
- [SMP in C Guide](https://wiki.simplego.dev/protocol/smp-in-c/) -- deep dive into the protocol implementation
- [Security Model](https://wiki.simplego.dev/security/) -- threat model and encryption layers
