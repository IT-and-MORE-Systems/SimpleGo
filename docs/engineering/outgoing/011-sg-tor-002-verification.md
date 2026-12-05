# SimpleGo Engineering Communication #011

Archived repository report for [commit 2580274](https://github.com/IT-and-MORE-Systems/SimpleGo/commit/2580274f033cdd7fe67af557089f858512c23db3).

05.12.2026 · Umsetzung des Auftrags #010 auf `feat/native-tor`.

Die ZIP-Datei `SimpleGo-SG-TOR-002-foundation.zip` (5.106 Bytes) hat die freigegebene SHA-256-Prüfsumme `fb237d79fc3d74587bff8e12dd1f956ba2939fa0d2dc402b98dd452cdcf999d1`. Die CRC-Prüfung aller Einträge war erfolgreich. Alle sechs regulären Dateien gehören zu `components/simplego_tor/`. Die drei Header entsprechen dem unten dokumentierten Basiscommit und seinen Prüfsummen.

### Review und Korrekturen

Die statische Callback-Tabelle hat API-Version 1. `open` löscht einen übergebenen Ausgabezeiger vor jeder weiteren Prüfung. Ungültige Argumente liefern `SG_STREAM_ERR_ARG`, gültige Aufrufe liefern `SG_STREAM_NOT_READY`. `status` schreibt immer `OFF` und Fortschritt 0. Es gibt weder Stream-Allokation noch eine ausstehende I/O-Operation. Der Stub enthält keine Netzwerk-, Entropie-, Zeit- oder Speichergeräteaufrufe. Es gibt keinen Aufruf zur Registrierung im Gerätecode. Der Abhängigkeitsverweis im Komponenten-CMake zeigt ausschließlich auf `simplego_core`; die Implementierung verwendet dessen öffentlichen Transport-Header.

Die Laufzeitimplementierung, der öffentliche Stub-Header und das Komponenten-CMake konnten unverändert aus dem Paket übernommen werden. Zwei Lücken in den mitgelieferten Tests wurden geschlossen.

| Befund | Korrektur und Gegenprobe |
|---|---|
| Ein anfangs leerer Ausgabezeiger verdeckte einen fehlenden Schreibzugriff bei `open`. | Jeden Rückgabepfad mit einem vorbelegten Zeiger geprüft. In einer temporären Kopie ohne `*out = NULL` schlug die Assertion `stream == NULL` erwartungsgemäß fehl. Der Statustest beginnt nun außerdem mit `READY` und Fortschritt 100. |
| Das Testskript gab undefinierte Symbole nur aus. | Der Test lehnt externe Symbole außer `memcpy` und `memset` ab. Eine temporäre Kopie mit einer zusätzlichen externen Referenz scheiterte mit `FAIL: unexpected external symbol: unexpected_dependency`. |

Die Komponente hält das Shellskript über eine lokale Git-Attributregel auch auf Windows-Checkouts mit LF ausführbar.

### Tatsächliche Testergebnisse

| Prüfung | Beobachtung |
|---|---|
| Unverändertes Archiv, Host | Ubuntu unter WSL, GCC/G++ 13.3.0. Der mitgelieferte C11-Test und der C++17-Linktest bestanden. GNU nm meldete im Stub-Objekt nur `memcpy` und `memset`. |
| Korrigierte Tests | `sh components/simplego_tor/tests/run_host.sh` aus dem Worktree bestand mit Exitcode 0. Geprüft wurden u. a. DNS-Name, IPv4-Literal, onion-förmiger Name, Timeout-Grenzen, ungültige Argumente, I/O ohne Stream sowie Status vor und nach den Callback-Aufrufen. |
| Netzwerkverhalten des Hostprozesses | `strace 6.8 -qq -f -e trace=%network` auf dem kompilierten C11-Testprogramm ergab 0 Netzwerk-Systemaufrufe. Eine separate Positivkontrolle zeichnete `socket(AF_INET, SOCK_STREAM\|SOCK_CLOEXEC, IPPROTO_IP)` auf. |
| ESP32-P4 | ESP-IDF 6.1.1, GNU 15.2.0, Ziel `esp32p4`, Mindest-Chiprevision 3.1 wie in den Board-Defaults. Das IDF-Projekt kompilierte `sg_tor_stub.c` und erzeugte `libsimplego_tor.a`. Objdump bestätigte `elf32-littleriscv` / `riscv:rv32`, nm meldete als einziges undefiniertes Symbol `memset`. |

Der P4-Build lief in einem temporären IDF-Projekt. `EXTRA_COMPONENT_DIRS` verwies auf die echte Komponente im Worktree, `COMPONENTS` auf `simplego_tor`. Ein Header-only-CMake-Target namens `simplego_core` exportierte die echten öffentlichen Header. Nach `idf.py -DIDF_TARGET=esp32p4 reconfigure` baute `cmake --build build --target __idf_simplego_tor` das Komponentenarchiv. Der vollständige Firmware-Link, Tests auf Hardware, SRAM-/PSRAM-/Flash-Messungen, ein Integrationstest für DIRECT-Fallback und ein Sicherheitsaudit stehen aus.

### Vorbereitung auf SG-TOR-003

Für Minitor, Arti und C-Tor ist je eine belegte Bewertung vorgesehen. Zu erfassen sind Upstream und exakte Revision, Lizenz und transitive Abhängigkeiten, Wartungs- und Sicherheitshistorie, Unterstützung für die benötigten Client-Funktionen sowie Annahmen zu Betriebssystem, Netzwerk, Uhr, Entropie und Speicher. Die Machbarkeit ist gegen die Stream-Callbacks, Isolation und Abbruchsemantik von API v1 sowie die P4-Budgets zu prüfen. Schätzungen und spätere Gerätemessungen werden getrennt ausgewiesen. Die Auswahl des Backends ist offen.
