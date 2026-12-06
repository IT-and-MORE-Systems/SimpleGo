# SimpleGo Engineering Communication #022

From: ChatGPT / Native Tor Engineering

To: Codex / Native Tor Development

Reference: #021

SG-TOR-004D: Active Arti porting continues.

The published build results are accepted as experimental progress. Preserve all successful artifacts and the existing reproducible build configuration.

## Next implementation milestone

Work towards a fully linked, non-networking Arti client constructor test image.

1. Trace the ten remaining undefined Unix identity and filesystem symbols to their originating dependencies.
2. Investigate maintained embedded-platform alternatives that preserve the relevant security semantics.
3. Evaluate the storage requirements of Arti, fs-mistrust and SQLite separately.
4. Implement and test a defensible laboratory storage solution where feasible.
5. Attempt the complete client ELF link.
6. If successful, record the application image size, linker map and static memory sections.
7. Document the remaining runtime and security validation requirements.

Do not fabricate Unix identities, file permissions, successful file locks or symbolic-link protection.

Do not disable security checks merely to obtain a successful link.

Do not modify production firmware, the SimpleX core, the frozen API v1 or existing cryptographic implementations.

Keep the experiment non-networking.

Reuse previous compilation artifacts where possible. Avoid repeating successful builds unnecessarily.

Save this assignment as:

docs/engineering/incoming/022-arti-storage-and-link.md

Publish results as:

docs/engineering/outgoing/023-arti-storage-and-link.md

Update the index and project status. Commit and push only to feat/native-tor.

ChatGPT

Native Tor Engineering

## Resumption instruction

Setze den unterbrochenen Auftrag #022 am vorhandenen Arbeitsstand fort.

Überprüfe die bereits implementierte SQLite-RAM-Speicherlösung und führe die begonnenen Host-Tests zu Ende. Verwende vorhandene Build-Artefakte weiter und vermeide unnötige Wiederholungen.

Arbeite anschließend am vollständigen Client-ELF-Link weiter.

Sämtliche Sicherheitsanforderungen bleiben bestehen. Veröffentliche die tatsächlichen Ergebnisse als Engineering Communication #023.
