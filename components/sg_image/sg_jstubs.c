/**
 * SimpleGo - sg_jstubs.c
 * The parts of libjpeg-turbo's decoder that sg_image leaves out: 12- and
 * 16-bit samples, lossless JPEG, colour quantizing and the fast and float
 * IDCTs. The library refers to them unconditionally (jmorecfg.h); each one
 * here stops the decode with JERR_NOT_COMPILED, which sg_image reports as
 * SG_IMAGE_ERR_UNSUPPORTED. sg_image refuses such pictures after the header
 * already; these are the second line.
 *
 * Copyright (C) 2026 Sascha Dämgen, IT & MORE Systems
 * SPDX-License-Identifier: AGPL-3.0
 */

#define JPEG_INTERNALS
#define BITS_IN_JSAMPLE 8
#include "jinclude.h"
#include "jpeglib.h"
#include "jdct.h"

#define STUB(name)                              \
    GLOBAL(void) name(j_decompress_ptr cinfo)   \
    {                                           \
        ERREXIT(cinfo, JERR_NOT_COMPILED);      \
    }
#define STUB_B(name)                                            \
    GLOBAL(void) name(j_decompress_ptr cinfo, boolean need_full) \
    {                                                           \
        (void)need_full;                                        \
        ERREXIT(cinfo, JERR_NOT_COMPILED);                      \
    }

/* 12-bit samples */
STUB(j12init_1pass_quantizer)
STUB(j12init_2pass_quantizer)
STUB(j12init_color_deconverter)
STUB_B(j12init_d_coef_controller)
STUB_B(j12init_d_diff_controller)
STUB_B(j12init_d_main_controller)
STUB_B(j12init_d_post_controller)
STUB(j12init_inverse_dct)
STUB(j12init_lossless_decompressor)
STUB(j12init_merged_upsampler)
STUB(j12init_upsampler)

/* 16-bit samples (lossless only) */
STUB(j16init_color_deconverter)
STUB_B(j16init_d_diff_controller)
STUB_B(j16init_d_main_controller)
STUB_B(j16init_d_post_controller)
STUB(j16init_lossless_decompressor)
STUB(j16init_upsampler)

/* 8-bit paths sg_image never takes */
STUB(jinit_1pass_quantizer)
STUB(jinit_2pass_quantizer)
STUB_B(jinit_d_diff_controller)
STUB(jinit_lhuff_decoder)
STUB(jinit_lossless_decompressor)

/* dct_method stays JDCT_ISLOW */
GLOBAL(void)
_jpeg_idct_ifast(j_decompress_ptr cinfo, jpeg_component_info *compptr, JCOEFPTR coef_block,
                 _JSAMPARRAY output_buf, JDIMENSION output_col)
{
    (void)compptr; (void)coef_block; (void)output_buf; (void)output_col;
    ERREXIT(cinfo, JERR_NOT_COMPILED);
}

GLOBAL(void)
_jpeg_idct_float(j_decompress_ptr cinfo, jpeg_component_info *compptr, JCOEFPTR coef_block,
                 _JSAMPARRAY output_buf, JDIMENSION output_col)
{
    (void)compptr; (void)coef_block; (void)output_buf; (void)output_col;
    ERREXIT(cinfo, JERR_NOT_COMPILED);
}
