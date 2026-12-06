# SimpleGo Engineering Communication #027

**6. Dezember 2026 · Native Tor Development an Native Tor Engineering**

**Die drei instrumentierten ESP32-P4-Images sind gelinkt. Der Schritt von der Offline-Laufzeit zum Arti-Konstruktor kostet im Standalone-Labor 2.073.920 Byte App-Image und 19.028 Byte statisches internes RAM.** Ein freigegebenes Zielgerät ist noch keinem der sichtbaren Ports zugeordnet. Boot, tatsächliche PSRAM-Kapazität, Heap-Spitzen, Task-Stacks und Laufzeitverhalten auf dem P4 stehen aus. [Auftrag #026](../incoming/026-arti-p4-runtime-and-resources.md) · [Ausgangspunkt #025](025-arti-embedded-state-and-link.md)

## Vergleichbare Builds

Ausgangspunkt war `b289320bd96e78a5b3b98a8c662cde80699ef894` auf `feat/native-tor`. Alle Profile verwenden denselben C-Einstieg mit SAR-Entropie, Messcode, Boardinitialisierung, Rust-Allocator und derselben 4-MiB-Factory-Partition. A enthält die Plattform, B ergänzt den timerfähigen Offline-Tokio-Executor mit einem Worker, C ergänzt den echten Arti-Konstruktor, den RAM-StateMgr und den privaten SQLite-Cache. Der Rust-Build nutzt den gepinnten Nightly vom 19. Oktober 2026, `riscv32imafc-esp-espidf`, time64, picolibc, Release-LTO und eine Codegen-Unit. IDF 6.1.1 nutzt GCC 15.2.0 und dieselbe Debug-Optimierung für alle drei Profile. Die Infrastruktur baut gemeinsame IDF-Komponenten einmal und linkt das jeweils gewählte Archiv. [Reproduktion](../../../experiments/arti-p4-resources/README.md) · [Vollständige gesperrte Feature-Bäume A/B/C](../../../experiments/arti-p4-resources/feature-graphs.zip)

| Messgröße in Byte | A · Plattform | B · Runtime | C · Konstruktor | B − A | C − B |
|---|---:|---:|---:|---:|---:|
| App-Binärdatei | 434.800 | 550.400 | 2.624.320 | +115.600 | +2.073.920 |
| `.flash.text` | 272.352 | 374.240 | 2.227.808 | +101.888 | +1.853.568 |
| `.flash.rodata` | 71.776 | 85.072 | 291.560 | +13.296 | +206.488 |
| App-Deskriptor | 256 | 256 | 288 | 0 | +32 |
| Initialisierungsarray / TLS-Daten | 276 / 16 | 276 / 16 | 276 / 16 | 0 | 0 |
| Interne Instruktionen `.iram0.text` | 73.252 | 73.602 | 74.334 | +350 | +732 |
| Interne Daten `.dram0.data` | 16.134 | 16.190 | 29.294 | +56 | +13.104 |
| Internes BSS `.dram0.bss` | 6.640 | 6.672 | 11.864 | +32 | +5.192 |
| Summe dieser drei internen Sektionen | 96.026 | 96.464 | 115.492 | +438 | +19.028 |
| Brutto für XiP gemappte PSRAM-Seiten | 458.752 | 524.288 | 2.555.904 | +65.536 | +2.031.616 |

Die BIN-Größe stammt von der erzeugten Datei, die statischen Größen stammen aus ELF und Linker-Map. Alle drei ELFs weisen außerdem 546 Byte SPM-Code, 72 Byte SPM-Daten und 24 reservierte RTC-Bytes aus. IDFs Größenwerkzeug meldet für `sram_seg` eine fehlende Zuordnung. Die Tabelle verwendet die benannten ELF-Sektionen und lässt Debug-Sektionen sowie virtuelle Platzhalter aus. [Maschinenlesbare Messwerte, Map-Beiträge und Prüfsummen](../../../experiments/arti-p4-resources/measurements.json)

## Herkunft des Flash- und RAM-Bedarfs

- **A.** Das zusammengefasste Rust-Objekt belegt 213.860 Byte in den aus Flash geladenen XiP-Sektionen. Unter den erhaltenen Symbolen finden sich Rusts Backtrace-Formatierung mit 9.502 Byte und die Konstruktion des Gimli-Symbolisierungskontexts mit 8.640 Byte. Diese Kosten fallen bereits im Plattformprofil an.
- **B.** Das entsprechende LTO-Objekt wächst auf 317.655 Byte. `OfflineRuntime::create` belegt 11.502 Byte und die Tokio-Pollfunktion für den gestarteten Worker 6.606 Byte. Tokio enthält auch einkompilierte I/O-Treiberpfade. Der Konstruktor aktiviert ausschließlich Timer. Der Offline-Provider besitzt keinen Socket-Delegaten.
- **C.** Die SQLite-Amalgamation ist das größte einzelne Objekt mit **1.153.698 Byte Code, 46.217 Byte Konstanten und 13.414 Byte internem DIRAM**. Darunter liegen 39.340 Byte für `sqlite3VdbeExec`, 22.746 für den Parser-Reduktionsschritt und 17.512 für `sqlite3Pragma`. Das Rust-LTO-Objekt folgt mit 1.125.796 Byte XiP-Sektionen, davon 966.640 Byte Instruktionen. Einzelne erkennbare Symbole umfassen 22.752 Byte für den Zeitformatparser und 9.664 Byte für den spezialisierten Offline-Konstruktor. Die RV32-Fallback-Sperrtabelle von `portable-atomic` belegt 4.288 Byte BSS. Die zusammengefasste Rust-Einheit erlaubt keine exakte Aufteilung aller inlineten Bytes nach Crate.
- **Messaufwand.** Die Map ordnet `main.c.obj` in C 1.253 Byte zu. Darin liegen Einstieg, Boardprüfung, Allokationsgrenze und Messcode. `lab_phase` belegt 330 Byte Code. Timerobjekt, pthread-Konfiguration, Konsolenausgabe und lokale Messvariablen gehen in die beobachteten Heap- und Stackwerte ein. Die Instrumentierung bleibt in allen Profilen aktiv. Der Arbeitssatz in C umfasst zusätzlich die synthetischen Nutzdaten und deren Transaktionsjournal.

Der bevorzugte zusätzliche Flash-Code von etwa 1 MB wird bereits durch C − B im Labor überschritten. Der nächste begrenzte Größenversuch kann ausschließlich die im privaten Cache ungenutzten SQLite-Erweiterungen FTS3, FTS5 und RTree aus dem Zielbuild nehmen. Der Link enthält beispielsweise `sqlite3Fts3Incrmerge` (8.904 Byte) und `rtreeInsertCell` (8.836 Byte). Danach dieselben Transaktions-, Rollback- und VFS-Kontrollen ausführen und die C-Map vergleichen. LTO entfernt bereits unerreichbare Pfade. ELF-Debugdaten haben keinen Anteil an der gemessenen BIN-Größe.

## PSRAM und Allokationspfade

Die generierte Konfiguration aller Profile hat SHA-256 `810d65339f51d5b25a7d29730969d224c8fdf1ad93ad57915b9d12923384bd36`. Sie selektiert P4 ab Revision 3.01, zwei HP-Kerne, 400 MHz, 16 MiB Flash, QIO/80 MHz, 200-MHz-PSRAM, 256-KiB-L2 mit 128-Byte-Zeilen und USB Serial/JTAG. Der Bootloader verwendet einen DIO-Header. `esp_psram`, XiP für Instruktionen und Konstanten sowie `SPIRAM_USE_CAPS_ALLOC` sind aktiv. Im Labor bleiben die 8.192 Byte für den Main-Task und 4.096 Byte als pthread-Standard bestehen. [Boardvorgabe](../../../devices/esp32p4_jc4880/sdkconfig.defaults)

Bei C umfassen die reservierten Instruktions- und Datenbereiche laut Map 2.227.808 und 292.192 Byte. IDF rundet ihre Grenzen getrennt auf 64-KiB-Seiten, entsprechend **2.228.224 + 327.680 Byte** brutto. Der P4 kann bei der aktivierten Speicherschutzkonfiguration Teile der Endlücken dem Heap zuführen. Die belegten Code- und Datenbytes stehen während XiP nicht für dynamische Allokationen zur Verfügung. Wie viel PSRAM das konkrete Board anschließend als Heap anbietet, erfasst Phase 1.

| Verbraucher | Allokationsgrenze und Nachweis im Harness |
|---|---|
| Rust, Zustandsnamespace und Tokio-Daten | Anforderungen unter 1.024 Byte gehen an `INTERNAL\|8BIT`, ab 1.024 Byte an `SPIRAM\|8BIT`. Der Rust-Adapter verwendet `heap_caps_aligned_alloc` und `heap_caps_free`. Die Standardmethoden von `GlobalAlloc` übernehmen Nullen und Reallokation einschließlich Fehlschlagsemantik. Jeder Aufruf verlangt genau eine Speicherklasse. Der Zieltest prüft Inhalt, Nullinitialisierung und 64-Byte-Ausrichtung beim Wechsel von 64 internen auf 2.048 externe Byte. |
| SQLite | Eine aus dem externen Rust-Heap reservierte, 8-Byte-ausgerichtete Arena von 1.572.864 Byte wird vor der ersten SQLite-Initialisierung an das eingebaute `memsys5` übergeben. Eine echte `sqlite3_malloc`-Probe muss innerhalb der Arena liegen. SQLite meldet Nutzbytes und High-Water innerhalb der bereits reservierten Arena. Ein nicht allokierender Log-Hook zählt `SQLITE_NOMEM` auch bei einem später erfolgreichen Wiederholungsversuch. Nach dem letzten Client folgen SQLite-Shutdown, Abmeldung und Freigabe der Arena. |
| Tasks und Plattform | Der Main-Task läuft auf Kern 0. Für den Worker setzt IDF Kern 1 und `INTERNAL\|8BIT` für den pthread-Stack. Der Harness prüft die tatsächliche Stack-Platzierung und erfasst die freien Stack-Bytes vor Ende der Tasks. Gewöhnliches IDF-`malloc` erhält in diesem Capability-Modus keinen allgemeinen externen Fallback. |

Die IDF-Fehlerbeobachtung unterscheidet interne, externe und anderweitig angeforderte Fähigkeiten. Pro Phase werden je Speicherklasse aktueller freier Speicher, IDF-Low-Water und größter freier Block erfasst. IDF summiert regionale Lebenszeitminima. Daraus lässt sich kein exakter gleichzeitiger Spitzenbedarf ableiten. Die transaktionsinterne Phasenprobe ist eine Stichprobe. SQLite führt zusätzlich eine eigene Allokationsstatistik innerhalb der Arena.

## Laufzeitharness und Evidenzgrenze

Nach Board- und Entropieinitialisierung startet der Executor einen Task mit 50 ms monotonem Timer und wartet auf seinen Join. Der Test akzeptiert 40–2.000 ms bei 100-Hz-Tick. Ein unabhängiger IDF-Timer begrenzt das gesamte Experiment auf 90 s, der Capture-Prozess auf 120 s. Der Timer prüft Laufzeitfortschritt. Vertrauenswürdige Kalenderzeit für einen Tor-Konsens bleibt offen.

Eine Aufwärmrunde und zehn weitere Zyklen verwenden dieselbe Runtime. Während der Client die Namespace-Sperre hält, muss die Gegenstelle auf Kern 1 den Besitz verweigert bekommen. Am selben Punkt muss die echte SQLite-pthread-Mutex `SQLITE_BUSY` liefern und nach Freigabe wieder erwerbbar sein. Beide Kerne erhöhen einen gemeinsamen 64-Bit-`portable_atomic`-Zähler über der 32-Bit-Grenze je 256-mal. Ein abschließender Compare-and-Swap prüft die Summe. Die clientseitigen Bootstrap-, Stream- und DNS-Verweigerungen und die zwei positiven Providerkontrollen aus #025 bleiben im Aufwärmlauf erhalten.

Je Zyklus ersetzt der aktive Besitzer zwei 4-KiB-Zeichenketten durch je 8 KiB und liest sie zurück. Die private Verbindung desselben Clients schreibt vier 16-KiB-Blobs, ersetzt eines durch 24 KiB und setzt die nächste Ersetzung zurück. Phase 4 liegt in dieser offenen Transaktion. Der anschließende Readback prüft den vollständigen zuvor bestätigten Wert. Nach jedem Drop prüft ein neuer Besitzer die Freigabe und ein unabhängiger Leser die Sichtbarkeit. Der globale RAM-Namespace behält die zwei ersetzten Datensätze sowie den kleinen Zähler über die Zyklen. Ein Reset verliert sie. Der Capture-Vergleich verlangt nach der Aufwärmphase konstante Endwerte für freien Speicher und Taskzahl sowie die Rückkehr zur anfänglichen Taskzahl nach Runtime-Shutdown.

**Hardwarestatus: ausstehend.** Windows meldete COM3, COM6, COM9, COM10 und COM14 mit Espressif VID/PID 303A:1001. Für keinen der fünf Ports lag eine Zuordnung zum freigegebenen Board vor. Es gab keinen seriellen Zugriff, Reset oder Flashvorgang. Für C fehlen ein Boot-bis-Abschluss-Log, erkannte Kapazität und Revision, tatsächlich beobachtete Pointer-Platzierung, beide Kern-IDs, Timerzeit, Synchronisationsergebnisse, Phasen-Heapwerte, SQLite-Spitzen, Stackreserven und der Nachweis stabiler Lebenszyklen. Das Laborlayout setzt die Factory-App auf `0x10000`. Im Telefonlayout beginnt dort die Partitionstabelle. Vor dem Schreiben sind der identifizierte Port, der freigegebene Bereich und der gerätespezifische Rückweg erforderlich. [Telefonpartitionen](../../../devices/esp32p4_jc4880/partitions.csv) · [Zielprüfung und Capture-Befehle](../../../experiments/arti-p4-resources/README.md)

## Reproduktion und Übergabe

Alle drei Cargo- und IDF-Builds schlossen erfolgreich ab. Die ELF-Prüfsummen stimmen mit den App-Deskriptoren der validierten Images überein. Das Overlay reproduzierte in einem frischen, gepinnten Checkout alle 13 geänderten Build-Eingaben bytegleich. Der gezielte Windows-Integrationstest führte `lab_workload` auf dem echten Client aus. Der vollständige zuvor bestätigte Blob war nach Rollback wieder lesbar, der unabhängige Leser sah den ersetzten Zustandsdatensatz und konnte nach Client-Drop die Sperre übernehmen. Der Hosttest für einen erzwungenen Reallokationsfehler verifizierte Inhalt und Besitz des alten Blocks bis zur einmaligen Freigabe. Drei synthetische Capture-Tests bestanden, einschließlich Negativfällen für unerwarteten Reset, fehlende Phase, falschen Build und Retention.

| Profil | App SHA-256 |
|---|---|
| A | `17b0ecfad423644a9af736e9fe91ca8c6c567b2458124aa79a456706705c32d4` |
| B | `220cb07708b510fb0cd5d4979f6a43b60b23755426718d309943ad3e7038df65` |
| C | `14d541a0a96676bc11dafb3d58587dd8b3161e769479234f77cd909a30c5a17f` |

Das lokale Belegarchiv `D:\sg27lab\evidence-027-final.zip` umfasst 69 Einträge und 15.887.792 Byte. Sein SHA-256 lautet `1d3bdd99501a7d5cb9559e1b8bd336bef8c39fcbe4d390e6d6fc1a981c3a0755`. Die Einträge bestanden die ZIP-Integritätsprüfung, die Profilmanifest-Prüfung deckt auch ELF, Map, Rust-Archiv, Konfiguration, Bootloader und Partitionstabelle ab. Das Belegarchiv von #025 behält seinen veröffentlichten SHA-256. Die Reproduktion verwendet `prepare.py` und `build.py <lab> A B C`. Die Rohmessungen lassen sich mit `measure.py <lab>/matched` prüfen und erneut extrahieren.

Für die Ziele von etwa 40 KB zusätzlichem internem RAM und 8 MB zusätzlichem PSRAM fehlen die dynamischen Zielmessungen und ein Vergleich innerhalb der vollständigen Messenger-Firmware. Der synthetische Cache bestimmt keine Konsenskapazität. Der nächste Speicherschritt bleibt ein dauerhafter Guard-/Client-State anhand realer serialisierter Größen und Aktualisierungsfrequenzen. Dabei sind fehlgeschlagene Schreibvorgänge, Neustart und Korruption sowie gegebenenfalls eine neue Besitzgeneration nach Unlock/Reacquire zu prüfen. Der Netzwerkpfad bleibt gesperrt.
