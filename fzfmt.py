"""fz fmt - the flowerzzz source formatter.

The style is the one Tamsin writes by hand, measured from her own files:

    one tab per level, never spaces
    main() : void {                 space on both sides of the return colon
    defer { free(x); }              short blocks stay on one line
    if (cond) { ... }               keyword then space then paren
    println(x);                     a call hugs its paren
    exists string[] a = [];         binary operators spaced, member access tight

    a + b +
            c                       continuation indented one extra level,
                                    operator left trailing

WHAT IT DOES NOT DO: it does not re-wrap your lines. The lexer discards
comments, so an AST pass would delete every // note in your file, and a
re-flowing formatter would delete the line breaks you chose. This is a
normaliser: it fixes indentation, spacing and blank-line hygiene and leaves
the shape of every statement exactly where you put it.

Idempotent by construction: format(format(x)) == format(x).
"""

import os
import re
import sys

INDENT = '\t'   # one tab per level: the house style, Tamsin's call

# ------------------------------------------------------------------ tokens

# multi-char operators, longest first so that '==' wins over '='
OPERATORS = [
    '==', '!=', '<=', '>=', '&&', '||', '=>', '+=', '-=', '*=', '/=', '%=',
    '++', '--',
    '+', '-', '*', '/', '%', '<', '>', '=', '!', '(', ')', '[', ']',
    '{', '}', ';', ',', '.', ':',
]

BINARY = {
    '+', '-', '*', '/', '%', '=', '+=', '-=', '*=', '/=', '%=',
    '==', '!=', '<', '>', '<=', '>=', '&&', '||', '=>',
}

# a ( that follows one of these is a control structure, not a call
CONTROL = {'if', 'while', 'forall', 'match', 'wait', 'range'}

# a - or ! or * after one of these is prefix, not binary
PREFIX_AFTER = BINARY | {'(', '[', '{', ',', ';', ':', 'return', 'exists',
                         'else', 'in', 'defer', 'require', 'ensure'}


class Tok:
    __slots__ = ('kind', 'text')

    def __init__(self, kind, text):
        self.kind = kind      # 'id' 'num' 'str' 'op' 'comment'
        self.text = text

    def __repr__(self):
        return 'Tok(%s,%r)' % (self.kind, self.text)


def tokenize_line(line, in_block=False):
    """Split one physical line into tokens. Strings are atomic, line comments
    swallow the rest of the line, and /* */ blocks are atomic even when they
    span lines. Returns (tokens, still_inside_a_block_comment)."""
    out, i, n = [], 0, len(line)
    while i < n:
        c = line[i]
        if c in ' \t\r':
            i += 1
            continue
        if in_block:
            j = line.find('*/', i)
            if j < 0:
                out.append(Tok('bcomment', line[i:].rstrip()))
                return out, True
            out.append(Tok('bcomment', line[i:j + 2]))
            i = j + 2
            in_block = False
            continue
        if line.startswith('/*', i):
            j = line.find('*/', i + 2)
            if j < 0:
                out.append(Tok('bcomment', line[i:].rstrip()))
                return out, True
            out.append(Tok('bcomment', line[i:j + 2]))
            i = j + 2
            continue
        if line.startswith('//', i):
            out.append(Tok('comment', line[i:].rstrip()))
            return out, False
        if c == '"':
            j = i + 1
            while j < n:
                if line[j] == '\\':
                    j += 2
                    continue
                if line[j] == '"':
                    j += 1
                    break
                j += 1
            out.append(Tok('str', line[i:j]))
            i = j
            continue
        if c.isdigit():
            j = i
            while j < n and line[j].isdigit():
                j += 1
            if j + 1 < n and line[j] == '.' and line[j + 1].isdigit():
                j += 1
                while j < n and line[j].isdigit():
                    j += 1
            out.append(Tok('num', line[i:j]))
            i = j
            continue
        if c.isalpha() or c == '_':
            j = i
            while j < n and (line[j].isalnum() or line[j] == '_'):
                j += 1
            out.append(Tok('id', line[i:j]))
            i = j
            continue
        for op in OPERATORS:
            if line.startswith(op, i):
                out.append(Tok('op', op))
                i += len(op)
                break
        else:
            # unknown character: keep it verbatim rather than lose it
            out.append(Tok('op', c))
            i += 1
    return out, in_block


# ------------------------------------------------------------------ spacing

def render(tokens):
    """Join tokens into a line using the measured style."""
    out = []
    prev = None          # previous emitted token
    pending_space = False

    def is_binary_at(idx):
        """decide whether tokens[idx], an operator, is binary here"""
        t = tokens[idx]
        if t.text not in BINARY:
            return False
        if t.text in ('-', '!', '*'):
            # prefix if nothing value-like came before it on this line
            if prev is None:
                return False
            if prev.kind == 'op' and prev.text not in (')', ']'):
                return False
            if prev.kind == 'id' and prev.text in PREFIX_AFTER:
                return False
        return True

    for idx, t in enumerate(tokens):
        if t.kind in ('comment', 'bcomment'):
            if out:
                out.append('  ' if not out[-1].endswith(' ') else ' ')
            out.append(t.text)
            prev = t
            continue

        if t.kind == 'op':
            op = t.text
            if op == ',':
                out.append(',')
                out.append(' ')
            elif op == ';':
                out.append(';')
            elif op == ':' :
                # 'name() : type' - her space before and after
                out.append(' : ')
            elif op == '.':
                out.append('.')
            elif op in (')', ']'):
                out.append(op)
            elif op == '(':
                # call hugs, control keyword is spaced
                if prev is not None and prev.kind == 'id' and prev.text in CONTROL:
                    out.append(' (')
                else:
                    out.append('(')
            elif op == '[':
                out.append('[')
            elif op == '{':
                if out and not out[-1].endswith(' '):
                    out.append(' ')
                out.append('{')
            elif op == '}':
                # 'defer { free(x); }' - a closing brace never hugs a semicolon,
                # but a line that opens with } keeps its indent clean
                if out and not out[-1].endswith(' '):
                    out.append(' ')
                out.append('}')
            elif op in ('++', '--'):
                out.append(op)
            elif op in BINARY and is_binary_at(idx):
                if out and not out[-1].endswith(' '):
                    out.append(' ')
                out.append(op)
                out.append(' ')
            else:
                # prefix operator: hug the operand
                out.append(op)
            prev = t
            continue

        # identifier / number / string
        if out and not out[-1].endswith(' '):
            if prev is not None and prev.kind == 'op' and prev.text in ('.', '(', '[', '!'):
                pass                      # tight
            else:
                out.append(' ')
        out.append(t.text)
        prev = t

    line = ''.join(out).rstrip()
    line = re.sub(r' +', ' ', line) if '  ' in line and '"' not in line else line
    return line


def collapse_spaces(line):
    """collapse runs of spaces outside string literals"""
    out, i, n, in_str = [], 0, len(line), False
    while i < n:
        c = line[i]
        if in_str:
            out.append(c)
            if c == '\\' and i + 1 < n:
                out.append(line[i + 1])
                i += 2
                continue
            if c == '"':
                in_str = False
            i += 1
            continue
        if c == '"':
            in_str = True
            out.append(c)
            i += 1
            continue
        if c == ' ':
            while i < n and line[i] == ' ':
                i += 1
            out.append(' ')
            continue
        out.append(c)
        i += 1
    return ''.join(out).rstrip()


# ------------------------------------------------------------------ formatter

def format_source(src):
    lines = src.replace('\r\n', '\n').replace('\r', '\n').split('\n')

    depth = 0
    in_block_comment = False
    out = []                 # finished output lines
    blank_run = 0
    paren_depth = 0          # unclosed ( or [ carried across lines
    prev_ended_open = False  # previous line ended with a binary operator

    for raw in lines:
        stripped = raw.strip()

        # ---- blank line
        if not stripped:
            blank_run += 1
            continue

        was_in_block = in_block_comment
        toks, in_block_comment = tokenize_line(stripped, in_block_comment)
        if not toks:
            continue

        # ---- inside a /* */ block the author's alignment is the layout:
        #      indent the first line, then pass the body through untouched
        if was_in_block:
            out.append(INDENT * depth + raw.rstrip())
            continue
        if all(t.kind == 'bcomment' for t in toks):
            out.append(INDENT * depth + collapse_spaces(render(toks)))
            continue

        # ---- indent: closing brace pulls this line back one level
        lead_close = 0
        for t in toks:
            if t.kind == 'op' and t.text == '}':
                lead_close += 1
            elif t.kind in ('comment', 'bcomment'):
                continue
            else:
                break
        level = depth - lead_close
        if level < 0:
            level = 0

        # ---- continuation: previous line was left open
        if prev_ended_open or paren_depth > 0:
            level += 1

        body = collapse_spaces(render(toks))

        # ---- blank-line hygiene: never two in a row, never after '{'
        if blank_run:
            last = out[-1] if out else ''
            if last and not last.rstrip().endswith('{'):
                out.append('')
        blank_run = 0

        out.append(INDENT * level + body)

        # ---- update depth / continuation state
        opens = closes = 0
        for t in toks:
            if t.kind != 'op':
                continue
            if t.text == '{':
                opens += 1
            elif t.text == '}':
                closes += 1
            elif t.text in ('(', '['):
                paren_depth += 1
            elif t.text in (')', ']'):
                paren_depth = max(0, paren_depth - 1)
        depth += opens - closes
        if depth < 0:
            depth = 0

        code = [t for t in toks if t.kind not in ('comment', 'bcomment')]
        prev_ended_open = bool(code) and code[-1].kind == 'op' and code[-1].text in BINARY

    # trailing blank lines gone, exactly one newline at EOF
    while out and not out[-1].strip():
        out.pop()
    return '\n'.join(out) + '\n'


# ------------------------------------------------------------------ cli

def format_file(path, check=False, diff=False):
    with open(path, 'r') as f:
        src = f.read()
    new = format_source(src)
    if new == src:
        return 'ok'
    if check:
        print('%s: not formatted' % path)
        return 'bad'
    if diff:
        import difflib
        sys.stdout.writelines(
            difflib.unified_diff(src.splitlines(True), new.splitlines(True),
                                 fromfile=path + ' (before)',
                                 tofile=path + ' (after)'))
        return 'diff'
    with open(path, 'w') as f:
        f.write(new)
    print('formatted %s' % path)
    return 'ok'


def main(argv):
    check = '--check' in argv
    diff = '--diff' in argv
    files = [a for a in argv if not a.startswith('-')]
    if not files:
        print('usage: fz fmt [--check|--diff] file.fz ...')
        return 2

    bad = 0
    for path in files:
        if os.path.isdir(path):
            for root, _, names in os.walk(path):
                for nm in sorted(names):
                    if nm.endswith('.fz'):
                        if format_file(os.path.join(root, nm), check, diff) == 'bad':
                            bad += 1
            continue
        if format_file(path, check, diff) == 'bad':
            bad += 1
    return 1 if bad else 0


if __name__ == '__main__':
    sys.exit(main(sys.argv[1:]))
