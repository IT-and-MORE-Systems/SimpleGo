# sntrup761 ESP-IDF Component
#
# Post-quantum KEM based on Streamlined NTRU Prime 761.
# Source: github.com/saschadaemgen/sntrup761 (forked from PQClean round3)
# License: Public Domain (PQClean), AGPL-3.0 (SimpleGo wrapper)
#
# Platform dependencies:
#   - libsodium: randombytes_buf() for random bytes (the core routes it to
#     its entropy pool), crypto_hash_sha512() for SHA-512

# Collect all PQClean source files
file(GLOB PQCLEAN_SRCS "pqclean/*.c")

# Platform glue + SimpleGo wrapper + crypto task + test
set(PLATFORM_SRCS
    "platform/randombytes_sodium.c"
    "platform/sha2_esp32.c"
    "sntrup761.c"
    "pq_crypto_task.c"
    "test/test_sntrup761.c"
    "test/test_pq_crypto_task.c"
)

idf_component_register(
    SRCS ${PQCLEAN_SRCS} ${PLATFORM_SRCS}
    INCLUDE_DIRS "include"
    PRIV_INCLUDE_DIRS "pqclean" "platform"
    REQUIRES esp_hw_support libsodium freertos esp_timer
    PRIV_REQUIRES sg_mem
)

# Suppress warnings in PQClean code (public domain, we don't modify)
# PQClean uses some patterns that trigger -Wsign-compare etc.
set_source_files_properties(${PQCLEAN_SRCS} PROPERTIES
    COMPILE_FLAGS "-Wno-sign-compare -Wno-unused-parameter"
)

# The P4 locks a profile without a restart: every heap block of this
# component goes through the tracked allocator (components/sg_mem).
if(CONFIG_SG_MEM_TRACK)
    idf_component_get_property(sg_mem_dir sg_mem COMPONENT_DIR)
    target_compile_options(${COMPONENT_LIB} PRIVATE "SHELL:-include ${sg_mem_dir}/include/sg_mem_redirect.h")
    # no small data: the static state stays in the range sg_mem resets
    # (components/sg_mem/linker.lf)
    if(CONFIG_IDF_TARGET_ARCH_RISCV)
        target_compile_options(${COMPONENT_LIB} PRIVATE -msmall-data-limit=0)
    endif()
endif()
