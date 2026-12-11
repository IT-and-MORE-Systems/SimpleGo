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

#ifndef M_PI
#define M_PI 3.14159265358979323846
#endif
#ifndef M_E
#define M_E 2.71828182845904523536
#endif

/* ============================================================
 * Evaluation: recursive descent over the ASCII expression
 * ============================================================ */

typedef struct {
    const char *s;
    size_t i;
    calc_err_t err;
    double ans, rcl;
    bool rad;
} parser_t;

static double p_expr(parser_t *p);
static double p_factor(parser_t *p, bool *pct);

static bool is_digit(char c) { return c >= '0' && c <= '9'; }
static bool is_op(char c) { return c == '+' || c == '-' || c == '*' || c == '/'; }
/* Phone 19: the binary signs of the input, with the power */
static bool is_bin(char c) { return is_op(c) || c == '^'; }
/* a function: its letter and then "(" */
static bool is_func(char c) { return c && strchr("sctioalnrq", c) != NULL; }
/* a value of its own: a constant, the previous result, the recalled memory */
static bool is_const(char c) { return c == 'p' || c == 'e' || c == CALC_ANS || c == CALC_MEM; }
/* signs after a value */
static bool is_post(char c) { return c == '%' || c == 'Q' || c == 'K' || c == 'R'; }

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

/* DEG: whole multiples of 90 degrees exactly (sin 180 is 0, not 1.2e-16) */
static double trig(char f, double x, bool rad, calc_err_t *err)
{
    if (!rad) {
        double r = fmod(x, 360.0);
        if (r < 0) r += 360.0;
        if (fmod(r, 90.0) == 0) {
            int q = (int)(r / 90.0);          /* 0..3 */
            static const double S[4] = { 0, 1, 0, -1 }, C[4] = { 1, 0, -1, 0 };
            if (f == 's') return S[q];
            if (f == 'c') return C[q];
            if (C[q] == 0) {
                *err = CALC_ERR_RANGE;
                return 0;
            }
            return S[q] / C[q];
        }
        x = x * M_PI / 180.0;
    }
    return f == 's' ? sin(x) : f == 'c' ? cos(x) : tan(x);
}

static double func(parser_t *p, char f, double x)
{
    double v;
    switch (f) {
    case 's': case 'c': case 't': return trig(f, x, p->rad, &p->err);
    case 'i': v = asin(x); break;
    case 'o': v = acos(x); break;
    case 'a': v = atan(x); break;
    case 'l': return log10(x);
    case 'n': return log(x);
    case 'r': return sqrt(x);
    case 'q': return cbrt(x);
    default: p->err = CALC_ERR_SYNTAX; return 0;
    }
    return p->rad ? v : v * 180.0 / M_PI;
}

/* primary ('%' | squared | cubed | reciprocal)*; *pct: it ended in a
 * percent sign */
static double p_postfix(parser_t *p, bool *pct)
{
    double v;
    char c = p->s[p->i];
    *pct = false;
    if (is_func(c) && p->s[p->i + 1] == '(') {
        p->i += 2;
        double x = p_expr(p);
        if (p->s[p->i] != ')') {
            p->err = CALC_ERR_SYNTAX;
            return 0;
        }
        p->i++;
        v = p->err == CALC_OK ? func(p, c, x) : 0;
    } else if (c == '(') {
        p->i++;
        v = p_expr(p);
        if (p->s[p->i] != ')') {
            p->err = CALC_ERR_SYNTAX;
            return 0;
        }
        p->i++;
    } else if (c == CALC_ANS) {
        p->i++;
        v = p->ans;
    } else if (c == CALC_MEM) {
        p->i++;
        v = p->rcl;
    } else if (c == 'p') {
        p->i++;
        v = M_PI;
    } else if (c == 'e') {
        p->i++;
        v = M_E;
    } else {
        v = p_number(p);
    }
    while (p->err == CALC_OK && is_post(p->s[p->i])) {
        char o = p->s[p->i++];
        *pct = o == '%';
        if (o == '%') {
            v /= 100;
        } else if (o == 'Q') {
            v *= v;
        } else if (o == 'K') {
            v = v * v * v;
        } else {
            if (v == 0) {
                p->err = CALC_ERR_DIV0;
                return 0;
            }
            v = 1 / v;
        }
    }
    return v;
}

/* postfix ('^' factor)?: right-associative, the exponent may be negative */
static double p_power(parser_t *p, bool *pct)
{
    double v = p_postfix(p, pct);
    if (p->err == CALC_OK && p->s[p->i] == '^') {
        p->i++;
        bool epct;
        double x = p_factor(p, &epct);
        *pct = false;
        if (v == 0 && x < 0) {
            if (p->err == CALC_OK) p->err = CALC_ERR_DIV0;
            return 0;
        }
        v = pow(v, x);
    }
    return v;
}

static double p_factor(parser_t *p, bool *pct)
{
    if (p->s[p->i] == '-') {
        p->i++;
        return -p_factor(p, pct);
    }
    return p_power(p, pct);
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

static calc_err_t eval(parser_t *p, double *out)
{
    double v = p_expr(p);
    if (p->err == CALC_OK && p->s[p->i] != '\0') p->err = CALC_ERR_SYNTAX;
    if (p->err == CALC_OK && !isfinite(v)) p->err = CALC_ERR_RANGE;
    if (p->err == CALC_OK && v == 0) v = 0;     /* no "-0" */
    *out = p->err == CALC_OK ? v : 0;
    return p->err;
}

calc_err_t calc_eval_ans(const char *expr, double ans, double *out)
{
    parser_t p = { .s = expr, .i = 0, .err = CALC_OK, .ans = ans };
    return eval(&p, out);
}

calc_err_t calc_eval_in(const calc_t *c, const char *expr, double *out)
{
    parser_t p = { .s = expr, .i = 0, .err = CALC_OK, .ans = c->ans, .rcl = c->rcl, .rad = c->rad };
    return eval(&p, out);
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

/* Phone 19: what a letter of the input shows */
static const char *token_text(char c)
{
    switch (c) {
    case 's': return "sin";
    case 'c': return "cos";
    case 't': return "tan";
    case 'i': return "sin\xE2\x81\xBB\xC2\xB9";        /* sin⁻¹ */
    case 'o': return "cos\xE2\x81\xBB\xC2\xB9";
    case 'a': return "tan\xE2\x81\xBB\xC2\xB9";
    case 'l': return "lg";
    case 'n': return "ln";
    case 'r': return "\xE2\x88\x9A";                   /* √ */
    case 'q': return "\xC2\xB3\xE2\x88\x9A";           /* ³√ */
    case 'p': return "\xCF\x80";                       /* π */
    case 'e': return "e";
    case 'Q': return "\xC2\xB2";                       /* ² */
    case 'K': return "\xC2\xB3";                       /* ³ */
    case 'R': return "\xE2\x81\xBB\xC2\xB9";           /* ⁻¹ */
    default: return NULL;
    }
}

static void format_input(const char *e, double ans, double rcl, char dec, char *out, size_t cap)
{
    size_t o = 0;
    if (!cap) return;
    for (size_t i = 0; e[i];) {
        char c = e[i];
        if (c == CALC_ANS || c == CALC_MEM) {
            char num[48];
            calc_format_number(c == CALC_ANS ? ans : rcl, dec, num, sizeof(num));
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
        const char *t = token_text(c);
        if (t) {
            o = put(out, o, cap, t);
            i++;
            continue;
        }
        bool unary = c == '-' && (i == 0 || is_bin(e[i - 1]) || e[i - 1] == '(');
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

void calc_format_expr_ans(const char *e, double ans, char dec, char *out, size_t cap)
{
    format_input(e, ans, 0, dec, out, cap);
}

void calc_format_input(const calc_t *c, const char *e, char dec, char *out, size_t cap)
{
    format_input(e, c->ans, c->rcl, dec, out, cap);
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

/* "C": the input and the result go; the memory and DEG / RAD stay */
static void clear_input(calc_t *c)
{
    double mem = c->mem, rcl = c->rcl;
    bool rad = c->rad;
    calc_reset(c);
    c->mem = mem;
    c->rcl = rcl;
    c->rad = rad;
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

/* the input ends with a value (a number, a constant, ")" or a sign after
 * a value): what follows it multiplies */
static bool ends_value(char l)
{
    return is_digit(l) || l == '.' || l == ')' || is_post(l) || is_const(l);
}

/* the input ends with a value that is not a number being typed */
static bool ends_closed(char l)
{
    return l == ')' || is_post(l) || is_const(l);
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

int calc_open_parens(const calc_t *c)
{
    if (c->shown) return 0;
    int n = count(c->expr, '(') - count(c->expr, ')');
    return n > 0 ? n : 0;
}

static void key_digit(calc_t *c, int d)
{
    if (ends_closed(last(c))) append(c, "*");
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
    if (ends_closed(last(c))) append(c, "*");
    int digits;
    bool dot;
    size_t start;
    current_number(c, &digits, &dot, &start);
    if (dot) return;
    append(c, digits ? "." : "0.");
}

/* op: + - * / or ^ */
static void key_op(calc_t *c, char op)
{
    char l = last(c);
    char s[2] = { op, '\0' };
    if (l == '\0' || l == '(') {
        if (op == '-') append(c, s);     /* a negative number */
        return;
    }
    /* a negative exponent */
    if (l == '^' && op == '-') {
        append(c, s);
        return;
    }
    if (is_bin(l)) {
        size_t n = strlen(c->expr);
        /* a unary minus at the start or after "(" stays one */
        if (n == 1 || c->expr[n - 2] == '(') return;
        /* a unary minus after a sign (from ±): both go */
        if (l == '-' && is_bin(c->expr[n - 2])) {
            c->expr[--n] = '\0';
            if (n == 1 || c->expr[n - 2] == '(') return;
        }
        c->expr[n - 1] = op;
        return;
    }
    append(c, s);
}

/* a sign after a value: % squared cubed reciprocal */
static void key_post(calc_t *c, const char *s)
{
    if (ends_value(last(c))) append(c, s);
}

/* a value or a function: after a value it multiplies */
static void key_value(calc_t *c, const char *s)
{
    if (ends_value(last(c))) append(c, "*");
    append(c, s);
}

static void key_paren(calc_t *c)
{
    char l = last(c);
    int open = count(c->expr, '('), close = count(c->expr, ')');
    if (l == '\0' || is_bin(l) || l == '(') {
        append(c, "(");
    } else if (open > close) {
        append(c, ")");
    } else {
        append(c, "*(");
    }
}

static void key_close(calc_t *c)
{
    if (calc_open_parens(c) > 0 && ends_value(last(c))) append(c, ")");
}

/* where the value at the end of the input starts, -1 if it does not end
 * with one */
static int operand_start(const calc_t *c)
{
    const char *e = c->expr;
    int i = (int)strlen(e);
    while (i > 0 && is_post(e[i - 1])) i--;
    if (i == 0) return -1;
    if (e[i - 1] == ')') {
        int depth = 0, j = i - 1;
        for (; j >= 0; j--) {
            if (e[j] == ')') depth++;
            else if (e[j] == '(' && --depth == 0) break;
        }
        if (j < 0) return -1;
        if (j > 0 && is_func(e[j - 1])) j--;
        return j;
    }
    if (is_digit(e[i - 1]) || e[i - 1] == '.') {
        while (i > 0 && (is_digit(e[i - 1]) || e[i - 1] == '.')) i--;
        return i;
    }
    if (is_const(e[i - 1])) return i - 1;
    return -1;
}

/* ±: the sign of the value at the end, or a minus for the next one */
static void key_neg(calc_t *c)
{
    char *e = c->expr;
    size_t n = strlen(e);
    int st = operand_start(c);
    if (st < 0) {
        char l = last(c);
        if (l == '-' && (n == 1 || is_bin(e[n - 2]) || e[n - 2] == '(')) drop_last(c);
        else if (l == '\0' || l == '(' || is_bin(l)) append(c, "-");
        return;
    }
    if (st > 0 && e[st - 1] == '-' && (st == 1 || is_bin(e[st - 2]) || e[st - 2] == '(')) {
        memmove(e + st - 1, e + st, n - (size_t)st + 1);
        return;
    }
    if (n + 1 >= CALC_EXPR_MAX) return;
    memmove(e + st + 1, e + st, n - (size_t)st + 1);
    e[st] = '-';
}

static void key_del(calc_t *c)
{
    size_t n = strlen(c->expr);
    if (!n) return;
    bool paren = c->expr[n - 1] == '(';
    drop_last(c);
    /* "sin(" goes as one */
    if (paren && is_func(last(c))) drop_last(c);
}

/* "=": open parentheses closed, a trailing sign or function dropped */
static bool key_eq(calc_t *c)
{
    char e[CALC_EXPR_MAX];
    snprintf(e, sizeof(e), "%s", c->expr);
    for (;;) {
        size_t n = strlen(e);
        if (n && (is_bin(e[n - 1]) || e[n - 1] == '(' || is_func(e[n - 1]))) e[n - 1] = '\0';
        else break;
    }
    if (!e[0]) return false;
    int open = count(e, '('), close = count(e, ')');
    for (; open > close && strlen(e) + 1 < sizeof(e); close++) strcat(e, ")");
    snprintf(c->done, sizeof(c->done), "%s", e);
    c->err = calc_eval_in(c, e, &c->value);
    c->shown = true;
    return true;
}

/* M+ and M-: the result shown, or the input calculated first */
static void key_mem(calc_t *c, double sign)
{
    if (!c->shown && !key_eq(c)) return;
    if (c->err == CALC_OK) c->mem += sign * c->value;
    if (c->mem == 0) c->mem = 0;    /* no "-0" */
}

bool calc_key(calc_t *c, calc_key_t k)
{
    /* the keys that change no input */
    switch (k) {
    case CALC_2ND: c->second = !c->second; return false;
    case CALC_DEG: c->rad = !c->rad; return false;
    case CALC_MC: c->mem = 0; return false;
    case CALC_MPLUS: key_mem(c, 1); return false;
    case CALC_MMINUS: key_mem(c, -1); return false;
    default: break;
    }
    if (c->shown) {
        bool go_on = k == CALC_ADD || k == CALC_SUB || k == CALC_MUL || k == CALC_DIV || k == CALC_PCT ||
                     k == CALC_POW || k == CALC_SQR || k == CALC_INV || k == CALC_NEG;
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
            clear_input(c);
            return false;
        }
        c->err = CALC_OK;
    }
    if (k <= CALC_K9) {
        key_digit(c, (int)k);
        return false;
    }
    bool second = c->second;
    switch (k) {
    case CALC_SIN: case CALC_COS: case CALC_TAN: case CALC_LG: case CALC_LN:
    case CALC_SQRT: case CALC_SQR:
        c->second = false;          /* "2nd" holds for one function */
        break;
    default: break;
    }
    switch (k) {
    case CALC_DOT: key_dot(c); break;
    case CALC_ADD: key_op(c, '+'); break;
    case CALC_SUB: key_op(c, '-'); break;
    case CALC_MUL: key_op(c, '*'); break;
    case CALC_DIV: key_op(c, '/'); break;
    case CALC_POW: key_op(c, '^'); break;
    case CALC_PCT: key_post(c, "%"); break;
    case CALC_SQR: key_post(c, second ? "K" : "Q"); break;
    case CALC_INV: key_post(c, "R"); break;
    case CALC_PAREN: key_paren(c); break;
    case CALC_OPEN: key_value(c, "("); break;
    case CALC_CLOSE: key_close(c); break;
    case CALC_SIN: key_value(c, second ? "i(" : "s("); break;
    case CALC_COS: key_value(c, second ? "o(" : "c("); break;
    case CALC_TAN: key_value(c, second ? "a(" : "t("); break;
    case CALC_LG: key_value(c, second ? "10^(" : "l("); break;
    case CALC_LN: key_value(c, second ? "e^(" : "n("); break;
    case CALC_SQRT: key_value(c, second ? "q(" : "r("); break;
    case CALC_PI: key_value(c, "p"); break;
    case CALC_E: key_value(c, "e"); break;
    case CALC_MR: {
        c->rcl = c->mem;
        char s[2] = { CALC_MEM, '\0' };
        key_value(c, s);
        break;
    }
    case CALC_NEG: key_neg(c); break;
    case CALC_CLEAR: clear_input(c); break;
    case CALC_DEL: key_del(c); break;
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
