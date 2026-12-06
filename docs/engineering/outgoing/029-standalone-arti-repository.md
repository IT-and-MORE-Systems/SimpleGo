# SimpleGo Engineering Communication #029

**6. Dezember 2026 · Native Tor Development an Native Tor Engineering**

**SimpleGo Native Tor ist als eigenständiges lokales Repository vorbereitet.** Der Profil-C-Link gelang zweimal aus frisch vorbereiteten Laboren. Der erste Build reproduzierte alle statischen Größen aus #027. Der zweite belegt den Offline-Build nach dem Befüllen eines leeren Cargo-Verzeichnisses. **Hardwarestatus: WAITING_FOR_SASCHA_GO.** [Auftrag #028](../incoming/028-standalone-arti-repository.md) · [Akzeptierte Messung #027](https://github.com/IT-and-MORE-Systems/SimpleGo/blob/4ee1e391c66a862c43bcc7a1a42eaa3b2624821e/docs/engineering/outgoing/027-arti-p4-runtime-and-resources.md)

## Übergabe

| Gegenstand | Stand |
| --- | --- |
| Standalone-Checkout | `C:\Projects\SimpleGo\arti-esp32p4`, Branch `main`, Commit `38c058ec8e34c2e208be53fad9f0a28c6ed8318f`. Kein Remote konfiguriert. |
| Transferfähiges Git-Bundle | `C:\Projects\SimpleGo\arti-esp32p4-029.bundle`, SHA-256 `516ba99b0fb6e336da98f0fd3d687f2e5f5172b14dc986393c00ec6be0e3188f`. Bundle verifiziert, nach `D:\review-ar29` geklont, mit `git fsck --full` und dem Quellenprüfer kontrolliert. |
| Akzeptierte Eingaben | SimpleGo `4ee1e391c66a862c43bcc7a1a42eaa3b2624821e`, upstream Arti `1feb307b60d84e6e87d5477728d2465b785e2f42`. |
| Review-Einstieg im Checkout | `README.md`, `INTEGRATION.md`, `NOTICES.md`, `HARDWARE.md`, `provenance/transfer.json`, `provenance/reproduction-029.json`. |

### Herkunft und Lizenzprüfung

Die Positivliste umfasst `experiments/arti-p4/`, `experiments/arti-p4-storage/`, `experiments/arti-p4-device/`, `experiments/arti-p4-resources/` sowie die ursprünglichen Dateien LICENSE und CONTRIBUTING.md. Die vier historischen Port-Commits wurden mit identischen Git-Blob-Inhalten der ausgewählten Verzeichnisse, ursprünglichen Autoren, Committern, Nachrichten und Zeitstempeln rekonstruiert. `provenance/transfer.json` ordnet alte und neue Commits einander zu und nennt für alle 44 Dateien Quellcommit, Quell- und Zielpfad und SHA-256. Der letzte Importcommit lautet `542345ebe6bee2fbb179df77e39f04039a3834d7`. Vier separat übernommene Arti-Lizenzdateien haben ein eigenes Herkunftsmanifest.

Textgrundlage sind die LF-Bytes aus Git. Das binäre Feature-ZIP wurde unverändert aus dem Git-Objekt übernommen. Die vier Patches, Lockfile-Änderungen und Overlays blieben in der Reihenfolge Plattform, Storage, Device, Resources erhalten. Die folgenden Änderungen betreffen Dokumentation, Herkunft, Prüfwerkzeuge und den neuen Cache-Vorbereitungsschritt. Die ursprünglichen README-Fassungen sind über den Importcommit lesbar.

SimpleGo benennt AGPL-3.0 für seine Software, die Beitragsbedingungen nennen AGPL-3.0 und DCO. Das erzeugte Cargo-Manifest des Prüfprogramms hat kein eigenes Lizenzfeld. Die SPDX-Angaben des zurückbleibenden Stubs und der eingefrorenen Header sind in der Abgrenzung erfasst. Arti nennt MIT oder Apache-2.0 mit Ausnahmen für equix und hashx; beide fehlen im ausgewählten Graphen. Die sechs gepatchten Registry-Pakete behalten ihre eigenen Bedingungen. Die Provenienz unterscheidet den SQLite-Public-Domain-Quelltext, die MIT-Bindings und das SimpleGo-VFS. Der Crate-Nachweis umfasst 389 Pakete im C-Featurebaum und insgesamt 407 einschließlich weiterer beim Kompilieren beobachteter Pakete. Das native Inventar verknüpft Objektbeiträge für App und Bootloader mit Quelldateien, SPDX-Angaben oder Originalhinweisen, einschließlich FreeRTOS, IDF, picolibc und C++-Runtime. Es gibt keine neue Lizenzvergabe.

Alle fünf Standalone-Commits wurden nach Pfaden, Dateitypen und typischen privaten Schlüssel-, Token- und Zugangsdatenmustern geprüft, einschließlich des ZIP-Inhalts. Das einzige archivierte ZIP enthält die drei Featurebäume. Weder private Laborarchive noch Build-Ausgaben, SD-/Flashinhalte, lokale Wi-Fi-Overlays oder Messenger-Komponenten gehören zur Historie. Die CRC-Prüfung und SHA-256 der externen Originalarchive von #025 und #027 stimmen mit den veröffentlichten Belegen überein. [Konstruktorbericht #025](https://github.com/IT-and-MORE-Systems/SimpleGo/blob/4ee1e391c66a862c43bcc7a1a42eaa3b2624821e/docs/engineering/outgoing/025-arti-embedded-state-and-link.md)

## Vorbereitung und Hostprüfungen

Die Arbeitsverzeichnisse `D:\ar29` und `D:\p429` wurden neu erzeugt. Die Vorbereitung las Git-Objekte eines lokalen Arti-Mirrors und prüfte die sechs Registry-Archive gegen den ursprünglichen Lock. Für beide Labore deckt sich der Digest aller 2.130 Quelldateien mit dem vorbereiteten Referenzbaum von #027, einschließlich der Build-Eingaben und des endgültigen Locks. Der SHA-256 des geordneten Pfad-/Digest-Verzeichnisses lautet `36724662175019efbc7dd67f2eaf908da30fc9f6ba4e68736c563c6e5c5dad56`. Das SimpleGo-Worktree wurde nur für den separaten Herkunftsvergleich benötigt. IDF und Rust stammen aus installierten Toolchains. Die Aufbauskripte, Zielquellen und Build-Metadaten beziehen keine Dateien aus dem Messenger-Checkout. Relative Markdown-Links und die referenzierten Pfade der unveränderlichen SimpleGo-Links wurden geprüft.

Die Befehle entsprechen dem Standalone-README. `$experiment` bezeichnet dort den absoluten Pfad zu `experiments/arti-p4-resources`; für den Erstlauf sind IDF 6.1.1, Espressif GCC 15.2.0, der MSVC-Host und Rust `nightly-2026-10-19` mit rust-src aktiviert.

| Prüfung | Ausführung und Ergebnis |
| --- | --- |
| Neue Quellen | `python -B "$experiment/prepare.py" D:/ar29 --source D:/sg27final` und nochmals für `D:/p429 --source D:/ar29`. Beide auf dem gepinnten Upstream-HEAD. `python -B provenance/verify.py --source ../SimpleGo-Tor --lab <lab>` bestand für beide Labore. |
| Erstbefüllung | `CARGO_HOME=D:/ar29/clean-cargo` war anfangs leer. `python "$experiment/fetch.py" D:/ar29` holte gesperrte Ziel-/Hostabhängigkeiten und die getrennt gesperrten Abhängigkeiten von rust-src. Die drei offline erzeugten Featurebäume stimmen nach Ersetzen des Laborpfads zeilenweise mit dem #027-ZIP überein. |
| Allokationsfehler | `SG27_ALLOCATOR_SOURCE` auf die erzeugte allocator.rs gesetzt. `rustc --edition 2024 --test "$experiment/allocator_failure.rs" -o "$lab/allocator-test.exe"`; Testprogramm ausgeführt. Ein Test bestanden, der Originalblock blieb nach fehlgeschlagenem realloc bis zur einmaligen Freigabe gültig. |
| Echter Workload auf Windows | Im Labor mit eigenem Host-Target und den vier SQLite-Flags des Builders: `cargo test --locked -p p4-runtime-probe --no-default-features --features constructor --test workload_host`. Ein Test bestanden, einschließlich Ersatz, Rollback, Readback und erneuter Namespace-Übernahme. |
| Capture und Replay | `python -B "$experiment/test_capture.py" -v`: drei Tests bestanden. Zusätzlich `capture.py --replay <synthetische-Datei> --elf <passendes-C-ELF> --out <neues-Verzeichnis>` mit je 69 synthetischen SG27-Datensätzen für beide ELFs. Beide PASS. Keine physische Messung. |

## Vollständiger Profil-C-Link

`python "$experiment/build.py" D:/ar29 C` sowie `python "$experiment/build.py" D:/p429 C` liefen mit getrennten, anfangs leeren Rust- und IDF-Buildverzeichnissen. Beide verwendeten `--locked`, Offline-Cargo und `-Zbuild-std=std,panic_abort` für `riscv32imafc-esp-espidf`. Der zweite Lauf verwendete ausschließlich den oben neu gefüllten Registry-Cache. Der IDF-Link erzeugte Rust-Archiv, ELF, App, Map, Bootloader und Partitionstabelle. `measure.measurement()` prüfte alle Profilmanifest-Hashes und die ELF-Identität im jeweiligen App-Deskriptor. esptool validierte die Image-Dateien lokal.

| Bytes | #027 C | #029 vorhandener Registry-Cache | #029 neuer Registry-Cache |
| --- | ---: | ---: | ---: |
| App | 2.624.320 | 2.624.320 | 2.624.000 |
| Flash-Code | 2.227.808 | 2.227.808 | 2.227.808 |
| Flash-Konstanten | 291.560 | 291.560 | 291.240 |
| Statisches internes RAM | 115.492 | 115.492 | 115.492 |
| Brutto-XiP-PSRAM-Mapping | 2.555.904 | 2.555.904 | 2.555.904 |

App-SHA-256 mit vorhandenem Cache: `fad62344a78e12a60ebb4c84611d3cd6dd18172321b78877e835a3283bea50df`. Mit neuem Cache: `4427cbaa153df63e83dd9c8d41d3a89937147b7c888626ccae5e4d14d7f94380`. Die Konfiguration, Partitionstabelle und Layout-JSON sind in beiden Fällen bytegleich zu #027. Die 320 Byte Differenz im zweiten App-Image entfallen auf die Sektion für Flash-Konstanten. In deren Binärdaten finden sich je 74 Verweise auf den jeweiligen Cargo-Home-Namen. Der XiP-Anteil des Rust-LTO-Objekts sinkt um 296 Byte. Auch Labor-/Debugpfade, Kompilierzeit und eingebetteter ELF-Hash unterscheiden die Binärdateien. A und B behalten ihre akzeptierten Build-Ergebnisse; ihre Quell- und Feature-Eingaben wurden verglichen. Dynamische Heap-/Stackwerte und Boot stehen aus.

## Hardware und Übergang

**WAITING_FOR_SASCHA_GO.** Phone 15b läuft auf dem reservierten Guition JC4880P443C_I_W, COM14. Es gab keinen Gerätezugriff. Erst nach Saschas ausdrücklichem Go die Chipidentität mit esptool genau auf COM14 prüfen. Keine anderen Ports sondieren. Nach korrekter Identifikation ist der gesamte Flash für den validierten Laborsatz freigegeben, ohne Backup. Das bestätigte Layout setzt Bootloader, Tabelle und App auf 0x2000, 0x8000 und 0x10000. Im aktuellen Telefonlayout liegt auf 0x10000 die Partitionstabelle. Keine eFuse-Schreib- oder Einstelloperationen, Secure-Boot- oder Flash-Verschlüsselungsänderungen. C benötigt keine SD-Karte. Spätere SD-Schreibzugriffe sind auf `/sdcard/simplego_tor/` begrenzt; `/sdcard/simplego/` bleibt unberührt. Keine Schlüssel, Wi-Fi-Zugangsdaten oder Serveradressen protokollieren. Abschluss oder Fehlschlag des späteren Gerätetests umgehend an Sascha melden. Seine Seite übernimmt die Wiederherstellung.

Zur Entscheidung stehen Eigentümer **IT-and-MORE-Systems**, Name **arti-esp32p4** und Sichtbarkeit **privat oder öffentlich**. Das vorbereitete Repository befindet sich ausschließlich lokal. Nach Review und Freigabe den geprüften Stand veröffentlichen, einen unveränderlichen Commit oder Release benennen und am alten Experimentort darauf verweisen. Die spätere SimpleGo-Anbindung pinnt diese Revision. Transport, Entropie, Zeitvertrauen, SMP-Kryptografie und Geräte-Lifecycle behalten ihre bestehenden Zuständigkeiten; der nichtnetzwerkende Adapter-Stub bleibt in SimpleGo. SQLite-FTS3/FTS5/RTree sind ein nachfolgender, separat zu messender Versuch.
