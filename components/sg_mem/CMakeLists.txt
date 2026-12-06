# SimpleGo - sg_mem: the tracked allocator of the core
#
# Every heap block the core, sntrup761, zstd, cJSON and wolfSSL take goes
# through sg_mem when CONFIG_SG_MEM_TRACK is set (the P4): the blocks are on
# one list, every free zeroes the block first, and sg_mem_release_all()
# zeroes and frees what is still live when a profile is locked.
# tools/check_core_alloc.py proves that no allocation escapes it.
#
# SPDX-License-Identifier: AGPL-3.0

idf_component_register(
    SRCS "sg_mem.c" "sg_mem_state.c"
    INCLUDE_DIRS "include"
    PRIV_REQUIRES heap
    LDFRAGMENTS "linker.lf"
)

