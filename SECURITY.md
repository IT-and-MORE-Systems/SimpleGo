# Security Policy

## Supported Versions

| Version | Supported |
| ------- | --------- |
| latest release | yes |
| older releases | no |

SimpleGo is beta software. Security updates are made for the latest version
only. Versions up to v0.2.1-beta have known security problems; update to
v0.4.0-beta or later.

## Reporting a Vulnerability

Report vulnerabilities privately through GitHub's **Private Vulnerability
Reporting** on this repository:
[Report a vulnerability](https://github.com/IT-and-MORE-Systems/simplego-phone/security/advisories/new).
Do NOT open a public issue for a security vulnerability.

**What to expect:**
- Acknowledgment within 72 hours
- Status update within 7 days
- Coordinated disclosure after a fix is available

**What to include:**
- Description of the vulnerability
- Steps to reproduce (if applicable)
- Affected component (firmware, protocol, hardware)
- Impact assessment

## Scope

SimpleGo Phone is an encrypted messenger on a microcontroller that
implements the SimpleX Messaging Protocol (SMP). Security-relevant areas
include:
- Cryptographic implementation (double ratchet, post-quantum key exchange,
  NaCl, AES-256-GCM, random numbers)
- Relay authentication and the SMP protocol handling
- Key storage in NVS (Open and Vault mode)
- Encrypted chat history and files on the SD card
- Profiles and the screen lock of the SimpleGo Phone
- The App host and App payloads
- Memory safety in embedded C (ESP-IDF / FreeRTOS)
- What the device writes to its logs

## Known Limits

Secure boot, flash encryption and signed updates are designed but not active.
Someone who holds the device can read or change its software. The release files
and the normal builds have no Tor: the relay sees the device's IP address. (A
development overlay of the Phone adds a Tor transport from a prebuilt archive
that is not part of this repository.)

## Contact

For non-vulnerability security questions, open a regular GitHub issue.

Copyright (C) 2026 Sascha Dämgen, IT & MORE Systems
