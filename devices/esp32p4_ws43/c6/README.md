# ESP32-C6 co-processor image on the Waveshare 4.3

The radio is an ESP32-C6 on the P4's SDMMC slot 1 (SDIO, CLK 18, CMD 19,
D0-D3 14-17, reset on GPIO 54), as on the JC4880. The image, how it is built
and how the P4 sends it are described in
[`../../esp32p4_jc4880/c6/README.md`](../../esp32p4_jc4880/c6/README.md).

## What differs

- **The factory firmware reports no version.** It sends 0.0.0 at the start
  and does not answer the version request (the vendor's sources name
  esp_hosted 1.4.7, the chip itself does not say). The P4 counts such a C6
  as older than any version and sends it the image in `c6_fw`; there is no
  activate call for it, the C6 boots the new image on its own.
- **`c6_fw` is at 0xe00000** (2 MB), see `../partitions.csv`:

      python -m esptool --chip esp32p4 -p <port> write-flash 0xe00000 eh_cp_ota_coprocessor_ota.bin

- **The update, once per board** (Phone 36, 2026-12-25): 1,163,040 bytes in
  8.3 s, first attempt, over SDIO; the C6 reported 3.1.0 after the restart.
- Without an image in `c6_fw` the start takes about 10 s longer (the version
  requests time out) and the C6 keeps its firmware. esp_hosted 3.1 on the P4
  can stall when receiving from a C6 this old (one read above 1,536 bytes),
  so update it before using Wi-Fi.
