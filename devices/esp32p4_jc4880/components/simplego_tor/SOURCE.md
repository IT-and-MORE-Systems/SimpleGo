# simplego_tor (copy)

The Tor transport of the Native Tor team, copied unchanged for the Phone build (Phone 19t; 0.115.0 since Phone 19v; 0.117.0 since Phone 19w; 0.122.0 since Phone 19x; 0.127.0 since Phone 19z; 0.150.0 since Phone 19z5; 0.161.0 since Phone 30).

- Source: `IT-and-MORE-Systems/arti-esp32p4`, `components/simplego_tor` at `c8b0c96d` (main after PR #45, archive 0.161.0: a stop never waits for a save, `simplego_tor_stopped()`,
  `simplego_tor_need()`, the directory decoded through the card, the ETA profile of the Phone; 0.150.0 before)
  (C side, Kconfig, headers, platform layer, `profiles/phone.defaults`, `prebuilt/archive.cmake`).
  Not copied: `rust/` and `test/` (the archive is prebuilt).
- Archive: `prebuilt/libsimplego_tor-0.161.0-esp32p4-idf6.1.1.a`, SHA-256
  `754ad01d079a607cae286b3170b4186c62f49510c253fa0b26b021bdc94bf36f`, 65,595,450 B, not in git
  (`prebuilt/*.a`): take it from the Native Tor team's handover next to the pin and put it here.
  `CMakeLists.txt` refuses any file whose SHA-256 differs from `prebuilt/archive.cmake`.
- Guide: `docs/integration-phone.md` of the same repository (section 32 for 0.161.0).
- In the image only of a P4 build with `sdkconfig.defaults.devtor` (root `CMakeLists.txt`).
  No other build gets it.

Changes go to the Native Tor repository and come back as a new copy with a new pinned archive;
nothing here is edited by hand.
