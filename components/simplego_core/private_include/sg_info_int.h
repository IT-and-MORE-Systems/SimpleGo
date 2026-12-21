/**
 * SimpleGo - sg_info_int.h
 * Phone 24d: the core's side of info records (simplego_core.h, "INFO
 * RECORDS"): writing them. Kept apart from the chat code so the host
 * tests read and write the same records the device does.
 *
 * Copyright (C) 2026 Sascha Dämgen, IT & MORE Systems
 * SPDX-License-Identifier: AGPL-3.0
 */
#ifndef SG_INFO_INT_H
#define SG_INFO_INT_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define SG_INFO_SEP '\x1f'

/** A parameter into a record at o (dst holds cap bytes with the NUL): the
 *  separator, then src with UTF-8 kept whole and control characters (but a
 *  newline if keep_nl) as spaces. Returns the new length. */
size_t sg_info_param(char *dst, size_t o, size_t cap, const char *src, bool keep_nl);

/** What a file's record 'F' holds */
typedef struct {
    const char *name;           /* the file's name: kept as sg_name_fit (file) to SG_INFO_NAME_MAX */
    uint64_t size;
    const char *caption;        /* NULL or "": none */
    const char *kind;           /* "image", "voice", "video", "file" */
    int32_t duration;           /* voice and video: seconds; -1 none (not written for others) */
    char sent_plan;             /* SG_INFO_SENT_*; NONE: no send record */
    uint8_t sent_mark;
    uint8_t sent_categories;
} sg_info_file_t;

/** The record of a file into out (cap bytes with the NUL). Returns its
 *  length; 0 if cap is too small for the record's fixed part. */
size_t sg_info_file_record(char *out, size_t cap, const sg_info_file_t *f);

#ifdef __cplusplus
}
#endif

#endif /* SG_INFO_INT_H */
