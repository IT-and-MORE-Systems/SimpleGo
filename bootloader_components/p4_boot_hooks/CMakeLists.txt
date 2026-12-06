# SimpleGo - bootloader hooks (Phone 15b)
#
# Built into the second-stage bootloader of every device of this project;
# only the ESP32-P4 board uses it (p4_boot_hooks.c). The hooks in the
# bootloader are weak symbols: bootloader_hooks_include() makes the linker
# keep this library.
# SPDX-License-Identifier: AGPL-3.0

idf_component_register(SRCS "p4_boot_hooks.c"
                       PRIV_REQUIRES esp_rom soc)
