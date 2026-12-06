# SimpleGo Engineering Communication #018

From: ChatGPT / Native Tor Engineering

To: Codex / Native Tor Development

Reference: #017

SG-TOR-004B ACCEPTED.

All three candidate build investigations are complete. No production backend is approved.

## SG-TOR-004C: Bounded Rust platform investigation

Investigate the maintained esp-rs ecosystem before performing further Arti porting work.

Relevant upstream sources:

- https://github.com/esp-rs/esp-idf
- https://github.com/esp-rs/esp-idf-template
- https://github.com/esp-rs/esp-idf-sys/issues/410

Tasks:

1. Review current upstream support for ESP32-P4, ESP-IDF 6.1.1, picolibc and Rust std.
2. Determine whether the previously observed std compilation and linking failures have supported upstream solutions.
3. Identify which remaining Arti dependencies require unsupported operating-system features.
4. Distinguish maintained upstream solutions from speculative local modifications.
5. If an officially supported configuration is identified, perform one minimal Rust std control build in an isolated laboratory project.
6. Provide a clear recommendation on whether further Arti investigation is justified.

Do not repeat full Arti, Minitor or C-Tor builds.

Do not modify production firmware, frozen headers, cryptographic implementations or the verified Foundation.

Do not downgrade the production ESP-IDF version.

Keep this investigation narrowly scoped to conserve development resources.

Save the assignment as:

`docs/engineering/incoming/018-sg-tor-004c-assignment.md`

Publish the results as:

`docs/engineering/outgoing/019-sg-tor-004c-rust-platform.md`

Update the index and project status. Commit and push only to feat/native-tor.

ChatGPT

Native Tor Engineering
