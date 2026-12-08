/*
 * jconfig.h for libjpeg-turbo 3.2.1 in SimpleGo (sg_image)
 * Written by hand from src/jconfig.h.in: decoder only, 8-bit samples,
 * no SIMD, no arithmetic coding. The build system of libjpeg-turbo is not
 * used (ESP-IDF builds the sources listed in ../CMakeLists.txt).
 */
#define JPEG_LIB_VERSION  62
#define LIBJPEG_TURBO_VERSION  3.2.1
#define LIBJPEG_TURBO_VERSION_NUMBER  3002001
/* #undef C_ARITH_CODING_SUPPORTED */
/* #undef D_ARITH_CODING_SUPPORTED */
#define MEM_SRCDST_SUPPORTED  1
/* #undef WITH_SIMD */
#ifndef BITS_IN_JSAMPLE
#define BITS_IN_JSAMPLE  8
#endif
#ifdef _WIN32
#undef RIGHT_SHIFT_IS_UNSIGNED
#ifndef __RPCNDR_H__
typedef unsigned char boolean;
#endif
#define HAVE_BOOLEAN
#if !(defined(_BASETSD_H_) || defined(_BASETSD_H))
typedef short INT16;
typedef signed int INT32;
#endif
#define XMD_H
#else
/* #undef RIGHT_SHIFT_IS_UNSIGNED */
#endif
