/**
 * SimpleGo - sg_lodepng.h
 * LodePNG as sg_image builds it: the decoder only, no files, no ancillary
 * chunks, no error texts, no C++; memory from sg_image (sg_lodepng.c).
 * Include this, never lodepng.h directly.
 *
 * Copyright (C) 2026 Sascha Dämgen, IT & MORE Systems
 * SPDX-License-Identifier: AGPL-3.0
 */

#ifndef SG_LODEPNG_H
#define SG_LODEPNG_H

#define LODEPNG_NO_COMPILE_ENCODER
#define LODEPNG_NO_COMPILE_DISK
#define LODEPNG_NO_COMPILE_ANCILLARY_CHUNKS
#define LODEPNG_NO_COMPILE_ERROR_TEXT
#define LODEPNG_NO_COMPILE_CPP
#define LODEPNG_NO_COMPILE_ALLOCATORS

#include "lodepng.h"

#endif /* SG_LODEPNG_H */
