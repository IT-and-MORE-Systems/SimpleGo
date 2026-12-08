# SimpleGo - sg_mem: the tracked allocator of the core
#
# Every heap block the core, sntrup761, zstd, cJSON and wolfSSL take goes
# through sg_mem when CONFIG_SG_MEM_TRACK is set (the P4): the blocks are on
# one list, every free zeroes the block first, and sg_mem_release_all()
# zeroes and frees what is still live when a profile is locked.
# tools/check_core_alloc.py proves that no allocation escapes it.
#
# sg_mem_arena.c: the shared block (sg_mem.h), with the hook that gives
# libsodium's Argon2id its memory from it (argon2/sg_argon2_mman.h, set
# up for the P4 in the project's CMakeLists.txt).
#
# SPDX-License-Identifier: AGPL-3.0

idf_component_register(
    SRCS "sg_mem.c" "sg_mem_state.c" "sg_mem_arena.c"
    INCLUDE_DIRS "include"
    PRIV_REQUIRES heap esp_mm esp_timer
    LDFRAGMENTS "linker.lf"
)

