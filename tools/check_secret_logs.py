#!/usr/bin/env python3
# SPDX-License-Identifier: AGPL-3.0-or-later
"""
check_secret_logs.py - fail if a log statement may print secret material.

Two modes:

  Source mode (default): scans the C sources of the firmware for log calls
  (ESP_LOGx, ESP_EARLY_LOGx, ESP_DRAM_LOGx, ESP_LOG_BUFFER_*, esp_log_buffer_*,
  printf, fprintf, puts) and fails on:

    A. an argument that names secret material: private keys, shared secrets,
       chain, root, header and message keys, DH and KDF outputs, post-quantum
       secrets, nonces and IVs, message plaintext, display names, connection
       info, invitation links;
    B. a buffer dump (ESP_LOG_BUFFER_*, esp_log_buffer_*) of anything;
    C. a hex dump loop: a %x conversion whose argument is indexed by a
       variable (buf[i]), which prints whole buffers such as raw
       transmissions;
    D. a queue, session or entity ID indexed at byte 4 or above (only a
       prefix of at most 4 bytes may be logged).

  A finding is accepted only with a marker comment on the same line or on
  the line directly above the call:   // log-ok: <reason>
  Use it only for public data or fixed test vectors.

  Log mode (--log FILE): scans a captured serial log for lines that look
  like secret material leaked at run time (long hex strings next to key
  words, plaintext markers). Use it on a full session log.

Exit code: 0 clean, 1 findings, 2 usage error.

Usage:
  python tools/check_secret_logs.py            # scan sources from repo root
  python tools/check_secret_logs.py --log monitor.log
"""

import argparse
import os
import re
import sys

ROOT = os.path.abspath(os.path.join(os.path.dirname(__file__), ".."))

SCAN_DIRS = ["main", "devices", "components"]
# Third-party code we do not modify (no logging of our secrets inside).
EXCLUDE_DIRS = {
    os.path.join("components", "zstd"),
    # upstream wolfSSL submodule; our glue in components/wolfssl is scanned
    os.path.join("components", "wolfssl", "wolfssl"),
    os.path.join("components", "sntrup761", "pqclean"),
    # upstream libjpeg-turbo and LodePNG submodules of sg_image (their
    # command-line tools print picture data; our code in sg_image is scanned)
    os.path.join("components", "sg_image", "libjpeg-turbo"),
    os.path.join("components", "sg_image", "lodepng"),
}

LOG_CALL = re.compile(
    r"\b(ESP_(?:EARLY_|DRAM_)?LOG[EWIDV]|ESP_LOG_LEVEL(?:_LOCAL)?|"
    r"ESP_LOG_BUFFER_\w+|esp_log_buffer_\w+|esp_log_write|"
    r"printf|fprintf|puts|putchar|sprintf|snprintf)\s*\("
)
# Formatting into a buffer is only checked for hex dumps (rule C): the
# buffer is usually logged a few lines later.
FORMAT_ONLY = re.compile(r"^(sprintf|snprintf)$")
BUFFER_DUMP = re.compile(r"^(ESP_LOG_BUFFER_\w+|esp_log_buffer_\w+)$")

# Identifiers (lower case, whole identifier or component split on '_')
# that name secret material.
SECRET_IDENT = re.compile(
    r"""(
        private | priv | secret | shared | seed |
        root_key | chain_key | header_key | message_key | msg_key |
        next_header | nhk\w* | (?<![a-z])hk[a-z0-9_]* |
        (?<![a-z])rk\d* | (?<![a-z])ck\d* | (?<![a-z])mk\b | hist_mk |
        (?<![a-z])sk(?![a-z]) | own_kem_sk | kem_ss | pending_ss | (?<![a-z])ss(?![a-z]) | ss_enc | ss_dec |
        dh_out | dh_secret | dh_combined | (?<![a-z])dh\d | dh_result |
        kdf_output | kdf_out | (?<![a-z])ikm | (?<![a-z])okm | (?<![a-z])prk |
        nonce | (?<![a-z])iv(?![a-z]) | iv_body | iv_header |
        plaintext | plain | (?<![a-z])pt(?![a-z]) | decrypted | msg_text | message_text |
        display_name | peer_name | contact_name | user_name | (?<![a-z])name(?![a-z]) |
        conn_info | conninfo | (?<![a-z])json(?![a-z]) | invitation | inv_link | (?<![a-z])link(?![a-z]) | (?<![a-z])uri(?![a-z]) |
        (?<![a-z])invite(?![a-z]) | (?<![a-z])text(?![a-z]) | text_start | (?<![a-z])content(?![a-z]) |
        password | passwd | (?<![a-z])psk |
        ^(?:msg|message|kbd_msg|chat_msg|text_msg|out_msg|in_msg)$
    )""",
    re.X,
)
# Identifier suffixes that are metadata, never the secret itself.
META_SUFFIX = re.compile(r"(_len|len|_length|length|_size|size|_count|count|_idx|idx|_chars|_bytes|"
                         r"_valid|valid|_ready|ready|_state|_set|_ok|_ret|_err|_type|_tag|"
                         r"_bytes|_max|_offset|_flag|_flags|_mode|_enabled|_active)$")

ID_IDENT = re.compile(r"(session_id|sess_id|sessid|queue_id|(?<![a-z])qid|rcv_id|snd_id|"
                      r"recipient_id|sender_id|entity_id|ent_id|notifier_id|conn_id|"
                      r"(?<![a-z])rid|(?<![a-z])sid)")

# A byte selected by a variable index, as in a dump loop: buf[i], buf[d+j].
# Not a struct array element such as contacts[i].id[0].
VAR_INDEX = re.compile(r"\[\s*[A-Za-z_][A-Za-z0-9_]*\s*(?:[+\-*]\s*\w+\s*)?\](?!\s*(?:\.|->|\[))")

HEX_CONV = re.compile(r"%[-+ #0]*\d*(?:hh|h|l|ll)?[xX]")

STRING_LIT = re.compile(r'"(?:\\.|[^"\\])*"')
CHAR_LIT = re.compile(r"'(?:\\.|[^'\\])'")


def strip_comments(src):
    """Replace comments with spaces, keep line structure and strings."""
    out = []
    i, n = 0, len(src)
    in_str = None
    while i < n:
        c = src[i]
        if in_str:
            out.append(c)
            if c == "\\" and i + 1 < n:
                out.append(src[i + 1])
                i += 2
                continue
            if c == in_str:
                in_str = None
            i += 1
            continue
        if c in "\"'":
            in_str = c
            out.append(c)
            i += 1
            continue
        if src.startswith("//", i):
            j = src.find("\n", i)
            j = n if j < 0 else j
            out.append(" " * (j - i))
            i = j
            continue
        if src.startswith("/*", i):
            j = src.find("*/", i + 2)
            j = n if j < 0 else j + 2
            out.append("".join(ch if ch == "\n" else " " for ch in src[i:j]))
            i = j
            continue
        out.append(c)
        i += 1
    return "".join(out)


def call_args(code, start):
    """Return (args_text, end_index) for the call whose '(' is at start."""
    depth = 0
    i, n = start, len(code)
    in_str = None
    while i < n:
        c = code[i]
        if in_str:
            if c == "\\":
                i += 2
                continue
            if c == in_str:
                in_str = None
        elif c in "\"'":
            in_str = c
        elif c == "(":
            depth += 1
        elif c == ")":
            depth -= 1
            if depth == 0:
                return code[start + 1:i], i
        i += 1
    return code[start + 1:], n


def identifiers(expr):
    """Identifiers used as values: no string contents, no function names."""
    expr = STRING_LIT.sub(" ", expr)
    expr = CHAR_LIT.sub(" ", expr)
    expr = re.sub(r"[A-Za-z_][A-Za-z0-9_]*\s*\(", "(", expr)
    return re.findall(r"[A-Za-z_][A-Za-z0-9_]*", expr)


def is_secret_ident(ident):
    low = ident.lower()
    if low.isupper() or ident.isupper():
        return False  # macros and constants such as SNTRUP761_BYTES
    if META_SUFFIX.search(low):
        return False
    return bool(SECRET_IDENT.search(low))


def has_marker(lines, first_line, last_line):
    lo = max(0, first_line - 2)
    for k in range(lo, min(len(lines), last_line + 1)):
        if "log-ok:" in lines[k]:
            return True
    return False


def scan_file(path):
    with open(path, encoding="utf-8", errors="replace") as f:
        raw = f.read()
    lines = raw.split("\n")
    code = strip_comments(raw)
    findings = []
    for m in LOG_CALL.finditer(code):
        name = m.group(1)
        args, end = call_args(code, m.end() - 1)
        first = code.count("\n", 0, m.start())
        last = code.count("\n", 0, end)
        if has_marker(lines, first, last):
            continue
        reasons = []
        fmt = " ".join(s[1:-1] for s in STRING_LIT.findall(args))
        if FORMAT_ONLY.match(name):
            if HEX_CONV.search(fmt) and "%s" not in fmt and VAR_INDEX.search(STRING_LIT.sub(" ", args)):
                snippet = " ".join(code[m.start():end + 1].split())[:160]
                findings.append((first + 1, "C hex dump into a buffer", snippet))
            continue
        if name == "putchar" or (name == "printf" and re.search(r"%c", fmt)):
            if identifiers(args):
                reasons.append("E character dump")
        # Argument expressions without the format string
        idents = identifiers(args)
        # Skip the TAG / tag argument and the call's own name
        secret = sorted({i for i in idents if is_secret_ident(i)})
        if secret:
            reasons.append("A secret identifier: " + ", ".join(secret))
        if BUFFER_DUMP.match(name):
            reasons.append("B buffer dump")
        if HEX_CONV.search(fmt) and VAR_INDEX.search(STRING_LIT.sub(" ", args)):
            reasons.append("C hex dump loop")
        for idm in re.finditer(r"([A-Za-z_][A-Za-z0-9_.>\-]*)\s*\[\s*(\d+)\s*\]", STRING_LIT.sub(" ", args)):
            base = idm.group(1).lower()
            if ID_IDENT.search(base) and int(idm.group(2)) >= 4:
                reasons.append("D ID byte %s beyond a 4-byte prefix" % idm.group(2))
                break
        if reasons:
            snippet = " ".join(code[m.start():end + 1].split())
            if len(snippet) > 160:
                snippet = snippet[:157] + "..."
            findings.append((first + 1, "; ".join(reasons), snippet))
    return findings


def scan_sources():
    total = 0
    for d in SCAN_DIRS:
        base = os.path.join(ROOT, d)
        for dirpath, dirnames, filenames in os.walk(base):
            rel = os.path.relpath(dirpath, ROOT)
            if any(rel == e or rel.startswith(e + os.sep) for e in EXCLUDE_DIRS):
                dirnames[:] = []
                continue
            for fn in sorted(filenames):
                if not fn.endswith((".c", ".h", ".cpp")):
                    continue
                p = os.path.join(dirpath, fn)
                for line, why, snip in scan_file(p):
                    total += 1
                    print("%s:%d: %s\n    %s" % (os.path.relpath(p, ROOT).replace(os.sep, "/"), line, why, snip))
    return total


# ---- Log mode ----

# Key words are whole words ("iv" must not match inside "driver"). Up to
# 8 hex digits are a prefix of at most 4 bytes, the same limit as rule D
# in source mode; more digits are reported.
LOG_PATTERNS = [
    (re.compile(r"(?i)\b(priv\w*|secret|shared|root|chain|header key|hk\w*|nhk\w*|msg key|message key|"
                r"mk|kem_ss|pending_ss|nonce|iv|dh)\b[^\n]{0,24}[:=]\s*(?:0x)?[0-9a-f]{9,}"),
     "key word followed by hex"),
    (re.compile(r"(?i)\b(?:[0-9a-f]{2}[ :]){15,}[0-9a-f]{2}\b"), "long hex dump"),
    (re.compile(r"simplex:/|smp://[^\s]*#|https://simplex\.chat/(?:contact|invitation)"),
     "invitation link"),
    # "Plaintext: 309 bytes" is a length, not the text.
    (re.compile(r"(?i)\b(plaintext|decrypted text|msg text|message text)\b\s*[:=](?!\s*\d+\s*bytes\b)"),
     "plaintext marker"),
]


def scan_log(path):
    total = 0
    with open(path, encoding="utf-8", errors="replace") as f:
        for no, line in enumerate(f, 1):
            for rx, why in LOG_PATTERNS:
                if rx.search(line):
                    total += 1
                    print("%s:%d: %s\n    %s" % (path, no, why, line.rstrip()[:160]))
                    break
    return total


def main():
    for stream in (sys.stdout, sys.stderr):
        try:
            stream.reconfigure(errors="backslashreplace")
        except AttributeError:
            pass
    ap = argparse.ArgumentParser(description=__doc__.split("\n\n")[0])
    ap.add_argument("--log", help="scan a captured serial log instead of the sources")
    a = ap.parse_args()
    if a.log:
        if not os.path.isfile(a.log):
            print("no such file: " + a.log, file=sys.stderr)
            return 2
        n = scan_log(a.log)
        what = "log lines"
    else:
        n = scan_sources()
        what = "log statements"
    if n:
        print("\nFAIL: %d %s may print secret material." % (n, what))
        return 1
    print("OK: no secret material found in %s." % what)
    return 0


if __name__ == "__main__":
    sys.exit(main())
