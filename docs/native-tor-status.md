# SimpleGo Native Tor · Entwicklungsstand

## Standalone repository publication

SimpleGo Native Tor is public. The [verified publication commit](https://github.com/IT-and-MORE-Systems/arti-esp32p4/tree/3ffa11722fceb11e5749759a5e17517c84fee76b) retains baseline #029 and its build instructions. The [experiment index](../experiments/README.md) points to the standalone development source. The existing SimpleGo transport stub remains in place. Device execution and Tor networking are pending.

## SimpleGo Engineering Communication #029 · Eigenständiger ESP32-P4-Port

6. Dezember 2026. SimpleGo Native Tor ist als eigenständiges lokales Repository vorbereitet. Zwei Offline-Links für Profil C sowie die Host- und Replay-Prüfungen waren erfolgreich. Beide Builds ergeben 115.492 Byte statisches internes RAM. Die Entscheidung über das Standalone-Remote steht aus. Das Guition-Board auf COM14 ist für Phone 15b reserviert. Hardwarestatus **WAITING_FOR_SASCHA_GO**. [Auftrag #028](engineering/incoming/028-standalone-arti-repository.md) · [Übergabe und Ergebnisse #029](engineering/outgoing/029-standalone-arti-repository.md)

## SimpleGo Engineering Communication #027 · Ressourcen des Offline-Konstruktors

6. Dezember 2026. Die drei vergleichbaren P4-Laborimages umfassen 434.800 Byte (Plattform), 550.400 Byte (Offline-Runtime) und 2.624.320 Byte (Konstruktor). Vom Runtime- zum Konstruktorprofil kommen 1.853.568 Byte Flash-Code und 19.028 Byte statisches internes RAM hinzu. Die SQLite-Amalgamation ist der größte einzelne Flash-Beitrag. Für die Messung der tatsächlichen PSRAM-Platzierung, Stackreserven und Speicherentwicklung über zehn Zyklen fehlt die Zuordnung eines freigegebenen Testboards. [Auftrag #026](engineering/incoming/026-arti-p4-runtime-and-resources.md) · [Messwerte und Hardwarestatus #027](engineering/outgoing/027-arti-p4-runtime-and-resources.md)

## SimpleGo Engineering Communication #025 · ESP32-P4-Konstruktor gelinkt

6. Dezember 2026. Das isolierte Offline-Labor erzeugt ein vollständiges ESP32-P4-ELF und ein Anwendungsimage mit **2.560.176 Byte**. Die Disassemblierung bestätigt die Aufrufe des echten Arti-Konstruktors und der RAM-Speicheroperationen. Unter Windows bestanden die Tests für konkurrierende Besitzer, atomaren Wertersatz, den privaten SQLite-Cache und die Ablehnung von Bootstrap, Streams und Namensauflösung. ESP-IDF ordnet dem gesamten Laborimage **90.222 Byte** statisches DIRAM zu. Der P4-Hardwarelauf, Heap- und Stack-Spitzen, PSRAM-Platzierung und der Mehrbedarf in der Messenger-Firmware stehen aus. Vor jedem Netzbetrieb braucht Arti dauerhaften, fehlerfesten Guard-Zustand. [Auftrag #024](engineering/incoming/024-arti-embedded-state-and-link.md) · [Messergebnisse und Artefakte #025](engineering/outgoing/025-arti-embedded-state-and-link.md)

## SimpleGo Engineering Communication #023 · Speicher und Client-Link

Der Arti-Konstruktor lief auf Windows mit privatem SQLite-RAM-Cache und abgeschotteter Testlaufzeit. Die Zustandssperre hielt einem zweiten Zugriff bis zur Freigabe stand. Die 48 Hosttests des Verzeichnismanagers bestanden, ebenso der separate Konstruktor- und VFS-Test. Auf dem ESP32-P4 wurde das Client-Archiv mit 14.368.958 Byte erzeugt. Beim endgültigen ELF-Link fehlten acht Unix-Identitätsfunktionen sowie `lstat` und `readlink`. Die vier zusätzlichen Unix-Abhängigkeiten des SQLite-Dateisystems sind für den RAM-Cache beseitigt. Ein Client-Image und Messungen auf Hardware stehen aus. [Auftrag #022](engineering/incoming/022-arti-storage-and-link.md) · [Ergebnisse und Sicherheitsgrenzen #023](engineering/outgoing/023-arti-storage-and-link.md)

## SimpleGo Engineering Communication #021 · Aktive Arti-Portierung

6. Dezember 2026. Das isolierte ESP32-P4-Image mit Arti-Laufzeit, Tokio, Rustls und monotoner Uhr ist gelinkt und umfasst 522.576 Byte. Der echte Client-Konstruktor mit manuellem Bootstrap, Onion-Service-Unterstützung, Kompression und SQLite wurde in ein P4-Archiv von 14.092.108 Byte übersetzt. Beim ELF-Link fehlen zehn Unix-Funktionen zur Identitäts- und Pfadprüfung. Der FatFS-Treiber erzwingt die von SQLite benötigten Dateisperren nicht. Hardwarelauf, TLS-Provider, Tor-Verbindung und Speicherbudgets bleiben offen. [Auftrag #020](engineering/incoming/020-active-arti-porting.md) · [Messergebnisse und Einschränkungen #021](engineering/outgoing/021-active-arti-porting.md)

## SimpleGo Engineering Communication #019 · SG-TOR-004C

6. Dezember 2026. Mit dem esp-rs-Template und dessen Rust-Nightly vom 19. Oktober ließ sich ein unmodifizierter Rust-`std`-Kontrollbuild mit Dateisystemaufruf für ESP32-P4 und ESP-IDF 6.1.1 linken. Das App-Image hat 432.944 Byte. Es gab keinen Hardwarelauf. Die sechs in #015 beobachteten Arti-Abhängigkeitsfehler bleiben offen. [Bericht und Empfehlung zur Portierungspause](engineering/outgoing/019-sg-tor-004c-rust-platform.md)

## SimpleGo Engineering Communication #017 · SG-TOR-004B

6. Dezember 2026. [Auftrag #016](engineering/incoming/016-sg-tor-004b-assignment.md) nimmt #015 an. Im isolierten P4-Versuch scheiterte C-Tors offizieller Client-Build beim Linktest für libevent. [Bericht #017](engineering/outgoing/017-sg-tor-004b-feasibility.md) empfiehlt eine bedingte weitere Upstream-Prüfung für Arti und vorerst keine Portierung von Minitor oder C-Tor. Für den Produktionseinsatz erhalten alle drei ein NO GO. Die bisherigen Speicherbudgets bleiben vorläufige Ziele, bis vergleichbare Messungen mit einem gelinkten Client vorliegen. Die Auswahl ist offen.

## SimpleGo Engineering Communication #015 · SG-TOR-004A

6. Dezember 2026. Mit [Auftrag #014](engineering/incoming/014-sg-tor-004a-assignment.md) wurde SG-TOR-003 angenommen. Der [Versuchsbericht #015](engineering/outgoing/015-sg-tor-004a-feasibility.md) dokumentiert einen erfolgreichen P4-Link für eine Rust-Kontrollfunktion (+32 Byte im App-Image). Arti scheiterte beim Ziel-Build unter anderem an Betriebssystem- und Atomics-Abhängigkeiten. Minitor benötigt neben lwIP auch wolfSSL-Funktionen und interne Datenstrukturen, die der freigegebene Build nicht bereitstellt. Für beide Kandidaten fehlen ein gelinktes Client-Image und Messungen auf Hardware. C-Tor bleibt Reserve, die Backend-Auswahl ist offen.

## SimpleGo Engineering Communication #013 · SG-TOR-003

SG-TOR-002 wurde mit #012 angenommen. Die [Bewertung von Minitor, Arti und C-Tor](engineering/sg-tor-003-evaluation.md) liegt zur Prüfung vor. Für keinen der drei Kandidaten liegen vergleichbare P4-Messwerte zu internem SRAM, PSRAM und Flash vor. Die Backend-Auswahl ist offen. Aufträge und Statusmeldungen sind im [nummerierten Kommunikationsarchiv](engineering/README.md) abgelegt.

## SimpleGo Engineering Communication #011 · SG-TOR-002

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

## SimpleGo Engineering Communication #009 · Ausgangsstand

Stand 05.12.2026 · SG-TOR-002 · Einrichtung der Native-Tor-Entwicklung für das SimpleGo Phone

Der Worktree `C:\Projects\SimpleGo\SimpleGo-Tor` wurde für `feat/native-tor` am Commit `c7fcc579123d780fe0f25b75feaafa90f5ba9a1b` angelegt. Beim Anlegen und Veröffentlichen zeigte auch `origin/feat/transport-api-v1` auf diesen Commit.

## Schnittstellenvertrag

SHA-256 über die unveränderten Git-Blobs aus `components/simplego_core/include/` am Basiscommit. Alle drei Werte stimmen mit der Freigabe überein. Im Windows-Worktree verwendet Git CRLF, die veröffentlichten Blobs verwenden LF.

| Header | SHA-256 |
|---|---|
| `sg_transport.h` | `5f5f8841fecbe9d94db18ef38d557844a4df23a792baa32e071c5ff113e0d840` |
| `sg_entropy.h` | `067a144936f4d36142023a3141702496eea4b498364ee33321b4e36415c1f973` |
| `sg_time.h` | `6da5d0ed230b1128d50a234af59402e4d471b30f195f7f16faceeb769b5592a4` |

Die drei Prüfungen lassen sich im Worktree mit Python und Git für Windows wiederholen. Python liest die Ausgabe von Git als Bytes.

```powershell
python -c "import hashlib,subprocess; base='c7fcc579123d780fe0f25b75feaafa90f5ba9a1b'; names=['sg_transport.h','sg_entropy.h','sg_time.h']; print('\n'.join(n+' '+hashlib.sha256(subprocess.check_output(['git','cat-file','blob',base+':components/simplego_core/include/'+n])).hexdigest() for n in names))"
```

## Lokale Toolchain und ausgeführte Tests

Die zum P4 passende Installation liegt unter `D:\SimpleGo\esp-idf\v6.1.1`, die Werkzeuge unter `D:\SimpleGo\espressif`. So wurde die Umgebung in einer PowerShell aktiviert und geprüft:

```powershell
$env:PYTHONUTF8 = '1'
$env:IDF_TOOLS_PATH = 'D:\SimpleGo\espressif'
. 'D:\SimpleGo\esp-idf\v6.1.1\export.ps1'
idf.py --version
riscv32-esp-elf-gcc --version
```

| Prüfung | Ergebnis |
|---|---|
| ESP-IDF | Git-Tag und `idf.py --version` ergeben `v6.1.1`. Bei der Aktivierung meldete die Prüfung der Python-Abhängigkeiten Erfolg. Ein Direktaufruf vor der Aktivierung scheiterte am fehlenden `ESP_IDF_VERSION`. |
| Windows-Host | MinGW-w64 GCC 13.2.0 übersetzte und linkte ein C11-Programm mit allen drei Headern unter `-Wall -Wextra -Werror`. Das Programm endete mit Exitcode 0. |
| ESP32-P4-Crosscompiler | Espressif RISC-V GCC 15.2.0 übersetzte dieselbe Quelldatei mit `-march=rv32imafcb_zicsr_zifencei_zaamo_zalrsc -mabi=ilp32f -c`. Objdump bestätigte ein 32-Bit-RISC-V-ELF-Objekt. |

Das Testprogramm prüfte zur Übersetzungszeit API-Version 1, den Entropie-Erfolgscode und die Unterscheidbarkeit von DIRECT und TOR_STRICT. Beim Hostlauf prüfte es die Initialisierung lokaler Statusstrukturen mit `SG_TRANSPORT_STATE_OFF` und `SG_TIME_UNSET`. Es rief keine Core-Funktionen auf. Die Build-Artefakte lagen in einem temporären Verzeichnis.

## Foundation und ausstehende Tests

Dem Auftrag lag kein Foundation-Paket bei. Am Basiscommit fehlt `components/simplego_tor/`. Der Branch enthält bislang nur diesen Statusbericht als Ergänzung zur Basis. Eine Registrierung oder Produktaktivierung des Stubs ist nicht erfolgt.

Mit einem vorliegenden Paket kann SG-TOR-002 auf dem Host die Stream-Callbacks prüfen. Für den Stub muss ein gültiger Öffnungsversuch fehlschlagen, ohne einen nutzbaren Stream zu liefern. Der Status darf nie `READY` melden. Ein Hosttest mit überwachten Netzwerkaufrufen kann zusätzlich ausschließen, dass der Stub Namensauflösung oder Verbindungsaufbau versucht. Die Prüfung des ausbleibenden DIRECT-Fallbacks im Messenger erfordert die Core-Implementierung.

Firmware-Build, Hardwarelauf, Ressourcenmessung und Sicherheitsaudit stehen aus. Das wolfSSL-Submodul ist im neuen Worktree noch nicht initialisiert. Für SG-TOR-004 sind vergleichbare Firmware-Builds mit und ohne Komponente sowie Messungen des minimal freien internen SRAM und des PSRAM-Verbrauchs unter gleicher Last vorgesehen. Speicherwerte des Header-Tests eignen sich dafür nicht.
