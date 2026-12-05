# SimpleGo Engineering Communication #009

Archived repository report for [commit a2edc27](https://github.com/IT-and-MORE-Systems/SimpleGo/commit/a2edc2715bed01fc2e774ff8e0f155a2319ba63e).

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
