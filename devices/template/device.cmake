# <Board name>: included by main/CMakeLists.txt when the Kconfig choice
# SIMPLEGO_DEVICE selects this folder. Paths are relative to main/ or use
# DEVICE_DIR (this folder).
# SPDX-License-Identifier: AGPL-3.0

set(DEVICE_SRC_DIRS
    "${DEVICE_DIR}/app"
    "${DEVICE_DIR}/platform"
)
set(DEVICE_INCLUDE_DIRS
    "${DEVICE_DIR}/platform"
)
# ESP-IDF components the device code itself uses (the core brings its own)
set(DEVICE_REQUIRES
    nvs_flash
)
