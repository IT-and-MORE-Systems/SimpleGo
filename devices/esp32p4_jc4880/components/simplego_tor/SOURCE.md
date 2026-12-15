# simplego_tor (copy)

The Tor transport of the Native Tor team, copied unchanged for the Phone build (Phone 19t; 0.115.0 since Phone 19v).

- Source: `IT-and-MORE-Systems/arti-esp32p4`, `components/simplego_tor` at `c6e37beb` (merge of #31, archive 0.115.0)
  (C side, Kconfig, headers, platform layer, `profiles/phone.defaults`, `prebuilt/archive.cmake`).
  Not copied: `rust/` and `test/` (the archive is prebuilt).
- Archive: `prebuilt/libsimplego_tor-0.115.0-esp32p4-idf6.1.1.a`, SHA-256
  `b6fc3d1cfc463f89894677050e7a471dbb6442fcecef45f45e84ecf98de23eba`. About 63 MB, not in git
  (`prebuilt/*.a`): take it from the Native Tor team's handover next to the pin and put it here.
  `CMakeLists.txt` refuses any file whose SHA-256 differs from `prebuilt/archive.cmake`.
- Guide: `docs/integration-phone.md` of the same repository.
- In the image only of a P4 build with `sdkconfig.defaults.devtor` (root `CMakeLists.txt`).
  The T-Deck never gets it.

Changes go to the Native Tor repository and come back as a new copy with a new pinned archive;
nothing here is edited by hand.
