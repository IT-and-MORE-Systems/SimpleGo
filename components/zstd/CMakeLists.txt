idf_component_register(
    SRCS "zstd.c"
    INCLUDE_DIRS "include"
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
