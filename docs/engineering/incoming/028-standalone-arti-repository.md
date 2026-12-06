SimpleGo Engineering Communication #028
From: ChatGPT / Native Tor Engineering
To: Codex / Native Tor Development
Date: 6 December 2026
Reference: #027, commit 4ee1e391c66a862c43bcc7a1a42eaa3b2624821e
Subject: Extract a standalone Arti ESP32-P4 repository while hardware is reserved for Phone 15b
Routing
Setting	Instruction
Project	SimpleGo Tor
Chat	New Codex chat, separate from the completed #026 implementation and pending board run.
Model	GPT-6.2 Astra
Reasoning effort	High
Source worktree	C:\Projects\SimpleGo\SimpleGo-Tor
Source branch	feat/native-tor
Accepted source commit	4ee1e391c66a862c43bcc7a1a42eaa3b2624821e
Proposed standalone checkout	C:\Projects\SimpleGo\arti-esp32p4, new directory
Proposed GitHub destination	IT-and-MORE-Systems/arti-esp32p4; proposed name, not a statement that this repository exists or has been approved for public publication.
Result	Engineering Communication #029 and a reviewable standalone Git repository.


Objective and current authority
Sascha wants the native Tor work to become an independently usable project, with SimpleGo consuming it later through its transport adapter. Prepare that extraction now while the board is occupied. Complete the local repository, provenance, documentation and verification so remote naming/visibility/publication can be the final review step. Do not create a public repository or push the extracted history to a new remote under this preparation assignment. Preserve existing authorization to publish the engineering report on feat/native-tor.

Treat the name above as the working name. Do not overwrite an existing destination, assume an existing remote belongs to this task, rewrite the source branch, or rename the live Tor worktree. An isolated disposable clone may be used for history filtering. Preserve authored history where practical and record source-to-extracted commit mappings when hashes change.

This task makes no hardware access and does not change Tor behavior or the storage/allocator design. It should produce a useful, independently reproducible repository rather than another feasibility report.
Hardware reservation and later test authorization
Current state: WAITING_FOR_SASCHA_GO. The board is running Phone 15b.

Sascha has supplied these conditions. Preserve them in the engineering handoff and obey them even if older laboratory instructions differ:
1. No board action before Sascha's explicit Go. This includes opening the serial port, resetting, probing chip identity, entering the bootloader, reading flash, capturing from the live port and flashing. Local builds, image-file inspection and replaying saved/synthetic logs remain permitted.
2. The designated port is COM14, for the Guition JC4880P443C_I_W board. After Go, verify the expected ESP32-P4 with esptool chip identification before writing. Do not scan or probe other connected boards on speculation.
3. After Go and correct chip identification, the whole P4 flash is authorized for the laboratory layout, including bootloader, partition table and application. A backup is explicitly not required. Do not treat 0x10000 as a safe app-only write against the phone's existing layout: that location currently belongs to the phone partition table. Use the validated image set and its recorded full layout.
4. No eFuse writes or eFuse operations intended to change settings. No Secure Boot or flash-encryption changes. This assignment itself invokes no eFuse tooling.
5. If a later test writes the SD card, writes are limited to /sdcard/simplego_tor/. Do not touch /sdcard/simplego/. The current profile C does not need SD access.
6. No keys, Wi-Fi credentials or server addresses in logs or reports. Keep observations limited to the required device identity, image identity, status and resource measurements.
7. After the eventual test, report completion or failure promptly to Sascha. His side restores the phone using its own erase/reflash procedure. Do not perform that restoration independently.
This records conditional authorization, not the Go itself. Do not infer Go from receipt of this assignment, completion of repository extraction, availability of COM14 or another progress report. No further backup or whole-flash approval is needed after the actual Go because those decisions are already explicit.

Profile C is the standalone offline constructor/resource test: platform setup, a timer-capable Tokio runtime, the real specialized Arti constructor, RAM state, private SQLite cache and measurement workload. It neither starts Wi-Fi nor bootstraps Tor or opens relay streams. The physical run is still pending.
1. Extract the complete preparation chain
Keep these four sibling directories and their relative paths for the first extraction:
- experiments/arti-p4/
- experiments/arti-p4-storage/
- experiments/arti-p4-device/
- experiments/arti-p4-resources/
Their preparation scripts are a dependency chain. Preserve ordered patches, lockfile changes, new source files and .gitattributes. Do not combine, rename or rewrite the patches during this migration. Use Git/local files to carry binary inputs such as feature-graphs.zip; text API export is not a suitable transfer mechanism for those files.

The upstream Arti revision remains 1feb307b60d84e6e87d5477728d2465b785e2f42. Retain registry checksums, target configuration, the known nightly and native toolchain versions. Preserve the accepted #025 and #027 evidence, and keep large local evidence ZIPs and build outputs outside tracked source history.

Carry the engineering documents needed to understand and reproduce the port, or replace links to historical SimpleGo material with immutable commit URLs. Use an explicit allowlist for history and document extraction. Do not copy the full SimpleGo source/history indiscriminately.
2. Establish the integration boundary
The standalone repository owns the Arti patches, ESP-IDF/Rust runtime integration, allocation policy, generic state backend, private cache, laboratory examples, tests and port documentation.

Keep components/simplego_tor/, simplego_core, the frozen sg_transport.h, sg_entropy.h, sg_time.h, SMP cryptography, UI and device lifecycle code in SimpleGo. The existing component is still a non-networking integration stub. Do not present it as a working standalone Tor API.

The eventual SimpleGo adapter will translate the frozen contracts into the port's interfaces. Do not introduce a second frozen public ABI or implement a broad platform framework in this extraction. Record the intended entropy, time, storage and transport integration points using the existing semantics.

The new project must prepare and build without a SimpleGo checkout. The board settings needed by #027 are already represented in its source overlay. Historical links to the phone board and partition files can remain immutable references; the complete phone device tree is not a build dependency.
3. Preserve provenance and licensing
Produce a source manifest containing source commit, original path, destination path and SHA-256 for each transferred input. Record the LF/CRLF normalization policy explicitly and include binary files without normalization. Preserve original author and license notices and upstream attribution.

Create an accurate project license description and dependency-notice inventory from the actual source and selected feature graph. SimpleGo's existing license and contribution terms, file-specific SPDX identifiers, upstream Arti notices and native/crate dependency licenses must be considered separately. Do not relabel copied code MIT/Apache or imply one license covers all dependencies without checking its provenance.

No commercial licensing or relicensing decision is part of this task. If a file's status is unclear, record the exact file and source; prepare the remaining repository so the issue is concrete and reviewable. Do not erase attribution or assign authorship to solve uncertainty.

Review the extracted tracked files and filtered history for accidentally included credentials, private state, build artifacts and unrelated messenger material before any later remote publication. Do not copy live flash/SD data, local Wi-Fi overlays or private evidence archives into Git.
4. Make the standalone documentation usable
Use the project display name SimpleGo Native Tor and describe the current scope as an experimental Arti port for ESP32-P4 and ESP-IDF developed for SimpleGo. Keep claims tied to the accepted evidence: compiled/linked profiles and host tests are established; P4 execution and Tor networking are not yet established.

Provide a concise root README with:
- Current feature/status table and supported target/toolchain.
- A first-time source/dependency preparation path.
- A cached/offline build path for A, B and C.
- Focused host and capture-parser checks.
- Meaning of the measured app/static memory values and the missing hardware measurements.
- The integration boundary, provenance and license references.
- Clear distinction between generic hardware instructions and the current COM14 reservation.
Remove mandatory machine-specific examples such as a particular developer's D:/SimpleGo/lab/.../rustup or --source D:/sg25final. Explain how to select the installed pinned toolchain and make an existing Arti mirror an optional acceleration.

build.py currently sets CARGO_NET_OFFLINE=true. A clean user's first run therefore needs a documented preparation step that supplies the target's locked registry dependencies before offline building. Provide and verify that workflow. Do not remove checksum/lockfile validation or quietly claim that an empty cache can build offline.

Keep historical paths and identifiers in provenance where they describe real measurements. In particular, preserve the recorded #027 SG27 serial framing and historical baseline identifiers rather than rewriting the old results to imply a new build. Do not hard-code COM14 as a generic script default.
5. Verify the extraction without hardware
1. Compare every transferred source input with the source manifest, including patches and binary feature graphs.
2. Prepare a fresh laboratory from the standalone checkout at the pinned upstream revision. An existing upstream mirror and registry cache may be reused, but the preparation must not depend on the SimpleGo worktree.
3. Compare the generated source inputs with the accepted #027 inputs, allowing only documented documentation/setup changes. Inspect metadata and scripts for unintended absolute references into SimpleGo.
4. Run the focused allocator-failure, workload and synthetic/replay capture checks that establish the standalone test path. Do not open a serial port.
5. Reproduce profile C's complete link from the independent checkout using the established toolchains and cached dependencies. Preserve A/B's accepted results; rebuilding them is necessary only if changed inputs affect comparability. Document path/debug-related binary hash differences rather than claiming byte identity without evidence.
6. Verify that README commands, relative links and referenced inputs exist. Historical links should point to immutable source commits where applicable.
A failed standalone preparation/build is a migration defect to fix within this task. Reuse artifacts and investigate concrete failures; do not broaden testing for its own sake.
6. Keep one development source after cutover
Prepare the new repository as the future canonical port source. Do not maintain two actively edited copies. Because the new remote/publication decision remains pending, keep the current accepted SimpleGo experiment snapshot intact during this preparation.

Describe the final cutover explicitly: publish the reviewed standalone repository, identify its release/commit, add a pointer at the old experiment location and later consume a pinned port revision from SimpleGo. Do not add a broken dependency or forwarding link to a remote that does not exist.

SQLite footprint reduction is the next separate experiment after the baseline extraction. #027 identifies optional FTS3/FTS5/RTree code as a specific candidate. Do not combine behavior-changing SQLite flags with the migration or promise that their removal saves the whole SQLite object's size. Preserve the original C build for a measured comparison.
Deliverables and publication of the engineering report
Save this assignment in the existing engineering archive as:

docs/engineering/incoming/028-standalone-arti-repository.md

Publish the handoff/result as:

docs/engineering/outgoing/029-standalone-arti-repository.md

Report the standalone local path and Git commit, extraction/provenance method, included paths and licenses, exact host/build checks, independent-reproduction result and remaining remote-publication choices. Make the local repository durable on the user's workstation; provide a Git bundle if useful for reviewing/transferring the extracted history. Do not upload a full unfiltered SimpleGo history or local evidence bundle.

Only the engineering assignment/report/index/status changes are to be committed and pushed on the existing feat/native-tor branch. Code preparation happens in the new isolated repository. Verify the original code inputs and accepted evidence remain intact. Before any new remote creation/publication, present the concrete prepared repository with its proposed name, ownership and visibility for the final decision.

The report must say hardware still waiting for Sascha's Go unless that explicit instruction actually arrives. A source build or repository handoff does not release the reserved board.
Sources
- Accepted #027 report
- Resource preparation
- Profile builder
- Capture and replay
- Existing SimpleGo integration boundary
The hardware conditions in this assignment come directly from Sascha's current message and supersede the earlier generic backup/write-range instructions for this designated test.