# SimpleGo - wolfSSL component
#
# wolfSSL is a git submodule pinned to tag v5.9.4-stable
# (commit 3c5eead44904df64e6a5a1f4ebdce377d35a849a). The component registry
# stops at 5.8.2, and the wolfSSL repository has no idf_component.yml, so it
# cannot be used as a git source of the component manager.
# Only the sources SimpleGo needs are compiled; see include/user_settings.h.
#
# Licence: wolfSSL is GPL-3.0-or-later or commercial (wolfssl/LICENSING).
# SPDX-License-Identifier: AGPL-3.0

set(WOLFSSL_DIR "${CMAKE_CURRENT_LIST_DIR}/wolfssl")

if(NOT EXISTS "${WOLFSSL_DIR}/src/tls13.c")
    message(FATAL_ERROR "wolfSSL sources missing. Run: git submodule update --init --depth 1 components/wolfssl/wolfssl")
endif()

set(WOLFSSL_SRCS
    "${WOLFSSL_DIR}/src/ssl.c"
    "${WOLFSSL_DIR}/src/internal.c"
    "${WOLFSSL_DIR}/src/tls.c"
    "${WOLFSSL_DIR}/src/tls13.c"
    "${WOLFSSL_DIR}/src/keys.c"
    "${WOLFSSL_DIR}/src/wolfio.c"
)
foreach(f aes asn hash sha sha256 sha512 sha3 chacha poly1305 chacha20_poly1305
          hmac kdf random memory error logging wc_port wc_encrypt coding
          signature curve25519 fe_operations ge_operations fe_low_mem ge_low_mem ed25519
          curve448 fe_448 ge_448 ed448 wolfmath sp_int)
    list(APPEND WOLFSSL_SRCS "${WOLFSSL_DIR}/wolfcrypt/src/${f}.c")
endforeach()

idf_component_register(
    SRCS ${WOLFSSL_SRCS} "smp_wolfssl_port.c"
    INCLUDE_DIRS "include" "wolfssl"
    PRIV_REQUIRES heap sg_mem
)

target_compile_definitions(${COMPONENT_LIB} PUBLIC WOLFSSL_USER_SETTINGS)
# Upstream code, not ours to fix: keep the build log readable.
target_compile_options(${COMPONENT_LIB} PRIVATE -Wno-unused-function -Wno-unused-variable)
# The P4 locks a profile without a restart: wolfSSL's static state stays in
# the range sg_mem resets (components/sg_mem/linker.lf), so no small data
if(CONFIG_SG_MEM_TRACK AND CONFIG_IDF_TARGET_ARCH_RISCV)
    target_compile_options(${COMPONENT_LIB} PRIVATE -msmall-data-limit=0)
endif()
