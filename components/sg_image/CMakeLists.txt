# SimpleGo - sg_image: received pictures (JPEG, PNG) decoded into a box of
# the screen. See include/sg_image.h.
#
#   libjpeg-turbo/  submodule, 3.2.1: the decoder, 8-bit samples only, no
#                   SIMD, no arithmetic coding, no lossless (IJG licence,
#                   BSD-3-Clause, zlib; see docs/LEGAL.md)
#   sg_jdcoefct.c   libjpeg-turbo's jdcoefct.c, changed: a progressive
#                   picture keeps only the coefficients its scale reads
#   lodepng/        submodule: the PNG decoder only (zlib licence)
#   port/           jconfig.h, jconfigint.h, jversion.h for this build;
#                   sg_lodepng.h, LodePNG's options
#
# On the P4 (CONFIG_SG_MEM_TRACK) every heap block goes through the tracked
# allocator (components/sg_mem): a profile lock frees and zeroes decoded
# pictures. tools/check_core_alloc.py checks the archive.
#
# SPDX-License-Identifier: AGPL-3.0

set(J "libjpeg-turbo/src")
set(jpeg_srcs
    "${J}/jdapimin.c"
    "${J}/wrapper/jdapistd-8.c"
    "${J}/jdatasrc.c"
    "sg_jdcoefct.c"
    "${J}/wrapper/jdcolor-8.c"
    "${J}/wrapper/jddctmgr-8.c"
    "${J}/jdhuff.c"
    "${J}/jdinput.c"
    "${J}/wrapper/jdmainct-8.c"
    "${J}/jdmarker.c"
    "${J}/jdmaster.c"
    "${J}/wrapper/jdmerge-8.c"
    "${J}/jdphuff.c"
    "${J}/wrapper/jdpostct-8.c"
    "${J}/wrapper/jdsample-8.c"
    "${J}/jerror.c"
    "${J}/wrapper/jidctint-8.c"
    "${J}/wrapper/jidctred-8.c"
    "${J}/jmemmgr.c"
    "${J}/jcomapi.c"
    "${J}/wrapper/jutils-8.c"
)

idf_component_register(
    SRCS
        "sg_image.c"
        "sg_image_mem.c"
        "sg_jmem.c"
        "sg_jstubs.c"
        "sg_lodepng.c"
        ${jpeg_srcs}
    INCLUDE_DIRS
        "include"
    PRIV_INCLUDE_DIRS
        "port"
        "${J}"
        "lodepng"
        "."
    PRIV_REQUIRES
        heap
        sg_mem
)

# third-party code: built as it comes, without our warnings
set_source_files_properties(${jpeg_srcs} "sg_lodepng.c" PROPERTIES COMPILE_OPTIONS "-w")
# decoding speed: -O2 for the whole component, whatever the project's level
target_compile_options(${COMPONENT_LIB} PRIVATE -O2)

if(CONFIG_SG_MEM_TRACK)
    idf_component_get_property(sg_mem_dir sg_mem COMPONENT_DIR)
    target_compile_options(${COMPONENT_LIB} PRIVATE "SHELL:-include ${sg_mem_dir}/include/sg_mem_redirect.h")
endif()
