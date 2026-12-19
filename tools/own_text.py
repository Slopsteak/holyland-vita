#!/usr/bin/env python3
"""Holyland's own words and their translations (port/include/port/own_text.h, port/text/, docs/port/DISCS.md
"Holyland's own words").

The English is in the code. This finds it, so that every language's file can be checked against it:

    python3 tools/own_text.py check              every word translated into every language, formats alike (a test)
    python3 tools/own_text.py list               the words, one per line, with where each was found
    python3 tools/own_text.py missing fr > a.json   the words French lacks, as {"English": ""} to fill in
    python3 tools/own_text.py merge fr a.json    the filled-in words written into port/text/fr.inc
    python3 tools/own_text.py tidy               every language's file rewritten in the words' order, unused ones out

The words are found in port_own_text("..."), own_text_in("...", ...) and OWN_WORD("...") (MARKERS) in the code
(MARKED_DIRS) and in the lines the game patches (patches/) add.
"""
import json
import os
import re
import sys

ROOT = os.path.normpath(os.path.join(os.path.dirname(os.path.abspath(__file__)), ".."))
TEXT = os.path.join(ROOT, "port", "text")
LANGUAGES = ("fr", "de", "it", "es", "ja")

MARKED_DIRS = ["game", "port/include", "port/platform", "port/overlay", "port/sdk", "port/gs/vita"]

MARKERS = ("port_own_text", "own_text_in", "OWN_WORD", "own_format", "port_own_format", "port_own_glyphs", "Smith_InfoWord")


def c_unescape(body):
    out, i = [], 0
    while i < len(body):
        c = body[i]
        if c != "\\":
            out.append(c)
            i += 1
            continue
        n = body[i + 1]
        i += 2
        if n == "n":
            out.append("\n")
        elif n == "t":
            out.append("\t")
        elif n in "\\\"'?":
            out.append(n)
        elif n == "x":
            m = re.match(r"[0-9a-fA-F]+", body[i:])
            out.append(chr(int(m.group(0), 16)))
            i += len(m.group(0))
        elif n in "01234567":
            m = re.match(r"[0-7]{0,2}", body[i:])
            out.append(chr(int(n + m.group(0), 8)))
            i += len(m.group(0))
        else:
            out.append(n)
    # (UTF-8 bytes written as \x escapes are rare here; the files are UTF-8)
    return "".join(out)


def c_escape(text):
    out = text.replace("\\", "\\\\").replace("\"", "\\\"").replace("\n", "\\n").replace("\t", "\\t")
    return out


class Literal:
    def __init__(self, text, line, call, joined, prefix):
        self.text = text      # the adjacent literals joined
        self.line = line
        self.call = call      # the function whose argument it is ("" when none)
        self.joined = joined  # + before or after it
        self.prefix = prefix  # u8, L, R ... (a raw string is skipped)


def c_literals(source):
    """The string literals of C or C++ source, adjacent ones joined, with the call each is an argument of"""
    out = []
    i, n, line = 0, len(source), 1
    stack = []  # for each open paren: the identifier before it
    last_ident = ""
    pending = None  # [texts, line, call, joined_before]
    last_sig = ""   # the last significant character before a literal group

    def flush(next_char):
        nonlocal pending
        if pending is not None:
            texts, ln, call, before = pending
            out.append(Literal("".join(texts), ln, call, before or next_char == "+", ""))
            pending = None

    while i < n:
        c = source[i]
        if c == "\n":
            line += 1
            i += 1
            continue
        if c.isspace():
            i += 1
            continue
        if source.startswith("//", i):
            j = source.find("\n", i)
            i = n if j < 0 else j
            continue
        if source.startswith("/*", i):
            j = source.find("*/", i + 2)
            j = n if j < 0 else j + 2
            line += source.count("\n", i, j)
            i = j
            continue
        if c == "#" and (i == 0 or source[source.rfind("\n", 0, i) + 1:i].strip() == ""):
            # a preprocessor line (#include "x.h"): to its end, with continuations
            j = i
            while True:
                k = source.find("\n", j)
                if k < 0:
                    j = n
                    break
                if source[k - 1] == "\\":
                    j = k + 1
                    continue
                j = k
                break
            line += source.count("\n", i, j)
            i = j
            continue
        if c == "'":
            j = i + 1
            while j < n and source[j] != "'":
                j += 2 if source[j] == "\\" else 1
            i = j + 1
            last_sig = "'"
            continue
        m = re.match(r'(u8|u|U|L)?(R)?"', source[i:i + 4])
        if m and (i == 0 or not (source[i - 1].isalnum() or source[i - 1] == "_")):
            start = i + len(m.group(0))
            if m.group(2):
                d_end = source.index("(", start)
                delim = source[start:d_end]
                end = source.index(")" + delim + "\"", d_end)
                flush("")
                out.append(Literal(source[d_end + 1:end], line, "", False, "R"))
                line += source.count("\n", i, end)
                i = end + len(delim) + 2
                continue
            j = start
            while source[j] != "\"":
                j += 2 if source[j] == "\\" else 1
            text = c_unescape(source[start:j])
            if pending is None:
                call = stack[-1] if stack and last_sig in "(," else ""
                pending = [[text], line, call, last_sig == "+"]
            else:
                pending[0].append(text)
            i = j + 1
            continue
        if pending is not None:
            flush(c)
        if c.isalpha() or c == "_":
            m = re.match(r"[A-Za-z_][A-Za-z_0-9]*", source[i:])
            last_ident = m.group(0)
            i += len(last_ident)
            last_sig = "a"
            continue
        if c == "(":
            stack.append(last_ident)
        elif c == ")":
            if stack:
                stack.pop()
        if c not in "(,+":
            last_ident = "" if c not in ":" else last_ident
        last_sig = c
        i += 1
    flush("")
    return out


CONVERSION = re.compile(r"%[-+ #0]*[0-9*]*(\.[0-9*]+)?(hh|h|ll|l|z|j|t)?[diouxXeEfgGcsp%]")


def conversions(text):
    return [m.group(0)[-1] for m in CONVERSION.finditer(text) if not m.group(0).endswith("%%")]


def marked_files():
    for d in MARKED_DIRS:
        for base, _, names in os.walk(os.path.join(ROOT, d)):
            for name in sorted(names):
                if name.endswith((".c", ".cpp", ".h", ".hpp")):
                    yield os.path.relpath(os.path.join(base, name), ROOT).replace(os.sep, "/")


def words(warnings=None):
    """{english: [where, ...]}, in the order found"""
    found = {}

    def add(text, where):
        found.setdefault(text, []).append(where)

    for path in marked_files():
        source = open(os.path.join(ROOT, path), encoding="utf-8", errors="replace").read()
        if not any(m + "(" in source for m in MARKERS):
            continue
        for lit in c_literals(source):
            if lit.call in MARKERS and lit.prefix != "R":
                add(lit.text, "%s:%d" % (path, lit.line))
    for path in patch_files():  # the game code's PC edits: the lines they add (a removed or kept line: blank)
        lines = open(os.path.join(ROOT, path), encoding="utf-8", errors="replace").read().split("\n")
        added = "\n".join(l[1:] if l.startswith("+") and not l.startswith("+++") else "" for l in lines)
        for lit in c_literals(added):
            if lit.call in MARKERS and lit.prefix != "R":
                add(lit.text, "%s:%d" % (path, lit.line))
    return found


def patch_files():
    for base, _, names in os.walk(os.path.join(ROOT, "patches")):
        for name in sorted(names):
            if name.endswith(".patch"):
                yield os.path.relpath(os.path.join(base, name), ROOT)


INC_LINE = re.compile(r'^\s*\{\s*"((?:[^"\\]|\\.)*)"\s*,\s*"((?:[^"\\]|\\.)*)"\s*\},\s*$')


def read_language(language):
    path = os.path.join(TEXT, language + ".inc")
    out = {}
    if not os.path.exists(path):
        return out
    for raw in open(path, encoding="utf-8"):
        m = INC_LINE.match(raw)
        if m:
            out[c_unescape(m.group(1))] = c_unescape(m.group(2))
    return out


LANGUAGE_NAMES = {"fr": "French", "de": "German", "it": "Italian", "es": "Spanish", "ja": "Japanese"}


def write_language(language, table, order):
    path = os.path.join(TEXT, language + ".inc")
    lines = ["// Holyland's own words in %s: {English, %s}, one a line, in the order tools/own_text.py finds the"
             % (LANGUAGE_NAMES[language], LANGUAGE_NAMES[language]),
             "// English in the code. Written by tools/own_text.py (merge, tidy); port/include/port/own_text.h. UTF-8.",
             "// Terms as the disc of this language has them (tools/text_glossary.py)."]
    for english in order:
        if english in table:
            lines.append('{"%s", "%s"},' % (c_escape(english), c_escape(table[english])))
    open(path, "w", encoding="utf-8").write("\n".join(lines) + "\n")


def main():
    if len(sys.argv) < 2:
        sys.exit(__doc__)
    command = sys.argv[1]
    if command == "list":
        for english, where in words().items():
            print("%s\t%s" % (c_escape(english), " ".join(where)))
        return
    if command == "missing":
        language = sys.argv[2]
        have = read_language(language)
        missing = {e: "" for e in words() if e not in have}
        json.dump(missing, sys.stdout, ensure_ascii=False, indent=1)
        print()
        return
    if command == "merge":
        language, file = sys.argv[2], sys.argv[3]
        table = read_language(language)
        new = json.load(open(file, encoding="utf-8"))
        known = words()
        for english, text in new.items():
            if text and english in known:
                table[english] = text
        write_language(language, table, list(known))
        return
    if command == "tidy":
        order = list(words())
        for language in LANGUAGES:
            write_language(language, read_language(language), order)
        return
    if command == "check":
        warnings = []
        known = words(warnings)
        problems = []
        for language in LANGUAGES:
            table = read_language(language)
            for english in known:
                if english not in table:
                    problems.append("%s: no translation of \"%s\" (%s)" % (language, c_escape(english),
                                                                            known[english][0]))
                elif conversions(english) != conversions(table[english]):
                    problems.append("%s: \"%s\" has other conversions than \"%s\"" % (
                        language, c_escape(table[english]), c_escape(english)))
            for english in table:
                if english not in known:
                    problems.append("%s: \"%s\" is not used (tools/own_text.py tidy)" % (language, c_escape(english)))
        for line in warnings + problems:
            print(line)
        print("%d words, %d problems, %d warnings" % (len(known), len(problems), len(warnings)))
        sys.exit(1 if problems or warnings else 0)
    sys.exit(__doc__)


if __name__ == "__main__":
    main()
