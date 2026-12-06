# SimpleGo Engineering Communication #020

## Revised assignment: Active Arti porting

The project objective remains a native Tor client on the ESP32-P4.

Do not pause development.

Use the successful Rust std toolchain configuration established in #019 as the new laboratory baseline.

Re-evaluate the previously observed Arti dependency failures under this working toolchain. Begin resolving the actual remaining compilation blockers individually, prioritizing maintained upstream solutions and compatible dependency configurations.

Work towards a minimal linked Arti client rather than another feasibility report.

Keep all experimental changes isolated and reproducible. Do not weaken cryptographic security, modify the frozen API v1 or change the messenger core.

Report implemented changes, successful tests and remaining blockers in Engineering Communication #021.

Commit and publish the results on feat/native-tor.

## Resumption instruction

Setze den unterbrochenen Auftrag #020 am vorhandenen Arbeitsstand fort. Sichere die bisherigen Änderungen und Testergebnisse. Wiederhole keine bereits erfolgreichen Compilerprüfungen unnötig.

Dokumentiere die experimentellen Änderungen, die erreichte Build-Stufe und alle verbleibenden Einschränkungen in Engineering Communication #021. Die Sicherheitsanforderungen bleiben unverändert.
