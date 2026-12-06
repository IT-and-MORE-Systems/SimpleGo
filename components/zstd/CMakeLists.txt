idf_component_register(
    SRCS "zstd.c"
    INCLUDE_DIRS "include"
    PRIV_REQUIRES sg_mem
)

# Suppress warnings in third-party code
target_compile_options(${COMPONENT_LIB} PRIVATE
    -Wno-unused-function
    -Wno-unused-variable
    -Wno-sign-compare
    -Wno-missing-field-initializers
    -Wno-implicit-fallthrough
    -Wno-maybe-uninitialized
    -Wno-format
    -O2
)

# ESP-IDF 6 (picolibc): zstd.c requests C11 Annex K (__STDC_WANT_LIB_EXT1__)
# half way through the amalgamation, after the first libc headers, and
# picolibc's stdio.h then misses its Annex K types. Request it for the
# whole file so every libc header sees the same (zstd.c defines it only if
# it is not set yet). ESP-IDF 5 (newlib) builds as before.
if(IDF_VERSION_MAJOR GREATER_EQUAL 6)
    target_compile_definitions(${COMPONENT_LIB} PRIVATE __STDC_WANT_LIB_EXT1__=1)
endif()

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
