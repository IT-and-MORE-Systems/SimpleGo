/**
 * SimpleGo - test_calc.c
 * The P4 calculator (ui_calc_engine.c) against the reference
 * (calc_ref.py): results and expressions in both languages' forms, and the
 * input rules key by key.
 *
 *   test_calc CASES     (CASES written by calc_ref.py)
 *
 * Copyright (C) 2026 Sascha Dämgen, IT & MORE Systems
 * SPDX-License-Identifier: AGPL-3.0
 */
#include "ui_calc_engine.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int fails, checks;

static void expect(const char *what, const char *got, const char *want)
{
    checks++;
    if (strcmp(got, want) != 0) {
        fails++;
        printf("FAIL %s: got \"%s\", want \"%s\"\n", what, got, want);
    }
}

static const char *err_name(calc_err_t e)
{
    switch (e) {
    case CALC_ERR_DIV0: return "ERR:div0";
    case CALC_ERR_SYNTAX: return "ERR:syntax";
    case CALC_ERR_RANGE: return "ERR:range";
    default: return "";
    }
}

static int run_cases(const char *path)
{
    FILE *f = fopen(path, "rb");
    if (!f) {
        printf("cannot open %s\n", path);
        return -1;
    }
    char line[1024];
    int n = 0;
    while (fgets(line, sizeof(line), f)) {
        line[strcspn(line, "\r\n")] = '\0';
        char *field[5];
        char *p = line;
        for (int i = 0; i < 5; i++) {
            field[i] = p;
            char *t = p ? strchr(p, '\t') : NULL;
            if (t) {
                *t = '\0';
                p = t + 1;
            } else {
                p = NULL;
            }
        }
        if (!field[4]) continue;
        double v;
        calc_err_t e = calc_eval(field[0], &v);
        char de[64], en[64], what[160];
        if (e == CALC_OK) {
            calc_format_number(v, ',', de, sizeof(de));
            calc_format_number(v, '.', en, sizeof(en));
        } else {
            snprintf(de, sizeof(de), "%s", err_name(e));
            snprintf(en, sizeof(en), "%s", err_name(e));
        }
        snprintf(what, sizeof(what), "\"%s\" de", field[0]);
        expect(what, de, field[1]);
        snprintf(what, sizeof(what), "\"%s\" en", field[0]);
        expect(what, en, field[2]);
        char xd[256], xe[256];
        calc_format_expr(field[0], ',', xd, sizeof(xd));
        calc_format_expr(field[0], '.', xe, sizeof(xe));
        snprintf(what, sizeof(what), "\"%s\" expression de", field[0]);
        expect(what, xd, field[3]);
        snprintf(what, sizeof(what), "\"%s\" expression en", field[0]);
        expect(what, xe, field[4]);
        n++;
    }
    fclose(f);
    return n;
}

/* keys as characters: digits . + - * / % ( C D(elete) =; Phone 19: S O T
 * sin cos tan, ^ power, L lg, N ln, [ ] parentheses, R square root, Q x²,
 * P pi, E e, I 1/x, Z 2nd, G deg, m MC, r MR, p M+, n M-, ~ ± */
static void keys(calc_t *c, const char *k)
{
    for (; *k; k++) {
        calc_key_t key;
        switch (*k) {
        case '.': key = CALC_DOT; break;
        case '+': key = CALC_ADD; break;
        case '-': key = CALC_SUB; break;
        case '*': key = CALC_MUL; break;
        case '/': key = CALC_DIV; break;
        case '%': key = CALC_PCT; break;
        case '(':
        case ')': key = CALC_PAREN; break;
        case 'C': key = CALC_CLEAR; break;
        case 'D': key = CALC_DEL; break;
        case '=': key = CALC_EQ; break;
        case ' ': continue;
        case 'S': key = CALC_SIN; break;
        case 'O': key = CALC_COS; break;
        case 'T': key = CALC_TAN; break;
        case '^': key = CALC_POW; break;
        case 'L': key = CALC_LG; break;
        case 'N': key = CALC_LN; break;
        case '[': key = CALC_OPEN; break;
        case ']': key = CALC_CLOSE; break;
        case 'R': key = CALC_SQRT; break;
        case 'Q': key = CALC_SQR; break;
        case 'P': key = CALC_PI; break;
        case 'E': key = CALC_E; break;
        case 'I': key = CALC_INV; break;
        case 'Z': key = CALC_2ND; break;
        case 'G': key = CALC_DEG; break;
        case 'm': key = CALC_MC; break;
        case 'r': key = CALC_MR; break;
        case 'p': key = CALC_MPLUS; break;
        case 'n': key = CALC_MMINUS; break;
        case '~': key = CALC_NEG; break;
        default: key = (calc_key_t)(*k - '0'); break;
        }
        calc_key(c, key);
    }
}

typedef struct {
    const char *keys;
    const char *expr;       /* the input after the keys (shown == false) */
    const char *result;     /* or the result in English form (shown) */
    const char *candidate;  /* the candidate after "=", "" for none */
} seq_t;

static const seq_t SEQ[] = {
    { "1250*12=", NULL, "15,000", "1250*12" },
    { "12+-3", "12-3", NULL, NULL },
    { "-5+3=", NULL, "-2", "" },
    { "0005", "5", NULL, NULL },
    { "0.05", "0.05", NULL, NULL },
    { "..5", "0.5", NULL, NULL },
    { "5..2", "5.2", NULL, NULL },
    { "(2+3(4=", NULL, "20", "" },
    { "2(3", "2*(3", NULL, NULL },
    { "(2+3)4", "(2+3)*4", NULL, NULL },
    { "50%2", "50%*2", NULL, NULL },
    { "100+10%=", NULL, "110", "" },
    { "5/0=", NULL, NULL, "5/0" },
    { "12+=", NULL, "12", "" },
    { "1+2=*3=", NULL, "9", "" },
    { "1+2=*", "A*", NULL, NULL },
    { "1+2=7", "7", NULL, NULL },
    { "1+2=D", "", NULL, NULL },
    { "123D", "12", NULL, NULL },
    { "123C", "", NULL, NULL },
    { "1234567890123456", "123456789012345", NULL, NULL },
    { "+*5", "5", NULL, NULL },
    { "(-5)", "(-5)", NULL, NULL },
    { "(*5", "(5", NULL, NULL },
    { "1/3=*3=", NULL, "1", "" },
    { "007+0042=", NULL, "49", "7+42" },
    { "%", "", NULL, NULL },
    { "=", "", NULL, NULL },
    /* Phone 19: the scientific keys (DEG unless G) */
    { "S30)*128=", NULL, "64", "" },
    { "S30*128", "s(30*128", NULL, NULL },
    { "S30=", NULL, "0.5", "" },
    { "O90=", NULL, "0", "" },
    { "S180=", NULL, "0", "" },
    { "O-180=", NULL, "-1", "" },
    { "T45=", NULL, "1", "" },
    { "T90=", NULL, NULL, "" },
    { "ZS0.5=", NULL, "30", "" },
    { "ZO0=", NULL, "90", "" },
    { "ZT1=", NULL, "45", "" },
    { "ZS2=", NULL, NULL, "" },
    { "GOP=", NULL, "-1", "" },
    { "GO0=", NULL, "1", "" },
    { "GZT1=", NULL, "0.785398163", "" },
    { "GG S30=", NULL, "0.5", "" },
    { "2^10=", NULL, "1,024", "" },
    { "2^-1=", NULL, "0.5", "" },
    { "2^-1", "2^-1", NULL, NULL },
    { "-2^2=", NULL, "-4", "" },
    { "2^3^2=", NULL, "512", "" },
    { "0^-1=", NULL, NULL, "" },
    { "2^+", "2+", NULL, NULL },
    { "L1000=", NULL, "3", "" },
    { "L0=", NULL, NULL, "" },
    { "NE=", NULL, "1", "" },
    { "ZL3=", NULL, "1,000", "" },
    { "ZN1=", NULL, "2.718281828", "" },
    { "ZL", "10^(", NULL, NULL },
    { "R16=", NULL, "4", "" },
    { "R-4=", NULL, NULL, "" },
    { "ZR27=", NULL, "3", "" },
    { "ZR-8=", NULL, "-2", "" },
    { "3Q=", NULL, "9", "" },
    { "2ZQ=", NULL, "8", "" },
    { "ZSZ", "i(", NULL, NULL },
    { "ZSS", "i(s(", NULL, NULL },
    { "4I=", NULL, "0.25", "" },
    { "0I=", NULL, NULL, "" },
    { "I", "", NULL, NULL },
    { "P=", NULL, "3.141592654", "" },
    { "2P=", NULL, "6.283185307", "" },
    { "P2", "p*2", NULL, NULL },
    { "2E", "2*e", NULL, NULL },
    { "2S", "2*s(", NULL, NULL },
    { "2[3]=", NULL, "6", "" },
    { "2[", "2*(", NULL, NULL },
    { "[]", "(", NULL, NULL },
    { "2]", "2", NULL, NULL },
    { "[2]5", "(2)*5", NULL, NULL },
    { "SD", "", NULL, NULL },
    { "S3D", "s(", NULL, NULL },
    { "5*S=", NULL, "5", "" },
    { "5p3*r=", NULL, "15", "" },
    { "5p2nr=", NULL, "3", "" },
    { "5pmr=", NULL, "0", "" },
    { "5p", NULL, "5", "" },
    { "1+2=p3=r", "M", NULL, NULL },
    { "1+2=pC r=", NULL, "3", "" },
    { "4p5p r=", NULL, "9", "" },
    { "5~", "-5", NULL, NULL },
    { "5~~", "5", NULL, NULL },
    { "~", "-", NULL, NULL },
    { "~~", "", NULL, NULL },
    { "3+5~=", NULL, "-2", "" },
    { "3+~", "3+-", NULL, NULL },
    { "3+~*", "3*", NULL, NULL },
    { "(2+3)~=", NULL, "-5", "" },
    { "S30)~=", NULL, "-0.5", "" },
    { "2^3~=", NULL, "0.125", "" },
    { "P~", "-p", NULL, NULL },
    { "1+2=~=", NULL, "-3", "" },
    { "1+2=Q=", NULL, "9", "" },
    { "1+2=^2=", NULL, "9", "" },
    { "1+2=S", "s(", NULL, NULL },
    { "123+123=", NULL, "246", "123+123" },
};

static void run_sequences(void)
{
    for (size_t i = 0; i < sizeof(SEQ) / sizeof(SEQ[0]); i++) {
        calc_t c;
        calc_reset(&c);
        keys(&c, SEQ[i].keys);
        char what[96], got[64];
        if (SEQ[i].expr) {
            snprintf(what, sizeof(what), "keys \"%s\" input", SEQ[i].keys);
            expect(what, c.shown ? "(result shown)" : c.expr, SEQ[i].expr);
            continue;
        }
        snprintf(what, sizeof(what), "keys \"%s\" result", SEQ[i].keys);
        if (!c.shown) {
            expect(what, "(no result)", SEQ[i].result ? SEQ[i].result : "(error)");
            continue;
        }
        if (SEQ[i].result) {
            if (c.err == CALC_OK) calc_format_number(c.value, '.', got, sizeof(got));
            else snprintf(got, sizeof(got), "%s", err_name(c.err));
            expect(what, got, SEQ[i].result);
        } else {
            expect(what, c.err == CALC_OK ? "(a result)" : "(error)", "(error)");
        }
        snprintf(what, sizeof(what), "keys \"%s\" candidate", SEQ[i].keys);
        char cand[48] = "";
        if (!calc_candidate(&c, cand, sizeof(cand))) cand[0] = '\0';
        expect(what, cand, SEQ[i].candidate);
    }
}

int main(int argc, char **argv)
{
    if (argc != 2) {
        printf("usage: test_calc CASES\n");
        return 2;
    }
    int n = run_cases(argv[1]);
    if (n < 0) return 1;
    run_sequences();
    printf("test_calc: %d expressions, %d checks, %d failed\n", n, checks, fails);
    printf("%s\n", fails ? "FAIL" : "PASS");
    return fails ? 1 : 0;
}
