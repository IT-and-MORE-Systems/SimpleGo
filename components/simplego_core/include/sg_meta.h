/**
 * SimpleGo - sg_meta.h
 * Phone 18 addendum 4: the identifying details a file carries (metadata),
 * read to be shown on the device and removed on request. Values are only
 * shown, never logged.
 *
 * Reading and cleaning work on a source the caller reads for them (a file
 * in the encrypted store need not be in memory whole), and cleaning writes
 * through a sink: the content stays byte for byte, only the details go.
 * The content's hash (sg_meta_content_hash) proves it.
 *
 * Copyright (C) 2026 Sascha Dämgen, IT & MORE Systems
 * SPDX-License-Identifier: AGPL-3.0
 */
#pragma once

#include <stddef.h>
#include <stdint.h>
#include <stdbool.h>
#include "sg_ftype.h"

typedef enum {
    SG_META_OK = 0,
    SG_META_ERR_ARG = -1,
    SG_META_ERR_FORMAT = -2,        /* not what its type says, or damaged */
    SG_META_ERR_UNSUPPORTED = -3,   /* a type (or a variant) not read or not cleaned yet */
    SG_META_ERR_NOMEM = -4,
    SG_META_ERR_IO = -5,            /* the source or the sink */
    SG_META_ERR_TOO_LARGE = -6,     /* a part larger than is read into memory */
} sg_meta_err_t;

/* What a detail is (the UI names it) */
typedef enum {
    SG_MF_LOCATION = 0,             /* GPS, a video's location: the red mark */
    SG_MF_TAKEN,                    /* date and time taken */
    SG_MF_CREATED,
    SG_MF_MODIFIED,
    SG_MF_MAKE,                     /* camera or device make */
    SG_MF_MODEL,
    SG_MF_SERIAL,                   /* body serial number */
    SG_MF_LENS,                     /* lens model or serial */
    SG_MF_SOFTWARE,                 /* software, creator tool, producer, encoder */
    SG_MF_AUTHOR,                   /* artist, author, creator, owner */
    SG_MF_LAST_BY,                  /* last modified by */
    SG_MF_COMPANY,
    SG_MF_MANAGER,
    SG_MF_REVIEWER,                 /* authors of comments and tracked changes */
    SG_MF_COPYRIGHT,
    SG_MF_TITLE,
    SG_MF_SUBJECT,
    SG_MF_KEYWORDS,
    SG_MF_COMMENT,                  /* a comment or description */
    SG_MF_THUMBNAIL,                /* an embedded preview (may show the uncropped original) */
    SG_MF_XMP,                      /* an XMP packet */
    SG_MF_IPTC,
    SG_MF_MAKERNOTE,                /* the camera maker's private data */
    SG_MF_TEXT,                     /* another text field (PNG text, a tag) */
    SG_MF_ORIENTATION,              /* kept: the picture stays upright */
    SG_MF_COUNT
} sg_meta_field_t;

#define SG_META_VALUE_MAX   80
#define SG_META_ITEMS_MAX   24

typedef struct {
    uint8_t field;                  /* sg_meta_field_t */
    char value[SG_META_VALUE_MAX];  /* as shown ("51.61° N, 7.20° E"); may be "" */
} sg_meta_item_t;

typedef struct sg_meta {
    uint8_t mark;                   /* sg_files_mark_t */
    bool readable;                  /* the type is read (else the grey mark) */
    bool can_clean;                 /* sg_meta_clean does this type */
    uint8_t n;
    bool more;                      /* more details than items */
    sg_meta_item_t items[SG_META_ITEMS_MAX];
    int orientation;                /* EXIF 1..8, 0 none (a JPEG's: kept when cleaned) */
} sg_meta_t;

/* A source: size bytes, read at any offset (forward mostly). read returns
 * 0 when n bytes were read. */
typedef struct {
    uint64_t size;
    int (*read)(void *ctx, uint64_t off, uint8_t *buf, size_t n);
    void *ctx;
} sg_meta_src_t;

/* A sink for the clean file: write returns 0 when all n bytes went */
typedef struct {
    int (*write)(void *ctx, const uint8_t *d, size_t n);
    void *ctx;
} sg_meta_out_t;

/* A source over a buffer in memory */
typedef struct {
    const uint8_t *b;
    size_t n;
} sg_meta_mem_t;
void sg_meta_src_mem(sg_meta_src_t *src, sg_meta_mem_t *m, const uint8_t *b, size_t n);

/* The details of a file of type t. out->mark: clean, metadata, location,
 * or unreadable (a type not read yet, or damaged: never "clean" for
 * something unchecked). Returns SG_META_OK when it was read. */
int sg_meta_read(sg_ftype_t t, const sg_meta_src_t *src, sg_meta_t *out);

/* Whether sg_meta_clean does type t */
bool sg_meta_cleanable(sg_ftype_t t);

/* The file without its details, written to out: JPEG (EXIF, XMP, IPTC,
 * comments, other application data and the EXIF thumbnail go; the ICC
 * profile stays; the orientation stays as the only EXIF tag), PNG, WebP,
 * GIF, MP4/MOV/M4A (metadata boxes become free space, times zeroed: the
 * streams keep their places), MP3 (ID3), OOXML and OpenDocument (their
 * properties, comment and change authors; the archive's dates), RTF (its
 * info group). Others: SG_META_ERR_UNSUPPORTED, nothing written. */
int sg_meta_clean(sg_ftype_t t, const sg_meta_src_t *src, const sg_meta_out_t *out);

/* A hash of what a file shows (its content, without its details): equal
 * for a file and its clean copy */
int sg_meta_content_hash(sg_ftype_t t, const sg_meta_src_t *src, uint8_t hash[32]);

/* Inflate raw DEFLATE data (a ZIP entry, PNG's zTXt without its zlib
 * header): into out (cap bytes); *outlen what came out. -1 broken, -2 out
 * of room. */
int sg_inflate(const uint8_t *in, size_t inlen, uint8_t *out, size_t cap, size_t *outlen);
