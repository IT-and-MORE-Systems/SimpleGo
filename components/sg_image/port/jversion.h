/*
 * jversion.h for libjpeg-turbo 3.2.1 in SimpleGo (sg_image)
 * Written by hand from src/jversion.h.in (see jconfig.h).
 */
#if JPEG_LIB_VERSION >= 80
#define JVERSION        "8d  15-Jan-2012"
#elif JPEG_LIB_VERSION >= 70
#define JVERSION        "7  27-Jun-2009"
#else
#define JVERSION        "6b  27-Mar-1998"
#endif
#define JCOPYRIGHT \
  "Copyright (C) 1991-2026 The libjpeg-turbo Project and many others"
