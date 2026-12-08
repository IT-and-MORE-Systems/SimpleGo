# ESP32-C6 co-processor image

The JC4880 board's Wi-Fi radio is an ESP32-C6 on the P4's SDMMC slot 1
(SDIO). It runs Espressif's esp_hosted co-processor firmware; the P4 runs
the esp_hosted host (`main/idf_component.yml`, `~3.1.0`). The two should be
the same version. The board ships with 2.3.2 on the C6.

The P4 keeps the C6 image in its `c6_fw` partition (`../partitions.csv`).
At start, `platform/p4_c6_update.c` compares the C6's version with the
host's; if they differ and `c6_fw` holds a valid ESP32-C6 image (chip id,
appended SHA-256), it sends the image over SDIO (esp_hosted co-processor
OTA) and restarts the P4. After two failed attempts for one host version it
stops trying, and the C6 keeps its old firmware.

## Building the image (esp_hosted 3.1.0, ESP-IDF 6.1.1)

The image is the generic co-processor of esp-hosted-mcu,
`examples/ota/coprocessor_ota/cp` at tag `v3.1.0`, unchanged except that
`main/idf_component.yml` takes `espressif/esp_hosted: "3.1.0"` from the
component registry instead of the example's relative `override_path`:

    idf.py -C <copy of the example> -B <build dir> -DIDF_TARGET=esp32c6 build

Defaults of the example for the C6: co-processor for an MCU host, RPC V2,
Wi-Fi only (Bluetooth off), SDIO transport, 160 MHz, -O2. The result,
`eh_cp_ota_coprocessor_ota.bin`, is 1 163 040 bytes; the C6's OTA slots
(2.3.2 partition table) hold up to 1.5 MB, and so does `c6_fw`.

## Putting the image on the P4

Write it into `c6_fw` (0xba0000 since Phone 17; 0xb20000 before) with the P4 in download mode, once after
the partition table is on the board:

    python -m esptool --chip esp32p4 -p <port> write-flash 0xba0000 eh_cp_ota_coprocessor_ota.bin

The image is not in the repository. A product build would carry it with the
P4 firmware update.
