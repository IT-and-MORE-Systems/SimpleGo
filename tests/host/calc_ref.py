#!/usr/bin/env python3
# SimpleGo - calc_ref.py
# SPDX-License-Identifier: AGPL-3.0
#
# The reference for the P4 calculator (devices/esp32p4_jc4880/ui/widgets/
# ui_calc_engine.c), written apart from it: evaluates expressions with
# Python floats and formats them as the calculator should show them.
#
#   python tests/host/calc_ref.py OUT
#
# writes OUT with one case per line, tab-separated:
#   ASCII expression, result (German), result (English),
#   expression (German), expression (English)
# The result is "ERR:div0", "ERR:syntax" or "ERR:range" for an error.
# 400 random expressions (fixed seed) and the fixed cases below.

import math
import random
import sys

FIXED = [
    '1250*12', '0.1+0.2', '1/3', '2/3', '10/4', '5/0', '0/0', '100+10%', '100-10%', '200*10%',
    '50%', '(100+10)%', '100+(10%)', '2+3*4', '(2+3)*4', '-5+3', '-(2+3)', '2*-3', '7/-2',
    '1234567.891', '999999999999999', '999999999999999*10', '0.000000001', '0.0000000001/7',
    '123456789*987654321', '1.5', '0.5-0.5', '12.', '3*(4+(5-1))', '100/3*3', '1e5',
    '1+', '(', ')', '1..2', '', '--5', '5%%',
]

OPS = '+-*/'


class Ref:
    def __init__(self, s):
        self.s = s
        self.i = 0

    def peek(self):
        return self.s[self.i] if self.i < len(self.s) else ''

    def expr(self):
        v = self.term(None)
        while self.peek() in ('+', '-') and self.peek():
            op = self.s[self.i]
            self.i += 1
            r = self.term(v)
            v = v + r if op == '+' else v - r
        return v

    def term(self, base):
        v, pct = self.factor()
        if base is not None and pct and self.peek() not in ('*', '/'):
            return base * v
        while self.peek() in ('*', '/') and self.peek():
            op = self.s[self.i]
            self.i += 1
            r, _ = self.factor()
            if op == '*':
                v = v * r
            else:
                if r == 0:
                    raise ZeroDivisionError
                v = v / r
        return v

    def factor(self):
        if self.peek() == '-':
            self.i += 1
            v, pct = self.factor()
            return -v, pct
        if self.peek() == '(':
            self.i += 1
            v = self.expr()
            if self.peek() != ')':
                raise SyntaxError
            self.i += 1
        else:
            j = self.i
            while self.peek() and (self.peek().isdigit() or self.peek() == '.'):
                self.i += 1
            text = self.s[j:self.i]
            if not any(ch.isdigit() for ch in text) or text.count('.') > 1:
                raise SyntaxError
            v = float(text)
        pct = False
        while self.peek() == '%':
            self.i += 1
            v = v / 100
            pct = True
        return v, pct


def evaluate(s):
    r = Ref(s)
    try:
        v = r.expr()
        if r.i != len(s):
            return 'syntax', 0.0
    except ZeroDivisionError:
        return 'div0', 0.0
    except (SyntaxError, OverflowError):
        return 'syntax', 0.0
    if math.isinf(v) or math.isnan(v):
        return 'range', 0.0
    return None, v + 0.0


def fmt_number(v, dec):
    group = '.' if dec == ',' else ','
    if v == 0:
        return '0'
    a = abs(v)
    if a >= 1e15 or a < 1e-9:
        m, e = ('%.9e' % v).split('e')
        if '.' in m:
            m = m.rstrip('0').rstrip('.')
        return m.replace('.', dec) + 'E' + str(int(e))
    digits = 1 if a < 1 else math.floor(math.log10(a)) + 1
    s = '%.*f' % (max(0, 10 - digits), v)
    if '.' in s:
        s = s.rstrip('0').rstrip('.')
    if s == '-0':
        s = '0'
    neg = s.startswith('-')
    if neg:
        s = s[1:]
    ip, _, fp = s.partition('.')
    out = ''
    for k, ch in enumerate(ip):
        if k and (len(ip) - k) % 3 == 0:
            out += group
        out += ch
    if fp:
        out += dec + fp
    return ('-' if neg else '') + out


def fmt_expr(s, dec):
    # numbers as typed (no grouping), the language's decimal separator
    out = ''
    i = 0
    while i < len(s):
        c = s[i]
        if c.isdigit() or c == '.':
            j = i
            while j < len(s) and s[j].isdigit():
                j += 1
            out += s[i:j]
            if j < len(s) and s[j] == '.':
                out += dec
                j += 1
                while j < len(s) and s[j].isdigit():
                    out += s[j]
                    j += 1
            i = j
            continue
        unary = c == '-' and (i == 0 or s[i - 1] in OPS or s[i - 1] == '(')
        out += {'+': ' + ', '-': '−' if unary else ' − ', '*': ' × ',
                '/': ' ÷ '}.get(c, c)
        i += 1
    return out


def rnd_number(r):
    k = r.random()
    if k < 0.5:
        return str(r.randint(0, 9999))
    if k < 0.8:
        return '%d.%s' % (r.randint(0, 999), str(r.randint(0, 999)).rstrip('0') or '5')
    return str(r.randint(0, 99999999))


def rnd_operand(r, depth):
    k = r.random()
    if depth < 2 and k < 0.15:
        return '(' + rnd_expr(r, depth + 1) + ')'
    s = rnd_number(r)
    if k > 0.9:
        s += '%'
    if r.random() < 0.05:
        s = '-' + s
    return s


def rnd_expr(r, depth=0):
    n = r.randint(1, 4)
    s = rnd_operand(r, depth)
    for _ in range(n):
        s += r.choice(OPS) + rnd_operand(r, depth)
    return s


def main():
    if len(sys.argv) != 2:
        print('usage: calc_ref.py OUT', file=sys.stderr)
        return 2
    r = random.Random(15)
    cases = FIXED + [rnd_expr(r) for _ in range(400)]
    with open(sys.argv[1], 'w', encoding='utf-8', newline='\n') as f:
        for s in cases:
            err, v = evaluate(s)
            de = 'ERR:' + err if err else fmt_number(v, ',')
            en = 'ERR:' + err if err else fmt_number(v, '.')
            f.write('\t'.join([s, de, en, fmt_expr(s, ','), fmt_expr(s, '.')]) + '\n')
    print('%d cases' % len(cases))
    return 0


if __name__ == '__main__':
    sys.exit(main())
