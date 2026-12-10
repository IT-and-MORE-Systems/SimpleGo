/**
 * SimpleGo - sg_meta_int.h
 * What the parts of sg_meta share (private to the core).
 *
 * Copyright (C) 2026 Sascha Dämgen, IT & MORE Systems
 * SPDX-License-Identifier: AGPL-3.0
 */
#pragma once

#include "sg_meta.h"
#include "sodium.h"

/* a part read into memory at most (an EXIF block, a ZIP's XML part) */
#define META_PART_MAX   (8u * 1024u * 1024u)

/* buffered reading of a source, byte by byte or in blocks */
typedef struct {
    const sg_meta_src_t *s;
    uint64_t base;
    size_t n;
    uint8_t buf[4096];
} m_br_t;

int m_read(const sg_meta_src_t *s, uint64_t off, void *buf, size_t n);
int m_byte(m_br_t *b, uint64_t off);                    /* -1 past the end or an error */
void m_add(sg_meta_t *m, sg_meta_field_t f, const char *value);
void m_addn(sg_meta_t *m, sg_meta_field_t f, const char *value, size_t n);  /* n bytes of text */
int m_put(const sg_meta_out_t *o, const void *d, size_t n);
int m_copy(const sg_meta_src_t *s, uint64_t off, uint64_t n, const sg_meta_out_t *o);
int m_hash(crypto_hash_sha256_state *h, const sg_meta_src_t *s, uint64_t off, uint64_t n);
void m_finish(sg_meta_t *m);                            /* the mark from the items */

uint16_t m_be16(const uint8_t *p);
uint32_t m_be32(const uint8_t *p);
uint16_t m_le16(const uint8_t *p);
uint32_t m_le32(const uint8_t *p);

/* EXIF (a TIFF block) into m: the camera, dates, GPS, serials, thumbnail */
void m_exif(const uint8_t *tiff, size_t n, sg_meta_t *m);
/* an XMP packet: its location if it has one, else the packet as XMP */
void m_xmp(const uint8_t *x, size_t n, sg_meta_t *m);

/* the ISO media (MP4, MOV, M4A) and ZIP (OOXML, OpenDocument) parts */
int m_mp4_read(const sg_meta_src_t *s, sg_meta_t *m);
int m_mp4_clean(const sg_meta_src_t *s, const sg_meta_out_t *o);
int m_mp4_hash(const sg_meta_src_t *s, crypto_hash_sha256_state *h);
int m_zip_read(sg_ftype_t t, const sg_meta_src_t *s, sg_meta_t *m);
int m_zip_clean(sg_ftype_t t, const sg_meta_src_t *s, const sg_meta_out_t *o);
int m_zip_hash(sg_ftype_t t, const sg_meta_src_t *s, crypto_hash_sha256_state *h);
