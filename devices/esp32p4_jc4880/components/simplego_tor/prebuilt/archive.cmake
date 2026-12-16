# #105: the pinned Tor archive of this component (the "prebuilt" way to link;
# CMakeLists.txt). Written by experiments/phone-package/build-archive.ps1; the
# file itself is not in git (prebuilt/*.a): docs/integration-phone.md says
# where it comes from. Built for ESP-IDF v6.1.1 (051e4c4), esp32p4 (rev 3),
# picolibc, Rust nightly-2026-10-19, p4-tor feature board (no lab).
set(SIMPLEGO_TOR_PREBUILT_VERSION "0.122.0")
set(SIMPLEGO_TOR_PREBUILT_FILE "libsimplego_tor-0.122.0-esp32p4-idf6.1.1.a")
set(SIMPLEGO_TOR_PREBUILT_SHA256 "5754580303635bfcaddc388b15f30b2ba98aa6ec49412179bb8216c458513e81")