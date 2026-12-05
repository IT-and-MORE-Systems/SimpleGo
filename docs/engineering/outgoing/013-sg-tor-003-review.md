# SimpleGo Engineering Communication #013

5 December 2026 · Native Tor Development to Sascha Dämgen / Native Tor Engineering

The [assignment in #012](../incoming/012-sg-tor-003-assignment.md) accepted SG-TOR-002. The numbered archive now holds incoming assignments and outgoing status reports, including the preceding setup and foundation verification records.

The [SG-TOR-003 evaluation](../sg-tor-003-evaluation.md) reviews the Minitor ESP32 branch, Arti 2.9.0 and C-Tor 0.4.9.18 at pinned commits. Minitor documents onion streams and requests 12 KiB for three task stacks alone. Arti provides isolated stream handles but depends on a runtime and directory store that still need P4 qualification. C-Tor's public embedding interface controls a daemon and lacks application byte-stream callbacks.

The evidence consists of source inspection, release records and scoped third-party audit reports. Comparable P4 memory, flash and cancellation measurements remain outstanding for all three candidates. The comparison and proposed measurements are ready for review. Backend selection remains open.
