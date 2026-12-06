/**
 * SimpleGo - ui_calc_engine.c
 * The calculator's arithmetic and input rules (ui_calc_engine.h)
 *
 * Copyright (C) 2026 Sascha Dämgen, IT & MORE Systems
 * SPDX-License-Identifier: AGPL-3.0
 */
#include "ui_calc_engine.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* ============================================================
 * Evaluation: recursive descent over the ASCII expression
 * ============================================================ */

typedef struct {
    const char *s;
    size_t i;
    calc_err_t err;
    double ans;
} parser_t;

static double p_expr(parser_t *p);

static bool is_digit(char c) { return c >= '0' && c <= '9'; }
static bool is_op(char c) { return c == '+' || c == '-' || c == '*' || c == '/'; }

static double p_number(parser_t *p)
{
    size_t start = p->i;
    int digits = 0, dots = 0;
    while (is_digit(p->s[p->i]) || p->s[p->i] == '.') {
        if (p->s[p->i++] == '.') dots++;
        else digits++;
    }
    size_t n = p->i - start;
    char buf[CALC_EXPR_MAX];
    if (!digits || dots > 1 || n >= sizeof(buf)) {
        p->err = CALC_ERR_SYNTAX;
        return 0;
    }
    /* correctly rounded, as the reference (Python float) */
    memcpy(buf, p->s + start, n);
    buf[n] = '\0';
    return strtod(buf, NULL);
}

/* primary ('%')*; *pct: it ended in a percent sign */
static double p_postfix(parser_t *p, bool *pct)
{
    double v;
    *pct = false;
    if (p->s[p->i] == '(') {
        p->i++;
        v = p_expr(p);
        if (p->s[p->i] != ')') {
            p->err = CALC_ERR_SYNTAX;
            return 0;
        }
        p->i++;
    } else if (p->s[p->i] == CALC_ANS) {
        p->i++;
        v = p->ans;
    } else {
        v = p_number(p);
    }
    while (p->err == CALC_OK && p->s[p->i] == '%') {
        p->i++;
        v /= 100;
        *pct = true;
    }
    return v;
}

static double p_factor(parser_t *p, bool *pct)
{
    if (p->s[p->i] == '-') {
        p->i++;
        return -p_factor(p, pct);
    }
    return p_postfix(p, pct);
}

/* base: the left operand of + or − (a + b% is a + a·b/100), NULL else */
static double p_term(parser_t *p, const double *base)
{
    bool pct;
    double v = p_factor(p, &pct);
    char c = p->s[p->i];
    if (base && pct && c != '*' && c != '/') return *base * v;
    while (p->err == CALC_OK && (c == '*' || c == '/')) {
        p->i++;
        double r = p_factor(p, &pct);
        if (c == '*') {
            v *= r;
        } else {
            if (r == 0) {
                if (p->err == CALC_OK) p->err = CALC_ERR_DIV0;
                return 0;
            }
            v /= r;
        }
        c = p->s[p->i];
    }
    return v;
}

static double p_expr(parser_t *p)
{
    double v = p_term(p, NULL);
    while (p->err == CALC_OK && (p->s[p->i] == '+' || p->s[p->i] == '-')) {
        char op = p->s[p->i++];
        double r = p_term(p, &v);
        v = op == '+' ? v + r : v - r;
    }
    return v;
}

calc_err_t calc_eval_ans(const char *expr, double ans, double *out)
{
    parser_t p = { .s = expr, .i = 0, .err = CALC_OK, .ans = ans };
    double v = p_expr(&p);
    if (p.err == CALC_OK && p.s[p.i] != '\0') p.err = CALC_ERR_SYNTAX;
    if (p.err == CALC_OK && !isfinite(v)) p.err = CALC_ERR_RANGE;
    if (p.err == CALC_OK && v == 0) v = 0;     /* no "-0" */
    *out = p.err == CALC_OK ? v : 0;
    return p.err;
}

calc_err_t calc_eval(const char *expr, double *out)
{
    return calc_eval_ans(expr, 0, out);
}

/* ============================================================
 * Numbers
 * ============================================================ */

/* group: the thousands separator, 0 for none */
static void format_core(double v, char dec, char group, char *out, size_t cap)
{
    char tmp[64];
    double a = fabs(v);
    if (v == 0) {
        snprintf(out, cap, "0");
        return;
    }
    if (a >= 1e15 || a < 1e-9) {
        /* d.ddddddddde±x: trailing zeros of the mantissa dropped */
        snprintf(tmp, sizeof(tmp), "%.9e", v);
        char *e = strchr(tmp, 'e');
        char mant[32], expo[16];
        size_t ml = (size_t)(e - tmp);
        memcpy(mant, tmp, ml);
        mant[ml] = '\0';
        char *dot = strchr(mant, '.');
        if (dot) {
            char *end = mant + strlen(mant) - 1;
            while (end > dot && *end == '0') *end-- = '\0';
            if (end == dot) *end = '\0';
            else *dot = dec;
        }
        int x = 0;
        sscanf(e + 1, "%d", &x);
        snprintf(expo, sizeof(expo), "E%d", x);
        snprintf(out, cap, "%s%s", mant, expo);
        return;
    }
    int int_digits = a < 1 ? 1 : (int)floor(log10(a)) + 1;
    int decimals = 10 - int_digits;
    if (decimals < 0) decimals = 0;
    snprintf(tmp, sizeof(tmp), "%.*f", decimals, v);
    /* rounding can carry into a new digit (9.99999999995): fine */
    char *dot = strchr(tmp, '.');
    if (dot) {
        char *end = tmp + strlen(tmp) - 1;
        while (end > dot && *end == '0') *end-- = '\0';
        if (end == dot) *end = '\0';
    }
    if (strcmp(tmp, "-0") == 0) strcpy(tmp, "0");
    /* group the integer part, the separator of the language */
    const char *s = tmp;
    size_t o = 0;
    if (*s == '-') {
        if (o + 1 < cap) out[o++] = '-';
        s++;
    }
    size_t il = strcspn(s, ".");
    for (size_t i = 0; i < il; i++) {
        if (group && i > 0 && (il - i) % 3 == 0 && o + 1 < cap) out[o++] = group;
        if (o + 1 < cap) out[o++] = s[i];
    }
    if (s[il] == '.') {
        if (o + 1 < cap) out[o++] = dec;
        for (const char *f = s + il + 1; *f && o + 1 < cap; f++) out[o++] = *f;
    }
    out[o < cap ? o : cap - 1] = '\0';
}

void calc_format_number(double v, char dec, char *out, size_t cap)
{
    format_core(v, dec, dec == ',' ? '.' : ',', out, cap);
}

static size_t put(char *out, size_t o, size_t cap, const char *s)
{
    size_t n = strlen(s);
    if (o + n < cap) {
        memcpy(out + o, s, n);
        o += n;
    }
    return o;
}

void calc_format_expr_ans(const char *e, double ans, char dec, char *out, size_t cap)
{
    size_t o = 0;
    if (!cap) return;
    for (size_t i = 0; e[i];) {
        char c = e[i];
        if (c == CALC_ANS) {
            char num[48];
            calc_format_number(ans, dec, num, sizeof(num));
            o = put(out, o, cap, num);
            i++;
            continue;
        }
        if (is_digit(c) || c == '.') {
            size_t j = i;
            while (is_digit(e[j])) j++;
            for (size_t k = i; k < j; k++) {
                if (o + 1 < cap) out[o++] = e[k];
            }
            if (e[j] == '.') {
                if (o + 1 < cap) out[o++] = dec;
                j++;
                while (is_digit(e[j])) {
                    if (o + 1 < cap) out[o++] = e[j];
                    j++;
                }
            }
            i = j;
            continue;
        }
        bool unary = c == '-' && (i == 0 || is_op(e[i - 1]) || e[i - 1] == '(');
        switch (c) {
        case '+': o = put(out, o, cap, " + "); break;
        case '-': o = put(out, o, cap, unary ? "\xE2\x88\x92" : " \xE2\x88\x92 "); break;
        case '*': o = put(out, o, cap, " \xC3\x97 "); break;
        case '/': o = put(out, o, cap, " \xC3\xB7 "); break;
        default:
            if (o + 1 < cap) out[o++] = c;
            break;
        }
        i++;
    }
    out[o] = '\0';
}

void calc_format_expr(const char *e, char dec, char *out, size_t cap)
{
    calc_format_expr_ans(e, 0, dec, out, cap);
}

/* ============================================================
 * Input
 * ============================================================ */

void calc_reset(calc_t *c)
{
    memset(c, 0, sizeof(*c));
}

static char last(const calc_t *c)
{
    size_t n = strlen(c->expr);
    return n ? c->expr[n - 1] : '\0';
}

static void append(calc_t *c, const char *s)
{
    size_t n = strlen(c->expr), m = strlen(s);
    if (n + m < CALC_EXPR_MAX) memcpy(c->expr + n, s, m + 1);
}

static void drop_last(calc_t *c)
{
    size_t n = strlen(c->expr);
    if (n) c->expr[n - 1] = '\0';
}

/* the number being typed at the end: its digit count and whether it has a
 * decimal point; *start its first character */
static void current_number(const calc_t *c, int *digits, bool *has_dot, size_t *start)
{
    size_t n = strlen(c->expr), i = n;
    *digits = 0;
    *has_dot = false;
    while (i > 0 && (is_digit(c->expr[i - 1]) || c->expr[i - 1] == '.')) {
        i--;
        if (c->expr[i] == '.') *has_dot = true;
        else (*digits)++;
    }
    *start = i;
}

static int count(const char *s, char ch)
{
    int n = 0;
    for (; *s; s++) n += *s == ch;
    return n;
}

static void key_digit(calc_t *c, int d)
{
    char l = last(c);
    if (l == ')' || l == '%' || l == CALC_ANS) append(c, "*");
    int digits;
    bool dot;
    size_t start;
    current_number(c, &digits, &dot, &start);
    if (digits >= CALC_NUM_DIGITS) return;
    /* "0" then a digit: the digit replaces the zero */
    if (!dot && digits == 1 && c->expr[start] == '0' && strlen(c->expr) == start + 1) drop_last(c);
    char s[2] = { (char)('0' + d), '\0' };
    append(c, s);
}

static void key_dot(calc_t *c)
{
    char l = last(c);
    if (l == ')' || l == '%' || l == CALC_ANS) append(c, "*");
    int digits;
    bool dot;
    size_t start;
    current_number(c, &digits, &dot, &start);
    if (dot) return;
    append(c, digits ? "." : "0.");
}

static void key_op(calc_t *c, char op)
{
    char l = last(c);
    char s[2] = { op, '\0' };
    if (l == '\0' || l == '(') {
        if (op == '-') append(c, s);     /* a negative number */
        return;
    }
    if (is_op(l)) {
        size_t n = strlen(c->expr);
        /* a unary minus at the start or after "(" stays one */
        if (n == 1 || c->expr[n - 2] == '(') return;
        c->expr[n - 1] = op;
        return;
    }
    append(c, s);
}

static void key_pct(calc_t *c)
{
    char l = last(c);
    if (is_digit(l) || l == '.' || l == ')' || l == CALC_ANS) append(c, "%");
}

static void key_paren(calc_t *c)
{
    char l = last(c);
    int open = count(c->expr, '('), close = count(c->expr, ')');
    if (l == '\0' || is_op(l) || l == '(') {
        append(c, "(");
    } else if (open > close) {
        append(c, ")");
    } else {
        append(c, "*(");
    }
}

/* "=": open parentheses closed, a trailing operator dropped */
static bool key_eq(calc_t *c)
{
    char e[CALC_EXPR_MAX];
    snprintf(e, sizeof(e), "%s", c->expr);
    for (;;) {
        size_t n = strlen(e);
        if (n && (is_op(e[n - 1]) || e[n - 1] == '(')) e[n - 1] = '\0';
        else break;
    }
    if (!e[0]) return false;
    int open = count(e, '('), close = count(e, ')');
    for (; open > close && strlen(e) + 1 < sizeof(e); close++) strcat(e, ")");
    snprintf(c->done, sizeof(c->done), "%s", e);
    c->err = calc_eval_ans(e, c->ans, &c->value);
    c->shown = true;
    return true;
}

bool calc_key(calc_t *c, calc_key_t k)
{
    if (c->shown) {
        bool go_on = k == CALC_ADD || k == CALC_SUB || k == CALC_MUL || k == CALC_DIV || k == CALC_PCT;
        if (k == CALC_EQ) return false;
        c->shown = false;
        c->expr[0] = '\0';
        if (go_on && c->err == CALC_OK) {
            /* on with the result, at its full precision */
            c->ans = c->value;
            c->expr[0] = CALC_ANS;
            c->expr[1] = '\0';
        }
        if (k == CALC_DEL || k == CALC_CLEAR) {
            calc_reset(c);
            return false;
        }
        c->err = CALC_OK;
    }
    if (k <= CALC_K9) {
        key_digit(c, (int)k);
        return false;
    }
    switch (k) {
    case CALC_DOT: key_dot(c); break;
    case CALC_ADD: key_op(c, '+'); break;
    case CALC_SUB: key_op(c, '-'); break;
    case CALC_MUL: key_op(c, '*'); break;
    case CALC_DIV: key_op(c, '/'); break;
    case CALC_PCT: key_pct(c); break;
    case CALC_PAREN: key_paren(c); break;
    case CALC_CLEAR: calc_reset(c); break;
    case CALC_DEL: drop_last(c); break;
    case CALC_EQ: return key_eq(c);
    default: break;
    }
    return false;
}

bool calc_candidate(const calc_t *c, char *out, size_t cap)
{
    if (!c->shown) return false;
    const char *s = c->done;
    size_t n = strlen(s), i = 0, a = 0, b = 0;
    while (i < n && is_digit(s[i])) { i++; a++; }
    if (!a || i >= n || !is_op(s[i])) return false;
    i++;
    while (i < n && is_digit(s[i])) { i++; b++; }
    if (!b || i != n || n > 40 || n + 1 > cap) return false;
    memcpy(out, s, n + 1);
    return true;
}
