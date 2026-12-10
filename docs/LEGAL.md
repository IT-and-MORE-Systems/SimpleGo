# Legal Information / Rechtliche Informationen

SimpleGo - Legal Documentation Overview

Copyright (C) 2026 Sascha Dämgen, IT & MORE Systems

---

## Legal Documents

| Document | Description |
|----------|-------------|
| [LICENSE](../LICENSE) | GNU AGPL-3.0, the licence of SimpleGo's own code |
| [TRADEMARK.md](TRADEMARK.md) | Trademark information |
| [DISCLAIMER.md](DISCLAIMER.md) | Liability disclaimer |
| [hardware/LICENSE](hardware/LICENSE) | Licence of the hardware design documents |

---

## SimpleX Messaging Protocol

SimpleGo implements the SimpleX Messaging Protocol and the SimpleX agent protocol in C, following the published protocol documents. The reference implementation, [simplexmq](https://github.com/simplex-chat/simplexmq), is licensed under AGPL-3.0. SimpleX is a trademark of SimpleX Chat Ltd, see [TRADEMARK.md](TRADEMARK.md).

---

## Third-Party Components in the Firmware

| Component | Version | Used for | Licence | Copyright | Source |
|-----------|---------|----------|---------|-----------|--------|
| wolfSSL | 5.9.4 (git submodule) | TLS 1.3 to relays, X448 | GPL-3.0-or-later, or a commercial licence from wolfSSL Inc. | wolfSSL Inc. | https://github.com/wolfSSL/wolfssl |
| libsodium (component `espressif/libsodium`) | 1.0.22 | Ed25519, X25519, NaCl boxes, hashes, random | ISC | Frank Denis | https://github.com/jedisct1/libsodium |
| zstd | 1.5.7 (single file, in `components/zstd`) | Decompression of compressed messages | BSD-3-Clause or GPL-2.0 | Meta Platforms, Inc. and affiliates | https://github.com/facebook/zstd |
| sntrup761 | PQClean implementation, in `components/sntrup761` | Post-quantum key exchange | Public domain | PQClean and the authors of Streamlined NTRU Prime | https://github.com/PQClean/PQClean |
| libjpeg-turbo | 3.2.1 (git submodule, the decoder only, in `components/sg_image`) | Received JPEG pictures | IJG License (the libjpeg API library, the only part built); BSD-3-Clause and zlib for the parts not built (TurboJPEG API, SIMD) | The libjpeg-turbo Project and the Independent JPEG Group (Thomas G. Lane, Guido Vollbeding) | https://github.com/libjpeg-turbo/libjpeg-turbo |
| LodePNG | 20261207 (git submodule, the decoder only, in `components/sg_image`) | Received PNG pictures | zlib | Lode Vandevenne | https://github.com/lvandeve/lodepng |
| LVGL | 9.6.0 | User interface | MIT | LVGL Kft | https://github.com/lvgl/lvgl |
| QR Code generator (inside LVGL) | with LVGL 9.6.0 | Invitation QR codes | MIT | Project Nayuki | https://www.nayuki.io/page/qr-code-generator-library |
| TLSF allocator (inside LVGL) | with LVGL 9.6.0 | LVGL memory pool | BSD-3-Clause | Matthew Conte | https://github.com/mattconte/tlsf |
| printf (inside LVGL) | with LVGL 9.6.0 | Text formatting | MIT | Marco Paland | https://github.com/mpaland/printf |
| cJSON (from ESP-IDF) | 1.7.19 | Chat message JSON | MIT | Dave Gamble and cJSON contributors | https://github.com/DaveGamble/cJSON |
| Montserrat font (LVGL fonts and `main/ui/fonts`) | | Text on screen | SIL Open Font License 1.1 | The Montserrat Project Authors | https://github.com/JulietaUla/Montserrat |
| Font Awesome Free symbols (inside LVGL fonts) | | Icons on screen | SIL Open Font License 1.1 (font) | Fonticons, Inc. | https://fontawesome.com |
| Fluent Emoji, 3D style (P4: the emoji partition, built by `tools/gen_emoji_partition.py`; the images are not in the repository) | commit 1ffb34c | Emoji in messages and the palette | MIT | Microsoft Corporation | https://github.com/microsoft/fluentui-emoji |
| flag-icons (P4: the flag emoji in the emoji partition, rendered and given the Fluent 3D look by `tools/gen_emoji_partition.py`; the images are not in the repository) | 7.7.0 (commit 967f886) | Flag emoji in messages and the palette | MIT | Panayiotis Lipiridis | https://github.com/lipis/flag-icons |

The Fluent Emoji licence (MIT), as it comes with the images:

```
MIT License

Copyright (c) Microsoft Corporation.

Permission is hereby granted, free of charge, to any person obtaining a copy
of this software and associated documentation files (the "Software"), to deal
in the Software without restriction, including without limitation the rights
to use, copy, modify, merge, publish, distribute, sublicense, and/or sell
copies of the Software, and to permit persons to whom the Software is
furnished to do so, subject to the following conditions:

The above copyright notice and this permission notice shall be included in all
copies or substantial portions of the Software.

THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR
IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY,
FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT. IN NO EVENT SHALL THE
AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER
LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING FROM,
OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER DEALINGS IN THE
SOFTWARE
```

The flag-icons licence (MIT), as it comes with the flags:

```
The MIT License (MIT)

Copyright (c) 2013 Panayiotis Lipiridis

Permission is hereby granted, free of charge, to any person obtaining a copy of
this software and associated documentation files (the "Software"), to deal in
the Software without restriction, including without limitation the rights to
use, copy, modify, merge, publish, distribute, sublicense, and/or sell copies
of the Software, and to permit persons to whom the Software is furnished to do
so, subject to the following conditions:

The above copyright notice and this permission notice shall be included in all
copies or substantial portions of the Software.

THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR
IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY,
FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT. IN NO EVENT SHALL THE
AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER
LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING FROM,
OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER DEALINGS IN THE
SOFTWARE.
```

This software is based in part on the work of the Independent JPEG Group.

The libjpeg-turbo sources are used unchanged but for one: the coefficient buffer controller `jdcoefct.c` is built as a modified copy, `components/sg_image/sg_jdcoefct.c` (changed by SimpleGo in 2026: a progressive picture keeps per DCT block only the coefficients its scaled IDCT reads; the file says what was changed and keeps the original notice and licence). SimpleGo adds its own configuration headers (`components/sg_image/port`), a memory back end in place of `jmemnobs.c` (`sg_jmem.c`) and stubs for the parts it leaves out (`sg_jstubs.c`). LodePNG is compiled unchanged through `sg_lodepng.c`.

## ESP-IDF

SimpleGo is built with [ESP-IDF](https://github.com/espressif/esp-idf) 5.5.x (tested with 5.5.6), Apache-2.0, Espressif Systems. The firmware contains parts of ESP-IDF and of the components it ships with, among them:

| Component | Licence |
|-----------|---------|
| Mbed TLS | Apache-2.0 or GPL-2.0-or-later |
| FreeRTOS kernel | MIT |
| lwIP | BSD-3-Clause |
| wpa_supplicant | BSD |
| FatFs | BSD-style (FatFs licence) |
| newlib | various BSD-style licences |
| Wi-Fi and PHY libraries | Apache-2.0, distributed as binaries |

The complete list and licence texts are in the ESP-IDF repository and its [copyright page](https://docs.espressif.com/projects/esp-idf/en/v5.5.6/esp32s3/COPYRIGHT.html).

---

## AGPL-3.0 Compliance

Under AGPL-3.0, you have the right to:
- Use the software for any purpose
- Study and modify the source code
- Distribute the software
- If you modify and provide network access, you must share source

The source code of every release is available at https://github.com/IT-and-MORE-Systems/SimpleGo under the release tag. The wolfSSL submodule is pinned to the tag `v5.9.4-stable`, libjpeg-turbo to the tag `3.2.1`, LodePNG to the commit `1810534` (version 20261207).

---

## Contact

Legal inquiries: https://github.com/IT-and-MORE-Systems/SimpleGo/issues

SimpleX trademark: chat@simplex.chat

---

Last updated: December 2026
