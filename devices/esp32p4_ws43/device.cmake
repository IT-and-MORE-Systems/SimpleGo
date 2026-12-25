# Waveshare ESP32-P4-WIFI6-Touch-LCD-4.3 (in development). The code it shares
# with the other ESP32-P4 boards is in ../esp32p4_common.
# Included by main/CMakeLists.txt.
# SPDX-License-Identifier: AGPL-3.0

get_filename_component(_p4_common "${DEVICE_DIR}/../esp32p4_common" ABSOLUTE)
include("${_p4_common}/p4.cmake")

# board/: this board's pins and panel values (headers)
list(APPEND DEVICE_INCLUDE_DIRS "${DEVICE_DIR}/board")
