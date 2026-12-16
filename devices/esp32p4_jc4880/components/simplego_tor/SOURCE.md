# simplego_tor (copy)

The Tor transport of the Native Tor team, copied unchanged for the Phone build (Phone 19t; 0.115.0 since Phone 19v; 0.117.0 since Phone 19w; 0.122.0 since Phone 19x).

- Source: `IT-and-MORE-Systems/arti-esp32p4`, `components/simplego_tor` at `754f622b` (merge of #37, archive 0.122.0, cold start and refresh through the card)
  (C side, Kconfig, headers, platform layer, `profiles/phone.defaults`, `prebuilt/archive.cmake`).
  Not copied: `rust/` and `test/` (the archive is prebuilt).
- Archive: `prebuilt/libsimplego_tor-0.122.0-esp32p4-idf6.1.1.a`, SHA-256
  `5754580303635bfcaddc388b15f30b2ba98aa6ec49412179bb8216c458513e81`, 64,933,268 B, not in git
  (`prebuilt/*.a`): take it from the Native Tor team's handover next to the pin and put it here.
  `CMakeLists.txt` refuses any file whose SHA-256 differs from `prebuilt/archive.cmake`.
- Guide: `docs/integration-phone.md` of the same repository.
- In the image only of a P4 build with `sdkconfig.defaults.devtor` (root `CMakeLists.txt`).
  The T-Deck never gets it.

Changes go to the Native Tor repository and come back as a new copy with a new pinned archive;
nothing here is edited by hand.
