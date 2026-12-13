/**
 * SimpleGo - sg_markdown.c
 * Phone 19j: the SimpleX message format (see sg_markdown.h). A port of
 * src/Simplex/Chat/Markdown.hs of the SimpleX client (AGPL-3.0), function
 * by function; the names in the comments are the upstream parsers.
 *
 * Copyright (C) 2026 Sascha Dämgen, IT & MORE Systems
 * SPDX-License-Identifier: AGPL-3.0
 */
#include "sg_markdown.h"

#include <string.h>

#define MAX_TICKS       32      /* code fences inline: longer runs are not cached */
#define MAX_DEPTH       7       /* maxListDepth */

typedef struct {
    const char *p;              /* a line without its end */
    uint16_t len;
    uint8_t eol;                /* 0 the text ends here, 1 "\n", 2 "\r\n" */
} line_t;

typedef struct {
    /* out */
    char *text;
    size_t text_len, text_cap;
    sg_md_span_t *span;
    int n_span, cap_span;
    sg_md_block_t *block;
    int n_block, cap_block;
    bool formatted;
    bool full;                  /* out of room (the arena was too small) */
    /* the block's spans start here: no merge into an earlier block's */
    int first;
    /* scratch: lines, and the joined lines of one inline run */
    line_t *line;
    int n_line;
    char *run;
    /* the inline run being parsed, and for each length of a back-tick run
     * the position from which no closing run of it exists (bounded scans) */
    const char *s;
    int n;
    int no_close_line[MAX_TICKS];       /* code_text: within the line */
    int no_close_all[MAX_TICKS];        /* code_span: within the run */
    int line_end_from, line_end;        /* code_text: the line of the cache */
} md_t;

/* ======================================================================
 * characters
 * ====================================================================*/

/* the code point at s[i] (n bytes in all), *len its bytes */
static uint32_t cp_at(const char *s, int n, int i, int *len)
{
    const unsigned char *u = (const unsigned char *)s + i;
    int left = n - i;
    uint32_t c = u[0];
    *len = 1;
    if (c < 0x80) return c;
    if ((c & 0xE0) == 0xC0 && left >= 2 && (u[1] & 0xC0) == 0x80) {
        *len = 2;
        return ((c & 0x1F) << 6) | (u[1] & 0x3F);
    }
    if ((c & 0xF0) == 0xE0 && left >= 3 && (u[1] & 0xC0) == 0x80 && (u[2] & 0xC0) == 0x80) {
        *len = 3;
        return ((c & 0x0F) << 12) | ((u[1] & 0x3F) << 6) | (u[2] & 0x3F);
    }
    if ((c & 0xF8) == 0xF0 && left >= 4 && (u[1] & 0xC0) == 0x80 && (u[2] & 0xC0) == 0x80 &&
        (u[3] & 0xC0) == 0x80) {
        *len = 4;
        return ((c & 0x07) << 18) | ((u[1] & 0x3F) << 12) | ((u[2] & 0x3F) << 6) | (u[3] & 0x3F);
    }
    return 0xFFFD;
}

/* the code point that ends before s[i] */
static uint32_t cp_before(const char *s, int i)
{
    int j = i - 1;
    while (j > 0 && i - j < 4 && ((unsigned char)s[j] & 0xC0) == 0x80) j--;
    int len;
    return cp_at(s, i, j, &len);
}

/* isSpace */
static bool is_space(uint32_t c)
{
    return c == ' ' || (c >= '\t' && c <= '\r') || c == 0xA0 || c == 0x1680 || (c >= 0x2000 && c <= 0x200A) ||
           c == 0x202F || c == 0x205F || c == 0x3000;
}

static bool is_alpha(uint32_t c)
{
    return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z');
}

static bool is_digit(uint32_t c)
{
    return c >= '0' && c <= '9';
}

/* isAlphaNum: ASCII, and letters of other scripts (not their punctuation) */
static bool is_punct(uint32_t c);
static bool is_alnum(uint32_t c)
{
    if (c < 0x80) return is_alpha(c) || is_digit(c);
    return !is_space(c) && !is_punct(c) && c >= 0xC0 && c != 0xD7 && c != 0xF7 && c < 0x2000;
}

/* isPunctuation (the symbols $+<=>^`|~ are not punctuation) */
static bool is_punct(uint32_t c)
{
    if (c < 0x80) return c && strchr("!\"#%&'()*,-./:;?@[\\]_{}", (int)c) != NULL;
    return c == 0xA1 || c == 0xA7 || c == 0xAB || c == 0xB6 || c == 0xB7 || c == 0xBB || c == 0xBF ||
           (c >= 0x2010 && c <= 0x2027) || (c >= 0x2030 && c <= 0x205E) || (c >= 0x3001 && c <= 0x3003);
}

static bool is_indent(char c)
{
    return c == ' ' || c == '\t';
}

/* isBlank */
static bool is_blank(const char *s, int n)
{
    for (int i = 0; i < n;) {
        int len;
        if (!is_space(cp_at(s, n, i, &len))) return false;
        i += len;
    }
    return true;
}

static bool space_at(const char *s, int n, int i)
{
    int len;
    return i < n && is_space(cp_at(s, n, i, &len));
}

/* s[a..b) is empty or starts or ends with a space */
static bool edge_space(const char *s, int a, int b)
{
    return b <= a || space_at(s, b, a) || is_space(cp_before(s, b));
}

/* ======================================================================
 * output
 * ====================================================================*/

/* n bytes into the text pool; their offset (0 and full if no room) */
static uint16_t put(md_t *m, const char *s, int n)
{
    if (n < 0 || m->text_len + (size_t)n + 1 > m->text_cap) {
        m->full = true;
        return 0;
    }
    uint16_t off = (uint16_t)m->text_len;
    memcpy(m->text + m->text_len, s, (size_t)n);
    m->text_len += (size_t)n;
    return off;
}

/* a span of s[0..n) in the current block; plain ones and equal formats
 * that follow each other are one */
static void span_add(md_t *m, int fmt, int color, const char *s, int n, const char *url, int url_n)
{
    if (n <= 0) return;
    if (fmt != SG_MD_PLAIN) m->formatted = true;
    if (fmt != SG_MD_LINK && m->n_span > m->first) {
        sg_md_span_t *last = &m->span[m->n_span - 1];
        if (last->fmt == fmt && last->color == color && (size_t)last->off + last->len == m->text_len) {
            put(m, s, n);
            if (!m->full) last->len = (uint16_t)(last->len + n);
            return;
        }
    }
    if (m->n_span >= m->cap_span) {
        m->full = true;
        return;
    }
    sg_md_span_t sp = { 0 };
    sp.fmt = (uint8_t)fmt;
    sp.color = (uint8_t)color;
    sp.off = put(m, s, n);
    sp.len = (uint16_t)n;
    if (url_n > 0) {
        sp.url_off = put(m, url, url_n);
        sp.url_len = (uint16_t)url_n;
    }
    if (!m->full) m->span[m->n_span++] = sp;
}

static void plain(md_t *m, const char *s, int n)
{
    span_add(m, SG_MD_PLAIN, 0, s, n, NULL, 0);
}

static sg_md_block_t *block_add(md_t *m, int type)
{
    if (m->n_block >= m->cap_block) {
        m->full = true;
        return NULL;
    }
    sg_md_block_t *b = &m->block[m->n_block++];
    memset(b, 0, sizeof(*b));
    b->type = (uint8_t)type;
    b->first = (uint16_t)m->n_span;
    m->first = m->n_span;
    return b;
}

static void block_done(md_t *m, sg_md_block_t *b)
{
    if (b) b->n = (uint16_t)(m->n_span - b->first);
}

/* ======================================================================
 * links
 * ====================================================================*/

/* parseUri: http or https with an authority whose host has a dot */
static bool is_web_uri(const char *s, int n)
{
    int i;
    if (n > 7 && memcmp(s, "http://", 7) == 0) i = 7;
    else if (n > 8 && memcmp(s, "https://", 8) == 0) i = 8;
    else return false;
    int end = i;
    for (; end < n && s[end] != '/' && s[end] != '?' && s[end] != '#'; end++) {
        if ((unsigned char)s[end] <= ' ') return false;
    }
    for (int k = end - 1; k >= i; k--) {
        if (s[k] == '@') {
            i = k + 1;
            break;
        }
    }
    for (int k = i; k < end; k++) {
        if (s[k] == ':') {
            end = k;
            break;
        }
    }
    for (int k = i; k < end; k++) {
        if (s[k] == '.') return true;
    }
    return false;
}

/* isDomain: what is likely to be a domain, not all valid domain names */
static bool is_domain(const char *s, int n)
{
    int dot[2], nd = 0;
    for (int i = 0; i < n; i++) {
        if (s[i] != '.') continue;
        if (nd == 2) return false;
        dot[nd++] = i;
    }
    if (nd == 0) return false;
    int name_a = nd == 2 ? dot[0] + 1 : 0, name_b = nd == 2 ? dot[1] : dot[0];
    if (nd == 2 && (dot[0] < 3 || dot[0] > 8)) return false;
    int tld_a = name_b + 1, name_n = name_b - name_a, tld_n = n - tld_a;
    if (name_n < 1 || name_n > 24 || tld_n < 2 || tld_n > 8) return false;
    for (int i = name_a; i < name_b; i++) {
        if (!is_alpha((unsigned char)s[i])) return false;
    }
    for (int i = tld_a; i < n; i++) {
        if (s[i] < 'a' || s[i] > 'z') return false;
    }
    return true;
}

static bool is_atext(char c)
{
    return is_alpha((unsigned char)c) || is_digit((unsigned char)c) || (c && strchr("!#$%&'*+-/=?^_`{|}~", c));
}

/* isEmail: one '@', dot-atoms on both sides */
static bool is_email(const char *s, int n)
{
    int at = -1;
    for (int i = 0; i < n; i++) {
        if (s[i] != '@') continue;
        if (at >= 0) return false;
        at = i;
    }
    if (at <= 0 || at >= n - 1) return false;
    for (int i = 0; i < n; i++) {
        if (i == at) continue;
        if (s[i] == '.') {
            if (i == 0 || i == n - 1 || i == at - 1 || i == at + 1 || s[i + 1] == '.') return false;
        } else if (i < at) {
            if (!is_atext(s[i])) return false;
        } else if (!is_alpha((unsigned char)s[i]) && !is_digit((unsigned char)s[i]) && s[i] != '-') {
            return false;
        }
    }
    return true;
}

/* linkEndLength: punctuation at the end of a word that is not its link */
static int link_end(const char *s, int n)
{
    int unmatched = 0;
    for (int i = 0; i < n; i++) unmatched += s[i] == ')' ? 1 : s[i] == '(' ? -1 : 0;
    int cut = 0;
    while (cut < n) {
        int e = n - cut;
        uint32_t c = cp_before(s, e);
        int len = 1;
        while (e - len > 0 && len < 4 && ((unsigned char)s[e - len] & 0xC0) == 0x80) len++;
        if (is_punct(c) && c != '/' && c != ')' && c != '_' && c != '!') cut += len;
        else if (c == ')' && unmatched > 0) {
            unmatched--;
            cut += len;
        } else break;
    }
    return cut;
}

/* linkMD: s is a link (emitted, its trailing punctuation plain) */
static bool link_word(md_t *m, const char *s, int n)
{
    int tail = link_end(s, n), k = n - tail;
    bool is_uri = k >= 10 && ((memcmp(s, "http://", 7) == 0) || (memcmp(s, "https://", 8) == 0) ||
                              (memcmp(s, "simplex:/", 9) == 0));
    bool link = is_uri ? is_web_uri(s, k) : is_domain(s, k) || is_email(s, k);
    if (!link) return false;
    span_add(m, SG_MD_LINK, 0, s, k, s, k);
    plain(m, s + k, tail);
    return true;
}

/* wordMD: a word, a link, or a link in parentheses */
static void word_md(md_t *m, const char *s, int n)
{
    if (link_word(m, s, n)) return;
    const char *par = memchr(s, '(', (size_t)n);
    if (par) {
        int a = (int)(par - s), b = a;
        while (b < n && s[b] == '(') b++;
        int mark = m->n_span;
        size_t len_mark = m->text_len;
        uint16_t last_len = mark > m->first ? m->span[mark - 1].len : 0;
        plain(m, s, b);
        if (link_word(m, s + b, n - b)) return;
        /* no link after all: the word as one */
        m->n_span = mark;
        m->text_len = len_mark;
        if (mark > m->first) m->span[mark - 1].len = last_len;
    }
    plain(m, s, n);
}

/* ======================================================================
 * inline formats (markdownP)
 * ====================================================================*/

static int run_of(const md_t *m, int p, char c)
{
    int q = p;
    while (q < m->n && m->s[q] == c) q++;
    return q - p;
}

static bool is_escape(const md_t *m, int p)
{
    if (p + 1 >= m->n || m->s[p] != '\\') return false;
    unsigned char c = (unsigned char)m->s[p + 1];
    return c > ' ' && c < 0x7F && !is_alpha(c) && !is_digit(c);       /* ASCII punctuation or symbol */
}

/* wordP: up to a space, a line end or an escape */
static int word(md_t *m, int p)
{
    int q = p;
    while (q < m->n && m->s[q] != ' ' && m->s[q] != '\n' && !(m->s[q] == '\\' && is_escape(m, q))) q++;
    if (q == p) q = p + 1;      /* never stands still */
    word_md(m, m->s + p, q - p);
    return q;
}

/* the end of the line holding p (code_text), found once per line */
static int line_end_of(md_t *m, int p)
{
    if (p >= m->line_end_from && p <= m->line_end) return m->line_end;
    const char *nl = memchr(m->s + p, '\n', (size_t)(m->n - p));
    m->line_end_from = p;
    m->line_end = nl ? (int)(nl - m->s) : m->n;
    for (int i = 0; i < MAX_TICKS; i++) m->no_close_line[i] = m->n + 1;
    return m->line_end;
}

/* codeTextP: a code run inside another format, its end (only the ticks if
 * it does not close on its line) */
static int code_text(md_t *m, int p)
{
    int k = run_of(m, p, '`');
    int end = line_end_of(m, p);
    if (k < MAX_TICKS && p >= m->no_close_line[k]) return p + k;
    for (int u = p + k; u < end;) {
        if (m->s[u] != '`') {
            u++;
            continue;
        }
        int r = run_of(m, u, '`');
        if (r == k) return u + k;
        u += r;
    }
    if (k < MAX_TICKS) m->no_close_line[k] = p;
    return p + k;
}

/* codeSpanP */
static int code_span(md_t *m, int p)
{
    int k = run_of(m, p, '`');
    if (k >= MAX_TICKS || p < m->no_close_all[k]) {
        for (int u = p + k; u < m->n;) {
            if (m->s[u] != '`') {
                u++;
                continue;
            }
            int r = run_of(m, u, '`');
            if (r == k) {
                int a = p + k, b = u;
                /* stripSpaces */
                if (b - a >= 2 && m->s[a] == ' ' && m->s[b - 1] == ' ') {
                    for (int i = a; i < b; i++) {
                        if (m->s[i] != ' ') {
                            a++;
                            b--;
                            break;
                        }
                    }
                }
                m->formatted = true;
                span_add(m, SG_MD_CODE, 0, m->s + a, b - a, NULL, 0);
                return u + k;
            }
            u += r;
        }
        if (k < MAX_TICKS) m->no_close_all[k] = p;
    }
    plain(m, m->s + p, k);
    return p + k;
}

/* notClosingBefore c: the character at i keeps a delimiter from closing */
static bool not_closing_before(const md_t *m, char c, int i)
{
    if (i >= m->n) return false;
    if (m->s[i] == c) return true;
    int len;
    return c == '_' && is_alnum(cp_at(m->s, m->n, i, &len));
}

/* doubleP: **x**, __x__, ~~x~~; -1 if not */
static int double_format(md_t *m, int p, char c, int fmt)
{
    if (p + 1 >= m->n || m->s[p + 1] != c) return -1;
    int r = p + 2;
    while (r < m->n && m->s[r] != c) r = m->s[r] == '`' ? code_text(m, r) : r + 1;
    if (r + 1 >= m->n || m->s[r] != c || m->s[r + 1] != c) return -1;
    if (not_closing_before(m, c, r + 2) || edge_space(m->s, p + 2, r)) return -1;
    span_add(m, fmt, 0, m->s + p + 2, r - (p + 2), NULL, 0);
    return r + 2;
}

/* formattedP: *x*, _x_, ~x~; always consumes */
static int formatted(md_t *m, int p, char c, int fmt)
{
    int q = p + 1, r = q;
    while (r < m->n) {
        char x = m->s[r];
        if (x == '\n') break;
        if (x == '`') {
            r = code_text(m, r);
        } else if (x == c) {
            /* delimitersP: a run of them, or one that cannot close */
            int k = run_of(m, r, c);
            if (k > 1) r += k;
            else if (not_closing_before(m, c, r + 1)) r++;
            else break;
        } else {
            r++;
        }
    }
    if (r < m->n && m->s[r] == c) {
        /* md: a space inside the delimiters is no format */
        if (r == q || m->s[q] == ' ' || m->s[r - 1] == ' ') plain(m, m->s + p, r + 1 - p);
        else span_add(m, fmt, 0, m->s + q, r - q, NULL, 0);
        return r + 1;
    }
    /* openedP: across one line break */
    int t = q;
    while (t < m->n && m->s[t] != c && m->s[t] != '\n') t++;
    if (t < m->n && m->s[t] == '\n') {
        int u = t + 1;
        while (u < m->n && m->s[u] != c) u++;
        if (u < m->n && t > q && !space_at(m->s, t, q) && !is_space(cp_before(m->s, u))) {
            span_add(m, fmt, 0, m->s + q, u - q, NULL, 0);
            return u + 1;
        }
    }
    plain(m, m->s + p, t - p);
    return t;
}

/* secretP after the first '#': #x# ; -1 if not */
static int secret(md_t *m, int p)
{
    int q = p + 1;
    int b = run_of(m, q, '#');
    int s = q + b, e = s;
    while (e < m->n && m->s[e] != '#') e++;
    int a = run_of(m, e, '#');
    if (a == 0 || edge_space(m->s, s, e)) return -1;
    /* all but the last '#' of what follows the first one */
    span_add(m, SG_MD_SECRET, 0, m->s + q, b + (e - s) + a - 1, NULL, 0);
    return e + a;
}

/* styledP: !- small!, !1 red!, !red red!; -1 if not */
static int styled(md_t *m, int p)
{
    static const struct {
        char c;
        const char *rest;
        uint8_t color;
    } names[] = {
        { 'r', "ed", SG_MD_RED }, { 'g', "reen", SG_MD_GREEN }, { 'b', "lue", SG_MD_BLUE },
        { 'y', "ellow", SG_MD_YELLOW }, { 'c', "yan", SG_MD_CYAN }, { 'm', "agenta", SG_MD_MAGENTA },
    };
    int q = p + 1, color = 0;
    if (q >= m->n) return -1;
    char c = m->s[q];
    if (c == '-') {
        q++;
    } else if (c >= '1' && c <= '6') {
        color = c - '0';
        q++;
    } else {
        for (size_t i = 0; i < sizeof(names) / sizeof(names[0]); i++) {
            if (names[i].c != c) continue;
            color = names[i].color;
            q++;
            int rn = (int)strlen(names[i].rest);
            if (m->n - q >= rn && memcmp(m->s + q, names[i].rest, (size_t)rn) == 0) q += rn;
            break;
        }
        if (!color) return -1;
    }
    /* one space, not a line break */
    int len;
    if (q >= m->n || m->s[q] == '\n' || !is_space(cp_at(m->s, m->n, q, &len))) return -1;
    q += len;
    int a = q, e = q;
    while (e < m->n && m->s[e] != '!' && !space_at(m->s, m->n, e)) e++;
    if (e == a) return -1;
    while (e < m->n && m->s[e] != '!') e++;
    if (e >= m->n || is_space(cp_before(m->s, e))) return -1;
    span_add(m, color ? SG_MD_COLOR : SG_MD_SMALL, color, m->s + a, e - a, NULL, 0);
    return e + 1;
}

/* sowLinkP: [text](url); -1 if not */
static int text_link(md_t *m, int p)
{
    int t = p + 1, te = t;
    while (te < m->n && m->s[te] != ']' && m->s[te] != '[' && m->s[te] != '\n') te++;
    if (te == t || te >= m->n || m->s[te] != ']') return -1;
    if (te + 1 >= m->n || m->s[te + 1] != '(') return -1;
    int l = te + 2, le = l;
    while (le < m->n && m->s[le] != ')' && !space_at(m->s, m->n, le)) le++;
    if (le == l || le >= m->n || m->s[le] != ')') return -1;
    int tn = te - t, ln = le - l;
    /* punctuation in the text: it must be the address (no spoofing) */
    bool punct = false;
    for (int i = t; i < te;) {
        int len;
        uint32_t c = cp_at(m->s, te, i, &len);
        if (is_punct(c) && c != '-' && c != '_') punct = true;
        i += len;
    }
    bool same = tn == ln && memcmp(m->s + t, m->s + l, (size_t)ln) == 0;
    bool https = ln == tn + 8 && memcmp(m->s + l, "https://", 8) == 0 && memcmp(m->s + l + 8, m->s + t, (size_t)tn) == 0;
    if (punct && !same && !https) return -1;
    bool simplex = ln > 9 && memcmp(m->s + l, "simplex:/", 9) == 0;
    if (!simplex && !is_web_uri(m->s + l, ln)) return -1;
    span_add(m, SG_MD_LINK, 0, m->s + t, tn, m->s + l, ln);
    return le + 1;
}

/* autolinkP: <url>, <e-mail>; -1 if not */
static int auto_link(md_t *m, int p)
{
    int l = p + 1, e = l;
    while (e < m->n && m->s[e] != '>' && m->s[e] != '<' && !space_at(m->s, m->n, e)) e++;
    if (e == l || e >= m->n || m->s[e] != '>') return -1;
    if (!is_email(m->s + l, e - l) && !is_web_uri(m->s + l, e - l)) return -1;
    span_add(m, SG_MD_LINK, 0, m->s + l, e - l, m->s + l, e - l);
    return e + 1;
}

/* markdownP over s[0..n): spans of the current block */
static void inline_run(md_t *m, const char *s, int n)
{
    m->s = s;
    m->n = n;
    m->line_end_from = 1;
    m->line_end = 0;
    for (int i = 0; i < MAX_TICKS; i++) m->no_close_all[i] = n + 1;
    for (int p = 0; p < n && !m->full;) {
        char c = s[p];
        int q = -1;
        switch (c) {
        case ' ':
            q = p + run_of(m, p, ' ');
            plain(m, s + p, q - p);
            break;
        case '\n':
            plain(m, s + p, 1);
            q = p + 1;
            break;
        case '*':
            q = double_format(m, p, '*', SG_MD_BOLD);
            if (q < 0) q = formatted(m, p, '*', SG_MD_ITALIC);
            break;
        case '_':
            q = double_format(m, p, '_', SG_MD_BOLD);
            if (q < 0) q = formatted(m, p, '_', SG_MD_ITALIC);
            break;
        case '~':
            q = double_format(m, p, '~', SG_MD_STRIKE);
            if (q < 0) q = formatted(m, p, '~', SG_MD_STRIKE);
            break;
        case '`':
            q = code_span(m, p);
            break;
        case '#':
            q = secret(m, p);
            if (q < 0) {
                /* secretFallback (and a SimpleX name, a word here) */
                for (q = p + 1; q < n && s[q] != ' ' && s[q] != '\n'; q++) {
                }
                plain(m, s + p, q - p);
            }
            break;
        case '!':
            q = styled(m, p);
            break;
        case '[':
            q = text_link(m, p);
            break;
        case '<':
            q = auto_link(m, p);
            break;
        case '\\':
            if (is_escape(m, p)) {
                m->formatted = true;            /* the backslash goes */
                plain(m, s + p + 1, 1);
                q = p + 2;
            }
            break;
        default:
            break;
        }
        if (q < 0) q = word(m, p);
        p = q > p ? q : p + 1;
    }
}

/* ======================================================================
 * block marks (documentP)
 * ====================================================================*/

static int indent_len(const line_t *l)
{
    int i = 0;
    while (i < l->len && is_indent(l->p[i])) i++;
    return i;
}

/* indentColumn */
static int column(const char *s, int n)
{
    int col = 0;
    for (int i = 0; i < n; i++) col = s[i] == '\t' ? (col / 4 + 1) * 4 : col + 1;
    return col;
}

typedef struct {
    int level;                  /* heading */
    int off;                    /* where its content starts */
    int column;                 /* of a list marker or a fence */
    int num_off, num_len;       /* a list number with its '.' or ')' */
    char ch;                    /* fence */
    int ticks;
} mark_t;

/* headingMarkP */
static bool heading_mark(const line_t *l, mark_t *k)
{
    int i = indent_len(l), h = 0;
    while (i + h < l->len && l->p[i + h] == '#') h++;
    if (h < 1 || h > 6 || i + h >= l->len || l->p[i + h] != ' ') return false;
    int j = i + h + 1;
    while (j < l->len && is_indent(l->p[j])) j++;
    if (is_blank(l->p + j, l->len - j)) return false;
    k->level = h;
    k->off = j;
    return true;
}

/* headingClosing: "# a #" without the closing hashes; the content's end */
static int heading_end(const char *s, int n)
{
    int t = n;
    while (t > 0 && is_indent(s[t - 1])) t--;
    int h = t;
    while (h > 0 && s[h - 1] == '#') h--;
    if (h == t || h == 0 || !is_indent(s[h - 1])) return n;
    int e = h;
    while (e > 0 && is_indent(s[e - 1])) e--;
    return is_blank(s, e) ? n : e;
}

/* isRule */
static bool is_rule(const line_t *l)
{
    char c = 0;
    int count = 0;
    for (int i = 0; i < l->len; i++) {
        char x = l->p[i];
        if (is_indent(x)) continue;
        if (!c) c = x;
        if (x != c) return false;
        count++;
    }
    return count >= 3 && (c == '-' || c == '*' || c == '_');
}

/* listMarkP */
static bool list_mark(const line_t *l, mark_t *k)
{
    int i = indent_len(l), j = i;
    k->num_len = 0;
    if (j < l->len && (l->p[j] == '-' || l->p[j] == '*' || l->p[j] == '+')) {
        j++;
    } else {
        int d = 0;
        while (j < l->len && is_digit((unsigned char)l->p[j])) {
            j++;
            d++;
        }
        if (d < 1 || d > 9 || j >= l->len || (l->p[j] != '.' && l->p[j] != ')')) return false;
        j++;
        k->num_off = i;
        k->num_len = j - i;
    }
    if (j >= l->len || l->p[j] != ' ') return false;
    j++;
    if (is_blank(l->p + j, l->len - j)) return false;
    k->column = column(l->p, i);
    k->off = j;
    return true;
}

/* quoteMarkP: k->off after the mark */
static bool quote_mark(const line_t *l, mark_t *k)
{
    int i = indent_len(l);
    if (i >= l->len || l->p[i] != '>') return false;
    i++;
    if (i < l->len) {
        if (!is_indent(l->p[i])) return false;
        i++;
    }
    k->off = i;
    return true;
}

/* quoteTextP: a quote line with text */
static bool quote_text(const line_t *l, mark_t *k)
{
    return quote_mark(l, k) && !is_blank(l->p + k->off, l->len - k->off);
}

/* blankQuoteLineP */
static bool quote_blank(const line_t *l)
{
    mark_t k;
    if (!quote_mark(l, &k)) return false;
    for (int i = k.off; i < l->len; i++) {
        if (!is_indent(l->p[i])) return false;
    }
    return true;
}

/* fenceLine */
static bool fence_line(const line_t *l, mark_t *k)
{
    int i = indent_len(l);
    if (i >= l->len || (l->p[i] != '`' && l->p[i] != '~')) return false;
    char ch = l->p[i];
    int t = i;
    while (t < l->len && l->p[t] == ch) t++;
    if (t - i < 3) return false;
    if (ch == '`' && memchr(l->p + t, '`', (size_t)(l->len - t))) return false;
    k->column = column(l->p, i);
    k->ticks = t - i;
    k->ch = ch;
    return true;
}

static bool closing_fence(const line_t *l, const mark_t *f)
{
    int i = indent_len(l), t = i;
    while (t < l->len && l->p[t] == f->ch) t++;
    return t - i >= f->ticks && is_blank(l->p + t, l->len - t);
}

/* underlineLevel: "===" under a paragraph */
static bool underline(const line_t *l)
{
    int i = indent_len(l), e = l->len;
    while (e > i && is_space((unsigned char)l->p[e - 1])) e--;
    if (e <= i) return false;
    for (; i < e; i++) {
        if (l->p[i] != '=') return false;
    }
    return true;
}

/* ---- tables ---- */

/* tableLine: the body between the optional outer pipes */
static void table_body(const line_t *l, int *a, int *b)
{
    int i = indent_len(l);
    if (i < l->len && l->p[i] == '|') i++;
    int e = l->len;
    while (e > i && is_space((unsigned char)l->p[e - 1])) e--;
    if (e > i && l->p[e - 1] == '|') e--;
    *a = i;
    *b = e;
}

/* the cell starting at *pos of body [.., b), its end; *pos the next one
 * (past b when there is none). join: the rest of the row is this cell */
static void cell_at(const line_t *l, int *pos, int b, bool join, int *ca, int *cb)
{
    int i = *pos, e = i;
    while (e < b && (join || l->p[e] != '|')) e++;
    *ca = i;
    *cb = e;
    *pos = e + 1;
}

static int cell_count(const line_t *l)
{
    int a, b, n = 1;
    table_body(l, &a, &b);
    for (int i = a; i < b; i++) n += l->p[i] == '|';
    return n;
}

static void trim(const char *s, int *a, int *b)
{
    while (*a < *b) {
        int len;
        if (!is_space(cp_at(s, *b, *a, &len))) break;
        *a += len;
    }
    while (*b > *a && is_space((unsigned char)s[*b - 1])) (*b)--;
}

/* delimiterRow: one cell; its alignment or -1 */
static int align_of(const char *s, int a, int b)
{
    trim(s, &a, &b);
    bool left = a < b && s[a] == ':';
    if (left) a++;
    bool right = a < b && s[b - 1] == ':';
    if (right) b--;
    if (a >= b) return -1;
    for (int i = a; i < b; i++) {
        if (s[i] != '-') return -1;
    }
    return left && right ? SG_MD_ALIGN_CENTER : right ? SG_MD_ALIGN_RIGHT : left ? SG_MD_ALIGN_LEFT
                                                                              : SG_MD_ALIGN_NONE;
}

/* tableStart */
static bool table_start(const md_t *m, int i, int *cols)
{
    if (i + 1 >= m->n_line || !m->line[i].eol) return false;
    const line_t *h = &m->line[i], *d = &m->line[i + 1];
    if (!memchr(h->p, '|', h->len) || !memchr(d->p, '|', d->len)) return false;
    int a, b, pos, n = 0;
    table_body(d, &a, &b);
    pos = a;
    do {
        int ca, cb;
        cell_at(d, &pos, b, false, &ca, &cb);
        if (align_of(d->p, ca, cb) < 0) return false;
        n++;
    } while (pos <= b);
    if (cell_count(h) != n) return false;
    *cols = n;
    return true;
}

/* blockStartP */
static bool block_start(const md_t *m, int i)
{
    const line_t *l = &m->line[i];
    mark_t k;
    int cols;
    if (table_start(m, i, &cols)) return true;
    if (fence_line(l, &k) && l->eol) return true;
    if (heading_mark(l, &k) || is_rule(l) || list_mark(l, &k)) return true;
    if (quote_text(l, &k)) return true;
    return quote_blank(l) && l->eol && i + 1 < m->n_line && quote_text(&m->line[i + 1], &k);
}

/* ======================================================================
 * blocks
 * ====================================================================*/

/* one inline run of line content [off, len) */
static void line_inline(md_t *m, const line_t *l, int off, int len)
{
    inline_run(m, l->p + off, len - off);
}

/* a line of a block after its breaks: the content, and what a hard break
 * at its end removes (breakAfter) */
typedef struct {
    int off, len;
} part_t;

static part_t part_after(md_t *m, const line_t *l, int off, int len, bool next_blank)
{
    part_t p = { off, len };
    if (next_blank || is_blank(l->p + off, len - off)) return p;
    int spaces = 0;
    while (p.len - spaces > off && l->p[p.len - spaces - 1] == ' ') spaces++;
    if (spaces >= 2) {
        p.len -= spaces;
        return p;
    }
    int back = 0;
    while (p.len - back > off && l->p[p.len - back - 1] == '\\') back++;
    if (back & 1) {
        p.len--;
        m->formatted = true;
    }
    return p;
}

/* the content of line i of a block as inline_lines sees it */
typedef part_t (*line_part_t)(const md_t *m, int i, int first_off);

static part_t part_para(const md_t *m, int i, int first_off)
{
    (void)first_off;
    return (part_t){ 0, m->line[i].len };
}

static part_t part_item(const md_t *m, int i, int first_off)
{
    const line_t *l = &m->line[i];
    return (part_t){ first_off >= 0 ? first_off : indent_len(l), l->len };
}

static part_t part_quote(const md_t *m, int i, int first_off)
{
    (void)first_off;
    mark_t k = { 0 };
    const line_t *l = &m->line[i];
    if (quote_text(l, &k)) return (part_t){ k.off, l->len };
    return (part_t){ 0, 0 };
}

/* inlineLines: lines a..b-1, each run of non-blank lines parsed as one */
static void inline_lines(md_t *m, int a, int b, int first_off, line_part_t of)
{
    int rn = 0;
    for (int i = a; i < b; i++) {
        const line_t *l = &m->line[i];
        part_t p = of(m, i, i == a ? first_off : -1);
        bool blank = is_blank(l->p + p.off, p.len - p.off);
        if (i + 1 < b) {
            part_t nx = of(m, i + 1, -1);
            bool nb = is_blank(m->line[i + 1].p + nx.off, nx.len - nx.off);
            p = part_after(m, l, p.off, p.len, nb);
        }
        if (blank) {
            if (rn) {
                inline_run(m, m->run, rn);
                plain(m, "\n", 1);
                rn = 0;
            }
            plain(m, l->p + p.off, p.len - p.off);
            if (i + 1 < b) plain(m, "\n", 1);
            continue;
        }
        if (rn) m->run[rn++] = '\n';
        memcpy(m->run + rn, l->p + p.off, (size_t)(p.len - p.off));
        rn += p.len - p.off;
    }
    if (rn) inline_run(m, m->run, rn);
}

static int table_block(md_t *m, int i, int cols)
{
    sg_md_block_t *t = block_add(m, SG_MD_TABLE);
    if (!t) return m->n_line;
    int ti = m->n_block - 1;
    int j = i + 2;
    while (j < m->n_line && m->line[j - 1].eol && !block_start(m, j) && memchr(m->line[j].p, '|', m->line[j].len))
        j++;
    int rows = 1 + (j - (i + 2));
    m->block[ti].cols = (uint16_t)cols;
    m->block[ti].rows = (uint16_t)rows;
    block_done(m, t);
    for (int r = 0; r < rows && !m->full; r++) {
        const line_t *l = &m->line[r == 0 ? i : i + 1 + r];
        const line_t *d = &m->line[i + 1];
        int a, b, pos, da, db, dpos;
        table_body(l, &a, &b);
        table_body(d, &da, &db);
        pos = a;
        dpos = da;
        for (int c = 0; c < cols && pos <= b && !m->full; c++) {
            int ca, cb, xa, xb;
            cell_at(l, &pos, b, c == cols - 1, &ca, &cb);
            cell_at(d, &dpos, db, false, &xa, &xb);
            sg_md_block_t *cell = block_add(m, SG_MD_CELL);
            if (!cell) break;
            cell->level = (uint8_t)(c > 255 ? 255 : c);
            cell->rows = (uint16_t)r;
            cell->align = (uint8_t)align_of(d->p, xa, xb);
            trim(l->p, &ca, &cb);
            line_inline(m, l, ca, cb);
            block_done(m, cell);
        }
    }
    return j;
}

static int code_block(md_t *m, int i, const mark_t *f)
{
    int j = i + 1;
    while (j < m->n_line && !closing_fence(&m->line[j], f)) j++;
    sg_md_block_t *b = block_add(m, SG_MD_CODEBLOCK);
    if (!b) return m->n_line;
    for (int k = i + 1; k < j; k++) {
        const line_t *l = &m->line[k];
        /* dropColumns: up to the fence's indent */
        int off = 0, col = 0;
        while (col < f->column && off < l->len && is_indent(l->p[off])) {
            col = l->p[off] == '\t' ? (col / 4 + 1) * 4 : col + 1;
            off++;
        }
        if (k > i + 1) plain(m, "\n", 1);
        plain(m, l->p + off, l->len - off);
    }
    block_done(m, b);
    return j < m->n_line ? j + 1 : j;
}

/* quoteP: the lines of one quote, 0 if line i is not one */
static int quote_block(md_t *m, int i)
{
    int j = i;
    while (j < m->n_line && quote_blank(&m->line[j]) && m->line[j].eol) j++;
    mark_t k;
    if (j >= m->n_line || !quote_text(&m->line[j], &k)) return 0;
    int first = j, last = j, e = j + 1;
    while (e < m->n_line && m->line[e - 1].eol && (quote_text(&m->line[e], &k) || quote_blank(&m->line[e]))) {
        if (!quote_blank(&m->line[e])) last = e;
        e++;
    }
    sg_md_block_t *b = block_add(m, SG_MD_QUOTE);
    if (!b) return m->n_line;
    inline_lines(m, first, last + 1, -1, part_quote);
    block_done(m, b);
    return e;
}

static int paragraph(md_t *m, int i)
{
    int j = i + 1;
    mark_t k;
    while (j < m->n_line && m->line[j - 1].eol && !underline(&m->line[j])) {
        const line_t *l = &m->line[j];
        bool more = !is_blank(l->p, l->len) && !block_start(m, j);
        if (!more)          /* numberedTextLineP: "14. b" is no list here */
            more = list_mark(l, &k) && k.num_len &&
                   !(k.num_len == 2 && l->p[k.num_off] == '1');
        if (!more) break;
        j++;
    }
    bool setext = j < m->n_line && m->line[j - 1].eol && underline(&m->line[j]);
    if (!setext) {
        bool any = false;
        for (int x = i; x < j; x++) any |= m->line[x].len > 0;
        if (!any) return j;
    }
    sg_md_block_t *b = block_add(m, setext ? SG_MD_HEADING : SG_MD_PARA);
    if (!b) return m->n_line;
    if (setext) b->level = 1;
    inline_lines(m, i, j, -1, part_para);
    block_done(m, b);
    return setext ? j + 1 : j;
}

/* blockP at line i; returns the line after it */
static int block(md_t *m, int i, int *stack, int *depth)
{
    const line_t *l = &m->line[i];
    mark_t k = { 0 };
    int cols;
    if (table_start(m, i, &cols)) {
        *depth = 0;
        return table_block(m, i, cols);
    }
    if (fence_line(l, &k) && l->eol) {
        *depth = 0;
        return code_block(m, i, &k);
    }
    if (heading_mark(l, &k)) {
        *depth = 0;
        sg_md_block_t *b = block_add(m, SG_MD_HEADING);
        if (!b) return m->n_line;
        b->level = (uint8_t)k.level;
        line_inline(m, l, k.off, k.off + heading_end(l->p + k.off, l->len - k.off));
        block_done(m, b);
        return i + 1;
    }
    if (is_rule(l)) {
        *depth = 0;
        sg_md_block_t *b = block_add(m, SG_MD_RULE);
        block_done(m, b);
        return i + 1;
    }
    if (list_mark(l, &k)) {
        int j = i + 1;
        while (j < m->n_line && m->line[j - 1].eol) {
            const line_t *c = &m->line[j];
            if (is_blank(c->p, c->len) || block_start(m, j) || !is_indent(c->p[0])) break;
            j++;
        }
        /* nestEntries: deeper than the column above is its child */
        while (*depth > 0 && k.column <= stack[*depth - 1]) (*depth)--;
        int level = *depth;
        if (level >= MAX_DEPTH) level = MAX_DEPTH - 1;
        else stack[(*depth)++] = k.column;
        sg_md_block_t *b = block_add(m, SG_MD_ITEM);
        if (!b) return m->n_line;
        b->level = (uint8_t)level;
        if (k.num_len) {
            b->mark_off = put(m, l->p + k.num_off, k.num_len);
            b->mark_len = (uint16_t)k.num_len;
            /* the block's spans follow its mark */
        }
        inline_lines(m, i, j, k.off, part_item);
        block_done(m, b);
        return j;
    }
    int q = quote_block(m, i);
    *depth = 0;
    if (q) return q;
    return paragraph(m, i);
}

/* the empty lines from line i on; *n their number, returns the next line */
static int blank_lines(const md_t *m, int i, int *n)
{
    *n = 0;
    while (i < m->n_line) {
        const line_t *l = &m->line[i];
        if (indent_len(l) != l->len) break;
        if (!l->eol) return i + 1;          /* indent only, at the end */
        (*n)++;
        i++;
    }
    return i;
}

/* documentP */
static void document(md_t *m)
{
    int stack[MAX_DEPTH], depth = 0, empty;
    int i = blank_lines(m, 0, &empty);
    while (i < m->n_line && !m->full) {
        int before = m->n_block;
        int j = block(m, i, stack, &depth);
        if (j <= i) j = i + 1;
        if (m->n_block > before) {
            m->block[before].empty_before = (uint8_t)(empty > 255 ? 255 : empty);
            empty = 0;
        }
        int blanks;
        i = blank_lines(m, j, &blanks);
        empty += blanks;
    }
}

/* ======================================================================
 * the whole message
 * ====================================================================*/

#define ALIGN_UP(x)     (((x) + 7u) & ~(size_t)7u)

typedef struct {
    size_t lines, spans, blocks, text, run;
} sizes_t;

static sizes_t sizes(size_t len)
{
    sizes_t s;
    s.lines = len + 1;
    s.spans = len + 8;
    s.blocks = len + 8;
    s.text = 3 * len + 64;              /* the text, the addresses, the marks */
    if (s.text > 65000) s.text = 65000;
    s.run = len + 1;
    return s;
}

size_t sg_md_arena_size(size_t len)
{
    if (len > SG_MD_MAX_SRC) len = SG_MD_MAX_SRC;
    sizes_t s = sizes(len);
    return 16 + ALIGN_UP(s.lines * sizeof(line_t)) + ALIGN_UP(s.spans * sizeof(sg_md_span_t)) +
           ALIGN_UP(s.blocks * sizeof(sg_md_block_t)) + ALIGN_UP(s.text) + ALIGN_UP(s.run);
}

bool sg_md_parse(const char *src, size_t len, void *arena, size_t arena_size, sg_md_doc_t *doc)
{
    if (doc) memset(doc, 0, sizeof(*doc));
    if (!src || !arena || !doc) return false;
    if (len > SG_MD_MAX_SRC) {
        len = SG_MD_MAX_SRC;
        while (len > 0 && ((unsigned char)src[len] & 0xC0) == 0x80) len--;
    }
    if (arena_size < sg_md_arena_size(len)) return false;
    sizes_t s = sizes(len);
    md_t m = { 0 };
    uint8_t *a = (uint8_t *)ALIGN_UP((uintptr_t)arena);
    m.line = (line_t *)a;
    a += ALIGN_UP(s.lines * sizeof(line_t));
    m.span = (sg_md_span_t *)a;
    m.cap_span = (int)s.spans;
    a += ALIGN_UP(s.spans * sizeof(sg_md_span_t));
    m.block = (sg_md_block_t *)a;
    m.cap_block = (int)s.blocks;
    a += ALIGN_UP(s.blocks * sizeof(sg_md_block_t));
    m.text = (char *)a;
    m.text_cap = s.text;
    a += ALIGN_UP(s.text);
    m.run = (char *)a;

    /* one trailing line end is not a line */
    size_t n = len;
    if (n >= 2 && src[n - 2] == '\r' && src[n - 1] == '\n') n -= 2;
    else if (n >= 1 && src[n - 1] == '\n') n -= 1;
    for (size_t i = 0;;) {
        const char *nl = n > i ? memchr(src + i, '\n', n - i) : NULL;
        line_t *l = &m.line[m.n_line++];
        l->p = src + i;
        if (!nl) {
            l->len = (uint16_t)(n - i);
            l->eol = 0;
            break;
        }
        size_t e = (size_t)(nl - src);
        l->eol = 1;
        if (e > i && src[e - 1] == '\r') {
            e--;
            l->eol = 2;
        }
        l->len = (uint16_t)(e - i);
        i = (size_t)(nl - src) + 1;
    }

    document(&m);

    /* one paragraph and no block syntax: its line breaks as they were
     * written (the two spaces or the backslash of a hard break stay) */
    if (m.n_block == 1 && m.block[0].type == SG_MD_PARA && m.block[0].empty_before == 0 && !m.full &&
        m.n_line > 0 && indent_len(&m.line[0]) != m.line[0].len) {
        m.n_block = 0;
        m.n_span = 0;
        m.text_len = 0;
        m.first = 0;
        m.formatted = false;
        sg_md_block_t *b = block_add(&m, SG_MD_PARA);
        inline_run(&m, src, (int)n);
        block_done(&m, b);
    }

    for (int i = 0; i < m.n_block; i++) {
        if (m.block[i].type != SG_MD_PARA) m.formatted = true;
    }
    m.text[m.text_len] = '\0';
    doc->text = m.text;
    doc->text_len = m.text_len;
    doc->span = m.span;
    doc->n_span = m.n_span;
    doc->block = m.block;
    doc->n_block = m.n_block;
    /* out of room (it cannot be with the sizes above): the blocks so far */
    doc->formatted = m.formatted;
    return !m.full;
}

/* ======================================================================
 * one line, for a preview
 * ====================================================================*/

typedef struct {
    char *out;
    size_t cap, len;
    bool space;                 /* a space is owed */
    bool full;
} flat_t;

static void flat_put(flat_t *f, const char *s, size_t n)
{
    for (size_t i = 0; i < n && !f->full;) {
        char c = s[i];
        if (c == ' ' || c == '\n' || c == '\r' || c == '\t') {
            f->space = f->len > 0;
            i++;
            continue;
        }
        int len;
        cp_at(s, (int)n, (int)i, &len);
        if (f->len + (f->space ? 1 : 0) + (size_t)len >= f->cap) {
            f->full = true;
            break;
        }
        if (f->space) f->out[f->len++] = ' ';
        f->space = false;
        memcpy(f->out + f->len, s + i, (size_t)len);
        f->len += (size_t)len;
        i += (size_t)len;
    }
}

size_t sg_md_plain(const sg_md_doc_t *doc, const char *secret_word, char *out, size_t cap)
{
    if (!out || cap == 0) return 0;
    flat_t f = { out, cap, 0, false, false };
    for (int i = 0; doc && i < doc->n_block && !f.full; i++) {
        const sg_md_block_t *b = &doc->block[i];
        flat_put(&f, " ", 1);
        if (b->type == SG_MD_ITEM) {
            if (b->mark_len) flat_put(&f, doc->text + b->mark_off, b->mark_len);
            else flat_put(&f, "\xE2\x80\xA2", 3);
            flat_put(&f, " ", 1);
        }
        for (int k = b->first; k < b->first + b->n && !f.full; k++) {
            const sg_md_span_t *sp = &doc->span[k];
            if (sp->fmt == SG_MD_SECRET) flat_put(&f, secret_word ? secret_word : "", secret_word ? strlen(secret_word) : 0);
            else flat_put(&f, doc->text + sp->off, sp->len);
        }
    }
    out[f.len] = '\0';
    return f.len;
}
