/**
 * SimpleGo - test_sg_markdown.c
 * Phone 19j: the SimpleX message format (components/sg_markdown). The cases
 * of the project's reference (simplex-markdown-support.md) and of the
 * client's own tests (tests/MarkdownTests.hs), then hostile input.
 *
 * A parsed message is written as one line:
 *   blocks separated by " | ", "^2 " two empty lines before the block
 *   P H1..H6 LI<depth>[number] Q CODE T<cols>x<rows> C<row>.<col>(l|c|r) HR
 *   spans: {b:..} bold, {i:..} italic, {s:..} strike, {c:..} code,
 *   {x:..} secret, {sm:..} small, {1:..}..{6:..} colour, {a URL:..} link,
 *   plain text as it is, a line break as \n
 *
 * SPDX-License-Identifier: AGPL-3.0
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include "sg_markdown.h"

static int s_ok, s_fail;

typedef struct {
    char s[65536];
    size_t n;
} buf_t;

static void add(buf_t *b, const char *s, size_t n)
{
    for (size_t i = 0; i < n && b->n + 3 < sizeof(b->s); i++) {
        if (s[i] == '\n') {
            b->s[b->n++] = '\\';
            b->s[b->n++] = 'n';
        } else if (s[i] == '\r') {
            b->s[b->n++] = '\\';
            b->s[b->n++] = 'r';
        } else {
            b->s[b->n++] = s[i];
        }
    }
    b->s[b->n] = '\0';
}

static void addz(buf_t *b, const char *s)
{
    add(b, s, strlen(s));
}

static void dump(const sg_md_doc_t *d, buf_t *o)
{
    static const char *tag[] = { "", "b", "i", "s", "c", "x", "sm", "", "a" };
    char t[64];
    o->n = 0;
    o->s[0] = '\0';
    for (int i = 0; i < d->n_block; i++) {
        const sg_md_block_t *k = &d->block[i];
        if (i) addz(o, " | ");
        if (k->empty_before) {
            snprintf(t, sizeof(t), "^%d ", k->empty_before);
            addz(o, t);
        }
        switch (k->type) {
        case SG_MD_PARA: addz(o, "P "); break;
        case SG_MD_HEADING: snprintf(t, sizeof(t), "H%d ", k->level); addz(o, t); break;
        case SG_MD_ITEM:
            snprintf(t, sizeof(t), "LI%d", k->level);
            addz(o, t);
            if (k->mark_len) {
                addz(o, "[");
                add(o, d->text + k->mark_off, k->mark_len);
                addz(o, "]");
            }
            addz(o, " ");
            break;
        case SG_MD_QUOTE: addz(o, "Q "); break;
        case SG_MD_CODEBLOCK: addz(o, "CODE "); break;
        case SG_MD_TABLE: snprintf(t, sizeof(t), "T%dx%d", k->cols, k->rows); addz(o, t); break;
        case SG_MD_CELL:
            snprintf(t, sizeof(t), "C%d.%d%s ", k->rows, k->level,
                     k->align == SG_MD_ALIGN_LEFT ? "l" : k->align == SG_MD_ALIGN_CENTER ? "c"
                                               : k->align == SG_MD_ALIGN_RIGHT ? "r" : "");
            addz(o, t);
            break;
        case SG_MD_RULE: addz(o, "HR"); break;
        }
        for (int j = k->first; j < k->first + k->n; j++) {
            const sg_md_span_t *s = &d->span[j];
            if (s->fmt == SG_MD_PLAIN) {
                add(o, d->text + s->off, s->len);
                continue;
            }
            addz(o, "{");
            if (s->fmt == SG_MD_COLOR) {
                snprintf(t, sizeof(t), "%d", s->color);
                addz(o, t);
            } else {
                addz(o, tag[s->fmt]);
            }
            if (s->fmt == SG_MD_LINK) {
                addz(o, " ");
                add(o, d->text + s->url_off, s->url_len);
            }
            addz(o, ":");
            add(o, d->text + s->off, s->len);
            addz(o, "}");
        }
    }
}

static void *s_arena;
static size_t s_arena_size;

static bool parse(const char *src, size_t len, sg_md_doc_t *d)
{
    size_t need = sg_md_arena_size(len);
    free(s_arena);
    /* exactly what it asks for: a write past it is found by the checks */
    s_arena = malloc(need);
    s_arena_size = need;
    return sg_md_parse(src, len, s_arena, s_arena_size, d);
}

static void check(int line, const char *src, const char *want)
{
    sg_md_doc_t d;
    static buf_t o;
    bool ok = parse(src, strlen(src), &d);
    dump(&d, &o);
    if (ok && strcmp(o.s, want) == 0) {
        s_ok++;
        printf("ok   line %d\n", line);
    } else {
        s_fail++;
        static buf_t in;
        in.n = 0;
        add(&in, src, strlen(src));
        printf("FAIL line %d: \"%s\"\n     want %s\n     got  %s%s\n", line, in.s, want, o.s,
               ok ? "" : " (parse failed)");
    }
}

#define T(src, want)    check(__LINE__, src, want)
/* no formats at all: the message shows as written */
#define RAW(src)        check_raw(__LINE__, src)

static void check_raw(int line, const char *src)
{
    sg_md_doc_t d;
    bool ok = parse(src, strlen(src), &d);
    if (ok && !d.formatted) {
        s_ok++;
        printf("ok   line %d\n", line);
    } else {
        static buf_t o;
        dump(&d, &o);
        s_fail++;
        printf("FAIL line %d: \"%s\" should be unformatted, got %s\n", line, src, o.s);
    }
}

static void preview(int line, const char *src, const char *want, size_t cap)
{
    sg_md_doc_t d;
    char out[256];
    parse(src, strlen(src), &d);
    sg_md_plain(&d, "Secret", out, cap);
    if (strcmp(out, want) == 0) {
        s_ok++;
        printf("ok   line %d\n", line);
    } else {
        s_fail++;
        printf("FAIL line %d: preview \"%s\" want \"%s\" got \"%s\"\n", line, src, want, out);
    }
}

#define PV(src, want)   preview(__LINE__, src, want, 256)

/* ---- the reference's "Works" table ---- */

static void reference(void)
{
    T("# One", "H1 One");
    T("## Two", "H2 Two");
    T("### Three", "H3 Three");
    T("#### Four", "H4 Four");
    T("###### Six", "H6 Six");
    RAW("####### seven");
    T("Title\n===", "H1 Title");
    T("**bold**", "P {b:bold}");
    T("__bold__", "P {b:bold}");
    T("_italic_", "P {i:italic}");
    T("*single star*", "P {i:single star}");
    T("~strike~", "P {s:strike}");
    T("~~strike~~", "P {s:strike}");
    T("a `code` b", "P a {c:code} b");
    T("#secret#", "P {x:secret}");
    T("!- small text!", "P {sm:small text}");
    T("!1 a! !2 b! !3 c! !4 d! !5 e! !6 f!", "P {1:a} {2:b} {3:c} {4:d} {5:e} {6:f}");
    T("!red a! !green b! !blue c! !yellow d! !cyan e! !magenta f!",
      "P {1:a} {2:b} {3:c} {4:d} {5:e} {6:f}");
    T("\\*not bold\\*", "P *not bold*");
    T("[text](https://example.com)", "P {a https://example.com:text}");
    T("<https://example.com>", "P {a https://example.com:https://example.com}");
    T("see https://example.com/x now", "P see {a https://example.com/x:https://example.com/x} now");
    T("example.com", "P {a example.com:example.com}");
    T("chat@simplex.chat", "P {a chat@simplex.chat:chat@simplex.chat}");
    RAW("one\ntwo");
    RAW("one\n\ntwo");
    T("- a\n- b", "LI0 a | LI0 b");
    T("* a\n+ b", "LI0 a | LI0 b");
    T("- a\n  - b\n    - c\n- d", "LI0 a | LI1 b | LI2 c | LI0 d");
    T("1. a\n   - b\n2. c", "LI0[1.] a | LI1 b | LI0[2.] c");
    T("1. one\n2) two", "LI0[1.] one | LI0[2)] two");
    T("> quoted", "Q quoted");
    T("---", "HR");
    T("```\nint  x;\n    y\n```", "CODE int  x;\\n    y");
    T("~~~c\nx\n~~~", "CODE x");
    T("| a | b | c |\n|:--|:-:|--:|\n| 1 | 2 | 3 |",
      "T3x2 | C0.0l a | C0.1c b | C0.2r c | C1.0l 1 | C1.1c 2 | C1.2r 3");
    T("- **a** and _b_\n> `c` ~d~", "LI0 {b:a} and {i:b} | Q {c:c} {s:d}");
    T("|**a**|\n|---|\n|#x#|", "T1x2 | C0.0 {b:a} | C1.0 {x:x}");
}

/* ---- the reference's "Does not work" table ---- */

static void does_not_work(void)
{
    /* never nested: the outer format applies, the inner stays raw */
    T("**bold _not italic_**", "P {b:bold _not italic_}");
    T("!1 long *red* (not bold)!", "P {1:long *red* (not bold)}");
    T("`this is *bold text*`", "P {c:this is *bold text*}");
    /* formatted link text breaks: only the URL is linked */
    T("[**x**](https://example.com)", "P [**x**]({a https://example.com:https://example.com})");
    /* task lists are bullets with brackets */
    T("- [ ] open\n- [x] done", "LI0 [ ] open | LI0 [x] done");
    /* a list inside a quote stays raw */
    T("> - a", "Q - a");
    /* images and raw HTML stay raw ("!" is punctuation: only the URL links) */
    T("![alt](https://example.com/a.png)",
      "P ![alt]({a https://example.com/a.png:https://example.com/a.png})");
    RAW("<b>bold?</b>");
    RAW("<br>");
}

/* ---- the client's tests: inline formats ---- */

static void upstream_inline(void)
{
    T("this is *bold formatted* text", "P this is {i:bold formatted} text");
    T("   *bold* text", "P    {i:bold} text");
    T("this is **bold formatted** text", "P this is {b:bold formatted} text");
    RAW("this is * unformatted * text");
    RAW("this is *unformatted * text");
    RAW("this is ** unformatted ** text");
    RAW("this is **unformatted text");
    RAW("this is **unformatted* text");
    RAW("this is*unformatted* text");
    T("*this* is *unformatted text", "P {i:this} is *unformatted text");
    T("this is #black_secret# text", "P this is {x:black_secret} text");
    T("##black_secret### text", "P {x:#black_secret##} text");
    T("this is #black secret# text", "P this is {x:black secret} text");
    RAW("this is # unformatted # text");
    RAW("this is # unformatted# text");
    RAW("this is ## unformatted ## text");
    RAW("this is#unformatted# text");
    RAW("this is #unformatted text");
    T("this is !- small! text", "P this is {sm:small} text");
    RAW("this is !- unformatted ! text");
    RAW("this is !-  unformatted! text");
    RAW("this is!- unformatted! text");
    RAW("this is !- unformatted text");
    T("this is !- long *small* (not bold)! text", "P this is {sm:long *small* (not bold)} text");
    T("this is !1 red color! text", "P this is {1:red color} text");
    RAW("this is !1 unformatted ! text");
    RAW("this is !1  unformatted! text");
    RAW("this is!1 unformatted! text");
    T("*this* is !1 unformatted text", "P {i:this} is !1 unformatted text");

    T("https://simplex.chat.", "P {a https://simplex.chat:https://simplex.chat}.");
    T("https://simplex.chat, hello", "P {a https://simplex.chat:https://simplex.chat}, hello");
    T("(https://simplex.chat)", "P ({a https://simplex.chat:https://simplex.chat})");
    T("see (https://simplex.chat).", "P see ({a https://simplex.chat:https://simplex.chat}).");
    T("https://en.m.wikipedia.org/wiki/Servo_(software)",
      "P {a https://en.m.wikipedia.org/wiki/Servo_(software):https://en.m.wikipedia.org/wiki/Servo_(software)}");
    T("https://simplex.chat/page))", "P {a https://simplex.chat/page:https://simplex.chat/page}))");
    T("https://simplex.chat/page_name_, hello",
      "P {a https://simplex.chat/page_name_:https://simplex.chat/page_name_}, hello");
    T("example.com...", "P {a example.com:example.com}...");
    T("www.example.com", "P {a www.example.com:www.example.com}");
    T("x.com", "P {a x.com:x.com}");
    T("(chat@simplex.chat)", "P ({a chat@simplex.chat:chat@simplex.chat})");
    RAW("_https://simplex.chat");
    RAW("this is https://");
    RAW("example.c");
    RAW("www.www.example.com");
    RAW("www.example1.com");
    RAW(".com");
    RAW("example.academytoolong");
    RAW("simplex:/example");
    RAW("end of sentence.Next sentence");
    RAW("Visit Example.Com today");

    T("[click here](https://example.com)", "P {a https://example.com:click here}");
    T("[example.com](https://example.com)", "P {a https://example.com:example.com}");
    T("[https://example.com](https://another.com)",
      "P [https://example.com]({a https://another.com:https://another.com})");
    T("[What's new](https://simplex.chat)", "P [What's new]({a https://simplex.chat:https://simplex.chat})");
    T("[click here](example.com)", "P [click here]({a example.com:example.com})");
    T("[click here](https://example.com )", "P [click here]({a https://example.com:https://example.com} )");

    T("text `a``b` c", "P text {c:a``b} c");
    T("`` a`b ``", "P {c:a`b}");
    RAW("a ` b");
    T("**a\nb** c", "P {b:a\\nb} c");
    T("*a\nb*", "P {i:a\\nb}");
    T("* a\nb *", "LI0 a | P b *");
    T("_a_b_", "P {i:a_b}");
    RAW("snake_case_name");
    T("~a~ ~~b~~", "P {s:a} {s:b}");
    T("a \\\\ b", "P a \\ b");
    T("\\# not a heading", "P # not a heading");
    T("<chat@simplex.chat>", "P {a chat@simplex.chat:chat@simplex.chat}");
    /* formats across line breaks */
    T("__a\nb__", "P {b:a\\nb}");
    T("~a\nb~", "P {s:a\\nb}");
    T("#a\nb#", "P {x:a\\nb}");
    T("!1 a\nb!", "P {1:a\\nb}");
    T("!- a\nb!", "P {sm:a\\nb}");
    T("*a\nb\nc*", "P {i:a\\nb\\nc}");
    T("- *a\n  b*", "LI0 {i:a\\nb}");
    T("> *a\n> b*", "Q {i:a\\nb}");
    T("*a\n\nb*", "P *a | ^1 P b*");
    T("# *a\nb*", "H1 *a | P b*");
    T("- *a\n- b*", "LI0 *a | LI0 b*");
    T("*a\n_b_", "P *a\\n{i:b}");
    RAW("*a\nb");
    RAW("*a\n*");
    RAW("*a\nb *");
    RAW("_ a\nb_");
    RAW("**a\n**");
    T("5 * 3\n*b*", "P 5 * 3\\n{i:b}");
    T("[a\nb](https://simplex.chat)", "P [a\\nb]({a https://simplex.chat:https://simplex.chat})");
    /* a secret a preview or a bubble must never show */
    T("#top secret# x", "P {x:top secret} x");
    T("| a |\n|---|\n| #pin# |", "T1x2 | C0.0 a | C1.0 {x:pin}");
}

/* ---- the client's tests: blocks ---- */

static void upstream_blocks(void)
{
    T("a\nb\nc\n# d", "P a\\nb\\nc | H1 d");
    T("- a\n  b", "LI0 a\\nb");
    T("> a\n> b", "Q a\\nb");
    T("a  \nb\n- c", "P a\\nb | LI0 c");
    T("a\\\nb\n- c", "P a\\nb | LI0 c");
    T("a\\\\\nb\n- c", "P a\\\\nb | LI0 c");
    T("> a  \n> b", "Q a\\nb");
    T("a \nb\n- c", "P a \\nb | LI0 c");
    T("a  \n\n- c", "P a   | ^1 LI0 c");
    T("## a\nb", "H2 a | P b");
    T("# a\n\nb", "H1 a | ^1 P b");
    T("# a\n\n\nb", "H1 a | ^2 P b");
    T("\n\n# a", "^2 H1 a");
    T("a\n\nb\n- c", "P a | ^1 P b | LI0 c");
    T("a\r\nb\r\n- c", "P a\\nb | LI0 c");
    T("a\r\n===", "H1 a");
    T("```\r\na\r\n```", "CODE a");

    for (int n = 1; n <= 6; n++) {
        char src[16], want[16];
        snprintf(src, sizeof(src), "%.*s a", n, "######");
        snprintf(want, sizeof(want), "H%d a", n);
        T(src, want);
    }
    RAW("#");
    RAW("# ");
    RAW("#a");
    RAW("#\ta");
    T("  # a", "H1 a");
    T("# *a* b", "H1 {i:a} b");
    T("# a #", "H1 a");
    T("# a ##  ", "H1 a");
    T("# a#", "H1 a#");
    T("# a \\#", "H1 a #");
    T("a\nb\n=", "H1 a\\nb");
    T("a\n  ===  ", "H1 a");
    T("a\n---", "P a | HR");
    T("a\n---\nb", "P a | HR | P b");
    RAW("a\n-");
    T("a\n***", "P a | HR");
    T("# a\n===", "H1 a | P ===");
    T("> a\n===", "Q a | P ===");
    RAW("a\n= =");
    RAW("===");

    T("---", "HR");
    T("- - -", "HR");
    T("_ _ _", "HR");
    T("-- -", "HR");
    T("----------", "HR");
    RAW("--");
    T("*-*", "P {i:-}");
    RAW("---x");

    T("123456789. a", "LI0[123456789.] a");
    RAW("-a");
    RAW("- ");
    RAW("1.a");
    RAW("1234567890. a");
    RAW("a. b");
    T("a\n1. b", "P a | LI0[1.] b");
    RAW("a\n14. b");
    T("a\n14. b\n- c", "P a\\n14. b | LI0 c");
    T("- a\n  - b", "LI0 a | LI1 b");
    T("- a\n\t- b", "LI0 a | LI1 b");
    T("- a\n    - b\n  - c", "LI0 a | LI1 b | LI1 c");
    T("  - a\n- b", "LI0 a | LI0 b");
    T("- 1\n  - 2\n    - 3\n      - 4\n        - 5\n          - 6\n            - 7\n              - 8",
      "LI0 1 | LI1 2 | LI2 3 | LI3 4 | LI4 5 | LI5 6 | LI6 7 | LI6 8");
    T("- a\n\tb", "LI0 a\\nb");
    T("- a\nb", "LI0 a | P b");
    T("- a\nb\n- c", "LI0 a | P b | LI0 c");
    T("- SimpleX (https://simplex.chat)", "LI0 SimpleX ({a https://simplex.chat:https://simplex.chat})");
    T("- a\n\n- b", "LI0 a | ^1 LI0 b");
    T("- a\n# h\n- b", "LI0 a | H1 h | LI0 b");
    T("- a\n> b", "LI0 a | Q b");

    T(">\ta", "Q a");
    T(">  a", "Q  a");
    RAW(">a");
    RAW(">_< sorry");
    RAW(">");
    RAW("> ");
    T(">a\n> b", "P >a | Q b");
    T("> > b\nc", "Q > b | P c");
    T("> # a", "Q # a");
    T("> a\n>\n> b", "Q a\\n\\nb");
    T(">\n> a\n>", "Q a");
    T("> a\nb\n> c", "Q a | P b | Q c");
    T("> a\n\n> b", "Q a | ^1 Q b");

    T("```\nx *y*\n```", "CODE x *y*");
    T("~~~\na\n\nb\n~~~", "CODE a\\n\\nb");
    T("```bash\necho 1", "CODE echo 1");
    T("``` bash\nx\n```", "CODE x");
    RAW("``` a`b\nc\n``");
    T("```\na\n~~~\nb\n```", "CODE a\\n~~~\\nb");
    T("````\na\n```\n````", "CODE a\\n```");
    T("```\na\n``` b", "CODE a\\n``` b");
    T("  ```\n    a\n  ```", "CODE   a");
    T("```\n*a* `b` @c https://simplex.chat\n```", "CODE *a* `b` @c https://simplex.chat");
    T("```\n```\nx", "CODE  | P x");
    RAW("```");
    RAW("```\n");
    T("a\n```\nb", "P a | CODE b");
    T("- a\n```\nb\n```", "LI0 a | CODE b");

    T("| a | b | c | d |\n|---|:--|--:|:-:|", "T4x1 | C0.0 a | C0.1l b | C0.2r c | C0.3c d");
    T("a | b\n:- | -:", "T2x1 | C0.0l a | C0.1r b");
    T("|a|b|\n|-|-|\n|c|", "T2x2 | C0.0 a | C0.1 b | C1.0 c");
    T("|a|b|\n|-|-|\n|c|d|e|", "T2x2 | C0.0 a | C0.1 b | C1.0 c | C1.1 d|e");
    T("|a|b|\n|-|-|\n||c|", "T2x2 | C0.0 a | C0.1 b | C1.0  | C1.1 c");
    T("  | a |\n  |---|\n  | b |", "T1x2 | C0.0 a | C1.0 b");
    RAW("| a |\n| b |");
    RAW("| a | b |\n|---|");
    RAW("| a |\n|---|x");
    RAW("a\n-|-");
    T("a | b\n- | -\nc", "T2x1 | C0.0 a | C0.1 b | P c");
    T("| a |\n|---|\n- b | c", "T1x1 | C0.0 a | LI0 b | c");
    T("> a\nb | c\n-|-", "Q a | T2x1 | C0.0 b | C0.1 c");
}

/* ---- the chat list's line ---- */

static void previews(void)
{
    PV("**bold** and _it_", "bold and it");
    PV("key #hunter2# here", "key Secret here");
    PV("# Title\n\ntext", "Title text");
    PV("- a\n- b", "\xE2\x80\xA2 a \xE2\x80\xA2 b");
    PV("1. a\n2) b", "1. a 2) b");
    PV("| a | b |\n|---|---|\n| 1 | 2 |", "a b 1 2");
    PV("> q", "q");
    PV("```\ncode\n```", "code");
    PV("[link](https://example.com) end", "link end");
    PV("line one\nline two", "line one line two");
    preview(__LINE__, "**abcdef**", "abc", 4);
    preview(__LINE__, "\xC3\xA4\xC3\xB6\xC3\xBC", "\xC3\xA4", 4);
}

/* ---- hostile input: it ends, stays inside its memory, stays fast ---- */

static void survive(const char *src, size_t len, const char *what)
{
    sg_md_doc_t d;
    static buf_t o;
    clock_t t0 = clock();
    bool ok = parse(src, len, &d);
    char pv[96];
    sg_md_plain(&d, "Secret", pv, sizeof(pv));
    for (int i = 0; ok && i < d.n_block; i++) {
        const sg_md_block_t *k = &d.block[i];
        if (k->first + k->n > d.n_span || (size_t)k->mark_off + k->mark_len > d.text_len) ok = false;
    }
    for (int i = 0; ok && i < d.n_span; i++) {
        const sg_md_span_t *s = &d.span[i];
        if ((size_t)s->off + s->len > d.text_len || (size_t)s->url_off + s->url_len > d.text_len) ok = false;
    }
    dump(&d, &o);
    double ms = 1000.0 * (double)(clock() - t0) / CLOCKS_PER_SEC;
    if (ok && ms < 500.0) {
        s_ok++;
    } else {
        s_fail++;
        printf("FAIL hostile %s (%u bytes, %.0f ms, %s)\n", what, (unsigned)len, ms, ok ? "slow" : "broken");
    }
}

static void hostile(void)
{
    static const char *seed[] = {
        "*", "**", "_", " _a", " *a", "~", "`", "``", " `a", "*a`", "**`", "#", "##", " #a", "!1 ", "!- a",
        "[", "[a](", "](", "<", "<a@", "\\", "\\\\\n", "> ", "> a\n", "- ", "- a\n", "  - a\n", "1. a\n", "|",
        "|a|\n|-|\n", "|-", "```\n", "~~~\n", "=\n", "a\n=\n", "\n", "\r\n", "  \n", "a.b ", "http://a.",
        "((((", "))))", "\xF0\x9F\x98\x80", "\xC3", "\xFF\xFE", "\x80\x80", "* * *\n", "# #\n",
    };
    static char src[8192];
    for (size_t k = 0; k < sizeof(seed) / sizeof(seed[0]); k++) {
        size_t sl = strlen(seed[k]), n = 0;
        while (n + sl <= SG_MD_MAX_SRC) {
            memcpy(src + n, seed[k], sl);
            n += sl;
        }
        survive(src, n, seed[k]);
        survive(src, n > 7 ? n - 7 : n, seed[k]);       /* cut in the middle */
    }
    /* table with as many columns and rows as fit */
    size_t n = 0;
    for (int i = 0; i < 600; i++) n += (size_t)sprintf(src + n, "|a");
    n += (size_t)sprintf(src + n, "\n");
    for (int i = 0; i < 600; i++) n += (size_t)sprintf(src + n, "|-");
    while (n + 3 < SG_MD_MAX_SRC) n += (size_t)sprintf(src + n, "\n|");
    survive(src, n, "wide table");
    /* random bytes of the syntax */
    static const char al[] = "*_~`#!-+.)1 a\n\r\t>|:=[](<\\@/h\xC3\xA4";
    srand(19);
    for (int r = 0; r < 20000; r++) {
        size_t len = (size_t)(rand() % (r % 100 == 0 ? SG_MD_MAX_SRC : 80));
        for (size_t i = 0; i < len; i++) src[i] = al[rand() % (sizeof(al) - 1)];
        survive(src, len, "random");
    }
    /* longer than the parser reads */
    memset(src, 'x', sizeof(src));
    survive(src, sizeof(src), "too long");
    /* refusals */
    sg_md_doc_t d;
    char small[16];
    if (!sg_md_parse("a", 1, small, sizeof(small), &d) && d.n_block == 0) s_ok++;
    else s_fail++, printf("FAIL small arena\n");
    if (!sg_md_parse(NULL, 0, small, sizeof(small), &d)) s_ok++;
    else s_fail++, printf("FAIL null source\n");
}

int main(void)
{
    reference();
    does_not_work();
    upstream_inline();
    upstream_blocks();
    previews();
    hostile();
    printf("%d ok, %d failed\n", s_ok, s_fail);
    free(s_arena);
    return s_fail ? 1 : 0;
}
