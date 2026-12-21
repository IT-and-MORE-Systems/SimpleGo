# SimpleGo Development Guide

Guide for developers who want to contribute to SimpleGo.

---

## Getting Started

### Prerequisites

| Requirement | Version | Notes |
|-------------|---------|-------|
| ESP-IDF | 5.5.x (tested with 5.5.6) | Espressif framework, unmodified |
| Python | 3.8+ | Build tools |
| Git | 2.30+ | Version control |
| Hardware | ESP32-S3 or ESP32-P4 | T-Deck Plus, or the SimpleGo Phone board |

### Clone Repository

Run: git clone --recursive --shallow-submodules https://github.com/IT-and-MORE-Systems/SimpleGo.git

---

## ESP-IDF Installation

### Windows

1. Create directory: mkdir C:\Espressif
2. Clone: git clone -b v5.5.6 --recursive https://github.com/espressif/esp-idf.git
3. Install: .\install.ps1 esp32s3
4. Activate: C:\Espressif\esp-idf\export.ps1

### Linux / macOS

1. Create directory: mkdir -p ~/esp
2. Clone: git clone -b v5.5.6 --recursive https://github.com/espressif/esp-idf.git
3. Install: ./install.sh esp32s3
4. Activate: source ~/esp/esp-idf/export.sh

---

The SimpleGo Phone (ESP32-P4) needs ESP-IDF 6.1.1 with the `esp32p4` target instead; see [BUILD_SYSTEM.md](BUILD_SYSTEM.md#esp32-p4-and-esp-idf-6). Keep the two installations apart and use one build directory per device.

---

## Project Structure

| Path | Description |
|------|-------------|
| main/ | The device app component and the T-Deck's app and UI |
| main/main.c | The T-Deck's entry point |
| components/simplego_core/ | The protocol core: protocol, state, net, crypto |
| components/sg_apphost/, sg_app_sdk/ | The Phone's App host and App headers |
| components/wolfssl/ | TLS 1.3 and X448 |
| components/sntrup761/ | Post-quantum key exchange |
| devices/esp32p4_jc4880/ | SimpleGo Phone: app, board, platform, UI |
| devices/t_deck_plus/ | T-Deck Plus drivers, defaults, partition table |
| tests/host/ | Host tests |
| tools/ | Generators and source checks |
| docs/ | Documentation |

---

## Build Commands

| Command | Description |
|---------|-------------|
| (no set-target) | The target comes from the device's sdkconfig.defaults |
| idf.py build | Compile project |
| idf.py flash -p COM5 | Flash to device |
| idf.py monitor -p COM5 | Serial monitor |
| idf.py build flash monitor -p COM5 | All in one |
| idf.py clean | Clean build |
| idf.py menuconfig | Configuration |

---

## Configuration

### WiFi

Join a network on the device's screen. For test builds of the Phone, `tools/wifi_local_config.py` writes a git-ignored overlay with the network from a local file. Never commit network names or passwords.

### Relays

Choose the relay in the device's settings. An App or firmware built on the core can set its own relay with `simplego_core_set_home_relay()`; see [core-component.md](core-component.md).

---

## Code Style

### Naming Conventions

| Element | Convention | Example |
|---------|------------|---------|
| Functions | snake_case with prefix | smp_ratchet_init() |
| Variables | snake_case | chain_key |
| Constants | UPPER_SNAKE_CASE | SMP_MAX_MSG_SIZE |
| Types | snake_case with _t | ratchet_state_t |

---

## Debugging

### Log Levels

| Level | Macro | Use Case |
|-------|-------|----------|
| Error | ESP_LOGE | Critical failures |
| Warning | ESP_LOGW | Unexpected |
| Info | ESP_LOGI | Normal operation |
| Debug | ESP_LOGD | Development |
| Verbose | ESP_LOGV | Detailed tracing |

---

## Git Workflow

### Branch Naming

| Type | Format | Example |
|------|--------|---------|
| Feature | feat/description | feat/group-messaging |
| Bugfix | fix/description | fix/kdf-order |
| Documentation | docs/description | docs/crypto-guide |

### Commit Messages

Format: type(scope): description

Types: feat, fix, docs, refactor, test, chore

Example: feat(crypto): add X448 key generation

---

## Troubleshooting

### Build Errors

| Error | Solution |
|-------|----------|
| Component not found | Run idf.py reconfigure |
| Header not found | Check include paths |
| Undefined reference | Add source to CMakeLists.txt |

### Flash Errors

| Error | Solution |
|-------|----------|
| Failed to connect | Check USB cable |
| Wrong chip | Run idf.py set-target esp32s3 |
| Timeout | Hold BOOT button |

---

## Resources

### Documentation

- ESP-IDF: https://docs.espressif.com/projects/esp-idf/en/latest/
- wolfSSL: https://www.wolfssl.com/documentation/
- SimpleX: https://github.com/simplex-chat/simplexmq

### Community

- Issues: https://github.com/IT-and-MORE-Systems/SimpleGo/issues
- Discussions: https://github.com/IT-and-MORE-Systems/SimpleGo/discussions

---

## License

AGPL-3.0 - See [LICENSE](https://github.com/IT-and-MORE-Systems/SimpleGo/blob/main/LICENSE)
