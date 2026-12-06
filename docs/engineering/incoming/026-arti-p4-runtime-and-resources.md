SimpleGo Engineering Communication #026
From: ChatGPT / Native Tor Engineering
To: Codex / Native Tor Development
Date: 6 December 2026
Reference: #025, commit b289320bd96e78a5b3b98a8c662cde80699ef894
Subject: Execute the offline P4 constructor with PSRAM and measure its resource requirements
Routing and scope
Setting	Instruction
Project	SimpleGo Tor
Chat	Start a new Codex chat for this completed-milestone handoff. The chat that published #025 has finished its assignment. Use the existing Tor worktree.
Model	GPT-6.2 Astra
Reasoning effort	High
Worktree	C:\Projects\SimpleGo\SimpleGo-Tor
Branch	feat/native-tor
Attachment	This assignment
Result	Engineering Communication #027


Continue implementing and testing. This is an offline platform execution and measurement task. All source changes remain in the isolated experiments and engineering documentation. The production transport stub, frozen API v1, SimpleX core and Claude's checkout are outside the write scope.

Read #025 and its reproduction instructions first. Reuse the established ESP-IDF 6.1.1 toolchain, Rust nightly 2026-10-19, locked dependency graph and source overlays. Do not restart the backend evaluation or repeat unaffected historical builds and tests. Verify the worktree and branch before modifying them; preserve unrelated changes if encountered.
Accepted milestone and immediate goal
#025 establishes a complete P4 link of the genuine specialized offline constructor. Its final app is 2,560,176 bytes. The 90,222-byte DIRAM figure is the entire laboratory application's classified static allocation: 55,084 bytes of internal instruction code plus 23,610 bytes of initialized data and 11,528 bytes of BSS. It is not incremental Tor memory usage or measured heap usage.

The image has PSRAM disabled. Tokio has one worker and timers but no socket reactor, and the exercised asynchronous operations currently fail immediately. A target run of real scheduling, timer waits and synchronization remains necessary.

The immediate goal is a runnable, instrumented offline image, a compatible PSRAM allocation policy, matched build-size comparisons, and an actual device result when the intended board is accessible. Durable guard storage remains required before networking and follows this platform characterization. Do not enable Tor networking in this task.
1. Prepare matched resource controls
Build three small profiles from the same experiment and configuration:
Profile	Included behavior
A: platform	The same C/Rust entry boundary, measurement support, entropy initialization and board setup; no Arti client, SQLite cache or Tokio executor.
B: runtime	A plus the actual offline Tokio runtime, a real timer wait and spawn/join exercise.
C: constructor	B plus the real #025 client, ownership/store/load exercise and private SQLite cache workload.


Use the same pinned compiler, IDF options, optimization/debug policy, PSRAM configuration, partition assumptions and instrumentation. Keep profiles mutually selectable and record their exact feature graphs. Reuse the linked controls wherever appropriate; compile only changed units.

Record binary size and static sections for A, B and C, with B-A and C-B differences. Explain libraries pulled in by each profile using maps and the largest relevant objects/symbols. Attribute the largest flash contributors before proposing optimizations. Removing ELF debug information is not a reduction in the already-generated application image.

These are standalone profile deltas. They are not measurements of the increment in the full messenger firmware. Do not subtract the older #021 image as a matched baseline because its runtime and configuration differ. LTO still removes unreachable network functionality from the offline profile.
2. Establish the correct PSRAM configuration
Use the working board settings in devices/esp32p4_jc4880/sdkconfig.defaults as the source for revision, CPU, flash, PSRAM, cache and console configuration, then verify them against the actual test board. Copy only relevant hardware settings into the laboratory. Do not import the messenger, UI, Wi-Fi setup, production main-task stack size or its partition table indiscriminately.

The board file currently selects P4 revision 3.01+, 400 MHz, 16 MiB flash, 200 MHz PSRAM and CONFIG_SPIRAM_XIP_FROM_PSRAM=y. Record the settings actually used and detected capacity. If XiP is enabled, include code/read-only-data copied into PSRAM in the memory accounting; those bytes are not free heap. Include esp_psram in the required IDF components so the PSRAM options are actually available.

Trace allocations for Rust, SQLite, the state namespace and runtime threads. Implement an explicit, testable policy for large ordinary data in PSRAM while retaining appropriate internal allocations for task stacks and platform requirements. Record actual pointer placement or equivalent allocator evidence. An enabled PSRAM setting alone does not demonstrate placement.

ESP-IDF's ordinary malloc policy may fall back between internal and external memory. Avoid an unreported fallback that consumes the remaining internal heap. Where placement must be guaranteed, use the appropriate capability allocation boundary or a bounded policy with visible failure. Keep small internal allocations separately accounted for.

Prefer the smallest defensible change to the existing allocator path. If a custom Rust or SQLite allocator adapter is necessary, correctly preserve alignment, zeroed allocation, realloc failure behavior and the matching free operation, with focused tests. Allocation hooks must not recurse into allocating/logging paths. Do not move task stacks into PSRAM merely to improve the reported internal-memory number.
3. Instrument bounded execution phases
Emit a short machine-readable serial record for each phase, plus a clear final PASS/FAIL result. Include the commit/build identity, profile, detected RAM, CPU/core configuration and timing units.

Measure at least:
1. Board/PSRAM initialization completed, before runtime creation.
2. Runtime created and real timer/task exercise completed.
3. First client constructed, with state ownership and SQLite connection established.
4. Bounded state and cache workload at its defined peak.
5. Client destroyed and associated temporary work released.
6. Repeated construction/destruction completed and runtime shut down.
For internal byte-addressable RAM and PSRAM separately, report current free space, minimum-free observations, largest free block, allocation failures and the method used to observe peaks. Include relevant stack high-water values and task counts before those tasks disappear. Verify API units against IDF 6.1.1; its stack high-water APIs report bytes.

Do not double-count overlapping heap-capability categories. Distinguish sampled minima from allocation-tracked peaks, and do not silently treat the sum of independent per-region lifetime minima as an exact simultaneous peak. Count the measurement code's overhead and intentionally retained objects.

Keep raw serial output and machine-readable data. A reset, timeout, panic, missing completion record or unclassified allocation failure is a failed/incomplete run, not a passed result. Do not log random bytes, private state contents or messenger data.
4. Exercise what the current link has not executed
Runtime and time
Run an actual timer wait and spawned task that must make progress before being joined. Check elapsed time with a monotonic clock and allow for documented scheduler/tick granularity. Bound the test with an independent timeout/watchdog mechanism; do not rely solely on the executor being tested to detect its own deadlock.

No SNTP or other network time source is needed for this offline exercise. A successful monotonic timer test does not establish trusted wall-clock time for a Tor consensus.
Two-core behavior
Run a small controlled contention exercise on both HP cores using the target implementations. Record observed core IDs. Exercise state ownership and the actual SQLite pthread mutex path. Include a bounded check of the portable-atomic operations used by this port on RV32, where those operations are present in the selected build. Do not replace them with a different host-only mechanism for the test.
Allocation and lifetime
After one documented warm-up, run a finite set of construction/destruction cycles, initially ten. Reuse the intended runtime where that represents the planned lifetime, and exercise runtime shutdown separately. Account for the intentionally persistent-in-execution global RAM namespace and any documented one-time initialization.

Use bounded state records and a private-cache workload that exercise allocation, replacement and rollback without requiring network documents. Scale within the existing record/cache limits and stop on a defined resource failure. Do not infer real-consensus capacity from synthetic payloads.

Investigate unexplained retained allocation or task growth before calling the lifecycle stable. Adjust stack sizes only in response to concrete measurements or a reproduced overflow, and record the cost. Extend repetitions only to resolve a remaining concrete issue.
Offline boundary
Retain #025's client-level refusals and transport-provider positive controls. No Wi-Fi start, SMP connection, Tor bootstrap, DNS lookup or production transport registration belongs in this image. Continue to distinguish the exercised provider test from the later whole-firmware leak test.
5. Prepare and perform the hardware run safely
Complete the images, serial capture tooling, hashes and measurement harness before requesting missing hardware information or approval. Identify the actual board and serial port using available local evidence. Apply any authorization already given for that target; do not repeatedly ask for the same permission.

The #025 standalone 4 MiB factory layout differs from the checked-in phone layout. The phone configuration currently places its partition table at 0x10000 and defines two 5 MiB OTA application slots plus NVS and C6 firmware storage. Repository files do not establish which layout is currently flashed.

Use a designated test board or a verified compatible test slot and a concrete restoration path. Do not run a generic full laboratory flash against an occupied phone without checking what bootloader, partition table, application and stored data it would replace. Avoid erasing state, replacing the C6 image or changing security settings. Keep any necessary backup private and outside the public repository.

If the intended device/port is not identified, or overwriting its existing firmware has not been authorized, finish all non-destructive preparation first and ask only for that missing target information or concrete write approval. State the affected image/slot and why the input is needed. Lack of a connected board must not stop instrumentation, compilation, size attribution or preparing the capture script.

Run profile C on the agreed board and collect the full boot-to-completion log. Additional A/B device runs are needed only if a remaining runtime-comparison question cannot be resolved from phase measurements and matched static sections. Preserve diagnostics on a failure; implement and retest a bounded fix within this experiment rather than suppressing the failure.

If hardware execution is unavailable, clearly publish the prepared artifacts and outstanding run as pending. Do not fabricate boot, PSRAM or memory measurements.
6. Interpret results and preserve the development path
Keep the engineering targets at about 40 KB additional internal RAM, 8 MB additional PSRAM and preferably 1 MB additional flash code. Report exactly what the standalone controls do and do not establish. Both internal instruction storage and internal data/runtime allocations matter; a global DIRAM number alone cannot establish the increment in the messenger.

The existing 2,560,176-byte offline application is an early reason to investigate flash costs, especially given the stated production headroom. It is not by itself a measured 2,560,176-byte firmware increment. Larger partitions or relaxed budgets are not automatic outcomes of this task.

Record measured pressure and concrete allocation/code contributors. If the current configuration misses a target, identify the next bounded implementation change. Keep progressing on the port rather than converting an unmeasured or isolated result into a backend verdict.

The next storage implementation remains a durable backend for guard/client state, chosen using actual serialized sizes and update behavior. It must preserve the previous committed state on failed writes and handle restart/corruption honestly. Before durable reuse, consider an acquisition generation if commits must reject an owner that unlocks and reacquires during serialization; the current #025 token check does not establish that stronger rule. This is a follow-up contract decision, not a blocker for the accepted offline link.

Do not enable networking or repurpose the volatile backend as persistent guard state in this task.
Publication and acceptance
Save this assignment as:

docs/engineering/incoming/026-arti-p4-runtime-and-resources.md

Publish implementation and actual results as:

docs/engineering/outgoing/027-arti-p4-runtime-and-resources.md

Include reproducible profile/configuration selection, matched size tables, allocation policy, relevant tests, serial/capture commands, artifact hashes and hardware evidence or its exact pending status. Store source changes in the isolated experiment and update the engineering index and project status. Preserve #025 and prior successful evidence. Commit and push only to feat/native-tor, then verify the remote revision.

Completion requires the instrumented build and resource attribution. A claim of hardware success additionally requires a genuine target log with completion status, detected PSRAM, real runtime progress, synchronization results and memory/stack observations. Do not repeat unaffected full host suites simply to increase a test count.
Source references
- Accepted report #025
- Reproduction and source inputs
- Offline runtime
- Constructor exercise
- Working board configuration
- Phone partition layout
- ESP-IDF 6.1.1 P4 external RAM
- ESP-IDF heap information and diagnostics
- ESP-IDF P4 allocation capabilities
- ESP-IDF pthread integration
- ESP-IDF FreeRTOS APIs and stack units