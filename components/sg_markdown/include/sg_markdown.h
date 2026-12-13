/**
 * SimpleGo - sg_markdown.h
 * Phone 19j: the SimpleX message format.
 *
 * A message is plain text; each client parses it into formats and renders
 * them. This is the parser of the SimpleX client, src/Simplex/Chat/Markdown.hs
 * (AGPL-3.0), ported to C: blocks first (headings, lists, quotes, code,
 * tables, rules, paragraphs), then the inline formats of each block's lines.
 * What the Phone does not have stays plain text: mentions, commands, phone
 * numbers, SimpleX names (all four are words here).
 *
 * No allocation: the caller gives the memory (sg_md_arena_size) and zeroes
 * it, it holds the message's text. No recursion, and every scan is bounded:
 * a hostile message costs quadratic time at most.
 *
 * Copyright (C) 2026 Sascha Dämgen, IT & MORE Systems
 * SPDX-License-Identifier: AGPL-3.0
 */
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* bytes of a message the parser reads; the rest is not looked at */
#define SG_MD_MAX_SRC       4096

typedef enum {
    SG_MD_PLAIN = 0,
    SG_MD_BOLD,             /* **x**, __x__ */
    SG_MD_ITALIC,           /* _x_, *x* (SimpleX's single star) */
    SG_MD_STRIKE,           /* ~x~, ~~x~~ */
    SG_MD_CODE,             /* `x` */
    SG_MD_SECRET,           /* #x# */
    SG_MD_SMALL,            /* !- x! */
    SG_MD_COLOR,            /* !1 x!, !red x!: color SG_MD_RED .. SG_MD_MAGENTA */
    SG_MD_LINK,             /* [x](url), <url>, a URL, a domain, an e-mail: url */
} sg_md_fmt_t;

typedef enum {
    SG_MD_RED = 1, SG_MD_GREEN, SG_MD_BLUE, SG_MD_YELLOW, SG_MD_CYAN, SG_MD_MAGENTA,
} sg_md_color_t;

/* A run of the visible text with one format (formats never nest) */
typedef struct {
    uint16_t off, len;              /* in doc->text; '\n' is a line break */
    uint16_t url_off, url_len;      /* SG_MD_LINK: the address, in doc->text */
    uint8_t fmt;                    /* sg_md_fmt_t */
    uint8_t color;                  /* SG_MD_COLOR */
} sg_md_span_t;

typedef enum {
    SG_MD_PARA = 0,
    SG_MD_HEADING,          /* level 1..6 */
    SG_MD_ITEM,             /* a list entry: level its depth, 0..6; mark "1." or "2)" (no mark: a bullet) */
    SG_MD_QUOTE,
    SG_MD_CODEBLOCK,        /* one plain span, lines kept as they are */
    SG_MD_TABLE,            /* cols, rows (the header is row 0); its cells follow as SG_MD_CELL */
    SG_MD_CELL,             /* level: column, row: row; align */
    SG_MD_RULE,
} sg_md_type_t;

typedef enum { SG_MD_ALIGN_NONE = 0, SG_MD_ALIGN_LEFT, SG_MD_ALIGN_CENTER, SG_MD_ALIGN_RIGHT } sg_md_align_t;

typedef struct {
    uint8_t type;                   /* sg_md_type_t */
    uint8_t level;
    uint8_t align;                  /* sg_md_align_t */
    uint8_t empty_before;           /* empty lines between this block and the one above */
    uint16_t first, n;              /* its spans: doc->span[first .. first + n) */
    uint16_t mark_off, mark_len;    /* SG_MD_ITEM: the number as written, in doc->text */
    uint16_t cols, rows;            /* SG_MD_TABLE; SG_MD_CELL: rows its row */
} sg_md_block_t;

typedef struct {
    const char *text;               /* the visible text of the spans, marks and addresses */
    size_t text_len;
    const sg_md_span_t *span;
    int n_span;
    const sg_md_block_t *block;
    int n_block;
    bool formatted;                 /* false: the message shows as it was written */
} sg_md_doc_t;

/** The bytes sg_md_parse needs for a message of len bytes */
size_t sg_md_arena_size(size_t len);

/** Parse src (len bytes, at most SG_MD_MAX_SRC of them) into doc, which
 *  points into arena (arena_size bytes, any alignment). False: arena too
 *  small or an argument missing (doc is then empty). Never fails on any
 *  input. */
bool sg_md_parse(const char *src, size_t len, void *arena, size_t arena_size, sg_md_doc_t *doc);

/** doc as one line of plain text without the markup, for a preview: blocks
 *  and lines joined by spaces, a secret as secret (a word, or a marker the
 *  caller replaces). Writes at most cap - 1 bytes, cut at a UTF-8
 *  character, terminated; returns the length written. */
size_t sg_md_plain(const sg_md_doc_t *doc, const char *secret, char *out, size_t cap);

#ifdef __cplusplus
}
#endif
