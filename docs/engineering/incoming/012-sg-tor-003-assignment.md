# SimpleGo Engineering Communication #012

SG-TOR-002 is accepted.

Establish the following permanent communication structure in the Native Tor worktree:

```text
docs/engineering/incoming/
docs/engineering/outgoing/
```

Store incoming engineering assignments and outgoing status reports as numbered Markdown files.

Commit and publish the communication structure on feat/native-tor.

For SG-TOR-003, prepare an evidence-based evaluation of Minitor, Arti and C-Tor covering:

- Licensing and third-party dependencies
- Maintenance and security audit history
- ESP32-P4 platform compatibility
- Resource requirements
- Compatibility with API version 1
- Known limitations

Document the evaluation and supporting sources in the repository.

Do not modify the messenger core, frozen API headers or production firmware. Backend selection remains open until the evaluation has been reviewed.
