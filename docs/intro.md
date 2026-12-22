---
slug: /
sidebar_position: 1
title: SimpleGo Documentation
---

# SimpleGo Documentation

Welcome to the SimpleGo technical documentation. SimpleGo is a native C implementation of the SimpleX Messaging Protocol for microcontrollers.

## What is SimpleGo?

SimpleGo is a dedicated encrypted messaging device. No smartphone, no Android, no Linux, no baseband processor. Just an ESP32-P4 microcontroller running FreeRTOS with four independent encryption layers per message.

**Current hardware:** SimpleGo Phone (ESP32-P4, 480x800 touch screen)

**Current status:** beta. There is no Phone release yet; the protocol core is 0.6.0-beta -- encrypted one-to-one messaging tested with the current SimpleX app and command line client.

## Documentation Sections

**[Getting Started](https://wiki.simplego.dev/development/building-from-source/)** -- Flash a device, build from source, first steps.

**[Architecture](https://wiki.simplego.dev/phone/firmware/architecture-and-security/)** -- FreeRTOS task model, memory layout, inter-task communication.

**[SMP in C](https://wiki.simplego.dev/protocol/smp-in-c/)** -- A guide to implementing the SimpleX Messaging Protocol in C.

**[Hardware](https://wiki.simplego.dev/hardware/)** -- Hardware tiers, PCB design, adding new devices.

**[Security](https://wiki.simplego.dev/security/)** -- Threat model, four encryption layers, known vulnerabilities, audit log.

**[Reference](https://wiki.simplego.dev/protocol/smp-in-c/constants/)** -- Constants, wire format, crypto primitives, changelog.

## Quick Links

- [GitHub Repository](https://github.com/IT-and-MORE-Systems/simplego-phone)
- [Website](https://simplego.dev)
- [SimpleX Protocol Specification](https://github.com/simplex-chat/simplexmq/blob/stable/protocol/simplex-messaging.md)

---

*SimpleGo -- IT & MORE Systems, Recklinghausen*
*A native C implementation of the SimpleX Messaging Protocol for microcontrollers*
