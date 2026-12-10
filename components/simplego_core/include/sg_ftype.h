/**
 * SimpleGo - sg_ftype.h
 * Phone 18 addendum 4: what a file really is, from its first bytes (read
 * in memory while it is stored; never logged). The name's extension only
 * when the bytes say nothing.
 *
 * Copyright (C) 2026 Sascha Dämgen, IT & MORE Systems
 * SPDX-License-Identifier: AGPL-3.0
 */
#pragma once

#include <stddef.h>
#include <stdint.h>
#include <stdbool.h>
#include "sg_xftp.h"

/* How much of a file's start the type is read from (a ZIP's entry names
 * may lie a little further in) */
#define SG_FTYPE_HEAD   (64u * 1024u)

/* Stored in the vault's index: values never change */
typedef enum {
    SG_FT_UNCHECKED = 0,        /* not looked at yet (an index before addendum 4) */
    SG_FT_OTHER,                /* nothing recognised */
    SG_FT_JPEG,
    SG_FT_PNG,
    SG_FT_GIF,
    SG_FT_WEBP,
    SG_FT_HEIF,                 /* HEIC, HEIF, AVIF */
    SG_FT_MP4,                  /* MP4, MOV, M4V, 3GP */
    SG_FT_MKV,                  /* Matroska, WebM */
    SG_FT_PDF,
    SG_FT_DOCX,
    SG_FT_XLSX,
    SG_FT_PPTX,
    SG_FT_ODF,                  /* OpenDocument */
    SG_FT_EPUB,
    SG_FT_OLE,                  /* old Office */
    SG_FT_RTF,
    SG_FT_TEXT,                 /* UTF-8 text named .txt, .md, .csv */
    SG_FT_MP3,
    SG_FT_M4A,
    SG_FT_ZIP,                  /* an archive (Files) */
    SG_FT_OGG,                  /* addendum 5: Ogg (Vorbis, Opus) */
    SG_FT_FLAC,
    SG_FT_WAV,
    SG_FT_AAC,                  /* AAC in ADTS frames */
    SG_FT_COUNT
} sg_ftype_t;

/* The type of a file from its first n bytes (up to SG_FTYPE_HEAD) and, if
 * they say nothing, its name's extension (name may be NULL). n == 0: by
 * the name only. */
sg_ftype_t sg_ftype_sniff(const uint8_t *head, size_t n, const char *name);

/* Its vault area (sg_area_t): a voice message by the message's kind, all
 * else by the type: Photos, Videos, Audio, Documents, else Files */
int sg_ftype_area(sg_ftype_t t, sg_xftp_kind_t kind);

/* A short label ("JPEG", "PDF", "DOCX"); NULL for unchecked and other */
const char *sg_ftype_label(sg_ftype_t t);
