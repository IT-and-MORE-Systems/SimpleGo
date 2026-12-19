# simplego_tor (copy)

The Tor transport of the Native Tor team, copied unchanged for the Phone build (Phone 19t; 0.115.0 since Phone 19v; 0.117.0 since Phone 19w; 0.122.0 since Phone 19x; 0.127.0 since Phone 19z; 0.145.0 since Phone 19z5).

- Source: `IT-and-MORE-Systems/arti-esp32p4`, `components/simplego_tor` at `e8064350` (main after PR #43, archive 0.145.0: one 8,000,000 B region for all of Tor, region wipe, link wraps, revised ETA, save gate)
  (C side, Kconfig, headers, platform layer, `profiles/phone.defaults`, `prebuilt/archive.cmake`).
  Not copied: `rust/` and `test/` (the archive is prebuilt).
- Archive: `prebuilt/libsimplego_tor-0.145.0-esp32p4-idf6.1.1.a`, SHA-256
  `070bbbcdc7b12c668613f35509b14a8fbf881c1882378d83145f187764c0ef26`, 65,392,514 B, not in git
  (`prebuilt/*.a`): take it from the Native Tor team's handover next to the pin and put it here.
  `CMakeLists.txt` refuses any file whose SHA-256 differs from `prebuilt/archive.cmake`.
- Guide: `docs/integration-phone.md` of the same repository.
- In the image only of a P4 build with `sdkconfig.defaults.devtor` (root `CMakeLists.txt`).
  The T-Deck never gets it.

Changes go to the Native Tor repository and come back as a new copy with a new pinned archive;
nothing here is edited by hand.
