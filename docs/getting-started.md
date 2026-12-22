---
slug: /getting-started
sidebar_position: 2
title: Getting Started
---

# Getting Started

## Build from Source

There is no pre-built firmware for the SimpleGo Phone yet.

**Prerequisites:** ESP-IDF 6.1.1 (unmodified, `esp32p4` target), Git, Python 3.10+

```bash
git clone --recursive --shallow-submodules https://github.com/IT-and-MORE-Systems/simplego-phone.git
cd simplego-phone
idf.py build
idf.py -p COM6 flash monitor
```

The Wi-Fi chip firmware and the emoji images are separate steps, see [BUILD_SYSTEM.md](BUILD_SYSTEM.md#esp32-p4-and-esp-idf-6).

**Important flash rules:**

Normal build (`idf.py build flash monitor -p COM6`) for: UI changes, bug fixes, new features, layout changes.

Full erase (`idf.py erase-flash` then build) required for: new or changed NVS keys, crypto state changes, NVS encryption changes. Note that erase-flash clears NVS but Kconfig credentials survive (compiled into binary).

## Hardware

- **SimpleGo Phone:** ESP32-P4 board Guition JC4880P443C_I_W, 480x800 touch screen, Wi-Fi through an ESP32-C6

See [Hardware](https://wiki.simplego.dev/hardware/) for details on all three device tiers.

## Next Steps

- [Architecture Overview](https://wiki.simplego.dev/phone/firmware/architecture-and-security/) -- understand the system design
- [SMP in C Guide](https://wiki.simplego.dev/protocol/smp-in-c/) -- deep dive into the protocol implementation
- [Security Model](https://wiki.simplego.dev/security/) -- threat model and encryption layers
