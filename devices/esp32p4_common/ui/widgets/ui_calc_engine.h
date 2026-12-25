/**
 * SimpleGo - ui_calc_engine.h
 * The calculator's arithmetic and input rules, without LVGL (host-tested:
 * tests/host/test_calc.c against tests/host/calc_ref.py).
 *
 * The expression is kept in plain ASCII: digits, '.', + - * /, %, ( and ),
 * and CALC_ANS for the previous result (kept at full precision).
 * The display turns it into the language's form (calc_format_expr:
 * decimal separator and the signs + − × ÷; the numbers as typed, as on
 * the Lock artboard; results get thousands separators).
 *
 * Phone 19, the scientific keys (the lock's calculator): functions are a
 * letter followed by "(" (s c t sin cos tan, i o a their inverses, l lg,
 * n ln, r square root, q cube root), constants p (pi), e and CALC_MEM (the
 * value MR recalled), postfix Q (squared), K (cubed), R (reciprocal), and
 * the binary "^" (power, right-associative, above the unary minus on its
 * left: -2^2 is -4). Trigonometry follows the DEG / RAD mode; in DEG whole
 * multiples of 90 degrees give exact values (cos 90 is 0, tan 90 an error).
 *
 * Rules:
 *  - x% is x/100, except right after + or −, where a + b% is a + a·b/100
 *    (as pocket calculators and phones do), when b% is the whole operand;
 *  - "( )" opens a parenthesis where a number may start, closes one where
 *    a number ends and one is open, else multiplies with a new one;
 *  - a digit after ")" or "%" multiplies; a second operator replaces the
 *    first; "=" closes open parentheses and drops a trailing operator;
 *  - after "=", a digit starts anew, an operator goes on with the result.
 *
 * Copyright (C) 2026 Sascha Dämgen, IT & MORE Systems
 * SPDX-License-Identifier: AGPL-3.0
 */
#ifndef UI_CALC_ENGINE_H
#define UI_CALC_ENGINE_H

#include <stdbool.h>
#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

#define CALC_EXPR_MAX    64     /* bytes of the ASCII expression */
#define CALC_NUM_DIGITS  15     /* digits of one number */
#define CALC_ANS         'A'    /* the previous result in an expression */
#define CALC_MEM         'M'    /* the value MR recalled */

typedef enum {
    CALC_K0 = 0, CALC_K1, CALC_K2, CALC_K3, CALC_K4, CALC_K5, CALC_K6, CALC_K7, CALC_K8, CALC_K9,
    CALC_DOT, CALC_ADD, CALC_SUB, CALC_MUL, CALC_DIV, CALC_PCT, CALC_PAREN, CALC_CLEAR, CALC_DEL,
    CALC_EQ,
    /* Phone 19: the scientific keys */
    CALC_2ND, CALC_DEG, CALC_SIN, CALC_COS, CALC_TAN,
    CALC_POW, CALC_LG, CALC_LN, CALC_OPEN, CALC_CLOSE,
    CALC_SQRT, CALC_SQR, CALC_PI, CALC_E, CALC_INV,
    CALC_MC, CALC_MR, CALC_MPLUS, CALC_MMINUS, CALC_NEG,
} calc_key_t;

typedef enum {
    CALC_OK = 0,
    CALC_ERR_SYNTAX = -1,
    CALC_ERR_DIV0 = -2,
    CALC_ERR_RANGE = -3,
} calc_err_t;

typedef struct {
    char expr[CALC_EXPR_MAX];   /* the input, ASCII */
    char done[CALC_EXPR_MAX];   /* the expression of the last "=" */
    double value;               /* its result */
    double ans;                 /* the value of CALC_ANS */
    bool shown;                 /* a result is shown (after "=") */
    calc_err_t err;             /* of the last "=" */
    /* Phone 19 */
    bool second;                /* "2nd": the next function key is its inverse */
    bool rad;                   /* angles in radians (DEG when false) */
    double mem;                 /* the memory (MC MR M+ M-) */
    double rcl;                 /* the value of CALC_MEM */
} calc_t;

void calc_reset(calc_t *c);

/** One key. Returns true if it was "=" with a result or an error. */
bool calc_key(calc_t *c, calc_key_t k);

/** Evaluate an ASCII expression (CALC_ANS: ans; angles in degrees) */
calc_err_t calc_eval(const char *expr, double *out);
calc_err_t calc_eval_ans(const char *expr, double ans, double *out);
/** Evaluate with the calculator's own values (ans, rcl) and its mode */
calc_err_t calc_eval_in(const calc_t *c, const char *expr, double *out);

/** A number in the language's form: dec is its decimal separator ('.' or
 *  ','), the other one groups thousands. At most 10 significant digits,
 *  scientific beyond 1e15. */
void calc_format_number(double v, char dec, char *out, size_t cap);

/** The ASCII expression in the language's form (UTF-8: spaces around the
 *  signs, − × ÷, the language's decimal separator, numbers ungrouped;
 *  CALC_ANS as a formatted result) */
void calc_format_expr(const char *expr, char dec, char *out, size_t cap);
void calc_format_expr_ans(const char *expr, double ans, char dec, char *out, size_t cap);
/** The input of c (its ans and rcl) in the language's form */
void calc_format_input(const calc_t *c, const char *expr, char dec, char *out, size_t cap);

/** Parentheses opened and not yet closed in the input */
int calc_open_parens(const calc_t *c);

/** The expression of the last "=" if it is a calculation that can open
 *  something: digits, one of + - * /, digits (sg_profile_candidate). */
bool calc_candidate(const calc_t *c, char *out, size_t cap);

#ifdef __cplusplus
}
#endif

#endif /* UI_CALC_ENGINE_H */
