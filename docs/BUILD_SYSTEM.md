# SimpleGo Build System

## ESP-IDF Build System Basics

SimpleGo verwendet das ESP-IDF Build System. Dieses hat eine **strikte Struktur** die eingehalten werden muss.

### Die zwei CMakeLists.txt Dateien

```
simplex_client/
├── CMakeLists.txt          ← ROOT (nur 10 Zeilen!)
└── main/
    └── CMakeLists.txt      ← COMPONENT (hier werden Sources registriert)
```

**WICHTIG:** Diese beiden Dateien haben KOMPLETT unterschiedliche Aufgaben!

#### Root CMakeLists.txt

Die ROOT `CMakeLists.txt` darf **NUR** folgendes enthalten:

```cmake
cmake_minimum_required(VERSION 3.16)
include($ENV{IDF_PATH}/tools/cmake/project.cmake)
project(simplex_client)
```

Das ist ALLES! Keine Source-Files, keine `idf_component_register()`, nichts!

**Warum?**
- ESP-IDF managed das komplette Build intern
- `include($ENV{IDF_PATH}/tools/cmake/project.cmake)` lädt das ESP-IDF System
- `project()` startet den eigentlichen Build-Prozess
- ESP-IDF scannt dann automatisch alle Verzeichnisse nach Components

#### Component CMakeLists.txt (main/)

Die Component `main/CMakeLists.txt` ist wo die eigentliche Registrierung passiert:

```cmake
idf_component_register(
    SRCS
        "main.c"
        "smp_crypto.c"
        ...
    INCLUDE_DIRS
        "include"
        "hal"
    REQUIRES
        nvs_flash
        esp_wifi
        ...
)
```

**`idf_component_register()` darf NUR in Component-Verzeichnissen aufgerufen werden!**

### Warum unsere Device-CMakeLists nicht funktionierte

Wir hatten versucht, in der ROOT CMakeLists.txt folgendes zu machen:

```cmake
# ❌ FALSCH - Das geht nicht in der ROOT!
idf_component_register(
    SRCS ${ALL_SOURCES}
    ...
)
```

**Error:**
```
CMake Error: Called idf_component_register from a non-component directory.
```

ESP-IDF erkennt: "Hey, das ist die ROOT CMakeLists.txt, keine Component - VERBOTEN!"

## Device-Selection: Der richtige Weg

### Option 1: Kconfig (EMPFOHLEN für ESP-IDF)

Wir nutzen das ESP-IDF Kconfig System:

**Kconfig (im Root):**
```kconfig
menu "SimpleGo Configuration"
    choice SIMPLEGO_DEVICE
        prompt "Target Device"
        default SIMPLEGO_DEVICE_T_DECK_PLUS
        
        config SIMPLEGO_DEVICE_T_DECK_PLUS
            bool "LilyGo T-Deck Plus"
            
        config SIMPLEGO_DEVICE_T_EMBED_CC1101
            bool "LilyGo T-Embed CC1101"
    endchoice
endmenu
```

**Dann in main/CMakeLists.txt:**
```cmake
# Device-spezifische Sources basierend auf Kconfig
if(CONFIG_SIMPLEGO_DEVICE_T_DECK_PLUS)
    set(DEVICE_DIR "${CMAKE_SOURCE_DIR}/devices/t_deck_plus")
elseif(CONFIG_SIMPLEGO_DEVICE_T_EMBED_CC1101)
    set(DEVICE_DIR "${CMAKE_SOURCE_DIR}/devices/t_embed_cc1101")
endif()

file(GLOB HAL_IMPL_SOURCES "${DEVICE_DIR}/hal_impl/*.c")

idf_component_register(
    SRCS
        "main.c"
        ${HAL_IMPL_SOURCES}
        ...
)
```

**Auswahl über menuconfig:**
```bash
idf.py menuconfig
# → SimpleGo Configuration → Target Device → [T-Deck Plus]
```

### Option 2: Separate Components

Jedes Device als eigene ESP-IDF Component:

```
components/
├── hal_t_deck_plus/
│   ├── CMakeLists.txt
│   └── hal_display.c
├── hal_t_embed_cc1101/
│   ├── CMakeLists.txt
│   └── hal_display.c
```

Dann per Kconfig auswählen welche Component included wird.

### Option 3: Build Varianten (sdkconfig)

Mehrere sdkconfig Dateien:

```bash
# T-Deck Plus Build
cp sdkconfig.t_deck_plus sdkconfig
idf.py build

# T-Embed Build
cp sdkconfig.t_embed_cc1101 sdkconfig
idf.py build
```

## Aktuelle Projekt-Struktur

```
simplex_client/
├── CMakeLists.txt              # Minimal! Nur project setup
├── Kconfig                     # Device-Auswahl + Optionen
├── sdkconfig.defaults          # Default Konfiguration (Sicherheitsmodus Open)
├── sdkconfig.defaults.vault    # Overlay für Vault (brennt eFuse, siehe unten)
│
├── main/
│   ├── CMakeLists.txt          # Component registration
│   ├── main.c                  # Entry point
│   ├── include/                # Protocol headers
│   │   └── smp_*.h
│   ├── hal/                    # HAL interface headers
│   │   └── hal_*.h
│   └── smp_*.c                 # Protocol implementation
│
├── devices/
│   ├── t_deck_plus/
│   │   ├── config/
│   │   │   └── device_config.h # Hardware-Konstanten
│   │   └── hal_impl/
│   │       └── hal_*.c         # HAL Implementierungen
│   └── t_embed_cc1101/
│       ├── config/
│       └── hal_impl/
│
└── components/                 # Externe Libraries
    ├── sntrup761/              # Post-Quantum KEM (sntrup761)
    ├── wolfssl/                # wolfSSL 5.9.4 (Submodule) + user_settings.h
    └── zstd/
```

## ESP-IDF und TLS (wolfSSL)

SimpleGo baut mit einem **unveränderten** ESP-IDF 5.5.x (getestet mit 5.5.6). Es gibt keine Patches mehr für ESP-IDF; der frühere Ordner `patches/` mit den mbedTLS-Änderungen ist entfernt.

Alle Verbindungen zu SMP-Relays laufen über wolfSSL (`main/net/smp_tls.c`), nicht über mbedTLS. Grund: SimpleX-Relays authentifizieren sich mit Ed25519- oder Ed448-Zertifikaten, und das mbedTLS in ESP-IDF kann EdDSA weder prüfen noch in TLS 1.3 anbieten. wolfSSL prüft die Kette [Leaf, CA], vergleicht den SHA-256 des CA-Zertifikats mit dem keyHash der Serveradresse und prüft CertificateVerify. mbedTLS bleibt für SHA-256 und die übrigen ESP-IDF-Komponenten im Build.

wolfSSL ist ein Git-Submodule in `components/wolfssl/wolfssl`, gepinnt auf das Tag `v5.9.4-stable` (Commit `3c5eead4`). Die Component Registry bietet nur 5.8.2, und das wolfSSL-Repository hat keine `idf_component.yml`, daher kein Bezug über den Component Manager. Konfiguration: `components/wolfssl/include/user_settings.h` (nur TLS-1.3-Client, ChaCha20-Poly1305, X25519/X448, Ed25519/Ed448).

```bash
# Neuer Clone
git clone --recursive --shallow-submodules https://github.com/IT-and-MORE-Systems/SimpleGo.git

# Bestehender Clone
git submodule update --init --depth 1
```

Fehlt das Submodule, bricht CMake mit einer Meldung samt diesem Befehl ab.

## Sicherheitsmodus: Open (Standard) und Vault

Ein normales `idf.py build` baut **Open**: NVS ist nicht verschlüsselt, keine eFuse wird verändert. **Vault** wird nur mit dem Overlay gebaut:

```bash
# Open (Standard)
idf.py build

# Vault: NVS-Verschlüsselung mit HMAC-Schlüssel in eFuse BLOCK_KEY1
idf.py -DSDKCONFIG_DEFAULTS="sdkconfig.defaults;sdkconfig.defaults.vault" build
```

> **Warnung:** Beim ersten Start einer Vault-Firmware brennt ESP-IDF einen zufälligen HMAC-Schlüssel in eFuse `BLOCK_KEY1`. Das ist **nicht umkehrbar**: Der Schlüsselblock kann nie wieder geändert oder gelöscht werden, und die verschlüsselten NVS-Daten sind nur mit ihm lesbar. Vault nur auf einem Gerät flashen, das in Vault bleiben soll.

> **Moduswechsel:** `sdkconfig.defaults` setzt nur Optionen, die noch nicht in `sdkconfig` stehen. Vor dem Bau des anderen Modus `sdkconfig` im Build-Verzeichnis löschen (oder `idf.py fullclean`).

`sdkconfig.defaults.open` bleibt erhalten, damit bestehende Build-Befehle weiter funktionieren; es setzt dasselbe wie der Standard.

## Test-Builds: Heap Poisoning

Normale Builds (Open und Vault) haben **kein** Heap Poisoning: Es kostet auf dem T-Deck etwa 7,8 KB interne RAM (gemessen in Phone 02a: freier interner Heap vor den App-Tasks 8,9 KB statt 16,7 KB), und interne RAM braucht das Gerät für Wi-Fi und TLS. Der Stack-Protector (`CONFIG_COMPILER_STACK_CHECK_MODE_NORM`) bleibt in allen Builds an.

Test-Builds bekommen Heap Poisoning über das Overlay `sdkconfig.defaults.test` (`CONFIG_HEAP_POISONING_COMPREHENSIVE`: erkennt Überläufe und Zugriffe nach `free`):

```bash
# Test-Build (Open)
idf.py -DSDKCONFIG_DEFAULTS="sdkconfig.defaults;sdkconfig.defaults.test" build

# Test-Build auf Vault
idf.py -DSDKCONFIG_DEFAULTS="sdkconfig.defaults;sdkconfig.defaults.vault;sdkconfig.defaults.test" build
```

Die Testschalter `CONFIG_SIMPLEGO_TEST_PQ_TASK` (Selbsttest der PQ-Task) und `CONFIG_SIMPLEGO_TEST_LOG_INVITE` (Einladungslinks auf der Konsole) werden für ihre Tests zusätzlich gesetzt. Eine Test-Firmware wird nie weitergegeben.

## Build Commands

```bash
# Standard Build (Default Device aus Kconfig, Sicherheitsmodus Open)
idf.py build

# Menuconfig für Device-Auswahl
idf.py menuconfig

# Full Rebuild nach Device-Wechsel
idf.py fullclean
idf.py build

# Flash und Monitor
idf.py flash monitor -p COM5
```

## Häufige Fehler

### "Called idf_component_register from a non-component directory"

**Ursache:** `idf_component_register()` in der ROOT CMakeLists.txt
**Lösung:** Nur in `main/CMakeLists.txt` oder anderen Component-Verzeichnissen verwenden

### "Component xyz not found"

**Ursache:** REQUIRES listet eine Component die nicht existiert
**Lösung:** Component-Namen prüfen, eventuell `managed_components` oder `components` checken

### "Header not found"

**Ursache:** Include-Pfad fehlt in INCLUDE_DIRS
**Lösung:** Pfad zu INCLUDE_DIRS in der Component CMakeLists.txt hinzufügen

## Nächste Schritte

1. **Kconfig vervollständigen** mit allen Device-Optionen
2. **main/CMakeLists.txt anpassen** für Device-abhängige Source-Auswahl
3. **HAL Implementierungen** für jedes Device fertigstellen
4. **sdkconfig.defaults** pro Device erstellen

## Referenzen

- [ESP-IDF Build System](https://docs.espressif.com/projects/esp-idf/en/latest/esp32/api-guides/build-system.html)
- [ESP-IDF Kconfig](https://docs.espressif.com/projects/esp-idf/en/latest/esp32/api-reference/kconfig.html)
- [ESP-IDF Components](https://docs.espressif.com/projects/esp-idf/en/latest/esp32/api-guides/build-system.html#component-configuration)
