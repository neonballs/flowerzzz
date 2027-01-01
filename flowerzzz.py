#!/usr/bin/env python3
"""flowerzzz - a small static language that compiles to plain readable C.

skeleton = class      hermetic = private (default)   overt = public
my = this             exists   = declare            forall i in range(a,b) = loop
"""
import sys, os, re, argparse, subprocess, difflib

HERE = os.path.dirname(os.path.abspath(__file__))

def user_pkg_dir():
    """Where `fz pkg` installs user libraries.

    Deliberately outside the install tree: `make uninstall` is rm -rf DATADIR,
    so a package stored beside the shipped libs would not survive it. $FZ_PKG_DIR
    overrides, then $XDG_DATA_HOME, then ~/.local/share. Mirrors fzpkg.py.
    """
    env = os.environ.get('FZ_PKG_DIR')
    if env:
        return os.path.abspath(os.path.expanduser(env))
    data = os.environ.get('XDG_DATA_HOME') or os.path.expanduser('~/.local/share')
    return os.path.join(data, 'fz', 'packages')


def use_roots(base):
    """directories searched for a `use` target, in order.

    The including file's own directory always wins, so a project that ships its
    own copy of a library keeps it. After that come the library roots: beside
    the compiler (the repo layout), beside the installed data dir, and finally
    anything named in $FZPATH.
    """
    roots = [base] + [os.path.abspath(d) for d in INCLUDE_DIRS] \
            + [HERE, os.path.join(HERE, 'lib')] \
            + [user_pkg_dir()]
    env = os.environ.get('FZPATH')
    if env:
        roots.extend(p for p in env.split(os.pathsep) if p)
    seen, out = set(), []
    for r in roots:
        r = os.path.realpath(r)
        if r not in seen:
            seen.add(r)
            out.append(r)
    return out

def _sync_runtime_header(cpath, quiet=False):
    """Keep the fz_runtime.h next to the generated C in step with ours.

    The C says #include "fz_runtime.h", and a quoted include is resolved against
    the source file's own directory before any -I path. So a stale copy left
    behind by an older fz silently wins, and the failure surfaces as something
    unrelated ("implicit declaration of fz_set_args"). Overwrite it and say so.
    """
    if not RUNTIME or not os.path.exists(RUNTIME):
        return
    srcdir = os.path.dirname(os.path.abspath(cpath))
    local = os.path.join(srcdir, 'fz_runtime.h')
    if os.path.abspath(local) == os.path.abspath(RUNTIME):
        return
    try:
        with open(RUNTIME, 'rb') as fh:
            good = fh.read()
    except OSError:
        return
    stale = None
    if os.path.exists(local):
        try:
            with open(local, 'rb') as fh:
                stale = fh.read()
        except OSError:
            stale = b''
        if stale == good:
            return
    try:
        with open(local, 'wb') as fh:
            fh.write(good)
    except OSError as e:
        sys.stderr.write('fz: warning: %s shadows the runtime header and could '
                         'not be replaced (%s)\n' % (local, e.strerror))
        return
    if stale is None:
        # Informational only, and only to a human. When stderr is a pipe or a
        # file - a build script, a test harness - this line is noise that
        # pollutes the captured output, so it stays quiet there. The stale
        # header warning below is a real problem and is never suppressed.
        if sys.stderr.isatty() and not quiet:
            sys.stderr.write('fz: placed fz_runtime.h next to %s\n'
                             % os.path.basename(cpath))
    else:
        sys.stderr.write('fz: replaced a stale fz_runtime.h in %s - it would '
                         'have been used instead of the current one\n'
                         % (srcdir or '.'))


def _find_runtime():
    """Locate fz_runtime.h in every layout the compiler is shipped in:
    source tree, release tarball, or `make install` (share/flowerzzz)."""
    for cand in (
        os.path.join(HERE, 'runtime', 'fz_runtime.h'),
        os.path.join(HERE, 'fz_runtime.h'),
        os.path.join(HERE, '..', 'share', 'flowerzzz', 'fz_runtime.h'),
        os.path.join(HERE, '..', 'share', 'flowerzzz', 'runtime', 'fz_runtime.h'),
    ):
        if os.path.isfile(cand):
            return os.path.abspath(cand)
    return os.path.join(HERE, 'runtime', 'fz_runtime.h')


RUNTIME = _find_runtime()

_RESERVED_CNAMES = None


def reserved_cnames():
    """Every `fz_*` identifier the runtime defines.

    User procedures are emitted into C as `fz_<name>`, the same namespace the
    runtime header fills with 500-odd helpers and counters. A procedure called
    `total` would therefore redeclare the allocator's `fz_total`, and `alloc`,
    `live` and friends collide just as badly. Parsing the header we are about
    to ship keeps this list honest without hand-maintaining it.
    """
    global _RESERVED_CNAMES
    if _RESERVED_CNAMES is None:
        names = set()
        try:
            with open(RUNTIME, 'r', encoding='utf-8', errors='replace') as f:
                names = set(re.findall(r'\bfz_[A-Za-z0-9_]+\b', f.read()))
        except OSError:
            pass
        _RESERVED_CNAMES = names
    return _RESERVED_CNAMES


def proc_cname(name):
    """C name for a user procedure, stepping aside if the runtime owns it."""
    cand = 'fz_' + name
    if cand in reserved_cnames():
        return 'fz_u_' + name
    return cand




def _as_list(x):
    """None -> [], 'text' -> ['text'], anything else -> a list of what it holds."""
    if x is None:
        return []
    if isinstance(x, str):
        return [x] if x else []
    return [y for y in x if y]


class FzError(Exception):
    """A compile error, carrying the advice that belongs next to it.

    `help` lines print as `= help:` after the source frame and `notes` as
    `= note:`. `label` is drawn beside the caret so the underlined token can
    say what is wrong with *it* rather than only with the file, and `width` is
    how many columns to underline - one token, as a rule.
    """

    def __init__(self, msg, line=0, col=0, fname=None, help=None, notes=None,
                 label=None, width=1):
        self.msg = msg
        self.line = line
        self.col = col
        self.fname = fname
        self.help = _as_list(help)
        self.notes = _as_list(notes)
        self.label = label
        self.width = max(1, width or 1)
        super().__init__(msg)

    def advise(self, *lines):
        """attach `= help:` lines; returns self, so it can wrap a raise"""
        self.help.extend(l for l in lines if l)
        return self

    def with_notes(self, *lines):
        self.notes.extend(l for l in lines if l)
        return self


ERROR_KINDS = [
    ('FZ0001', ('expected', 'unexpected', 'unterminated', 'unknown escape',
                'a trait holds', 'is never closed', 'a declaration needs',
                'missing `')),
    ('FZ0002', ('there exists no', 'there is no', 'has no', 'is defined twice',
                'is both a', 'already taken', 'already has', 'declared twice')),
    ('FZ0008', ('never used', 'never run', 'can never run', 'thrown away',
                'shadows', 'can never execute', 'declared again')),
    ('FZ0004', ('cannot be used as', 'exists as ')),
    ('FZ0005', ('match on', 'does not handle')),
    ('FZ0003', ('is ', 'not ', 'cannot ', 'needs ', 'takes ')),
    ('FZ0006', ('leaked', 'free(')),
    ('FZ0007', ('require failed', 'ensure failed')),
]


EXPLAIN = {
    'FZ0001': (
        'syntax',
        'The file does not parse. Something is missing, doubled or out of '
        'order: a `;`, a `)`, a `}`, a `,`, or a keyword in the wrong place.',
        ['every statement ends with `;` - `exists`, assignment, a call, '
         '`return`, `break`, `continue`',
         'a block opens with `{` and closes with `}`',
         'a declaration is `exists <type> <name> = <value>;`',
         'an `if` condition goes in parentheses: `if (x > 0)`']),
    'FZ0002': (
        'names',
        'A name does not exist, exists twice, or is not a member of what you '
        'used it on. Names are visible from the line that declares them '
        'onward, and only inside the block that declares them.',
        ['a variable is created by `exists <type> <name> = ...;`',
         'a field is read as `value.field` and written as `value.field = ...`',
         'a procedure is called as `name(args)`, a method as `value.name(args)`',
         'two `exists` of one name in one block would compile to the same C '
         'variable, so the second is refused']),
    'FZ0003': (
        'types',
        'A value has the wrong type for where it is being put. There is no '
        'implicit conversion anywhere: an `int` is not a `float`, a number is '
        'not a `bool`, and a variable keeps the type it was declared with.',
        ['`to_string(n)` turns a number into a string',
         '`to_int(s)` turns a string into a number',
         '`to_float(n)` turns an int into a float',
         'a condition must be a `bool` - there is no truthiness']),
    'FZ0004': (
        'conformance',
        'A value cannot be used as the type it is declared as. The usual cause '
        'is a trait: a skeleton becomes usable as a trait only when it has '
        'every procedure the trait lists, `overt`, with the same parameters '
        'and the same return type.',
        ['the trait declares the shape; the skeleton has to match it exactly',
         'parameter names do not matter, types and order do']),
    'FZ0005': (
        'matching',
        'A `match` on a choice does not cover every variant. A match is total: '
        'all the variants, or the file does not compile.',
        ['list every variant of the choice',
         'a variant that carries values binds them in the arm: `Red { ... }`']),
    'FZ0006': (
        'ownership',
        'Something that owns memory was lost or freed twice. Strings, arrays, '
        'maps and skeletons are owned; `int`, `float` and `bool` are not.',
        ['`free(x)` releases a string, array, map or skeleton',
         '`free(xs.pop())` pops and frees in one line',
         '`free(a.pop())` on an `int[]` is an error: a number is not owned']),
    'FZ0007': (
        'contracts',
        'A `require` or `ensure` failed while the program was running. '
        'Contracts are checked in a normal build and stripped by `--release`.',
        ['`require (cond)` runs on entry, `ensure (cond)` on exit',
         '`old(x)` inside `ensure` is the value `x` had on entry']),
    'FZ0008': (
        'warning',
        'A warning: the file compiles, and the code is legal, but something in '
        'it probably is not what was meant. Warnings never change what is '
        'emitted, and `-W` silences them all.',
        ['unused variable or parameter',
         'a statement after `return`, `break` or `continue` that can never run',
         'a name that shadows one declared further out',
         'an owned result that is thrown away instead of freed']),
}


def explain(code):
    """the long form of a diagnostic code, in the shape rustc --explain uses"""
    c = code.strip().upper()
    if not c.startswith('FZ'):
        c = 'FZ' + c.zfill(4)
    if c not in EXPLAIN:
        return 'fz: no such diagnostic code: %s (try FZ0001 to FZ0008)' % code
    kind, body, hints = EXPLAIN[c]
    out = ['%s: %s' % (c, kind), '', body, '']
    for h in hints:
        out.append('  - ' + h)
    return '\n'.join(out)


def error_code(msg):
    for code, needles in ERROR_KINDS:
        for n in needles:
            if n in msg:
                return code
    return 'FZ0000'


def _quote_list(xs):
    xs = list(xs)
    if not xs:
        return ''
    if len(xs) == 1:
        return "'%s'" % xs[0]
    if len(xs) == 2:
        return "'%s' or '%s'" % (xs[0], xs[1])
    return ', '.join("'%s'" % x for x in xs[:-1]) + " or '%s'" % xs[-1]


def close_names(word, candidates, n=3, cutoff=0.62):
    """The `n` most plausible corrections for `word` among `candidates`.

    difflib catches transpositions and dropped letters. The prefix pass catches
    what it misses: a name typed only part of the way (`pri` for `println`),
    which scores badly on edit distance but is obviously what was meant.
    """
    if not word or not candidates:
        return []
    seen, pool = {}, []
    for c in candidates:
        if c and c.lower() not in seen:
            seen[c.lower()] = c
            pool.append(c.lower())
    raw = difflib.get_close_matches(word.lower(), pool, n=n, cutoff=cutoff)
    hits = []
    if raw:
        # difflib returns them best-first. Keep the clearly-best tier only: a
        # second name that is far behind the first is noise, not a suggestion
        # (`countt` wants `count`, not `count` or `b_popcount`).
        scored = [(difflib.SequenceMatcher(None, word.lower(), h).ratio(), seen[h])
                  for h in raw]
        best = scored[0][0]
        hits = [name for sc, name in scored if sc >= best - 0.12]
    if len(hits) < n:
        low = word.lower()
        for p in sorted(pool, key=len):
            if len(hits) >= n:
                break
            if p.startswith(low) and p != low and seen[p] not in hits:
                hits.append(seen[p])
    return hits


def did_you_mean(word, candidates, n=3, cutoff=0.62):
    """'did you mean ...?' for the nearest names, or None if nothing is near."""
    hits = close_names(word, candidates, n=n, cutoff=cutoff)
    if not hits:
        return None
    return 'did you mean %s?' % _quote_list(hits)


def _frame(kind, code, msg, line, col, fname, fallback_file, label=None, width=1):
    """the shared rustc-style frame: header, location, source line, caret"""
    f = fname or fallback_file
    head = '%s[%s]: %s' % (kind, code, msg)
    if not line:
        return [head]
    out = [head, '  --> %s:%d:%d' % (f or '<input>', line, col or 1)]
    try:
        text = open(f, encoding='utf-8').read().splitlines()[line - 1]
    except (OSError, TypeError, IndexError):
        return out
    num = str(line)
    pad = ' ' * len(num)
    out.append(' %s |' % pad)
    out.append(' %s | %s' % (num, text.expandtabs(4)))
    if col:
        # expand the prefix before counting columns, or a tab-indented line
        # puts the caret somewhere the token is not
        caret_col = len(text[:col - 1].expandtabs(4)) + 1
        marks = '^' * max(1, width)
        tail = (' ' + label) if label else ''
        out.append(' %s | %s%s%s' % (pad, ' ' * (caret_col - 1), marks, tail))
    return out


# A short, specific hint for the error shapes that come up most often. When a
# raise site did not attach its own `= help:`, the first pattern that matches
# the message supplies one; failing that, the code's first hint from EXPLAIN
# does. So no error is ever printed with no advice at all.
HELP_HINTS = [
    ('needs a bool',
     'a condition has to be a bool - compare it: `if (x == 0)`, `if (s == "")`, '
     '`if (!b)`. There is no truthiness.'),
    ('needs two numbers',
     'arithmetic needs a number on both sides: int, int64, int128, float or '
     'float128. `+` also joins a string with a string, int, bool or float.'),
    ('needs two integers',
     'bitwise & | ^^ and the shifts << >> need int, int64 or int128 on both '
     'sides. Floats have no bits - convert with to_int() first.'),
    ('needs an integer',
     'this operator needs an int, int64 or int128. Convert a float with '
     'to_int() or to_int64(), and a string with to_int().'),
    ('shift count',
     'a shift count is a whole number of bits. Bits that leave the width are '
     'dropped: a count of 32 or more on an int (64 on int64, 128 on int128) '
     'gives 0 for << and a sign fill for >>, and a negative count moves nothing.'),
    ('on floats is not defined',
     'use fmod(x, y) for the remainder of two floats, or fdiv(x, y) for a '
     'float quotient.'),
    ('cannot put',
     'a container keeps one type for its whole life. Convert with to_int(), '
     'to_int64(), to_float() or to_string().'),
    ('cannot join',
     '`+` joins a string with a string, int, int64, bool, float or float128. '
     'Convert other things with to_string() first.'),
    ('takes no arguments',
     'this procedure takes nothing - remove the arguments, and check its '
     'signature with `man fzlib` or `fz --vocab`.'),
    ('takes exactly',
     'count the arguments against the signature: `man fzlib`, or `fz --vocab` '
     'for the builtins.'),
    ('is not a task',
     'a task handle comes from `task f(x)` or `horseback f(x)`; `wait(t)` '
     'takes that handle, not the procedure itself.'),
    ('was already waited on',
     'each task is waited on once - waiting twice would read freed memory.'),
    ('does not handle',
     'a `match` has to list every variant of the choice; add the missing arm.'),
    ('cannot be used as',
     'a skeleton conforms to a trait only when it has every procedure the '
     'trait lists, `overt`, with the same parameter types and return type.'),
    ('is never closed',
     'every `{`, `(` and `[` needs its closer - find the one that is missing.'),
    ('never closed',
     'every `{`, `(` and `[` needs its closer - find the one that is missing.'),
    ('leaked',
     'an owned value (string, array, map, skeleton) must be freed exactly '
     'once: `free(x)`.'),
    ('declared twice',
     'one block, one name - rename the second one, or wrap it in its own '
     '`{ ... }` block.'),
    ('already taken',
     'pick a different name - names have to be unique in their scope.'),
]


def fallback_help(msg, code):
    """one line of advice for a diagnostic that came without any"""
    low = msg.lower()
    for needle, hint in HELP_HINTS:
        if needle in low:
            return hint
    hints = EXPLAIN.get(code, (None, None, []))[2]
    return hints[0] if hints else None


def format_error(e, fallback_file=None):
    """a rustc-style error: code, location, source frame, then the advice"""
    code = error_code(e.msg)
    out = _frame('error', code, e.msg, e.line, e.col, e.fname,
                 fallback_file, getattr(e, 'label', None), getattr(e, 'width', 1))
    helps = list(getattr(e, 'help', []))
    if not helps:
        h = fallback_help(e.msg, code)
        if h:
            helps = [h]
    for h in helps:
        out.append('   = help: ' + h)
    notes = list(getattr(e, 'notes', []))
    for n in notes:
        out.append('   = note: ' + n)
    return '\n'.join(out)


def format_warning(msg, line=0, col=0, fname=None, fallback_file=None,
                   help=None, notes=None, label=None, width=1):
    """the same frame, with `warning` in place of `error`"""
    out = _frame('warning', error_code(msg), msg, line, col, fname,
                 fallback_file, label, width)
    for h in _as_list(help):
        out.append('   = help: ' + h)
    for n in _as_list(notes):
        out.append('   = note: ' + n)
    return '\n'.join(out)


# ---------------------------------------------------------------- lexer
KEYWORDS = {
    'skeleton', 'exists', 'forall', 'in', 'my', 'overt', 'hermetic',
    'if', 'else', 'while', 'for', 'return', 'new', 'free', 'true', 'false',
    'void', 'int', 'int64', 'bool', 'string', 'float', 'range', 'print', 'println', 'break', 'continue',
    'uint', 'uint64', 'uint128', 'nocheck',
    'to_string', 'defer', 'require', 'ensure', 'use', 'trait', 'choice', 'match',
    'map', 'horseback', 'task', 'wait', 'metal',
    'int128', 'float128', 'try', 'catch',
}
TWO = ('==', '!=', '<=', '>=', '&&', '||', '=>', '^^', '<<', '>>',
       '+=', '-=', '*=', '/=', '%=', '&=', '|=', '++', '--')
# three-char operators: ^^= xor-assign, <<= >>= shift-assign
THREE = ('^^=', '<<=', '>>=')
# ^ is exponentiation, so bitwise xor is written ^^ (and ^^=).
ONE = set('+-*/%^<>!=(){}[];,.~&|:?'.replace(' ', ''))


# token kind -> the type a suffixed literal carries (None for a bare one)
INT_TOK = {'INT': None, 'INT64': 'int64', 'INT128': 'int128',
           'UINT': 'uint', 'UINT64': 'uint64', 'UINT128': 'uint128'}
FLOAT_TOK = {'FLOAT': None, 'FLOAT128': 'float128'}

# A suffix is written straight after a literal to say what type it is:
# 1i / 1i32 is int, 1i64 int64, 1i128 int128, 1u / 1u32 is uint (32-bit
# unsigned), 1u64 uint64, 1u128 uint128, 1f / 1f64 is float, 1f128 float128.
# An integer literal may take f or f128 and become a float; a float literal
# may not take an integer suffix.  A bare literal keeps its old behaviour.
INT_SUFFIX = {'i': 'int', 'i32': 'int', 'i64': 'int64', 'i128': 'int128',
              'u': 'uint', 'u32': 'uint', 'u64': 'uint64', 'u128': 'uint128'}
FLOAT_SUFFIX = {'f': 'float', 'f64': 'float', 'f128': 'float128'}
SUFFIX_KIND = {'int': 'INT', 'int64': 'INT64', 'int128': 'INT128',
               'uint': 'UINT', 'uint64': 'UINT64', 'uint128': 'UINT128',
               'float': 'FLOAT', 'float128': 'FLOAT128'}


def num_tok(kind, sfx, text, line, col):
    """The token kind for a number literal: the bare kind when it has no
    suffix, else the one its suffix names."""
    if not sfx:
        return kind
    if sfx in FLOAT_SUFFIX:
        return SUFFIX_KIND[FLOAT_SUFFIX[sfx]]
    if sfx in INT_SUFFIX:
        if kind == 'FLOAT':
            raise FzError('a float literal cannot take the integer suffix %r' % sfx,
                          line, col=col, label='%s' % sfx,
                          help='the suffix names the type, and %s is not one: '
                               'write the number as an integer first' % text,
                          notes=['1.5f is a float, 15u64 is a uint64',
                                 'to_int64(1.5) turns a float into an int64'])
        return SUFFIX_KIND[INT_SUFFIX[sfx]]
    raise FzError('unknown suffix %r on the number %s' % (sfx, text), line, col=col,
                  label='%s' % sfx,
                  help='number suffixes: i, i32, i64, i128, u, u32, u64, u128, '
                       'f, f64, f128',
                  notes=['1i is int, 1i64 int64, 1i128 int128',
                         '1u is uint, 1u64 uint64, 1u128 uint128',
                         '1f is float, 1f128 float128'])


def lex(src, fname):
    toks, i, n, line = [], 0, len(src), 1
    bol = 0  # index of the first char of the current line

    def col_of(pos):
        return pos - bol + 1
    while i < n:
        c = src[i]
        if c == '\n':
            line += 1; i += 1; bol = i; continue
        if c in ' \t\r':
            i += 1; continue
        if src.startswith('//', i):
            j = src.find('\n', i); i = n if j < 0 else j; continue
        if src.startswith('/*', i):
            j = src.find('*/', i + 2)
            if j < 0: raise FzError('unterminated /* comment', line)
            nl = src.count('\n', i, j)
            if nl:
                line += nl; bol = src.rfind('\n', i, j) + 1
            i = j + 2; continue
        if c == '"' or (c == 'b' and i + 1 < n and src[i + 1] == '"'):
            kind = 'BYTES' if c == 'b' else 'STR'
            i += 1; buf = []
            if kind == 'BYTES': i += 1      # step over the b, the quote is next
            while True:
                if i >= n: raise FzError('unterminated string literal', line)
                ch = src[i]
                if ch == '\\':
                    if i + 1 >= n: raise FzError('unterminated string literal', line)
                    e = src[i + 1]
                    if e == 'x':
                        h = src[i + 2:i + 4]
                        if len(h) != 2 or any(d not in '0123456789abcdefABCDEF' for d in h):
                            raise FzError('expected two hex digits after \\x, like \\x41', line)
                        # One byte, not one code point: strings are byte strings
                        # (FzString carries a length), so \xff is the single byte
                        # 0xFF and \x41 is 'A'. surrogateescape keeps the byte
                        # intact through the str representation and back out.
                        buf.append(bytes([int(h, 16)]).decode('utf-8', 'surrogateescape'))
                        i += 4; continue
                    esc = {'n': '\n', 't': '\t', 'r': '\r', '"': '"', '\\': '\\', '0': '\0'}
                    if e not in esc: raise FzError('unknown escape \\' + e, line)
                    buf.append(esc[e]); i += 2; continue
                if ch == '"':
                    i += 1; break
                if ch == '\n': raise FzError('newline inside a string literal', line)
                buf.append(ch); i += 1
            toks.append((kind, ''.join(buf), line, col_of(i))); continue
        if c.isdigit():
            if c == '0' and i + 1 < n and src[i + 1] in 'xXbBoO':
                base = {'x': 16, 'b': 2, 'o': 8}[src[i + 1].lower()]
                digits = {16: '0123456789abcdefABCDEF', 2: '01', 8: '01234567'}[base]
                j = i + 2
                while j < n and (src[j] in digits or src[j] == '_'): j += 1
                body = src[i + 2:j].replace('_', '')
                # a suffix sits straight after the digits: 0xFFu64, 0b1010u
                k = j
                while k < n and (src[k].isalnum() or src[k] == '_'): k += 1
                if not body:
                    raise FzError('bad base-%d literal %r' % (base, src[i:k]), line,
                                  help='0x is hex (0-9 a-f), 0b is binary (0-1), '
                                       '0o is octal (0-7)',
                                  notes=['underscores are allowed as separators: '
                                         '0xFF_FF, 0b1010_1010'])
                kind = num_tok('INT', src[j:k], src[i:k], line, col_of(i))
                toks.append((kind, str(int(body, base)), line, col_of(i))); i = k; continue
            j = i
            while j < n and (src[j].isdigit() or (src[j] == '_' and j + 1 < n
                                                  and src[j + 1].isdigit())): j += 1
            # 12.5 is a float; 12.len and arr[0].x stay int + member access
            if j + 1 < n and src[j] == '.' and src[j + 1].isdigit():
                j += 1
                while j < n and (src[j].isdigit() or (src[j] == '_' and j + 1 < n
                                                      and src[j + 1].isdigit())): j += 1
                k = j
                while k < n and (src[k].isalnum() or src[k] == '_'): k += 1
                kind = num_tok('FLOAT', src[j:k], src[i:k], line, col_of(i))
                toks.append((kind, src[i:j].replace('_', ''), line, col_of(i)))
                i = k; continue
            k = j
            while k < n and (src[k].isalnum() or src[k] == '_'): k += 1
            kind = num_tok('INT', src[j:k], src[i:k], line, col_of(i))
            toks.append((kind, src[i:j].replace('_', ''), line, col_of(i)))
            i = k; continue
        if c.isalpha() or c == '_':
            j = i
            while j < n and (src[j].isalnum() or src[j] == '_'): j += 1
            w = src[i:j]
            toks.append(('KW' if w in KEYWORDS else 'ID', w, line, col_of(i))); i = j; continue
        hit = False
        for p in THREE:
            if src.startswith(p, i):
                toks.append(('P', p, line, col_of(i))); i += 3; hit = True; break
        if hit: continue
        for p in TWO:
            if src.startswith(p, i):
                toks.append(('P', p, line, col_of(i))); i += 2; hit = True; break
        if hit: continue
        if c in ONE:
            toks.append(('P', c, line, col_of(i))); i += 1; continue
        e = FzError('unexpected character %r' % c, line)
        e.advise('flowerzzz operators are: + - * / % ^ < > <= >= == != && || '
                 '& | ^^ ~ << >> ? : and = += -= *= /= %= &= |= ^^= <<= >>=')
        if c == '#':
            e.with_notes('`#` is not a comment here - comments are `//` and `/* */`')
        elif c in ('$', '@', '\\', '`'):
            e.with_notes('there is no such character in flowerzzz source')
        raise e
    toks.append(('EOF', '', line, col_of(i)))
    return toks


# ---------------------------------------------------------------- parser
class Parser:
    def __init__(self, toks, fname):
        self.tparams = []       # type parameters of the procedure being parsed
        self.t, self.i, self.fname = toks, 0, fname

    def tok(self, k=0):
        j = self.i + k
        return self.t[j] if j < len(self.t) else self.t[-1]
    def val(self, k=0): return self.tok(k)[1]
    def line(self, k=0): return self.tok(k)[2]
    def col(self, k=0):
        t = self.tok(k)
        return t[3] if len(t) > 3 else 0
    def at(self, v, k=0):
        t = self.tok(k)
        return t[1] == v and t[0] != 'STR'
    def adv(self):
        t = self.t[self.i]; self.i += 1; return t
    def expect(self, v):
        if not self.at(v):
            t = self.tok()
            found = self.val()
            e = FzError("expected '%s' but found '%s'" % (v, found),
                        t[2], t[3] if len(t) > 3 else 0, self.fname,
                        label='expected %s here' % v)
            if v == ';':
                e.advise('every statement ends with `;` - `exists`, assignment, '
                         'call, `return`, `break`, `continue`',
                         'if the `;` is on the line above, this line starts a '
                         'new statement that never got its own')
            elif v == ')':
                e.advise('this `(` is never closed - count the parentheses on '
                         'this line')
            elif v == '(':
                prev = self.val(-1) if self.i else ''
                if prev in ('if', 'while', 'forall', 'match'):
                    art = 'an' if prev in ('if', 'ensure') else 'a'
                    e.advise('%s `%s` condition is written in parentheses: '
                             '`%s (x > 0)`' % (art, prev, prev))
                elif prev in ('require', 'ensure'):
                    e.advise('a contract is a parenthesised condition: '
                             '`%s (x > 0)`' % prev)
                else:
                    e.advise('a call writes its arguments in parentheses right '
                             'after the name: `f(x)`, not `f x`')
            elif v == '}':
                e.advise('this block is never closed - find the `{` it belongs '
                         'to and add the `}`')
            elif v == '{':
                e.advise('a block opens with `{` and closes with `}`')
            elif v == ':':
                e.advise('a procedure puts its return type after `:`, as in '
                         '`overt add(int a): int {`')
            elif v in ('overt', 'hermetic'):
                e.advise('members are `overt` (public) or `hermetic` (private), '
                         'and there is no default')
            elif v == ']':
                e.advise('this `[` is never closed')
            if t[0] == 'EOF':
                e.with_notes('the file ended here, so something above it is '
                             'missing its closer')
            raise e
        return self.adv()
    def err(self, msg, help=None, notes=None, label=None, width=1):
        t = self.tok()
        raise FzError(msg, t[2], t[3] if len(t) > 3 else 0, self.fname,
                      help=help, notes=notes, label=label, width=width)

    def tok_text(self, a, b):
        """reconstruct readable source for tokens [a, b)"""
        out = ''
        for i in range(a, b):
            k, v = self.t[i][0], self.t[i][1]
            if k == 'STR':
                v = '"' + v.replace('\\', '\\\\').replace('"', '\\"') + '"'
            if out and not (v in (')', ']', ',', '.') or out.endswith(('(', '['))):
                out += ' '
            out += v
        return out

    def parse_program(self):
        items = []
        while self.tok()[0] != 'EOF':
            items.append(self.parse_item())
        return items

    def looks_like_func(self):
        if self.tok()[0] != 'ID':
            return False
        j0 = 1
        if self.at('<', 1):                 # overt identity<T>(x: T): T
            k = 1
            while k < len(self.t) and self.t[self.i + k][1] != '>':
                k += 1
            j0 = k + 1
            if j0 >= len(self.t) or self.t[self.i + j0][1] != '(':
                return False
        if not self.at('(', j0): return False
        depth, j = 0, self.i + 1
        while j < len(self.t):
            v = self.t[j][1]
            if v == '(': depth += 1
            elif v == ')':
                depth -= 1
                if depth == 0:
                    nxt = self.t[j + 1][1] if j + 1 < len(self.t) else ''
                    return nxt in (':', '{')
            j += 1
        return False

    def parse_item(self):
        t = self.tok()
        # a leading overt/hermetic is the declaration's own visibility: it goes
        # before a skeleton or a top-level procedure, and nowhere else.
        if t[0] == 'KW' and t[1] in ('overt', 'hermetic'):
            vis, visline = t[1], t[2]
            nxt = self.t[self.i + 1] if self.i + 1 < len(self.t) else ('EOF', '', 0)
            if nxt[0] == 'KW' and nxt[1] == 'skeleton':
                self.adv()
                return self.parse_skeleton(vis)
            if nxt[0] == 'ID' and (self.at('(', 2) or self.at('<', 2)):
                self.adv()
                return self.parse_function(vis)
            if self.looks_like_global():
                self.adv()
                return self.parse_global(vis, visline)
            self.err("'%s' goes before a skeleton or a procedure, not before '%s'"
                     % (vis, nxt[1]),
                     help='visibility comes first: `%s skeleton Dog { ... }` or '
                          '`%s add(int a): int { ... }`' % (vis, vis),
                     notes=['`overt` means any file may use it, `hermetic` means '
                            'only its own file may'])
        if t[0] == 'KW' and t[1] == 'use':
            line = t[2]; self.adv()
            if self.tok()[0] != 'STR':
                self.err('use needs a file name in quotes, like use "lib.fz";')
            path = self.adv()[1]
            self.expect(';')
            return {'t': 'Use', 'path': path, 'line': line, 'file': self.fname}
        if t[0] == 'KW' and t[1] == 'choice':
            return self.parse_choice()
        if t[0] == 'KW' and t[1] == 'trait':
            return self.parse_trait()
        if t[0] == 'KW' and t[1] == 'skeleton':
            return self.parse_skeleton()
        if self.looks_like_func():
            return self.parse_function()
        node = self.parse_stmt()
        node['file'] = self.fname
        return {'t': 'Stmt', 'node': node}

    def looks_like_global(self):
        """`overt World w = new World(...);` - a variable that belongs to the
        file rather than to one procedure.

        Called with the cursor still on `overt`/`hermetic`. Tries to read a
        type and a name, then puts the cursor back either way, so the error
        for a genuinely bad visibility still points at what follows."""
        save = self.i
        try:
            self.adv()
            self.parse_type()
            ok = self.tok()[0] == 'ID' and (self.at('=', 1) or self.at(';', 1))
        except FzError:
            ok = False
        self.i = save
        return ok

    def parse_global(self, vis, visline):
        """overt Type name = expr;  - one variable for the whole file."""
        ty = self.parse_type()
        if self.tok()[0] != 'ID':
            self.err('a global needs a name: `%s int count = 0;`' % vis)
        ncol = self.col()
        nm = self.adv()[1]
        init = None
        if self.at('='):
            self.adv()
            init = self.parse_expr()
        self.expect(';')
        return {'t': 'Global', 'type': ty, 'name': nm, 'init': init,
                'vis': vis, 'line': visline, 'col': ncol, 'ncol': ncol,
                'file': self.fname}

    def parse_type(self):
        t = self.tok()
        if t[0] == 'KW' and t[1] == 'task':
            self.adv()
            if self.at('<'):
                # task<T>: name the job's result type. Without this a `task[]`
                # field or parameter could only ever be `task of void`, so a
                # task array that crossed into a skeleton came back void and
                # `wait` had nothing to hand over.
                self.adv()
                rt = self.parse_type()
                if rt[0] in ('task', 'array', 'map', 'metal') or rt == ('void',):
                    self.err('a task cannot return %s' % tname(rt),
                             help='a task result is a value: an int, float, '
                                  'bool, string or skeleton handle',
                             notes=['`task<%s>` has no handle to box a %s in'
                                    % (tname(rt), tname(rt))])
                self.expect('>')
                ty = ('task', rt, '')
            else:
                ty = ('task', ('void',), '')
        elif t[0] == 'KW' and t[1] == 'metal':
            self.adv(); ty = ('metal',)
        elif t[0] == 'KW' and t[1] == 'map':
            self.adv()
            self.expect('[')
            k = self.parse_type()
            self.expect(',')
            v = self.parse_type()
            self.expect(']')
            if k not in (('int',), ('string',)):
                self.err('a map key must be int or string, not %s' % tname(k),
                         help='keys are compared by value, so only `int` and '
                              '`string` are allowed',
                         notes=['`map[%s, V]` has no way to hash a %s'
                                % (tname(k), tname(k))])
            if v[0] in ('array', 'map') or v == ('void',):
                self.err('a map value cannot be %s' % tname(v))
            return ('map', k, v)
        elif t[0] == 'KW' and t[1] in ('int', 'int64', 'int128', 'bool', 'string',
                                      'float', 'float128', 'void',
                                      'uint', 'uint64', 'uint128'):
            self.adv(); ty = (t[1],)
        elif t[0] == 'ID' and t[1] == 'bytes' and not self.at('.', 1):
            # a contextual type name, not a keyword: lib/fmtx.fz still has a
            # function called bytes(n), and `s.bytes()` is a string method
            self.adv(); ty = ('bytes',)
        elif t[0] == 'ID':
            self.adv()
            if t[1] in self.tparams:
                ty = ('tvar', t[1])     # `<T>` in scope: not a skeleton, a variable
            else:
                ty = ('class', t[1])
        else:
            self.err('expected a type, found %r' % t[1],
                     help=did_you_mean(str(t[1]), TYPENAMES + ['skeleton name',
                                                               'trait name']),
                     notes=['a type is `int`, `float`, `bool`, `string`, '
                            '`metal`, `T[]`, `map[K, V]`, a skeleton name or a '
                            'trait name'])
        while self.at('['):
            self.adv(); self.expect(']')
            if ty == ('bytes',):
                self.err('bytes is already a byte array - there is no bytes[]',
                         help='one `bytes` holds any number of bytes: b.push(v), '
                              'b[i], b.len',
                         notes=['bytes_new(n) makes n zero bytes',
                                'for a list of separate buffers use a skeleton '
                                'or a map[int, bytes]'])
            if ty[0] == 'task' and not ty[2]:
                # an array holds tasks as the uniform handle, so a declared
                # task[] is that handle type - pop, push and wait(tasks[i])
                # then know what they are looking at
                ty = ('task', ty[1], 'FzTaskH')
            ty = ('array', ty)
        return ty

    def parse_params(self):
        self.expect('(')
        ps = []
        if not self.at(')'):
            while True:
                line = self.line()
                ty = self.parse_type()
                if self.tok()[0] != 'ID': self.err('expected a parameter name')
                ps.append((ty, self.adv()[1], line))
                if self.at(','): self.adv(); continue
                break
        self.expect(')')
        return ps

    def parse_function(self, vis=None):
        line = self.line()
        name = self.adv()[1]
        tps = []
        if self.at('<'):
            self.adv()
            while True:
                if self.tok()[0] != 'ID':
                    self.err('expected a type parameter name, like <T>')
                tps.append(self.adv()[1])
                if self.at(','): self.adv(); continue
                break
            self.expect('>')
            if len(set(tps)) != len(tps):
                raise FzError("procedure '%s' lists the same type parameter twice"
                              % name, line)
        if vis is None:
            raise FzError("procedure '%s' needs overt or hermetic before it - "
                          "overt is callable from any file that uses this one, "
                          "hermetic only from this file" % name, line,
                          help='write `overt %s(...): ... {` or `hermetic %s(...): ... {`'
                               % (name, name),
                          notes=['there is no default visibility - every member '
                                 'says which it is'])
        saved, self.tparams = self.tparams, tps
        try:
            params = self.parse_params()
            ret = ('void',)
            if self.at(':'):
                self.adv(); ret = self.parse_type()
            body = self.parse_block()
        finally:
            self.tparams = saved
        out = {'t': 'Function', 'name': name, 'params': params, 'ret': ret,
               'body': body, 'vis': vis, 'line': line, 'file': self.fname}
        if tps:
            out['tparams'] = tps
        return out

    def parse_choice(self):
        line = self.expect('choice')[2]
        if self.tok()[0] != 'ID': self.err('expected a choice name')
        name = self.adv()[1]
        self.expect('{')
        variants = []
        while not self.at('}'):
            if self.tok()[0] == 'EOF': self.err("unexpected end of file - missing }")
            if self.tok()[0] != 'ID': self.err('a choice holds variant names')
            vline = self.line()
            vname = self.adv()[1]
            fields = []
            if self.at('('):
                fields = self.parse_params()
            self.expect(';')
            if any(v['name'] == vname for v in variants):
                raise FzError("choice '%s' already has a variant '%s'" % (name, vname), vline)
            variants.append({'name': vname, 'fields': fields, 'line': vline})
        self.expect('}')
        return {'t': 'Choice', 'name': name, 'variants': variants,
                'line': line, 'file': self.fname}

    def parse_trait(self):
        line = self.expect('trait')[2]
        if self.tok()[0] != 'ID': self.err('expected a trait name')
        name = self.adv()[1]
        self.expect('{')
        methods = []
        while not self.at('}'):
            if self.tok()[0] == 'EOF': self.err("unexpected end of file - missing }")
            if self.tok()[0] != 'ID': self.err('a trait holds procedure signatures')
            mline = self.line()
            mname = self.adv()[1]
            params = self.parse_params()
            ret = ('void',)
            if self.at(':'):
                self.adv(); ret = self.parse_type()
            self.expect(';')
            methods.append({'name': mname, 'params': params, 'ret': ret, 'line': mline})
        self.expect('}')
        return {'t': 'Trait', 'name': name, 'methods': methods,
                'line': line, 'file': self.fname}

    def parse_skeleton(self, vis=None):
        line = self.expect('skeleton')[2]
        if self.tok()[0] != 'ID': self.err('expected a skeleton name')
        name = self.adv()[1]
        if vis is None:
            raise FzError("skeleton '%s' needs overt or hermetic before it - "
                          "overt is visible to any file that uses this one, "
                          "hermetic only inside this file" % name, line,
                          help='write `overt skeleton %s {` or `hermetic skeleton %s {`'
                               % (name, name))
        self.expect('{')
        fields, methods, ctor = [], [], None
        traits, choices = [], []
        while not self.at('}'):
            if self.tok()[0] == 'EOF': self.err("unexpected end of file - missing }")
            mvis = None
            if self.val() in ('overt', 'hermetic'):
                mvis = self.adv()[1]
            # a trait or choice may be declared inside the skeleton body: it is
            # then encapsulated here and only this skeleton's own bodies may
            # reach it.  Nesting is inherently about hiding, so it must be
            # hermetic - an overt nested type would need a qualified name to
            # be useful, and there is no such syntax.
            if self.tok()[0] == 'KW' and self.tok()[1] in ('trait', 'choice'):
                what = self.tok()[1]
                nline = self.line()
                if mvis is None:
                    raise FzError("nested %s of skeleton '%s' needs hermetic before it"
                                  % (what, name), nline,
                                  help='write `hermetic %s ... {` inside the skeleton'
                                       % what,
                                  notes=['a nested %s lives inside its skeleton and is '
                                         'reachable only from that skeleton\'s methods'
                                         % what,
                                         'declare it at the top level if you want it '
                                         'open to the whole file'])
                if mvis == 'overt':
                    raise FzError("nested %s of skeleton '%s' cannot be overt - it is "
                                  "encapsulated in its skeleton (say hermetic)"
                                  % (what, name), nline,
                                  notes=['an overt nested %s could only be named from '
                                         'outside with a qualified name, and flowerzzz '
                                         'has no such syntax' % what,
                                         'top-level declarations are the way to share a '
                                         '%s across files' % what])
                if what == 'trait':
                    nd = self.parse_trait()
                    nd['vis'] = 'hermetic'; nd['owner'] = name
                    traits.append(nd)
                else:
                    nd = self.parse_choice()
                    nd['vis'] = 'hermetic'; nd['owner'] = name
                    choices.append(nd)
                continue
            # 'to_string' is a keyword, but it is also the one legal method
            # name we must accept here: a skeleton's printable face.
            if (self.tok()[0] == 'ID' or
                    (self.tok()[0] == 'KW' and self.tok()[1] == 'to_string')) \
                    and self.at('(', 1):
                mline = self.line()
                mname = self.adv()[1]
                params = self.parse_params()
                ret = None
                if self.at(':'):
                    self.adv(); ret = self.parse_type()
                body = self.parse_block()
                if mname == name and ret is None:
                    if mvis is None:
                        raise FzError("constructor of skeleton '%s' needs overt before "
                                      "it - say 'overt %s(...)'" % (name, name), mline)
                    if mvis == 'hermetic':
                        raise FzError("constructor of skeleton '%s' cannot be hermetic - "
                                      "nothing outside %s could ever call it (say overt)"
                                      % (name, name), mline)
                    if ctor is not None: raise FzError("skeleton '%s' has two constructors" % name, mline)
                    ctor = {'params': params, 'body': body, 'line': mline}
                else:
                    if mvis is None:
                        raise FzError("procedure '%s' of skeleton '%s' needs overt or "
                                      "hermetic before it" % (mname, name), mline,
                                      help='write `overt %s(...): ... {` inside the '
                                           'skeleton' % mname,
                                      notes=['`overt` is callable through a value from '
                                             'outside, `hermetic` only from the '
                                             "skeleton's own bodies"])
                    if mname == 'to_string' and mvis == 'hermetic':
                        raise FzError("'%s.to_string' cannot be hermetic - it is the "
                                      "skeleton's printable face, and print() calls it "
                                      "from outside (say overt)" % name, mline)
                    methods.append({'name': mname, 'params': params,
                                    'ret': ret or ('void',), 'body': body,
                                    'vis': mvis, 'line': mline})
            else:
                ftype = self.parse_type()
                if self.tok()[0] != 'ID': self.err('expected a field name')
                fline = self.line()
                fname = self.adv()[1]
                init = None
                if self.at('='):
                    self.adv(); init = self.parse_expr()
                self.expect(';')
                if mvis is None:
                    raise FzError("field '%s' of skeleton '%s' needs overt or hermetic "
                                  "before its type" % (fname, name), fline,
                                  help='write `overt %s %s;` - the visibility comes '
                                       'before the type' % (tname(ftype), fname),
                                  notes=['fields are read as `d.%s` from outside only '
                                         'when they are overt' % fname])
                fields.append({'name': fname, 'type': ftype, 'vis': mvis,
                               'init': init, 'line': fline})
        self.expect('}')
        return {'t': 'Skeleton', 'name': name, 'fields': fields,
                'methods': methods, 'ctor': ctor, 'vis': vis,
                'traits': traits, 'choices': choices,
                'line': line, 'file': self.fname}
    def parse_block(self):
        line = self.line()
        self.expect('{')
        body = []
        while not self.at('}'):
            if self.tok()[0] == 'EOF': self.err('unexpected end of file - missing }')
            body.append(self.parse_stmt())
        self.expect('}')
        return {'t': 'Block', 'body': body, 'line': line}

    def parse_stmt(self):
        col = self.col()
        st = self.parse_stmt_inner()
        if isinstance(st, dict):
            st.setdefault('col', col)
        return st

    def parse_stmt_inner(self):
        t = self.tok(); v, line = t[1], t[2]
        if v in ('require', 'ensure'):
            self.adv()
            start = self.i
            cond = self.parse_expr()
            text = self.tok_text(start, self.i)
            self.expect(';')
            return {'t': v.capitalize(), 'cond': cond, 'text': text, 'line': line}
        if v == 'match':
            self.adv()
            self.expect('(')
            subj = self.parse_expr()
            self.expect(')')
            self.expect('{')
            arms = []
            while not self.at('}'):
                if self.tok()[0] == 'EOF': self.err("unexpected end of file - missing }")
                aline = self.line()
                if self.tok()[0] != 'ID': self.err('a match arm names a variant')
                vname = self.adv()[1]
                binds = []
                if self.at('('):
                    self.adv()
                    while not self.at(')'):
                        if self.tok()[0] != 'ID': self.err('expected a name to bind')
                        binds.append(self.adv()[1])
                        if self.at(','): self.adv()
                        elif not self.at(')'): self.err("expected ',' or ')'")
                    self.expect(')')
                self.expect('=>')
                if self.at('{'):
                    body = self.parse_block()
                else:
                    body = {'t': 'Block', 'body': [self.parse_stmt()]}
                arms.append({'variant': vname, 'binds': binds, 'body': body, 'line': aline})
            self.expect('}')
            return {'t': 'Match', 'subj': subj, 'arms': arms, 'line': line}
        if v == 'try':
            self.adv()
            body = self.parse_block()
            if not (self.tok()[0] == 'KW' and self.tok()[1] == 'catch'):
                self.err('a try block needs a catch:  try { ... } catch (e) { ... }',
                         help='there is no finally in flowerzzz - use `defer` '
                              'inside the try if you need cleanup',
                         notes=['`defer` runs when the block is left normally, so a '
                                'fail() inside the try skips it'])
            self.adv()
            var = None
            if self.at('('):
                self.adv()
                if self.tok()[0] != 'ID':
                    self.err('catch binds a name:  catch (e) { ... }')
                var = self.adv()[1]
                self.expect(')')
            cbody = self.parse_block()
            return {'t': 'Try', 'body': body, 'var': var, 'cbody': cbody, 'line': line}
        if v == 'defer':
            self.adv()
            # `defer { ... }` for several statements, `defer fclose(f);` for one.
            if self.at('{'):
                body = self.parse_block()
            else:
                one = self.parse_stmt()
                body = {'t': 'Block', 'body': [one], 'line': one.get('line', line)}
            return {'t': 'Defer', 'body': body, 'line': line}
        if v == 'exists':
            self.adv()
            nc = False
            if self.at('nocheck'):
                self.adv(); nc = True
            ty = self.parse_type()
            if self.tok()[0] != 'ID': self.err('expected a name after the type')
            _ncol = self.col()
            nm = self.adv()[1]
            init = None
            if self.at('='):
                self.adv(); init = self.parse_expr()
            self.expect(';')
            return {'t': 'Exists', 'type': ty, 'name': nm, 'init': init,
                    'line': line, 'ncol': _ncol, 'nocheck': nc}
        if v == 'horseback':
            self.adv()
            if self.at('('):
                args = self.parse_args()
                self.expect(';')
                return {'t': 'HorsebackCallStmt', 'args': args, 'line': line}
            e = self.parse_expr()
            self.expect(';')
            if e['t'] != 'Call':
                self.err('horseback needs a procedure call, like horseback work(x);')
            return {'t': 'Horseback', 'call': e, 'line': line}
        if v == 'forall':
            self.adv()
            if self.tok()[0] != 'ID': self.err('expected a loop variable after forall')
            nm = self.adv()[1]
            self.expect('in')
            it = self.parse_expr()
            body = self.parse_block()
            return {'t': 'Forall', 'name': nm, 'iter': it, 'body': body, 'line': line}
        if v == 'for':
            # a traditional loop: for (exists int i = 0; i < 10; i = i + 1) { }
            # any of the three slots may be left empty, as in C.
            self.adv()
            self.expect('(')
            init = None
            if self.at(';'):
                self.adv()
            else:
                if self.at('exists'):
                    self.adv()
                    ty = self.parse_type()
                    if self.tok()[0] != 'ID':
                        self.err('a loop counter needs a name after the type')
                    nm = self.adv()[1]
                    ini = None
                    if self.at('='):
                        self.adv(); ini = self.parse_expr()
                    init = {'t': 'Exists', 'type': ty, 'name': nm, 'init': ini,
                            'line': line, 'ncol': self.col()}
                else:
                    init = self.parse_assign()
                self.expect(';')
            cond = None
            if not self.at(';'):
                cond = self.parse_expr()
            self.expect(';')
            step = None
            if not self.at(')'):
                step = self.parse_step()
            self.expect(')')
            body = self.parse_block()
            return {'t': 'For', 'init': init, 'cond': cond, 'step': step,
                    'body': body, 'line': line}
        if v == 'while':
            self.adv(); self.expect('(')
            cond = self.parse_expr(); self.expect(')')
            return {'t': 'While', 'cond': cond, 'body': self.parse_block(), 'line': line}
        if v == 'if':
            self.adv(); self.expect('(')
            cond = self.parse_expr(); self.expect(')')
            then = self.parse_block()
            els = None
            if self.at('else'):
                self.adv()
                if self.at('if'):
                    els = {'t': 'Block', 'body': [self.parse_stmt()], 'line': self.line()}
                else:
                    els = self.parse_block()
            return {'t': 'If', 'cond': cond, 'then': then, 'else': els, 'line': line}
        if v == 'return':
            self.adv()
            e = None
            if not self.at(';'): e = self.parse_expr()
            self.expect(';')
            return {'t': 'Return', 'e': e, 'line': line}
        if v == 'break':
            self.adv(); self.expect(';'); return {'t': 'Break', 'line': line}
        if v == 'continue':
            self.adv(); self.expect(';'); return {'t': 'Continue', 'line': line}
        if (v == '++' or v == '--') and self.tok(1)[0] == 'ID':
            op = self.adv()[1][0]
            nm = self.adv()[1]; self.expect(';')
            return self._incdec(nm, op, line)
        if v == '{': return self.parse_block()
        if v == ';': self.adv(); return {'t': 'Block', 'body': [], 'line': line}
        # `int x = 5;` - a declaration that forgot `exists`. It is the first
        # mistake anyone makes in this language, so name the fix outright
        # instead of reporting "unexpected 'int'".
        if v in ('int', 'string', 'bool', 'float'):
            nxt = self.tok(1)
            if nxt[0] == 'ID':
                self.err('a declaration needs `exists` before the type',
                         help='write `exists %s %s = ...;`' % (v, nxt[1]),
                         notes=['`exists` is what creates a variable - without it '
                                'the compiler finds a type where a statement '
                                'should begin'],
                         label='missing `exists`', width=len(v))
            self.err('`%s` is a type, not a statement' % v,
                     help='a type belongs in a declaration: `exists %s x = ...;`' % v,
                     notes=['to call a procedure, write its name and arguments: '
                            '`f(x);`'])
        e = self.parse_expr()
        if self.at('++') or self.at('--'):
            op = self.adv()[1][0]; self.expect(';')
            return {'t': 'Compound', 'target': e, 'op': op,
                    'value': {'t': 'Int', 'v': 1, 'line': line}, 'line': line}
        self.expect(';')
        if e['t'] in ('Assign', 'Compound'):
            return e
        return {'t': 'ExprStmt', 'e': e, 'line': line}

    def parse_expr(self): return self.parse_assign()
    def parse_ternary(self):
        """cond ? a : b - right-associative, so a ? b : c ? d : e nests"""
        c = self.parse_or()
        if not self.at('?'):
            return c
        line = self.line(); self.adv()
        a = self.parse_ternary()
        if not self.at(':'):
            raise FzError("expected ':' to close `cond ? a : b`", self.line(),
                          label='missing :',
                          help='a `?` needs its `:` - `n == 0 ? 1 : b_bitwidth(n)`',
                          notes=['the condition goes in the middle: '
                                 '`(n == 0) ? 1 : b_bitwidth(n)`',
                                 'if you meant a choice, an `if` statement has no `?`'])
        self.adv()
        b = self.parse_ternary()
        return {'t': 'Ternary', 'cond': c, 'a': a, 'b': b, 'line': line}

    def parse_assign(self):
        left = self.parse_ternary()
        if self.at('='):
            line = self.line(); self.adv()
            return {'t': 'Assign', 'target': left, 'value': self.parse_assign(), 'line': line}
        for op in ('+=', '-=', '*=', '/=', '%=', '&=', '|=', '^^=',
                   '<<=', '>>='):
            if self.at(op):
                line = self.line(); self.adv()
                rhs = self.parse_assign()
                # x += e stays a Compound node: codegen resolves the target
                # ONCE, so arr[f()] += 1 calls f() once, not twice.
                return {'t': 'Compound', 'target': left, 'op': op[:-1],
                        'value': rhs, 'line': line}
        return left
    def parse_step(self):
        # the third clause of a for: an assignment, or a bare increment, which
        # is a statement-shaped node and so cannot come out of parse_assign.
        line = self.line()
        if (self.at('++') or self.at('--')) and self.tok(1)[0] == 'ID':
            op = self.adv()[1][0]; nm = self.adv()[1]
            return self._incdec(nm, op, line)
        e = self.parse_assign()
        if self.at('++') or self.at('--'):
            op = self.adv()[1][0]
            return {'t': 'Compound', 'target': e, 'op': op,
                    'value': {'t': 'Int', 'v': 1, 'line': line}, 'line': line}
        return e
    def _incdec(self, nm, op, line):
        v = {'t': 'Var', 'name': nm, 'line': line}
        return {'t': 'Compound', 'target': v, 'op': op,
                'value': {'t': 'Int', 'v': 1, 'line': line}, 'line': line}
    def _bin(self, sub, ops):
        left = sub()
        while self.tok()[0] == 'P' and self.val() in ops:
            op = self.adv()[1]; line = self.line()
            left = {'t': 'Bin', 'op': op, 'left': left, 'right': sub(), 'line': line}
        return left
    def parse_or(self): return self._bin(self.parse_and, ('||',))
    def parse_and(self): return self._bin(self.parse_bitor, ('&&',))
    # C precedence for the bitwise family: | loosest, then ^^ (xor), then &,
    # then the shifts, which bind tighter than the comparisons and looser
    # than + -. So `a & b == c` is `a & (b == c)` and `a + 1 << 3` is
    # `(a + 1) << 3`, exactly as in C.
    def parse_bitor(self): return self._bin(self.parse_bitxor, ('|',))
    def parse_bitxor(self): return self._bin(self.parse_bitand, ('^^',))
    def parse_bitand(self): return self._bin(self.parse_eq, ('&',))
    def parse_eq(self): return self._bin(self.parse_cmp, ('==', '!='))
    def parse_cmp(self): return self._bin(self.parse_shift, ('<', '>', '<=', '>='))
    def parse_shift(self): return self._bin(self.parse_add, ('<<', '>>'))
    def parse_add(self): return self._bin(self.parse_mul, ('+', '-'))
    def parse_mul(self): return self._bin(self.parse_unary, ('*', '/', '%'))
    def parse_pow(self):
        # ^ is right-associative and binds tighter than * : 2^3^2 is 2^(3^2).
        # It sits above parse_unary, so -2^2 is -(2^2) and 2^-3 parses.
        left = self.parse_postfix()
        if self.at('^'):
            line = self.line(); self.adv()
            return {'t': 'Bin', 'op': '^', 'left': left,
                    'right': self.parse_unary(), 'line': line}
        return left
    def parse_unary(self):
        if self.at('!'):
            line = self.line(); self.adv()
            return {'t': 'Unary', 'op': '!', 'e': self.parse_unary(), 'line': line}
        if self.at('-'):
            line = self.line(); self.adv()
            return {'t': 'Unary', 'op': '-', 'e': self.parse_unary(), 'line': line}
        if self.at('~'):
            line = self.line(); self.adv()
            return {'t': 'Unary', 'op': '~', 'e': self.parse_unary(), 'line': line}
        return self.parse_pow()
    def parse_postfix(self):
        e = self.parse_primary()
        while True:
            if self.at('.'):
                line = self.line(); self.adv()
                if self.tok()[0] not in ('ID', 'KW'): self.err('expected a field or method name after .')
                _nt = self.tok()
                nm = self.adv()[1]
                ncol = _nt[3] if len(_nt) > 3 else 0
                if self.at('('):
                    e = {'t': 'MethodCall', 'obj': e, 'name': nm,
                         'args': self.parse_args(), 'line': line, 'col': ncol}
                else:
                    e = {'t': 'Field', 'obj': e, 'name': nm, 'line': line,
                         'col': ncol}
            elif self.at('['):
                line = self.line(); self.adv()
                idx = self.parse_expr(); self.expect(']')
                e = {'t': 'Index', 'obj': e, 'idx': idx, 'line': line}
            else:
                break
        return e
    def parse_args(self):
        self.expect('(')
        args = []
        if not self.at(')'):
            while True:
                args.append(self.parse_expr())
                if self.at(','): self.adv(); continue
                break
        self.expect(')')
        return args
    def parse_primary(self):
        t = self.tok(); line = t[2]; col = t[3] if len(t) > 3 else 0
        if t[0] == 'KW' and t[1] == 'wait':
            self.adv()
            self.expect('(')
            a = self.parse_expr()
            self.expect(')')
            return {'t': 'Call', 'name': 'wait', 'args': [a], 'line': line}
        if t[0] == 'KW' and t[1] == 'horseback':
            self.adv()
            if self.at('('):
                return {'t': 'HorsebackCall', 'args': self.parse_args(),
                        'line': line, 'col': col}
            e = self.parse_postfix()
            if e['t'] != 'Call':
                self.err('horseback needs a procedure call, like horseback work(x)')
            return {'t': 'HorsebackExpr', 'call': e, 'line': line}
        if t[0] == 'KW' and t[1] == 'task':
            # `task work(x)` builds a job without starting it: the handle is
            # yours until send_off(t) or wait(t) starts it.
            self.adv()
            e = self.parse_postfix()
            if e['t'] != 'Call':
                self.err('task needs a procedure call, like task work(x)')
            return {'t': 'TaskExpr', 'call': e, 'line': line}
        if t[0] in INT_TOK:
            self.adv()
            return {'t': 'Int', 'v': int(t[1]), 'line': line, 'ty': INT_TOK[t[0]]}
        if t[0] in FLOAT_TOK:
            self.adv()
            return {'t': 'Float', 'v': t[1] if '.' in t[1] else t[1] + '.0',
                    'line': line, 'ty': FLOAT_TOK[t[0]]}
        if t[0] == 'STR':
            self.adv(); return {'t': 'Str', 'v': t[1], 'line': line}
        if t[0] == 'BYTES':
            self.adv(); return {'t': 'BytesLit', 'v': t[1], 'line': line}
        if t[0] == 'KW' and t[1] in ('true', 'false'):
            self.adv(); return {'t': 'Bool', 'v': t[1] == 'true', 'line': line}
        if t[0] == 'KW' and t[1] == 'my':
            self.adv(); return {'t': 'Var', 'name': 'my', 'line': line}
        if t[0] == 'KW' and t[1] in ('range', 'print', 'println', 'free', 'to_string'):
            self.adv()
            return {'t': 'Call', 'name': t[1], 'args': self.parse_args(),
                    'line': line, 'col': t[3] if len(t) > 3 else 0}
        if t[0] == 'KW' and t[1] == 'new':
            self.adv()
            if self.tok()[0] != 'ID': self.err('expected a skeleton name after new')
            nm = self.adv()[1]
            return {'t': 'New', 'name': nm, 'args': self.parse_args(),
                    'line': line, 'col': t[3] if len(t) > 3 else 0}
        if t[0] == 'ID':
            self.adv()
            if self.at('('):
                return {'t': 'Call', 'name': t[1], 'args': self.parse_args(),
                        'line': line, 'col': col}
            return {'t': 'Var', 'name': t[1], 'line': line, 'col': col}
        if self.at('('):
            self.adv(); e = self.parse_expr(); self.expect(')'); return e
        if self.at('['):
            self.adv(); elems = []
            if not self.at(']'):
                while True:
                    elems.append(self.parse_expr())
                    if self.at(','): self.adv(); continue
                    break
            self.expect(']')
            return {'t': 'ArrayLit', 'elems': elems, 'line': line}
        self.err('unexpected %r' % t[1],
                 help=did_you_mean(str(t[1]), sorted(KEYWORDS)),
                 notes=['if this is a name you meant to use, check its spelling '
                        'and that it was declared in this scope'])


# ---------------------------------------------------------------- types
CT = {'int': 'int', 'int64': 'long long', 'bool': 'int', 'string': 'FzString *',
      'void': 'void', 'float': 'double',
      'int128': 'fz_i128', 'float128': 'long double', 'bytes': 'FzBytes *',
      'uint': 'unsigned int', 'uint64': 'unsigned long long',
      'uint128': 'fz_u128'}
AK = {'int': 'int', 'int64': 'i64', 'string': 'str', 'bool': 'bool', 'float': 'float',
      'int128': 'i128', 'float128': 'f128',
      'uint': 'u32', 'uint64': 'u64', 'uint128': 'u128'}


# widening order: int -> int64 -> int128 -> float -> float128.  A wider type
# never narrows on its own: going down costs a to_int / to_int64 / to_float.
#
# the unsigned types climb a ladder of their own: uint -> uint64 -> uint128 ->
# float -> float128.  The two integer ladders never touch: an int does not
# become a uint64 and a uint64 does not become an int by itself, because both
# conversions change what a bit means (a -1 turning into 2^64-1 is not a thing
# to do behind someone's back).  Write to_uint64(x) or to_int64(x) and mean it.
NUM_RANK = {'int': 0, 'int64': 1, 'int128': 2, 'float': 3, 'float128': 4,
            'uint': 0, 'uint64': 1, 'uint128': 2}
NUM_NAME = {0: 'int', 1: 'int64', 2: 'int128', 3: 'float', 4: 'float128'}
UNUM_NAME = {0: 'uint', 1: 'uint64', 2: 'uint128'}
NUM_FAMILY = {'int': 's', 'int64': 's', 'int128': 's',
              'uint': 'u', 'uint64': 'u', 'uint128': 'u'}
# the largest value each integer type can hold - the compiler range-checks
# a suffixed literal against it
INT_LIMITS = {'int': 2147483647, 'int64': 9223372036854775807,
              'int128': 170141183460469231731687303715884105727,
              'uint': 4294967295, 'uint64': 18446744073709551615,
              'uint128': 340282366920938463463374607431768211455}


def int_lit_c(v, ty):
    """The C spelling of an integer literal of type `ty`."""
    if ty == 'int':
        return str(v)
    if ty == 'int64':
        return '%dLL' % v
    if ty == 'int128':
        if v <= 0xFFFFFFFFFFFFFFFF:
            return '((fz_i128)%dULL)' % v
        return '(((fz_i128)%dLL << 64) + (fz_i128)%dULL)' % (v >> 64, v & 0xFFFFFFFFFFFFFFFF)
    if ty == 'uint':
        return '%dU' % v
    if ty == 'uint64':
        return '%dULL' % v
    if ty == 'uint128':
        if v <= 0xFFFFFFFFFFFFFFFF:
            return '((fz_u128)%dULL)' % v
        return '(((fz_u128)%dULL << 64) + (fz_u128)%dULL)' % (v >> 64, v & 0xFFFFFFFFFFFFFFFF)
    raise AssertionError(ty)


# b_* intrinsic width suffix and the cast that puts an operand into it
BIT_WIDTH = {'int': ('32', '(unsigned int)'), 'int64': ('64', '(unsigned long long)'),
             'int128': ('128', '(fz_u128)'), 'uint': ('32', '(unsigned int)'),
             'uint64': ('64', '(unsigned long long)'), 'uint128': ('128', '(fz_u128)')}


def num_family(t):
    """'s' for a signed integer, 'u' for an unsigned one, None for a float or
    for anything that is not a number at all."""
    if not isinstance(t, tuple) or len(t) != 1:
        return None
    return NUM_FAMILY.get(t[0])


def mixed(lt, rt):
    """True when lt and rt are integers from opposite families - one signed,
    one unsigned. They do not combine; the caller raises the error."""
    fa, fb = num_family(lt), num_family(rt)
    return fa is not None and fb is not None and fa != fb


def mixed_error(lt, rt, line):
    """The FzError for a signed/unsigned mix, or None when there is no mix."""
    if not mixed(lt, rt):
        return None
    sg, un = (lt, rt) if num_family(lt) == 's' else (rt, lt)
    return FzError('cannot mix %s and %s' % (tname(lt), tname(rt)), line,
                   label='%s with %s' % (tname(lt), tname(rt)),
                   help='a signed and an unsigned integer never convert into '
                        'each other on their own',
                   notes=['say which one you mean: to_%s(x) or to_%s(x)'
                          % (sg[0], un[0]),
                          '>> on an unsigned value shifts zeros in; on a signed '
                          'one it copies the sign bit'])


def num_rank(t):
    """Rank of a scalar numeric type, or None if `t` is not a number."""
    if not isinstance(t, tuple) or len(t) != 1:
        return None
    return NUM_RANK.get(t[0])


def numeric(a, b):
    """Common numeric type of two operands, or None if either is not a number,
    or if the two are a signed and an unsigned integer (see mixed()).
    Widening order is int -> int64 -> int128 -> float -> float128, and
    uint -> uint64 -> uint128 -> float -> float128 on the unsigned side."""
    ra, rb = num_rank(a), num_rank(b)
    if ra is None or rb is None:
        return None
    fa, fb = num_family(a), num_family(b)
    if fa is not None and fb is not None and fa != fb:
        return None
    if fa is None or fb is None:
        # one side is a float: the answer is a float, and float128 when
        # either side is one
        return 'float128' if 'float128' in (a[0], b[0]) else 'float'
    names = NUM_NAME if fa == 's' else UNUM_NAME
    return names[max(ra, rb)]


def coerce(code, have, want):
    """Emit an implicit widening conversion up the numeric ladder."""
    w = want[0] if isinstance(want, tuple) else want
    if isinstance(have, tuple) and len(have) == 1 and have[0] == w:
        return code
    rh, rw = num_rank(have), NUM_RANK.get(w)
    if rh is None or rw is None or rh >= rw:
        return code
    # a signed and an unsigned integer never convert into each other here -
    # the type check has already refused the mix, so leave the code alone
    fh, fw = num_family(have), NUM_FAMILY.get(w)
    if fh is not None and fw is not None and fh != fw:
        return code
    return '((%s)(%s))' % (CT[w], code)


def assignable(dst, src):
    """dst = src is legal when the types match, or when an int widens to a float.

    Two tasks match when their result types match: a bare `task` (result type
    void) is the unbound form used by `task[]` before the first concrete task is
    seen, and accepts any task so the array's element type can be refined later.
    Arrays compare element-wise so `task[]` holding `int`-tasks is one type."""
    if dst == src:
        return True
    rd, rs = num_rank(dst), num_rank(src)
    if rd is not None and rs is not None and rs < rd and not mixed(dst, src):
        return True
    if dst[0] == 'task' and src[0] == 'task':
        return dst[1] == src[1] or dst[1] == ('void',)
    if dst[0] == 'array' and src[0] == 'array':
        if dst[1][0] == 'task' and src[1][0] == 'task':
            return assignable(dst[1], src[1])
        return False
    return False


def widen(code, src, dst):
    if src == dst:
        return code
    return coerce(code, src, dst)


TYPENAMES = ['int', 'int64', 'int128', 'uint', 'uint64', 'uint128',
             'float', 'float128', 'bool', 'string', 'void', 'metal']


def cname(name):
    """Sanitise a language-level type name into a C identifier.

    Nested traits and choices carry a dotted name like 'Parser.Token' so they
    can live in the one flat symbol table; the dot cannot appear in a C
    identifier, so every name that reaches generated C goes through here."""
    return re.sub(r'[^0-9A-Za-z_]', '_', name)


def tname(t):
    if t[0] == 'metal': return 'metal'
    if t[0] == 'task': return 'task of %s' % tname(t[1])
    if t[0] == 'map': return 'map[%s, %s]' % (tname(t[1]), tname(t[2]))
    if t[0] == 'array': return tname(t[1]) + '[]'
    if t[0] == 'class': return t[1]
    if t[0] == 'choice': return t[1]
    if t[0] == 'tvar': return t[1]
    return t[0]


def ctype(t):
    if t[0] == 'metal': return 'FzMetal *'
    # a task handle is always the same C object no matter what the task
    # returns - t[2] is only the handle's C name, and a bare `task[]` or
    # `task[][]` element never gets one filled in, so default it
    if t[0] == 'task': return (t[2] or 'FzTaskH') + ' *'
    if t[0] == 'map': return 'FzMap *'
    if t[0] == 'array':
        e = t[1]
        if e[0] == 'class': return 'FzPtrArr *'
        if e[0] == 'task': return 'FzPtrArr *'
        if e[0] == 'metal': return 'FzPtrArr *'
        if e[0] == 'array': return 'FzArrArr *'
        return {'int': 'FzIntArr *', 'int64': 'FzI64Arr *', 'string': 'FzStrArr *',
                'bool': 'FzBoolArr *', 'float': 'FzFloatArr *',
                'int128': 'FzI128Arr *', 'float128': 'FzF128Arr *',
                'uint': 'FzU32Arr *', 'uint64': 'FzU64Arr *',
                'uint128': 'FzU128Arr *'}[e[0]]
    if t[0] == 'class': return cname(t[1]) + ' *'
    if t[0] == 'choice': return 'Fz' + cname(t[1])
    if t[0] == 'tvar':
        raise FzError("the type parameter '%s' reached code generation - it should "
                      "have been replaced by a concrete type before this point" % t[1])
    return CT[t[0]]


COW_KINDS = {'int', 'i64', 'i128', 'float', 'f128', 'bool', 'str',
             'u32', 'u64', 'u128'}


def arr_kind(t):
    e = t[1]
    if e[0] == 'class': return 'ptr'
    if e[0] == 'task': return 'ptr'
    if e[0] == 'metal': return 'ptr'
    if e[0] == 'array': return 'arr'
    return AK[e[0]]


def elem_free_fn(t):
    """C function that frees ONE element of the array whose type is t.

    For a nested array the element is itself an array, so pick the freer that
    matches the element's own element type - int[][] holds int[], not int[][].
    """
    e = t[1]                      # the element type
    if e[0] == 'task': return 'fz_freeelem_task'
    if e[0] == 'metal': return 'fz_freeelem_metal'
    if e[0] == 'class': return 'fz_freeelem_%s' % e[1]
    inner = e[1] if e[0] == 'array' else e
    if inner[0] == 'class': return 'fz_ptrarr_freeelem_%s' % inner[1]
    if inner[0] == 'task': return 'fz_ptrarr_freeelem_task'
    if inner[0] == 'metal': return 'fz_ptrarr_freeelem_metal'
    if inner[0] == 'array': return 'fz_arrarr_freeelem'
    return {'int': 'fz_intarr_freeelem', 'int64': 'fz_i64arr_freeelem',
            'string': 'fz_strarr_freeelem', 'bool': 'fz_boolarr_freeelem',
            'float': 'fz_floatarr_freeelem'}[inner[0]]


def arr_new_expr(t):
    """C expression that makes a fresh empty array of type t (no declaration)."""
    if arr_kind(t) == 'arr':
        return 'fz_arrarr_new(5, %s, "%s")' % (elem_free_fn(t), tname(t))
    return 'fz_%sarr_new()' % arr_kind(t)


def field_zero(fname, t):
    """C statement that gives a fresh skeleton field a usable empty value.

    new() calloc's the struct, so a pointer field starts as NULL and the first
    push/set on it would dereference NULL. Strings, arrays and maps all get a
    real empty value here. A skeleton field is left NULL - you cannot build one
    without arguments - and every freer is null-safe.
    """
    if t == ('string',):
        return 'my->f_%s = fz_str_new("", 0);' % fname
    if t[0] == 'map':
        return 'my->f_%s = fz_map_new(%s, %s);' % (fname, map_kkind(t), map_vkind(t))
    if t[0] == 'array':
        return 'my->f_%s = %s;' % (fname, arr_new_expr(t))
    return None


def arr_new(t, tv):
    """C statement that makes a fresh empty array of type t into tv."""
    if arr_kind(t) == 'arr':
        return '%s %s = fz_arrarr_new(%d, %s, "%s");' % (
            ctype(t), tv, 5, elem_free_fn(t), tname(t))
    return '%s %s = fz_%sarr_new();' % (ctype(t), tv, arr_kind(t))


# One-line meanings for `fz search` and for the man-page audit. Kept here, not
# in the roff, so a builtin cannot exist without saying what it does. Keyed by
# (owner, name) where a name means different things on different types.
DOC = {
    ('global', 'b_clz'): 'count leading zeros; the width when the value is 0',
    ('global', 'b_ctz'): 'count trailing zeros; the width when the value is 0',
    ('global', 'b_popcount'): 'number of set bits (POPCNT)',
    ('global', 'b_ffs'): '1-based index of the lowest set bit, 0 when there is none',
    ('global', 'b_bitwidth'): 'bits needed to write the value, 0 for zero',
    ('global', 'b_bswap'): 'swap the bytes: 4, 8 or 16 of them (BSWAP)',
    ('global', 'b_bitreverse'): 'reverse every bit in the width (RBIT)',
    ('global', 'b_rotl'): 'rotate left by n bits (ROL)',
    ('global', 'b_rotr'): 'rotate right by n bits (ROR)',
    ('global', 'b_pdep'): 'deposit the low bits of x into the mask positions (BMI2 PDEP)',
    ('global', 'b_pext'): 'extract the masked bits into the low bits (BMI2 PEXT)',
    ('global', 'b_clmul'): 'carry-less 64x64 multiply, low 64 bits (PCLMULQDQ)',
    ('global', 'b_clmul_hi'): 'carry-less 64x64 multiply, high 64 bits (PCLMULQDQ)',
    ('global', 'b_popcount_bytes'): 'set bits in a whole bytes buffer',
    ('global', 'bytes_new'): 'a new bytes of n zero bytes',
    ('global', 'to_bytes'): 'an owned bytes holding a string\'s bytes',
    ('global', 'abs'): 'absolute value',
    ('global', 'min'): 'smaller of two',
    ('global', 'max'): 'larger of two',
    ('global', 'clamp'): 'restrict a value to a range',
    ('global', 'clamp_idx'): 'hold an index inside 0..n-1 (stencil edges)',
    ('global', 'wrap_idx'): 'fold an index back into 0..n-1 (toroidal grids)',
    ('global', 'sign'): '-1, 0 or 1',
    ('global', 'sqrt'): 'integer square root, truncated',
    ('global', 'pow'): 'integer power; a negative exponent gives 0',
    ('global', 'random'): 'uniform integer in [lo, hi)',
    ('global', 'seed'): 'set the generator seed',
    ('global', 'split'): 'cut a string on a separator, into an owned array',
    ('global', 'join'): 'glue an array of strings with a separator',
    ('global', 'replace'): 'replace every occurrence',
    ('global', 'pad_left'): 'pad on the left to a width',
    ('global', 'pad_right'): 'pad on the right to a width',
    ('global', 'compare'): 'negative, zero or positive, like strcmp',
    ('global', 'char'): 'a one-byte string from a value 0-255',
    ('global', 'sum'): 'total of an int array',
    ('global', 'avg'): 'mean, truncated; 0 for an empty array',
    ('global', 'min_of'): 'smallest element; aborts on an empty array',
    ('global', 'max_of'): 'largest element; aborts on an empty array',
    ('global', 'read_line'): 'one line from stdin, owned',
    ('global', 'read_all'): 'everything left on stdin, owned',
    ('global', 'eof'): 'true once stdin has run out',
    ('global', 'read_int'): 'one int from stdin, 0 if it is not one',
    ('global', 'exec'): 'run through /bin/sh, return stdout and stderr merged',
    ('global', 'status'): 'exit status of the last exec',
    ('global', 'env'): 'an environment variable, or ""',
    ('global', 'read_file'): 'whole file as a string, owned',
    ('global', 'write_file'): 'write a string, replacing the file',
    ('global', 'args'): 'the program arguments, without the program name',
    ('global', 'pool_threads'): 'size of the horseback worker pool',
    ('global', 'send_off'): 'start a task that was built but never sent',
    ('global', 'is_done'): 'true once a sent task has finished',
    ('global', 'wait_any'): 'index of whichever task finishes first, or -1',
    ('global', 'exit'): 'stop now with a status',
    ('global', 'fmod'): 'floating-point remainder; % is refused on floats',
    ('global', 'to_float'): 'widen to float',
    ('global', 'to_int'): 'truncate toward zero',
    ('global', 'to_int64'): 'widen into a 64-bit integer',
    ('global', 'round'): 'nearest int, halves away from zero',
    ('global', 'floor'): 'nearest int at or below',
    ('global', 'ceil'): 'nearest int at or above',
    ('global', 'trunc'): 'drop the fraction, toward zero',
    ('global', 'round_to'): 'nearest multiple of a step',
    ('global', 'round_at'): 'round to n decimal places, still a float',
    ('global', 'print'): 'write, no newline; frees the string it is given',
    ('global', 'println'): 'write with a newline; frees the string it is given',
    ('global', 'flush'): 'push buffered stdout out now',
    ('global', 'free'): 'release a value and everything it owns',

    ('string', 'substr'): 'a slice, from an index and a length',
    ('string', 'index_of'): 'position of the first occurrence, or -1',
    ('string', 'last_index_of'): 'position of the last occurrence, or -1',
    ('string', 'contains'): 'true if the substring appears',
    ('string', 'starts_with'): 'true if it begins with the prefix',
    ('string', 'ends_with'): 'true if it ends with the suffix',
    ('string', 'upper'): 'a fresh string, upper-cased',
    ('string', 'lower'): 'a fresh string, lower-cased',
    ('string', 'trim'): 'a fresh string with surrounding space removed',
    ('string', 'repeat'): 'the string repeated n times',
    ('string', 'copy'): 'an independent duplicate',
    ('string', 'to_int'): 'parse a whole number, 0 if it is not one',
    ('string', 'len'): 'length in bytes',
    ('string', 'split'): 'cut on a separator into an owned array',
    ('string', 'count'): 'how many times the substring appears',
    ('string', 'replace'): 'replace every occurrence',
    ('string', 'replace_first'): 'replace only the first occurrence',
    ('string', 'strip_prefix'): 'drop the prefix if it is there',
    ('string', 'strip_suffix'): 'drop the suffix if it is there',
    ('string', 'chars'): 'one string per character',
    ('string', 'lines'): 'one string per line',
    ('string', 'words'): 'one string per run of non-space',
    ('string', 'reverse'): 'a fresh string, backwards',
    ('string', 'capitalize'): 'first character up, the rest down',
    ('string', 'is_empty'): 'true when the length is 0',
    ('string', 'is_digit'): 'true when every character is 0-9',
    ('string', 'is_alpha'): 'true when every character is a letter',
    ('string', 'is_space'): 'true when every character is whitespace',
    ('string', 'byte_at'): 'the raw byte at an index, as an int 0-255',
    ('string', 'bytes'): 'the whole string as an int array of bytes',

    ('array', 'push'): 'append; a skeleton moves in, do not free it again',
    ('array', 'pop'): 'remove and return the last element',
    ('array', 'insert'): 'put a value at an index, shifting the rest up',
    ('array', 'remove'): 'remove and return the element at an index',
    ('array', 'clear'): 'drop every entry',
    ('array', 'reverse'): 'reverse in place',
    ('array', 'contains'): 'true if the value is present',
    ('array', 'index_of'): 'position of the first match, or -1',
    ('array', 'sort'): 'sort in place, ascending (int, float or string)',
    ('array', 'len'): 'number of elements',
    ('array', 'first'): 'the first element; aborts if empty',
    ('array', 'last'): 'the last element; aborts if empty',
    ('array', 'slice'): 'a fresh array of a range',
    ('array', 'count'): 'how many elements equal the value',
    ('array', 'concat'): 'both arrays, as a fresh one',
    ('array', 'copy'): 'a fresh array, same elements',
    ('array', 'fill'): 'set every element to a value',
    ('array', 'unique'): 'a fresh array with duplicates dropped',
    ('array', 'shuffle'): 'reorder in place',
    ('array', 'binary_search'): 'index of a value in a sorted array, or -(insertion)-1',
    ('array', 'join'): 'glue string elements with a separator',
    ('array', 'sum'): 'total of the elements',
    ('array', 'avg'): 'mean, truncated',
    ('array', 'min'): 'smallest element',
    ('array', 'max'): 'largest element',

    ('map', 'set'): 'insert or replace a key',
    ('map', 'get'): 'the value, or abort if the key is missing',
    ('map', 'get_or'): 'the value, or a default',
    ('map', 'has'): 'true if the key is present',
    ('map', 'remove'): 'delete a key',
    ('map', 'clear'): 'drop every pair',
    ('map', 'keys'): 'a fresh array of the keys',
    ('map', 'values'): 'a fresh array of the values',
    ('map', 'len'): 'number of pairs',
    ('bytes', 'push'): 'append one byte (0 to 255)',
    ('bytes', 'pop'): 'remove and return the last byte',
    ('bytes', 'clear'): 'drop every byte, keeping the buffer',
    ('bytes', 'resize'): 'set the length: grow with zeros or truncate',
    ('bytes', 'fill'): 'set every byte to the same value',
    ('bytes', 'reverse'): 'reverse the bytes in place',
    ('bytes', 'copy'): 'an independent duplicate',
    ('bytes', 'to_string'): 'an owned string holding the same bytes',
    ('bytes', 'find'): 'index of a byte, or -1',
    ('bytes', 'slice'): 'a new bytes holding lo .. hi-1',
    ('bytes', 'concat'): 'append another bytes in place',
    ('bytes', 'cmp'): 'compare two bytes: -1, 0 or 1',
    ('bytes', 'show'): 'a quoted, escaped string for printing',
    ('bytes', 'len'): 'number of bytes',
}

# the b_* bit intrinsics: polymorphic over int / int64 / int128 (and bytes for
# b_popcount_bytes), so they are not STDLIB entries - a STDLIB row is one fixed
# type.  name -> (arity, result kind).  kind 'w' = same width as the argument,
# 'i' = int, 'n' = int64, 'b' = int over a bytes.
BBUILTINS = {
    'b_clz':           (1, 'i'),
    'b_ctz':           (1, 'i'),
    'b_popcount':      (1, 'i'),
    'b_ffs':           (1, 'i'),
    'b_bitwidth':      (1, 'i'),
    'b_bswap':         (1, 'w'),
    'b_bitreverse':    (1, 'w'),
    'b_rotl':          (2, 'w'),
    'b_rotr':          (2, 'w'),
    'b_pdep':          (2, 'w'),
    'b_pext':          (2, 'w'),
    'b_clmul':         (2, 'n'),
    'b_clmul_hi':      (2, 'n'),
    'b_popcount_bytes': (1, 'b'),
}

# set when the program calls any gfx_* builtin; --gfx is then required
INCLUDE_DIRS = []          # extra `use` search roots, set by --include
GFX_USED = []

# set when the program calls any net_* builtin; --net is then required
NET_USED = []

# set by --debug before the compiler runs: emit #line markers
DEBUG_LINES = []

STDLIB = {
    # name: {args: [types], ret: type, tmpl: C format with %s per argument}
    'abs':      {'args': [('int',)], 'ret': ('int',), 'tmpl': 'fz_abs(%s)'},
    'bytes_new': {'args': [('int',)], 'ret': ('bytes',),
                  'tmpl': 'fz_bytes_new(%s, __FILE__, __LINE__)'},
    'to_bytes': {'args': [('string',)], 'ret': ('bytes',),
                 'tmpl': 'fz_bytes_of_str(%s)'},
    'min':      {'args': [('int',), ('int',)], 'ret': ('int',), 'tmpl': 'fz_min(%s, %s)'},
    'max':      {'args': [('int',), ('int',)], 'ret': ('int',), 'tmpl': 'fz_max(%s, %s)'},
    'clamp':    {'args': [('int',), ('int',), ('int',)], 'ret': ('int',), 'tmpl': 'fz_clamp(%s, %s, %s)'},
    'clamp_idx': {'args': [('int',), ('int',)], 'ret': ('int',), 'tmpl': 'fz_clamp_idx(%s, %s)'},
    'wrap_idx': {'args': [('int',), ('int',)], 'ret': ('int',), 'tmpl': 'fz_wrap_idx(%s, %s)'},
    'sign':     {'args': [('int',)], 'ret': ('int',), 'tmpl': 'fz_sign(%s)'},
    'sqrt':     {'args': [('int',)], 'ret': ('int',), 'tmpl': 'fz_isqrt(%s)'},
    'pow':      {'args': [('int',), ('int',)], 'ret': ('int',), 'tmpl': 'fz_ipow(%s, %s)'},
    'random':   {'args': [('int',), ('int',)], 'ret': ('int',), 'tmpl': 'fz_random(%s, %s)'},
    'seed':     {'args': [('int',)], 'ret': ('void',), 'tmpl': 'fz_seed(%s)'},
    'pool_threads': {'args': [], 'ret': ('int',), 'tmpl': 'fz_pool_threads()'},
    'sleep':    {'args': [('int',)], 'ret': ('void',), 'tmpl': 'fz_sleep((long)(%s))'},

    # ---- the 128-bit ladder. Every one of these is also polymorphic from a
    # string or a narrower number; the special cases below in the call
    # compiler do that, these entries just make the names exist.
    'to_int128':   {'args': [('int',)], 'ret': ('int128',), 'tmpl': '((fz_i128)(%s))'},
    'to_uint':     {'args': [('int',)], 'ret': ('uint',), 'tmpl': '((unsigned int)(%s))'},
    'to_uint64':   {'args': [('int',)], 'ret': ('uint64',), 'tmpl': '((unsigned long long)(%s))'},
    'to_uint128':  {'args': [('int',)], 'ret': ('uint128',), 'tmpl': '((fz_u128)(%s))'},
    'to_float128': {'args': [('int',)], 'ret': ('float128',),
                    'tmpl': '((long double)(%s))'},

    # ---- graphics (only compiled with --gfx; see runtime FZ_GFX block) ----
    # The canvas is an int handle, 1 on success / 0 on failure. SDL is chosen
    # at runtime, so one binary covers X11, Wayland, KMSDRM and offscreen.
    'gfx_begin':   {'args': [('int',), ('int',), ('string',)], 'ret': ('int',),
                    'tmpl': 'fz_gfx_begin(%s, %s, %s)'},
    'gfx_clear':   {'args': [('int',), ('int',), ('int',), ('int',)], 'ret': ('void',),
                    'tmpl': 'fz_gfx_clear(%s, %s, %s, %s)'},
    'gfx_rect':    {'args': [('int',), ('int',), ('int',), ('int',),
                             ('int',), ('int',), ('int',), ('int',)], 'ret': ('void',),
                    'tmpl': 'fz_gfx_rect(%s, %s, %s, %s, %s, %s, %s, %s)'},
    'gfx_pixel':   {'args': [('int',), ('int',), ('int',), ('int',), ('int',), ('int',)],
                    'ret': ('void',), 'tmpl': 'fz_gfx_pixel(%s, %s, %s, %s, %s, %s)'},
    'gfx_blit':    {'args': [('array', ('int',)), ('int',), ('int',)], 'ret': ('void',),
                    'tmpl': 'fz_gfx_blit(%s, %s, %s)'},
    'gfx_tri':     {'args': [('int',)] * 10, 'ret': ('void',),
                    'tmpl': 'fz_gfx_tri(%s, %s, %s, %s, %s, %s, %s, %s, %s, %s)'},
    'gfx_tri3':    {'args': [('int',)] * 15, 'ret': ('void',),
                    'tmpl': 'fz_gfx_tri3(%s, %s, %s, %s, %s, %s, %s, %s, %s, %s, %s, %s, %s, %s, %s)'},
    'gfx_line':    {'args': [('int',), ('int',), ('int',), ('int',),
                             ('int',), ('int',), ('int',), ('int',)], 'ret': ('void',),
                    'tmpl': 'fz_gfx_line(%s, %s, %s, %s, %s, %s, %s, %s)'},
    'gfx_present': {'args': [], 'ret': ('void',), 'tmpl': 'fz_gfx_present()'},
    'gfx_now':     {'args': [], 'ret': ('int',), 'tmpl': 'fz_gfx_now()'},
    'gfx_us':      {'args': [], 'ret': ('int',), 'tmpl': 'fz_gfx_us()'},
    'gpu_prof_reset': {'args': [], 'ret': ('void',), 'tmpl': 'fz_gpu_prof_reset()'},
    'gpu_finish':     {'args': [], 'ret': ('void',), 'tmpl': 'fz_gpu_finish()'},
    'gfx_rt_hash':     {'args': [], 'ret': ('float',), 'tmpl': 'fz_gfx_rt_hash()'},
    'gfx_rt_dump':     {'args': [('string',)], 'ret': ('void',), 'tmpl': 'fz_gfx_rt_dump(%s)'},
    'tear_tick':   {'args': [('float',), ('float',), ('float',), ('float',)], 'ret': ('void',), 'tmpl': 'fz_tear_tick(%s, %s, %s, %s)'},
    'tear_hit':    {'args': [], 'ret': ('int',), 'tmpl': 'fz_tear_hit()'},
    'tear_lost':   {'args': [], 'ret': ('int',), 'tmpl': 'fz_tear_lost()'},
    'tear_events': {'args': [], 'ret': ('int',), 'tmpl': 'fz_tear_events()'},
    'tear_reset':  {'args': [], 'ret': ('void',), 'tmpl': 'fz_tear_reset()'},
    'tear_skip':   {'args': [], 'ret': ('void',), 'tmpl': 'fz_tear_skip()'},
    'tear_show':   {'args': [], 'ret': ('void',), 'tmpl': 'fz_tw_img_show()'},
    'gt_prof':        {'args': [('int',)], 'ret': ('float',), 'tmpl': 'fz_gt_prof(%s)'},
    'gpu_prof_us':    {'args': [('string',)], 'ret': ('float',), 'tmpl': 'fz_gpu_prof_us(%s)'},
    'gpu_prof_cnt':   {'args': [('string',)], 'ret': ('int',), 'tmpl': 'fz_gpu_prof_cnt(%s)'},
    'gfx_paint_cam':   {'args': [('int',), ('int',), ('float',), ('array', ('float',))],
                        'ret': ('void',),
                        'tmpl': 'fz_gfx_paint_cam(%s, %s, %s, %s)'},
    'gfx_paint_light': {'args': [('float',), ('float',), ('float',), ('float',), ('float',), ('float',), ('float',), ('float',), ('float',), ('float',), ('float',), ('float',), ('float',), ('float',), ('float',), ('float',), ('float',), ('float',), ('int',), ('float',)],
                        'ret': ('void',),
                        'tmpl': 'fz_gfx_paint_light(%s, %s, %s, %s, %s, %s, %s, %s, %s, %s, %s, %s, %s, %s, %s, %s, %s, %s, %s, %s)'},
    'gfx_paint_shadow': {'args': [('int',), ('float',), ('float',), ('float',), ('float',), ('float',), ('float',), ('float',), ('float',), ('float',), ('float',), ('float',), ('float',), ('float',), ('float',), ('float',), ('float',), ('float',)],
                        'ret': ('void',),
                        'tmpl': 'fz_gfx_paint_shadow(%s, %s, %s, %s, %s, %s, %s, %s, %s, %s, %s, %s, %s, %s, %s, %s, %s, %s)'},
    'gfx_paint_begin': {'args': [], 'ret': ('void',), 'tmpl': 'fz_gfx_paint_begin()'},
    'gfx_paint_add':   {'args': [('array', ('float',)), ('array', ('int',)),
                                 ('array', ('int',)), ('array', ('float',))],
                        'ret': ('void',),
                        'tmpl': 'fz_gfx_paint_add(%s, %s, %s, %s)'},
    'gfx_paint_run':   {'args': [('int',)], 'ret': ('void',),
                        'tmpl': 'fz_gfx_paint_run(%s)'},
    'gfx_triq_worker_begin': {'args': [], 'ret': ('int',), 'tmpl': 'fz_gfx_triq_worker_begin()'},
    'gfx_triq_worker_end':   {'args': [], 'ret': ('void',), 'tmpl': 'fz_gfx_triq_worker_end()'},
    'gfx_delay':   {'args': [('int',)], 'ret': ('void',), 'tmpl': 'fz_gfx_delay(%s)'},
    'gfx_key':     {'args': [], 'ret': ('int',), 'tmpl': 'fz_gfx_key()'},
    'gfx_key_pressed': {'args': [('int',)], 'ret': ('int',), 'tmpl': 'fz_gfx_key_pressed(%s)'},
    'gfx_quit':    {'args': [], 'ret': ('int',), 'tmpl': 'fz_gfx_should_quit()'},
    'gfx_width':   {'args': [], 'ret': ('int',), 'tmpl': 'fz_gfx_width()'},
    'gfx_height':  {'args': [], 'ret': ('int',), 'tmpl': 'fz_gfx_height()'},
    'gfx_mouse_x':  {'args': [], 'ret': ('int',), 'tmpl': 'fz_gfx_mouse_x()'},
    'gfx_mouse_y':  {'args': [], 'ret': ('int',), 'tmpl': 'fz_gfx_mouse_y()'},
    'gfx_mouse_btn': {'args': [], 'ret': ('int',), 'tmpl': 'fz_gfx_mouse_btn()'},
    'gfx_mouse_dx':   {'args': [], 'ret': ('int',), 'tmpl': 'fz_gfx_mouse_dx()'},
    'gfx_mouse_dy':   {'args': [], 'ret': ('int',), 'tmpl': 'fz_gfx_mouse_dy()'},
    'gfx_mouse_capture': {'args': [('int',)], 'ret': ('void',), 'tmpl': 'fz_gfx_mouse_capture(%s)'},
    'gfx_key_down': {'args': [('int',)], 'ret': ('int',), 'tmpl': 'fz_gfx_key_down(%s)'},
    'gfx_fullscreen': {'args': [('int',)], 'ret': ('void',), 'tmpl': 'fz_gfx_fullscreen(%s)'},
    'gfx_is_fullscreen': {'args': [], 'ret': ('int',), 'tmpl': 'fz_gfx_is_fullscreen()'},
    'gfx_end':     {'args': [], 'ret': ('void',), 'tmpl': 'fz_gfx_end()'},

    # ---- post-processing (runtime: the fz_post_* block) -------------------
    'gfx_blend':          {'args': [('int',)], 'ret': ('void',), 'tmpl': 'fz_gfx_blend(%s)'},
    'gfx_post_fb':        {'args': [('array', ('int',)), ('int',), ('int',), ('float',), ('float',), ('float',), ('float',)],
                          'ret': ('void',),
                          'tmpl': 'fz_gfx_post_fb(%s, %s, %s, (float)%s, (float)%s, (float)%s, (float)%s)'},
    'gfx_tri_tex':        {'args': [('array', ('int',)), ('array', ('float',)), ('int',), ('int',), ('float',), ('float',), ('float',), ('float',), ('float',), ('float',), ('float',), ('float',), ('float',), ('float',), ('float',), ('float',), ('float',), ('float',), ('float',), ('array', ('int',)), ('int',), ('int',), ('int',), ('int',), ('int',), ('int',)],
                          'ret': ('void',),
                          'tmpl': 'fz_gfx_tri_tex(%s, %s, %s, %s, %s, %s, %s, %s, %s, %s, %s, %s, %s, %s, %s, %s, %s, %s, %s, %s, %s, %s, %s, %s, %s, %s)'},
    'gfx_shadow_setup':    {'args': [('float',)]*13,
                          'ret': ('void',),
                          'tmpl': 'fz_gfx_shadow_setup(%s, %s, %s, %s, %s, %s, %s, %s, %s, %s, %s, %s, %s)'},
    'gfx_shadow_flush':    {'args': [('array', ('float',)), ('int',), ('int',)],
                          'ret': ('void',),
                          'tmpl': 'fz_gfx_shadow_flush(%s, %s, %s)'},
    'gfx_shadow_fill':     {'args': [('array', ('float',)), ('int',), ('float',)],
                          'ret': ('void',),
                          'tmpl': 'fz_gfx_shadow_fill(%s, %s, %s)'},
    'gfx_shadow_add':      {'args': [('array', ('float',)), ('int',), ('array', ('float',)), ('array', ('int',)), ('int',)] + [('float',)]*12,
                          'ret': ('void',),
                          'tmpl': 'fz_gfx_shadow_add(%s, %s, %s, %s, %s, %s, %s, %s, %s, %s, %s, %s, %s, %s, %s, %s, %s)'},
    'gfx_lit_begin':       {'args': [('array', ('float',)), ('int',), ('float',), ('float',), ('int',)],
                          'ret': ('void',),
                          'tmpl': 'fz_gfx_lit_begin(%s, %s, %s, %s, %s)'},
    'gfx_lit_ao':          {'args': [('int',), ('int',), ('float',), ('float',), ('float',)],
                          'ret': ('void',),
                          'tmpl': 'fz_gfx_lit_ao(%s, %s, %s, %s, %s)'},
    'gfx_triq_flat':       {'args': [('float',), ('float',), ('float',), ('float',), ('float',), ('float',), ('float',), ('float',), ('float',), ('float',), ('float',), ('float',), ('float',), ('float',), ('float',), ('float',), ('float',), ('float',), ('int',), ('int',), ('int',), ('float',)],
                          'ret': ('void',),
                          'tmpl': 'fz_gfx_triq_flat(%s, %s, %s, %s, %s, %s, %s, %s, %s, %s, %s, %s, %s, %s, %s, %s, %s, %s, %s, %s, %s, %s)'},
    'gfx_triq_tex':        {'args': [('float',), ('float',), ('float',), ('float',), ('float',), ('float',), ('float',), ('float',), ('float',), ('float',), ('float',), ('float',), ('float',), ('float',), ('float',), ('array', ('int',)), ('int',), ('int',), ('int',), ('int',), ('int',), ('int',)],
                          'ret': ('void',),
                          'tmpl': 'fz_gfx_triq_tex(%s, %s, %s, %s, %s, %s, %s, %s, %s, %s, %s, %s, %s, %s, %s, %s, %s, %s, %s, %s, %s, %s)'},
    'gfx_triq_flush':      {'args': [('array', ('int',)), ('array', ('float',)), ('int',), ('int',), ('int',)],
                          'ret': ('void',),
                          'tmpl': 'fz_gfx_triq_flush(%s, %s, %s, %s, %s)'},
    'gfx_triq_count':      {'args': [],
                          'ret': ('int',),
                          'tmpl': 'fz_gfx_triq_count()'},
    'gfx_triq_clear':      {'args': [],
                          'ret': ('void',),
                          'tmpl': 'fz_gfx_triq_clear()'},
    'gfx_aa':             {'args': [('float',)], 'ret': ('void',), 'tmpl': 'fz_gfx_aa((float)%s)'},
    'gfx_post_capture':   {'args': [], 'ret': ('int',), 'tmpl': 'fz_post_capture()'},
    'gfx_post_present':   {'args': [], 'ret': ('void',), 'tmpl': 'fz_post_present()'},
    'gfx_post_bloom':     {'args': [('int',), ('int',), ('float',)], 'ret': ('void',),
                           'tmpl': 'fz_post_bloom(%s, %s, (float)%s)'},
    'gfx_post_blur':      {'args': [('int',)], 'ret': ('void',), 'tmpl': 'fz_post_blur(%s)'},
    'gfx_post_sharpen':   {'args': [('float',)], 'ret': ('void',), 'tmpl': 'fz_post_sharpen((float)%s)'},
    'gfx_post_vignette':  {'args': [('float',)], 'ret': ('void',), 'tmpl': 'fz_post_vignette((float)%s)'},
    'gfx_post_chroma':    {'args': [('float',)], 'ret': ('void',), 'tmpl': 'fz_post_chroma((float)%s)'},
    'gfx_post_grain':     {'args': [('float',)], 'ret': ('void',), 'tmpl': 'fz_post_grain((float)%s)'},
    'gfx_post_scanlines': {'args': [('float',)], 'ret': ('void',), 'tmpl': 'fz_post_scanlines((float)%s)'},
    'gfx_post_contrast':  {'args': [('float',)], 'ret': ('void',), 'tmpl': 'fz_post_contrast((float)%s)'},
    'gfx_post_saturate':  {'args': [('float',)], 'ret': ('void',), 'tmpl': 'fz_post_saturate((float)%s)'},
    'gfx_post_brightness':{'args': [('int',)], 'ret': ('void',), 'tmpl': 'fz_post_brightness(%s)'},
    'gfx_post_tint':      {'args': [('int',), ('int',), ('int',), ('float',)], 'ret': ('void',),
                           'tmpl': 'fz_post_tint(%s, %s, %s, (float)%s)'},
    'gfx_post_invert':    {'args': [], 'ret': ('void',), 'tmpl': 'fz_post_invert()'},
    'gfx_post_pixelate':  {'args': [('int',)], 'ret': ('void',), 'tmpl': 'fz_post_pixelate(%s)'},
    'gfx_post_feedback':  {'args': [('float',)], 'ret': ('void',), 'tmpl': 'fz_post_feedback((float)%s)'},

    # ---- network (only compiled with --net; see runtime FZ_NET block) ----
    # Every call that can fail returns -1 or "" rather than panicking: the whole
    # point of a server is that one bad connection does not take it down.
    'net_listen':     {'args': [('int',), ('int',)], 'ret': ('int',),
                       'tmpl': 'fz_net_listen(%s, %s)'},
    'net_connect':    {'args': [('string',), ('int',)], 'ret': ('int',),
                       'tmpl': 'fz_net_connect(%s, %s)'},
    'net_accept':     {'args': [('int',)], 'ret': ('int',), 'tmpl': 'fz_net_accept(%s)'},
    'net_recv':       {'args': [('int',), ('int',)], 'ret': ('string',),
                       'tmpl': 'fz_net_recv(%s, %s)'},
    'net_send':       {'args': [('int',), ('string',)], 'ret': ('int',),
                       'tmpl': 'fz_net_send(%s, %s)'},
    'net_close':      {'args': [('int',)], 'ret': ('void',), 'tmpl': 'fz_net_close(%s)'},
    'net_timeout':    {'args': [('int',), ('int',)], 'ret': ('void',),
                       'tmpl': 'fz_net_timeout(%s, %s)'},
    'net_peer':       {'args': [('int',)], 'ret': ('string',), 'tmpl': 'fz_net_peer(%s)'},
    'net_last_error': {'args': [], 'ret': ('string',), 'tmpl': 'fz_net_last_error()'},

    'split':    {'args': [('string',), ('string',)], 'ret': ('array', ('string',)),
                 'tmpl': 'fz_str_split(%s, %s)'},
    'join':     {'args': [('array', ('string',)), ('string',)], 'ret': ('string',),
                 'tmpl': 'fz_str_join(%s, %s)'},
    'replace':  {'args': [('string',), ('string',), ('string',)], 'ret': ('string',),
                 'tmpl': 'fz_str_replace(%s, %s, %s)'},
    'pad_left': {'args': [('string',), ('int',), ('string',)], 'ret': ('string',),
                 'tmpl': 'fz_str_pad_left(%s, %s, %s)'},
    'pad_right':{'args': [('string',), ('int',), ('string',)], 'ret': ('string',),
                 'tmpl': 'fz_str_pad_right(%s, %s, %s)'},
    'compare':  {'args': [('string',), ('string',)], 'ret': ('int',), 'tmpl': 'fz_str_compare(%s, %s)'},
    'char':     {'args': [('int',)], 'ret': ('string',), 'tmpl': 'fz_str_of_byte(%s)'},

    'sum':      {'args': [('array', ('int',))], 'ret': ('int',), 'tmpl': 'fz_intarr_sum(%s)'},
    'avg':      {'args': [('array', ('int',))], 'ret': ('int',), 'tmpl': 'fz_intarr_avg(%s)'},
    'min_of':   {'args': [('array', ('int',))], 'ret': ('int',),
                 'tmpl': 'fz_intarr_min(%s, __FILE__, __LINE__)'},
    'max_of':   {'args': [('array', ('int',))], 'ret': ('int',),
                 'tmpl': 'fz_intarr_max(%s, __FILE__, __LINE__)'},

    'read_line':{'args': [], 'ret': ('string',), 'tmpl': 'fz_read_line()'},
    'read_int': {'args': [], 'ret': ('int',), 'tmpl': 'fz_read_int()'},
    'read_all': {'args': [], 'ret': ('string',), 'tmpl': 'fz_read_all()'},
    'eof':      {'args': [], 'ret': ('bool',), 'tmpl': 'fz_eof()'},
    'flush':    {'args': [], 'ret': ('void',), 'tmpl': 'fz_flush()'},

    # ---- process and file ----
    # exec runs the command through /bin/sh and hands back stdout+stderr merged.
    # The exit status is stashed for status(), so one call gives you both.
    'exec':     {'args': [('string',)], 'ret': ('string',), 'tmpl': 'fz_exec(%s)'},
    'status':   {'args': [], 'ret': ('int',), 'tmpl': 'fz_status()'},
    # exit(code) ends the program now. main() cannot return a value and the
    # generated main always returns 0, so without this a tool has no way to
    # report failure through its exit status.
    'exit':     {'args': [('int',)], 'ret': ('void',), 'tmpl': 'fz_exit(%s)'},
    'env':      {'args': [('string',)], 'ret': ('string',), 'tmpl': 'fz_env(%s)'},
    'read_file':{'args': [('string',)], 'ret': ('string',),
                 'tmpl': 'fz_read_file(%s, __FILE__, __LINE__)'},
    'write_file':{'args': [('string',), ('string',)], 'ret': ('int',),
                 'tmpl': 'fz_write_file(%s, %s)'},

    # ---- conversions ----
    'to_int':   {'args': [('float',)], 'ret': ('int',),
                 'tmpl': 'fz_float_to_int(%s, __FILE__, __LINE__)'},
    'to_float': {'args': [('int',)], 'ret': ('float',), 'tmpl': '((double)(%s))'},
    'to_int64': {'args': [('int',)], 'ret': ('int64',), 'tmpl': '((long long)(%s))'},
    'fmod':     {'args': [('float',), ('float',)], 'ret': ('float',), 'tmpl': 'fmod(%s, %s)'},

    # ---- rounding ----
    # to_int truncates toward zero. These are the other ways to land on an int.
    'round':    {'args': [('float',)], 'ret': ('int',),
                 'tmpl': 'fz_round(%s, __FILE__, __LINE__)'},
    'floor':    {'args': [('float',)], 'ret': ('int',),
                 'tmpl': 'fz_floor(%s, __FILE__, __LINE__)'},
    'ceil':     {'args': [('float',)], 'ret': ('int',),
                 'tmpl': 'fz_ceil(%s, __FILE__, __LINE__)'},
    'trunc':    {'args': [('float',)], 'ret': ('int',),
                 'tmpl': 'fz_trunc(%s, __FILE__, __LINE__)'},
    'round_to': {'args': [('float',), ('int',)], 'ret': ('int',),
                 'tmpl': 'fz_round_to(%s, %s, __FILE__, __LINE__)'},
    'round_at': {'args': [('float',), ('int',)], 'ret': ('float',),
                 'tmpl': 'fz_round_at(%s, %s, __FILE__, __LINE__)'},

    # ---- trigonometry and logarithms (angles in radians) ----
    # Float in, float out: an int argument widens to float for free, so
    # sin(0) and sin(0.0) are both legal and both give a float.
    'sin':      {'args': [('float',)], 'ret': ('float',), 'tmpl': 'fz_sin(%s)'},
    'cos':      {'args': [('float',)], 'ret': ('float',), 'tmpl': 'fz_cos(%s)'},
    'tan':      {'args': [('float',)], 'ret': ('float',), 'tmpl': 'fz_tan(%s)'},
    'asin':     {'args': [('float',)], 'ret': ('float',),
                 'tmpl': 'fz_asin(%s, __FILE__, __LINE__)'},
    'acos':     {'args': [('float',)], 'ret': ('float',),
                 'tmpl': 'fz_acos(%s, __FILE__, __LINE__)'},
    'atan':     {'args': [('float',)], 'ret': ('float',), 'tmpl': 'fz_atan(%s)'},
    'atan2':    {'args': [('float',), ('float',)], 'ret': ('float',),
                 'tmpl': 'fz_atan2(%s, %s)'},
    'sinh':     {'args': [('float',)], 'ret': ('float',), 'tmpl': 'fz_sinh(%s)'},
    'cosh':     {'args': [('float',)], 'ret': ('float',), 'tmpl': 'fz_cosh(%s)'},
    'tanh':     {'args': [('float',)], 'ret': ('float',), 'tmpl': 'fz_tanh(%s)'},
    'hypot':    {'args': [('float',), ('float',)], 'ret': ('float',),
                 'tmpl': 'fz_hypot(%s, %s)'},
    'exp':      {'args': [('float',)], 'ret': ('float',), 'tmpl': 'fz_exp(%s)'},
    'log':      {'args': [('float',)], 'ret': ('float',),
                 'tmpl': 'fz_log(%s, __FILE__, __LINE__)'},
    'log2':     {'args': [('float',)], 'ret': ('float',),
                 'tmpl': 'fz_log2(%s, __FILE__, __LINE__)'},
    'log10':    {'args': [('float',)], 'ret': ('float',),
                 'tmpl': 'fz_log10(%s, __FILE__, __LINE__)'},
    'pi':       {'args': [], 'ret': ('float',), 'tmpl': 'fz_pi()'},
    'deg':      {'args': [('float',)], 'ret': ('float',), 'tmpl': 'fz_deg(%s)'},
    'rad':      {'args': [('float',)], 'ret': ('float',), 'tmpl': 'fz_rad(%s)'},
}

# float variants of the numeric builtins. Chosen automatically when any
# argument is a float; otherwise the int version in STDLIB is used.
FSTDLIB = {
    'abs':      {'args': [('float',)], 'ret': ('float',), 'tmpl': 'fz_fabs(%s)'},
    'min':      {'args': [('float',), ('float',)], 'ret': ('float',), 'tmpl': 'fz_fmin(%s, %s)'},
    'max':      {'args': [('float',), ('float',)], 'ret': ('float',), 'tmpl': 'fz_fmax(%s, %s)'},
    'clamp':    {'args': [('float',), ('float',), ('float',)], 'ret': ('float',),
                 'tmpl': 'fz_fclamp(%s, %s, %s)'},
    'sqrt':     {'args': [('float',)], 'ret': ('float',),
                 'tmpl': 'fz_fsqrt(%s, __FILE__, __LINE__)'},
    'pow':      {'args': [('float',), ('float',)], 'ret': ('float',), 'tmpl': 'fz_fpow(%s, %s)'},
    'sum':      {'args': [('array', ('float',))], 'ret': ('float',), 'tmpl': 'fz_floatarr_sum(%s)'},
    'avg':      {'args': [('array', ('float',))], 'ret': ('float',), 'tmpl': 'fz_floatarr_avg(%s)'},
}

# blacksmith: the GPU builtins. Kept out of STDLIB because forge() has to
# generate a kernel from a procedure you wrote, which a C template cannot do.
METAL_BUILTINS = ('metal_of', 'forge', 'forge_into', 'metal_alloc', 'metal_blit',
                  'gpu_frame', 'gpu_frame_soup', 'gpu_post',
                  'gpu_shadow', 'gpu_ao', 'gpu_fog',
                  'gpu_shadow_box', 'gpu_shadow_box_clear',
                  'gpu_soup_clear', 'gpu_soup_cam', 'gpu_soup_box',
                  'gpu_soup_mesh', 'gpu_soup_mesh_rot', 'gpu_soup_count', 'gpu_soup_box_yaw',
                  'gpu_soup_shadow', 'gpu_available',
                  'thaw', 'thaw_int', 'thaw_i64', 'metal_read_into',
                  'thaw_float', 'metal_len', 'metal_device')

# task builtins: real builtins, but a task handle is a compiler-only type, so
# they are recognised by name in the call compiler rather than by a STDLIB
# template. Listed here so `fz search` and the man-page audit can see them.
TASK_BUILTINS = ('send_off', 'is_done', 'wait_any')

# The handful of runtime helpers that are pure arithmetic, rewritten for the
# device. Anything with a string or a heap allocation is deliberately absent:
# a kernel that reaches for one gets a compile error, not a build log.
# The handful of runtime helpers that are pure arithmetic, rewritten for the
# device. Anything with a string or a heap allocation is deliberately absent:
# a kernel that reaches for one gets a compile error, not a build log.
# 64-bit division is absent too - Intel's driver miscompiles it rather than
# refusing it, so the compiler refuses on its behalf.
# Each shim carries its own types.  They used to be templated on the kernel's
# element type, which broke the moment a kernel returned int and still did
# float arithmetic - the fz_fsqrt of an int kernel came out as
# `int fz_fsqrt(int v) { return sqrt(v); }` and OpenCL has no sqrt(int).
FZ_DEVICE_SHIMS = {
    'fz_div': 'int fz_div(int a, int b, __constant char *f, int ln) {\n'
              '    (void)f; (void)ln;\n'
              '    return b == 0 ? 0 : a / b;   /* no panic mid-kernel */\n}',
    'fz_mod': 'int fz_mod(int a, int b, __constant char *f, int ln) {\n'
              '    (void)f; (void)ln;\n'
              '    return b == 0 ? 0 : a % b;\n}',
    'fz_fdiv': 'float fz_fdiv(float a, float b, __constant char *f, int ln) {\n'
               '    (void)f; (void)ln;\n'
               '    return b == 0.0f ? 0.0f : a / b;\n}',
    'fz_fsqrt': 'float fz_fsqrt(float v, __constant char *f, int ln) {\n'
                '    (void)f; (void)ln;\n'
                '    return sqrt(v);\n}',
    'fz_fpow': 'float fz_fpow(float a, float b) { return pow(a, b); }',
    'fz_fabs': 'float fz_fabs(float v) { return v < 0.0f ? -v : v; }',
    'fz_fmin': 'float fz_fmin(float a, float b) { return a < b ? a : b; }',
    'fz_fmax': 'float fz_fmax(float a, float b) { return a > b ? a : b; }',
    'fz_fclamp': 'float fz_fclamp(float v, float lo, float hi) {\n'
                 '    if (v < lo) return lo;\n'
                 '    if (v > hi) return hi;\n'
                 '    return v;\n}',
    # stencil guards: a neighbour index that ran off the edge of the array
    'fz_clamp_idx': 'int fz_clamp_idx(int i, int n) {\n'
                    '    if (n <= 0) return 0;\n'
                    '    if (i < 0) return 0;\n'
                    '    if (i >= n) return n - 1;\n'
                    '    return i;\n}',
    # toroidal guard: flow fields, wrap-around grids
    'fz_wrap_idx': 'int fz_wrap_idx(int i, int n) {\n'
                   '    if (n <= 0) return 0;\n'
                   '    int r = i % n;\n'
                   '    return r < 0 ? r + n : r;\n}',
}

# a float literal in OpenCL C is a double unless it says so
FZ_FLOAT_LIT = re.compile(r'(?<![\w.])(\d+\.\d*(?:[eE][-+]?\d+)?)(?![\w.])')


def is_owned(t):
    """true when a value of this type is a pointer you have to free"""
    return t == ('string',) or t == ('bytes',) or t[0] in ('array', 'class', 'map', 'metal')


# --- map type helpers: which tagged kind the runtime slot uses -------------------
def map_kkind(t):
    return 'FZ_MK_INT' if t[1] == ('int',) else 'FZ_MK_STR'


def map_vkind(t):
    v = t[2]
    if v == ('string',): return 'FZ_MV_STR'
    if v == ('bool',): return 'FZ_MV_BOOL'
    if v == ('float',): return 'FZ_MV_FLOAT'
    return 'FZ_MV_INT'


def map_ksuf(t):
    return 'i' if t[1] == ('int',) else 's'


def map_vsuf(t):
    v = t[2]
    if v == ('string',): return 's'
    if v == ('bool',): return 'b'
    if v == ('float',): return 'f'
    return 'i'


def zero_of(t):
    """the C expression for 'no value here' of this type"""
    if t == ('float',): return '0.0'
    if t == ('string',): return 'fz_str_new("", 0)'
    if t == ('bytes',): return 'fz_bytes_alloc(0)'
    return '0'


def elem_cast(t):
    if t[0] == 'task': return '(FzTaskH *)'
    if t[0] == 'metal': return '(FzMetal *)'
    return '(%s)' % ctype(t) if t[0] in ('class', 'array') else ''


def free_stmt(name, t):
    if t[0] == 'task' and len(t) > 2 and t[2] == 'FzTaskH':
        return 'fz_task_handle_drop(%s);' % name
    if t[0] == 'metal': return 'fz_metal_free(%s);' % name
    if t == ('string',): return 'fz_str_free(%s);' % name
    if t == ('bytes',): return 'fz_bytes_free(%s);' % name
    if t[0] == 'map': return 'fz_map_free(%s);' % name
    if t[0] == 'array':
        if t[1][0] == 'class':
            return 'fz_ptrarr_free(%s, fz_freeelem_%s);' % (name, t[1][1])
        if t[1][0] == 'task':
            return 'fz_ptrarr_free(%s, fz_freeelem_task);' % name
        if t[1][0] == 'metal':
            return 'fz_ptrarr_free(%s, fz_freeelem_metal);' % name
        if t[1][0] == 'array':
            return 'fz_arrarr_free(%s);' % name
        return 'fz_%sarr_free(%s);' % (arr_kind(t), name)
    if t[0] == 'class': return '%s_free(%s);' % (t[1], name)
    if t[0] == 'choice': return 'fz_%s_free(%s);' % (cname(t[1]), name)
    return '/* nothing to free */'


def sbytes(s):
    """The literal bytes of a string value.

    Plain UTF-8, except that bytes introduced by a \\xNN escape are carried as
    lone surrogates (see the lexer) and must come back out as the same byte.
    """
    return s.encode('utf-8', 'surrogateescape')


def cstr(s):
    out = ['"']
    for b in sbytes(s):
        c = chr(b)
        if c in '"\\': out.append('\\' + c)
        elif c == '\n': out.append('\\n')
        elif c == '\t': out.append('\\t')
        elif c == '\r': out.append('\\r')
        elif 32 <= b < 127: out.append(c)
        else: out.append('\\%03o' % b)
    out.append('"')
    return ''.join(out)


# the method names each receiver answers to, kept as plain lists so an
# unknown one can be answered with "did you mean ...?" instead of a wall
STR_METHODS = [
    'substr', 'index_of', 'last_index_of', 'contains', 'starts_with',
    'ends_with', 'upper', 'lower', 'trim', 'repeat', 'copy', 'to_int', 'len',
    'split', 'count', 'replace', 'replace_first', 'strip_prefix',
    'strip_suffix', 'chars', 'lines', 'words', 'reverse', 'capitalize',
    'is_empty', 'is_digit', 'is_alpha', 'is_space', 'byte_at', 'bytes',
]
BYTES_METHODS = [
    'push', 'pop', 'clear', 'resize', 'fill', 'reverse', 'copy', 'to_string',
    'find', 'slice', 'concat', 'cmp', 'show', 'len',
]
MAP_METHODS = ['set', 'get', 'get_or', 'has', 'remove', 'clear', 'keys',
               'values', 'len']
ARR_METHODS = [
    'push', 'pop', 'insert', 'remove', 'remove_at', 'clear', 'len', 'first', 'last',
    'slice', 'count', 'concat', 'copy', 'fill', 'unique', 'shuffle',
    'binary_search', 'join', 'sum', 'avg', 'min', 'max', 'reverse', 'sort',
]


def idx_nocheck_node(node, env):
    # True when node['obj'] is a plain name declared `exists nocheck`
    ob = node.get('obj')
    return bool(ob) and ob.get('t') == 'Var' and env.is_nocheck(ob['name'])


class Env:
    def __init__(self, parent=None, cls=None):
        self.vars, self.parent, self.cls = {}, parent, cls
        self.decl = {}          # name -> line it was declared on, for errors
        self.nc = set()         # names declared `exists nocheck`, bounds unchecked

    def mark_nocheck(self, n):
        self.nc.add(n)

    def is_nocheck(self, n):
        # walk outwards; a shadowing declaration that is NOT nocheck wins
        e = self
        while e is not None:
            if n in e.nc:
                return True
            if n in e.vars:
                return False
            e = e.parent
        return False

    def get(self, n):
        e = self
        while e:
            if n in e.vars: return e.vars[n]
            e = e.parent
        return None

    def put(self, n, t):
        self.vars[n] = (t, 'v_' + n)

    def clsname(self):
        e = self
        while e:
            if e.cls: return e.cls
            e = e.parent
        return None


# ---------------------------------------------------------------- compiler
TYPE_TAGS = {'int', 'int64', 'int128', 'float', 'float128', 'bool', 'string',
              'void', 'metal',
              'array', 'map', 'task', 'class', 'trait', 'choice', 'tvar'}


def has_tvar(t):
    """True if this type mentions a type parameter anywhere inside it."""
    if not isinstance(t, tuple) or not t:
        return False
    if t[0] == 'tvar':
        return True
    return any(has_tvar(x) for x in t if isinstance(x, tuple))


def subst_type(t, m):
    """Replace every ('tvar', 'T') in a type with its concrete type from m."""
    if not isinstance(t, tuple) or not t:
        return t
    if t[0] == 'tvar':
        return m.get(t[1], t)
    return tuple(subst_type(x, m) if isinstance(x, tuple) else x for x in t)


def subst_node(n, m):
    """Deep-copy an AST node with every type in it substituted. This is what
    turns one written generic procedure into one C function per type it is
    called with: after this, nothing mentions a type parameter, so the ordinary
    checker and emitter run on it unchanged."""
    if isinstance(n, list):
        return [subst_node(x, m) for x in n]
    if isinstance(n, tuple):
        # a bare type
        if n and isinstance(n[0], str) and n[0] in TYPE_TAGS:
            return subst_type(n, m)
        # a parameter triple, (type, name, line)
        if (len(n) == 3 and isinstance(n[0], tuple) and n[0]
                and isinstance(n[0][0], str) and n[0][0] in TYPE_TAGS):
            return (subst_type(n[0], m), n[1], n[2])
        return n
    if not isinstance(n, dict):
        return n
    out = {}
    for k, v in n.items():
        if isinstance(v, tuple) and v and v[0] in TYPE_TAGS:
            out[k] = subst_type(v, m)
        else:
            out[k] = subst_node(v, m)
    return out


class Compiler:
    def __init__(self, items, fname):
        self.items, self.fname = items, fname
        self.sk, self.fn, self.main = {}, {}, []
        self.globals = {}        # name -> Global node: file-scope variables
        self.fn_over = {}       # name -> every overload, in source order
        self.tr = {}            # trait name -> declaration
        self.ch = {}            # choice name -> declaration
        self.emitted = []       # functions actually generated (incl. instances)
        self.queue = []         # generic instantiations waiting to be emitted
        self.lits, self.litmap = [], {}
        self.buf, self.temps, self.tmpn = [], [], 0
        self.moved = {}          # var name -> line it was handed to a container
        self.borrowed = set()    # names bound to a value owned elsewhere
        self.params = set()
        self.owned_arrays = set()
        self.ind, self.loops, self.ret, self.ctx = 1, 0, None, None
        self.loop_kinds = []
        self.for_labels = []
        self.iter_names = []
        self.scopes = []        # stack of deferred blocks, innermost last
        self.debug = bool(DEBUG_LINES)   # emit #line markers
        self._lastline = None
        self.loop_depths = []   # scope-stack depth at each enclosing loop
        self.loop_temps = []    # (depth, cname, ctype) of owned forall iterators
        self.ensures = []       # postconditions of the procedure being compiled
        self.release = False    # --release compiles contracts out
        self.result_slot = None # (type, c-name) of the value being returned
        self.curfile = fname    # file of the item being compiled
        self._copy_ok = {}      # skeleton name -> can be deep-copied
        self.jobs = []          # horseback trampolines, emitted at file scope
        self.jobn = 0

    # ---- infrastructure
    def emit(self, line):
        self.buf.append('    ' * self.ind + line)

    def mark(self, node):
        """A #line marker before a statement, so the C compiler's idea of the
        line matches the .fz source. Only with --debug: without it the markers
        are noise in a file people are meant to read."""
        if not self.debug or not isinstance(node, dict):
            return
        ln = node.get('line')
        if not ln or ln == self._lastline:
            return
        self._lastline = ln
        # the path as the user wrote it, so a debugger run from the same
        # directory finds the .fz without a -d substitution
        self.buf.append('#line %d "%s"' % (ln, self.curfile.replace('\\', '\\\\').replace('"', '\\"')))

    def srcname(self):
        return os.path.basename(self.curfile)

    def newtmp(self, p='t'):
        self.tmpn += 1
        return '__%s%d' % (p, self.tmpn)

    def add_temp(self, name, t):
        self.temps.append((name, t))
        return name

    # ---- diagnostics: every "no such name" can name the right one instead
    def names_in_scope(self, env):
        """every name that would resolve at this point, innermost first"""
        out, e = [], env
        while e is not None:
            out.extend(e.vars.keys())
            e = e.parent
        out.extend(self.fn.keys())
        out.extend(self.sk.keys())
        out.extend(self.ch.keys())
        out.extend(self.tr.keys())
        out.extend(STDLIB.keys())
        out.extend(BBUILTINS.keys())
        return out

    def no_name(self, name, line, env, declaring=False, col=0):
        """`there exists no 'x' here`, plus the nearest name that does exist"""
        e = FzError("there exists no '%s' here" % name, line, col,
                    label='not found in this scope', width=len(name))
        near = did_you_mean(name, self.names_in_scope(env))
        if near:
            e.advise(near)
        if declaring:
            e.advise('to create it here, write `exists <type> %s = ...;`' % name)
            e.with_notes('a variable only exists from the line that declares it '
                         'onward, and only inside the block that declares it')
        else:
            e.advise('a name is visible from the line that declares it onward, '
                     'and only inside the block that declares it')
        return e

    def trait_gap(self, skname, trname):
        """every reason `skname` does not satisfy `trname`, in words; [] if none"""
        s, t = self.sk.get(skname), self.tr.get(trname)
        if not s or not t:
            return []
        out, have = [], {m['name']: m for m in s['methods']}
        for want in t['methods']:
            got = have.get(want['name'])
            if got is None:
                out.append('`%s` has no procedure `%s`' % (skname, want['name']))
                continue
            if got.get('vis') == 'hermetic':
                out.append('`%s.%s` is hermetic' % (skname, want['name']))
                continue
            gp = [tname(x[0]) for x in got['params']]
            wp = [tname(x[0]) for x in want['params']]
            if gp != wp:
                out.append('`%s.%s` takes (%s), the trait wants (%s)'
                           % (skname, want['name'], ', '.join(gp), ', '.join(wp)))
            elif tname(got['ret']) != tname(want['ret']):
                out.append('`%s.%s` returns %s, the trait wants %s'
                           % (skname, want['name'], tname(got['ret']),
                              tname(want['ret'])))
        return out

    def sig_of(self, f):
        """the shape a call has to match: `add(int a, string b): int`"""
        ps = ', '.join('%s %s' % (tname(x[0]), x[1]) for x in f.get('params', []))
        return '%s(%s): %s' % (f.get('name', '?'), ps,
                               tname(f.get('ret', ('void',))))

    def escape(self, name):
        self.temps = [(n, t) for (n, t) in self.temps if n != name]

    def flush(self):
        for n, t in reversed(self.temps):
            self.emit(free_stmt(n, t))
        self.temps = []

    def lit(self, s):
        if s in self.litmap: return self.litmap[s]
        name = 'fz_L%d' % len(self.lits)
        self.lits.append((s, name))
        wrapped = '(&%s)' % name
        self.litmap[s] = wrapped
        return wrapped

    def materialize(self, c, t):
        if re.fullmatch(r'[A-Za-z_][A-Za-z0-9_]*', c): return c
        tmp = self.newtmp('o')
        self.emit('%s %s = %s;' % (ctype(t), tmp, c))
        return tmp

    def copy_of(self, c, t, skel=False):
        """an expression that makes an independent copy of an owned value.

        `skel` allows a deep skeleton copy. Only a return turns a borrow into
        an owned value, so only a return passes it: a container still moves a
        skeleton rather than duplicating a whole object graph behind your back.
        """
        if t == ('string',):
            return 'fz_str_copy(%s)' % c
        if t[0] == 'array':
            ek = t[1]
            kind = {'string': 'str', 'int': 'int', 'int64': 'i64', 'float': 'float', 'bool': 'bool',
                    'uint': 'u32', 'uint64': 'u64', 'uint128': 'u128'}.get(ek[0])
            if kind:
                return 'fz_%sarr_copy(%s)' % (kind, c)
            if skel and ek[0] == 'class' and self.copyable(ek[1]):
                return 'fz_ptrarr_copy_%s(%s)' % (ek[1], c)
        if skel and t[0] == 'class' and self.copyable(t[1]):
            return '%s_copy(%s)' % (t[1], c)
        return None

    def share_of(self, c, t):
        """Hand a second owner the SAME array buffer (refcount bump) instead
        of duplicating it. Only for the primitive/string array kinds we gave
        copy-on-write to; anything else returns None so the caller deep-copies."""
        if t[0] == 'array':
            k = arr_kind(t)
            if k in COW_KINDS:
                return 'fz_%sarr_share(%s)' % (k, c)
        return None

    def bytes_mut(self, obj, ot, oc):
        """receiver for an in-place write into a bytes: copy-on-write first
        when the storage is one we own outright (a local or a field)."""
        if obj is not None and (obj.get('t') == 'Field' or
                                (obj.get('t') == 'Var' and oc in self.owned_arrays)):
            self.emit('%s = fz_bytes_cow(%s);' % (oc, oc))
            return oc
        return self.materialize(oc, ot)

    def prep_mut(self, obj, ot, oc):
        """Receiver expression for an in-place array mutation. When the
        receiver is a variable or a field - storage we can write back to - and
        it is a refcounted array, emit copy-on-write first so a buffer shared
        with a horseback job (or another alias) is cloned only at the moment
        of the write. Fresh temporaries are uniquely owned and need no COW."""
        k = arr_kind(ot) if ot[0] == 'array' else None
        if k in COW_KINDS:
            # Only storage we truly own is safe to copy-on-write. A borrowed
            # param, a match/forall binding or a bare element aliases someone
            # else's buffer without a counted ref, so `cow` must NOT decrement
            # it - those mutate in place (reference semantics). A local array
            # we declared, or a field our struct owns, is a real refcounted
            # owner: sharing it with a horseback job and then mutating it here
            # clones, leaving the job its own copy.
            owned = obj is not None and (
                (obj.get('t') == 'Var' and oc in self.owned_arrays) or
                obj.get('t') == 'Field')
            if owned:
                self.emit('%s = fz_%sarr_cow(%s);' % (oc, k, oc))
                return oc
        return self.materialize(oc, ot)

    # ---- deep copy of skeletons -------------------------------------------
    # A parameter is borrowed and a field is owned, so handing one to the other
    # needs a real copy. Strings and primitive arrays already had one; a
    # skeleton did not, which is why `my.hand = ite` stored a pointer the caller
    # still owned and `return my.hand` handed out the field itself. Both then
    # freed memory somebody else was still using.
    def copyable(self, name, _seen=None):
        """true when a skeleton's field graph is finite (no cycles, all copyable)"""
        if name in self._copy_ok:
            return self._copy_ok[name]
        seen = set() if _seen is None else _seen
        if name in seen:
            return False
        seen.add(name)
        s = self.sk.get(name)
        if s is None:
            return False
        ok = True
        for f in s['fields']:
            t = f['type']
            if t == ('string',) or t[0] in ('int', 'bool', 'float'):
                continue
            if t[0] == 'array':
                ek = t[1]
                if ek[0] in ('int', 'bool', 'float', 'string'):
                    continue
                if ek[0] == 'class' and self.copyable(ek[1], seen):
                    continue
                ok = False
                break
            if t[0] == 'class':
                if self.copyable(t[1], seen):
                    continue
                ok = False
                break
            ok = False
            break
        seen.discard(name)
        self._copy_ok[name] = ok
        return ok

    def skel_copy_def(self, s):
        n = s['name']
        out = ['static %s *%s_copy(%s *my) {' % (n, n, n),
               '    if (!my) return NULL;',
               '    %s *cp = (%s *)fz_alloc(sizeof(%s), "%s");' % (n, n, n, n)]
        for f in s['fields']:
            t, fn = f['type'], f['name']
            src = 'my->f_%s' % fn
            if t == ('string',):
                out.append('    cp->f_%s = fz_str_copy(%s);' % (fn, src))
            elif t[0] in ('int', 'int64', 'bool', 'float',
                          'uint', 'uint64', 'uint128'):
                out.append('    cp->f_%s = %s;' % (fn, src))
            elif t[0] == 'array':
                ek = t[1]
                kind = {'string': 'str', 'int': 'int', 'int64': 'i64', 'float': 'float', 'bool': 'bool',
                        'uint': 'u32', 'uint64': 'u64', 'uint128': 'u128'}.get(ek[0])
                if kind:
                    out.append('    cp->f_%s = fz_%sarr_copy(%s);' % (fn, kind, src))
                else:
                    out.append('    cp->f_%s = fz_ptrarr_copy_%s(%s);' % (fn, ek[1], src))
            elif t[0] == 'class':
                out.append('    cp->f_%s = %s_copy(%s);' % (fn, t[1], src))
        out.append('    return cp;')
        out.append('}')
        return out

    def elem_into(self, node, et, where, ln, env):
        """hand one value to a container: copy it if we can, otherwise move it.

        An array keeps the pointer it is handed, so a string[] would end up
        owning the very string you still have a variable for - freeing both then
        crashes. Copying keeps both alive. A skeleton has no cheap copy, so the
        value is moved instead and a later free() of the variable is a compile
        error rather than a double free at run time.
        """
        c, ct, tmp = self.expr(node, env)
        self.need(c, node)
        if not assignable(et, ct):
            raise FzError('%s needs a %s here, not a %s' % (where, tname(et), tname(ct)), ln)
        c = widen(c, ct, et)
        if self.is_elem(node) and tmp is None:
            return self.unborrow(c, et, node, ln, where), ct
        borrowed = self.is_var(node)
        dup = self.copy_of(c, et) if (is_owned(et) and borrowed) else None
        if dup is not None:
            return dup, ct          # the temp, if any, is freed at end of statement
        if tmp:
            self.escape(tmp)        # the container keeps the pointer
        if borrowed:
            self.mark_moved(node, ln, 'an array')
        return c, ct

    @staticmethod
    def bind_task_result(t, vt):
        """Fill in an unbound task result type from a concrete value.

        `exists task[] tasks = []` declares a task whose result is void, and
        only a later `tasks.push(horseback f(x))` says what it really returns.
        `task[][]` needs the same refinement one level down: pushing a refined
        `task[]` into a `task[][]` must bind the outer element too, or the
        inner `forall` hands back a void task and `wait` has nothing to give.
        Returns the refined type, or None if nothing was learned."""
        if not (isinstance(t, tuple) and isinstance(vt, tuple)):
            return None
        if len(t) < 2 or len(vt) < 2 or t[0] != vt[0]:
            return None
        if t[0] == 'task':
            if t[1] == ('void',) and vt[1] != ('void',):
                return ('task', vt[1]) + tuple(vt[2:])
            if (len(t) < 3 or t[2] != 'FzTaskH') and len(vt) > 2 \
                    and vt[2] == 'FzTaskH':
                # a void task still arrives as a handle the array owns; learn
                # that much, or `wait(tasks[i])` cannot tell it is one
                return ('task', t[1], 'FzTaskH')
            return None
        if t[0] == 'array':
            r = Compiler.bind_task_result(t[1], vt[1])
            return ('array', r) if r is not None else None
        return None

    def refine_task_array(self, env, arrnode, vt):
        """When a task[] was declared with the unbound result type (`task[]`,
        result void) and a concrete task is pushed into it, bind the array's
        element result type to that task's. The C representation is identical
        (a FzPtrArr of FzTaskH), so this is a pure typing refinement that lets a
        later `forall t in tasks { wait(t) }` know what wait returns."""
        if not (isinstance(arrnode, dict) and arrnode.get('t') == 'Var'):
            return
        if not (isinstance(vt, tuple) and vt[0] in ('task', 'array')):
            return
        holder = env
        while holder is not None and arrnode['name'] not in holder.vars:
            holder = holder.parent
        if holder is None:
            return
        t, cn = holder.vars[arrnode['name']]
        if t[0] != 'array':
            return
        r = self.bind_task_result(t[1], vt)
        if r is not None:
            holder.vars[arrnode['name']] = (('array', r), cn)

    @staticmethod
    def is_var(e):
        return isinstance(e, dict) and e.get('t') == 'Var'

    @staticmethod
    def is_elem(e):
        """an array element or a field: its container owns it, and it cannot be
        moved out from under that container the way a local can."""
        return isinstance(e, dict) and e.get('t') in ('Index', 'Field')

    def unborrow(self, c, t, src, ln, where):
        """make `c` safe to give to a new owner.

        A local is copied when a cheap copy exists, otherwise moved (a later
        free() of it is then a compile error). An element or a field is still
        owned by its container, so it is always copied - aliasing it means two
        owners free the same memory, which is a double free at run time.
        """
        if not is_owned(t):
            return c
        if self.is_elem(src):
            dup = self.copy_of(c, t, skel=True)
            if dup is None:
                raise FzError('%s cannot take a %s out of a container: it has no copy'
                              % (where, tname(t)), ln)
            return dup
        if self.is_var(src):
            dup = self.copy_of(c, t)
            if dup is not None:
                return dup
            self.mark_moved(src, ln, where)
        return c

    def mark_moved(self, e, line, into='something else'):
        """remember that a local no longer owns its value (handed to a container)"""
        if isinstance(e, dict) and e.get('t') == 'Var':
            self.moved.setdefault(e['name'], (line, into))

    def moved_check(self, e, line, what='free'):
        if isinstance(e, dict) and e.get('t') == 'Var' and e['name'] in self.moved:
            ln, into = self.moved[e['name']]
            raise FzError(
                "'%s' was handed to %s on line %d, so it no longer owns its value - "
                "do not %s it (the container frees it now)" % (e['name'], into, ln, what), line)


    # ---- blacksmith: the GPU ------------------------------------------------
    def ksrc_names(self):
        out, seen = [], set()
        for kn, pn, pt, kinds in self.ksrcs:
            if kn not in seen:
                seen.add(kn); out.append(kn)
        return out

    def ksrc_defs(self):
        """Emit one C string per kernel, after every procedure body is known.

        This runs at the very end of codegen on purpose: a procedure may forge
        another procedure declared further down the file, so the bodies are not
        all in hand until the queue is empty."""
        out, done = [], set()
        for kn, pn, pt, kinds in self.ksrcs:
            if kn in done:
                continue
            done.add(kn)
            out.append('static const char *fz_ksrc_%s = %s;'
                       % (kn, cstr(self.kernel_source(
                           kn, self.fn[pn]['cname'][3:], pt, kinds))))
        return out

    def dev_gather(self, lines, n, pn, gnames):
        """Rewrite one procedure's device C so gather arrays become plain
        __global const pointers.

        The host build spells an array parameter `FzFloatArr * v_tris` and every
        read `v_tris->d[fz_check_index(i, v_tris->len, "f", 3)]`.  On the GPU
        the parameter IS the buffer, so both collapse: the decl becomes
        `__global const float * v_tris` and the read becomes `v_tris[i]`.  The
        length is only in scope inside the kernel's own procedure, where the
        runtime supplies it as fz_gN_len.
        """
        if not gnames:
            return lines
        out = []
        for ln2 in lines:
            for name, gidx in gnames:
                if name + '->d[' in ln2 or name + '->len' in ln2:
                    if n != pn and name + '->len' in ln2:
                        raise FzError(
                            "'%s' asks for the length of '%s' on the GPU, and only "
                            "the kernel itself is told it" % (n, name[2:]),
                            self.fn[n]['line'],
                            help='pass the count as an int parameter, or do the '
                                 'looping in the procedure you forge')
                    ln2 = self._dev_unwrap(ln2, name)
                    if name + '->len' in ln2:
                        ln2 = ln2.replace(name + '->len', 'fz_g%d_len' % gidx)
                    ln2 = ln2.replace(name + '->d[', name + '[')
                for arr, t in (('FzFloatArr', 'float'), ('FzIntArr', 'int'),
                               ('FzI64Arr', 'long long')):
                    decl = '%s * %s' % (arr, name)
                    if decl in ln2:
                        ln2 = ln2.replace(decl, '__global const %s * %s' % (t, name))
            out.append(ln2)
        return out

    @staticmethod
    def _dev_unwrap(line, name):
        """`name->d[fz_check_index(IDX, name->len, "file", 3)]` -> `name[IDX]`"""
        key = name + '->d[fz_check_index('
        out, i = [], 0
        while True:
            j = line.find(key, i)
            if j < 0:
                out.append(line[i:])
                break
            out.append(line[i:j])
            k = j + len(key)
            depth, first_end = 1, -1
            while k < len(line):
                ch = line[k]
                if ch == '(':
                    depth += 1
                elif ch == ')':
                    depth -= 1
                    if depth == 0:
                        break
                elif ch == ',' and depth == 1 and first_end < 0:
                    first_end = k
                k += 1
            idx = line[j + len(key):first_end if first_end > 0 else k].strip()
            out.append('%s[%s]' % (name, idx))
            i = k + 1
            if i < len(line) and line[i] == ']':
                i += 1
        return ''.join(out)

    def kernel_source(self, kn, pn, pt, kinds):
        """The OpenCL C for one kernel: the procedure you wrote, verbatim, plus
        a __kernel that runs it once per element.

        kinds is one entry per parameter of the procedure:
          ('m',)          a metal - the kernel hands over one element of it
          ('g', 'float')  a gather metal - the whole array, read by index
          ('s', 'float')  a scalar argument, passed as a kernel argument
          ('i',)          the element index fz_i - the procedure's own position
        """
        if pn not in self.proc_src:
            raise FzError("'%s' cannot be sent to the GPU - it is generic, so "
                          "there is no single C body to compile" % pn,
                          self.fn[pn]['line'])
        order, seen, shims = [], set(), []

        def walk(n):
            if n in seen:
                return
            seen.add(n)
            bodytxt = '\n'.join(self.proc_src[n][1:-1])
            if 'fz_L' in bodytxt:
                raise FzError("'%s' uses a string, and the GPU has no strings - "
                              "a kernel is arithmetic on int, int64 and float"
                              % n, self.fn[n]['line'])
            for m in re.finditer(r'\b(fz_[A-Za-z0-9_]+)\s*\(', bodytxt):
                full = m.group(1)
                callee = full[3:]
                if callee in self.proc_src:
                    walk(callee)
                elif full == 'fz_check_index':
                    pass    # the bounds check is host bookkeeping; a gather
                            # parameter's read is rewritten to a bare subscript
                elif full in FZ_DEVICE_SHIMS:
                    if full not in shims:
                        shims.append(full)
                elif full in ('fz_i64div', 'fz_i64mod'):
                    raise FzError("'%s' divides 64-bit integers, and the GPU "
                                  "cannot do that - Intel's driver miscompiles "
                                  "64-bit divide instead of refusing it" % n,
                                  self.fn[n]['line'],
                                  help='use `int` in the kernel, or divide on the '
                                       'host and forge the result',
                                  notes=['multiplication, addition and comparison '
                                         'of int64 on the device are fine'])
                else:
                    raise FzError("'%s' calls '%s', which is a builtin the GPU "
                                  "cannot run - a kernel may use arithmetic and "
                                  "procedures you wrote yourself" % (n, callee),
                                  self.fn[n]['line'],
                                  help='`proc square(int x) -> int { return x * x; }`')
            order.append(n)

        walk(pn)
        elemc = {'int': 'int', 'int64': 'long long', 'float': 'float'}[pt[0]]

        # A gather parameter is a whole array handed to the kernel rather than
        # one element of it.  On the host it is an Fz<Kind>Arr *; on the device
        # it becomes a plain __global const pointer, and every checked index
        # into it drops to a bare subscript.  The length arrives as fz_gN_len.
        gnames = []
        gi = 0
        for idx, k in enumerate(kinds):
            if k[0] == 'g':
                gnames.append(('v_' + self.fn[pn]['params'][idx][1], gi))
                gi += 1

        o = []
        for sh in shims:
            o.append(FZ_DEVICE_SHIMS[sh])
        for n in order:
            lines = list(self.proc_src[n])
            if lines[0].startswith('static '):
                lines[0] = lines[0][7:]
            # the host spells fz's float as C double; the device has no fp64,
            # and every literal the host wrote as 3.5 is a double in OpenCL C.
            # This is not conditional on the return type: an int kernel that
            # does any float arithmetic at all needs it just as much.
            lines = [FZ_FLOAT_LIT.sub(r'\1f', re.sub(r'\bdouble\b', 'float', ln2))
                     for ln2 in lines]
            lines = self.dev_gather(lines, n, pn, gnames)
            o.extend(lines)
            o.append('')
        sigs, calls, mi, si = [], [], 0, 0
        for k in kinds:
            if k[0] == 'm':
                sigs.append('__global const %s *fz_a%d' % (elemc, mi))
                calls.append('fz_a%d[fz_i]' % mi)
                mi += 1
            elif k[0] == 'g':
                gt = {'int': 'int', 'int64': 'long long', 'float': 'float'}[k[1]]
                sigs.append('__global const %s *fz_g%d' % (gt, mi))
                sigs.append('int fz_g%d_len' % mi)
                calls.append('fz_g%d' % mi)
                mi += 1
            elif k[0] == 's':
                sc = {'int': 'int', 'int64': 'long long', 'float': 'float'}[k[1]]
                sigs.append('%s fz_s%d' % (sc, si))
                calls.append('fz_s%d' % si)
                si += 1
            else:
                calls.append('fz_i')
        sig = ', '.join(sigs)
        call = ', '.join(calls)
        o.append('__kernel void %s(%s, __global %s *fz_o, int fz_n) {'
                 % (kn, sig, elemc))
        o.append('    int fz_i = (int)get_global_id(0);')
        o.append('    if (fz_i >= fz_n) return;')
        o.append('    fz_o[fz_i] = %s(%s);'
                 % (self.fn[pn].get('cname', 'fz_' + pn), call))
        o.append('}')
        return '\n'.join(o)

    def metal_call(self, nm, node, env, want):
        ln, args = node['line'], node['args']

        if nm == 'metal_device':
            if args:
                raise FzError('metal_device() takes no arguments', ln)
            return self.hold('fz_metal_device_str()', ('string',))

        if nm == 'metal_alloc':
            if len(args) != 2:
                raise FzError('metal_alloc takes a count and an element kind',
                              ln, help='`metal_alloc(960 * 540, "int")`')
            c, t, _ = self.expr(args[0], env)
            self.need(c, args[0])
            if t != ('int',):
                raise FzError('metal_alloc wants an int count, not %s' % tname(t), ln)
            if args[1].get('t') != 'Str':
                raise FzError('metal_alloc wants "int", "int64" or "float" as its '
                              'element kind', ln)
            kind = args[1]['v']
            if kind not in ('int', 'int64', 'float'):
                raise FzError('metal_alloc wants "int", "int64" or "float", not '
                              '"%s"' % kind, ln)
            tv = self.newtmp('metal')
            self.emit('FzMetal *%s = fz_metal_alloc(%s, %s);'
                      % (tv, c, {'int': 'FZ_MT_INT', 'int64': 'FZ_MT_I64',
                                 'float': 'FZ_MT_FLOAT'}[kind]))
            self.add_temp(tv, ('metal',))
            return (tv, ('metal',), tv)

        if nm == 'metal_blit':
            if len(args) != 3:
                raise FzError('metal_blit takes a metal, a width and a height', ln,
                              help='`metal_blit(fb, 960, 540)`')
            m, mt, _ = self.expr(args[0], env)
            self.need(m, args[0])
            if mt != ('metal',):
                raise FzError('metal_blit wants a metal, not %s' % tname(mt), ln)
            w, wt, _ = self.expr(args[1], env)
            self.need(w, args[1])
            h, ht, _ = self.expr(args[2], env)
            self.need(h, args[2])
            if wt != ('int',) or ht != ('int',):
                raise FzError('metal_blit wants int width and height', ln)
            self.emit('fz_gfx_blit_metal(%s, %s, %s);' % (m, w, h))
            return ('', ('void',), None)

        if nm == 'gpu_frame':
            if len(args) != 6:
                raise FzError('gpu_frame takes a framebuffer metal, a float[] '
                              'triangle soup, a triangle count, a width, a height '
                              'and a cam[]', ln,
                              help='`gpu_frame(fb, soup, ntris, 960, 540, cam)`',
                              notes=['the soup is 12 floats a triangle: three '
                                     'vertex positions then an rgb colour',
                                     'cam[] is the 24 floats documented next to '
                                     'fz_gpu_frame in fz_runtime.h'])
            fb, fbt, _ = self.expr(args[0], env)
            self.need(fb, args[0])
            if fbt != ('metal',):
                raise FzError('gpu_frame wants the framebuffer metal first, not %s'
                              % tname(fbt), ln)
            sp, spt, _ = self.expr(args[1], env)
            self.need(sp, args[1])
            if spt != ('array', ('float',)):
                raise FzError('gpu_frame wants a float[] triangle soup, not %s'
                              % tname(spt), ln,
                              help='`exists float[] soup = [];` then push() into it')
            nt, ntt, _ = self.expr(args[2], env)
            self.need(nt, args[2])
            if ntt != ('int',):
                raise FzError('gpu_frame wants an int triangle count, not %s'
                              % tname(ntt), ln)
            w, wt, _ = self.expr(args[3], env)
            self.need(w, args[3])
            h, ht, _ = self.expr(args[4], env)
            self.need(h, args[4])
            if wt != ('int',) or ht != ('int',):
                raise FzError('gpu_frame wants int width and height', ln)
            cm, cmt, _ = self.expr(args[5], env)
            self.need(cm, args[5])
            if cmt != ('array', ('float',)):
                raise FzError('gpu_frame wants a float[] cam of 24 floats, not %s'
                              % tname(cmt), ln)
            self.emit('fz_gpu_frame(%s, %s, %s, %s, %s, %s, "%s", %d);'
                      % (fb, sp, nt, w, h, cm, self.srcname(), node['line']))
            return ('', ('void',), None)

        if nm in ('gpu_shadow', 'gpu_ao', 'gpu_fog'):
            if nm == 'gpu_shadow' and len(args) not in (4, 5):
                raise FzError('gpu_shadow takes on, res, strength, bias and '
                              'optionally soft', ln,
                              help='`gpu_shadow(1, 1024, 0.55, 0.0025, 0)`')
            if nm == 'gpu_ao' and len(args) not in (3, 7):
                raise FzError('gpu_ao takes on, strength, radius and '
                              'optionally curve, r, g, b', ln,
                              help='`gpu_ao(1, 0.30, 1.0, 1.0, 0.0, 0.0, 0.0)`')
            if nm == 'gpu_fog' and len(args) != 6:
                raise FzError('gpu_fog takes on, r, g, b, density and start', ln,
                              help='`gpu_fog(1, 0.62, 0.70, 0.80, 0.02, 8.0)`')
            parts = []
            for a in args:
                c, t, tmp = self.expr(a, env)
                self.need(c, a)
                parts.append('(double)(%s)' % c)
            if nm == 'gpu_shadow':
                soft = parts[4] if len(parts) > 4 else '2.0'
                self.emit('fz_gpu_shadow((int)(%s), (int)(%s), %s, %s, %s);'
                          % (parts[0], parts[1], parts[2], parts[3], soft))
            elif nm == 'gpu_ao':
                extra = (parts[3], parts[4], parts[5], parts[6]) \
                    if len(parts) == 7 else ('1.0', '0.0', '0.0', '0.0')
                self.emit('fz_gpu_ao((int)(%s), %s, %s, %s, %s, %s, %s);'
                          % ((parts[0], parts[1], parts[2]) + extra))
            else:
                self.emit('fz_gpu_fog((int)(%s), %s, %s, %s, %s, %s);'
                          % tuple(parts))
            return ('', ('void',), None)

        if nm == 'gpu_shadow_box':
            if len(args) != 6:
                raise FzError('gpu_shadow_box takes a centre and three sizes: '
                              'x, y, z, w, h, d', ln,
                              help='`gpu_shadow_box(b.x, b.y, b.z, b.w, b.h, b.d)`')
            parts = []
            for a in args:
                c, t, tmp = self.expr(a, env)
                self.need(c, a)
                parts.append('(double)(%s)' % c)
            self.emit('fz_gpu_shadow_box(%s);' % ', '.join(parts))
            return ('', ('void',), None)

        if nm == 'gpu_shadow_box_clear':
            if len(args) != 0:
                raise FzError('gpu_shadow_box_clear takes no arguments', ln)
            self.emit('fz_gpu_shadow_box_clear();')
            return ('', ('void',), None)

        if nm == 'gpu_post':
            if len(args) != 7:
                raise FzError('gpu_post takes a framebuffer metal, w, h, vig, '
                              'contrast, sat and bloom', ln,
                              help='`gpu_post(fb, 960, 540, 0.35, 1.06, 1.03, 0.32)`')
            fb, fbt, _ = self.expr(args[0], env)
            self.need(fb, args[0])
            if fbt != ('metal',):
                raise FzError('gpu_post wants the framebuffer metal first, not %s'
                              % tname(fbt), ln)
            parts = []
            for a in args[1:]:
                c, t, tmp = self.expr(a, env)
                self.need(c, a)
                parts.append('(double)(%s)' % c)
            self.emit('fz_gpu_post(%s, (int)(%s), (int)(%s), %s, %s, %s, %s, "%s", %d);'
                      % (fb, parts[0], parts[1], parts[2], parts[3], parts[4],
                         parts[5], self.srcname(), node['line']))
            return ('', ('void',), None)

        if nm == 'gpu_frame_soup':
            if len(args) != 4:
                raise FzError('gpu_frame_soup takes a framebuffer metal, w, h and '
                              'a cam[]', ln,
                              help='`gpu_frame_soup(fb, 960, 540, cam)`',
                              notes=['the soup is whatever gpu_soup_box() and '
                                     'gpu_soup_mesh() have accumulated since '
                                     'gpu_soup_clear()'])
            fb, fbt, _ = self.expr(args[0], env)
            self.need(fb, args[0])
            if fbt != ('metal',):
                raise FzError('gpu_frame_soup wants the framebuffer metal first, '
                              'not %s' % tname(fbt), ln)
            w, wt, _ = self.expr(args[1], env)
            self.need(w, args[1])
            h, ht, _ = self.expr(args[2], env)
            self.need(h, args[2])
            if wt != ('int',) or ht != ('int',):
                raise FzError('gpu_frame_soup wants int width and height', ln)
            cm, cmt, _ = self.expr(args[3], env)
            self.need(cm, args[3])
            if cmt != ('array', ('float',)):
                raise FzError('gpu_frame_soup wants a float[] cam of 24 floats, '
                              'not %s' % tname(cmt), ln)
            self.emit('fz_gpu_frame_soup(%s, %s, %s, %s, "%s", %d);'
                      % (fb, w, h, cm, self.srcname(), node['line']))
            return ('', ('void',), None)

        if nm == 'gpu_soup_clear':
            if len(args) != 0:
                raise FzError('gpu_soup_clear takes no arguments', ln)
            self.emit('fz_gpu_soup_clear();')
            return ('', ('void',), None)

        if nm == 'gpu_soup_shadow':
            if len(args) != 1:
                raise FzError('gpu_soup_shadow takes one argument: 1 = the '
                              'following pushes are unculled shadow casters',
                              ln, help='`gpu_soup_shadow(1)`')
            c, t, tmp = self.expr(args[0], env)
            self.need(c, args[0])
            self.emit('fz_gpu_soup_shadow((int)(%s));' % c)
            return ('', ('void',), None)

        if nm == 'gpu_available':
            if len(args) != 0:
                raise FzError('gpu_available takes no arguments', ln)
            return self.hold('fz_gpu_available()', ('int',))

        if nm == 'gpu_soup_box_yaw':
            if len(args) != 10:
                raise FzError('gpu_soup_box_yaw takes x, y, z, w, h, d, yaw, r, g, b',
                              ln,
                              help='`gpu_soup_box_yaw(x, y, z, 2.0, 4.0, 2.0, 0.7, 1.0, 0.4, 0.3)`')
            parts = []
            for a in args:
                c, t, tmp = self.expr(a, env)
                self.need(c, a)
                parts.append('(float)(%s)' % c)
            self.emit('fz_gpu_soup_box_yaw(%s);' % ', '.join(parts))
            return ('', ('void',), None)

        if nm == 'gpu_soup_count':
            if len(args) != 0:
                raise FzError('gpu_soup_count takes no arguments', ln)
            return self.hold('fz_gpu_soup_count()', ('int',))

        if nm == 'gpu_soup_cam':
            if len(args) != 1:
                raise FzError('gpu_soup_cam takes one float[] cam of 24 floats', ln,
                              help='`gpu_soup_cam(cam)` - sets the frustum the '
                                   'soup builders cull against')
            c, t, tmp = self.expr(args[0], env)
            self.need(c, args[0])
            if t != ('array', ('float',)):
                raise FzError('gpu_soup_cam wants a float[] cam, not %s'
                              % tname(t), ln)
            self.emit('fz_gpu_soup_cam(%s);' % c)
            return ('', ('void',), None)

        if nm == 'gpu_soup_box':
            if len(args) != 9:
                raise FzError('gpu_soup_box takes x, y, z, w, h, d, r, g, b', ln,
                              help='`gpu_soup_box(x, y, z, 6.0, 5.5, 6.0, 0.2, 0.22, 0.24)`',
                              notes=['x, y, z is the centre; r, g, b are 0..1'])
            parts = []
            for a in args:
                c, t, tmp = self.expr(a, env)
                self.need(c, a)
                parts.append('(float)(%s)' % c)
            self.emit('fz_gpu_soup_box(%s);' % ', '.join(parts))
            return ('', ('void',), None)

        if nm in ('gpu_soup_mesh', 'gpu_soup_mesh_rot'):
            rot = nm == 'gpu_soup_mesh_rot'
            if len(args) != (13 if rot else 11):
                raise FzError('%s takes verts, tris, colors, x, y, z, %s, '
                              'scale, r, g, b'
                              % (nm, 'rx, ry, rz' if rot else 'yaw'), ln,
                              help='`gpu_soup_mesh(m.verts, m.tris, m.colors, x, y, z, yaw, 1.0, 1.0, 1.0, 1.0)`',
                              notes=['colors may be an empty int[] to use the '
                                     'tint alone',
                                     'the mesh is transformed, frustum culled and '
                                     'appended to the C-side soup'])
            vc, vt, _ = self.expr(args[0], env)
            self.need(vc, args[0])
            if vt != ('array', ('float',)):
                raise FzError('gpu_soup_mesh wants the verts float[] first, not %s'
                              % tname(vt), ln)
            tc, tt, _ = self.expr(args[1], env)
            self.need(tc, args[1])
            if tt != ('array', ('int',)):
                raise FzError('gpu_soup_mesh wants the tris int[] second, not %s'
                              % tname(tt), ln)
            cc, ct, _ = self.expr(args[2], env)
            self.need(cc, args[2])
            if ct != ('array', ('int',)):
                raise FzError('gpu_soup_mesh wants the colors int[] third, not %s'
                              % tname(ct), ln)
            parts = []
            for a in args[3:]:
                c, t, tmp = self.expr(a, env)
                self.need(c, a)
                parts.append('(float)(%s)' % c)
            self.emit('%s(%s, %s, %s, %s);'
                      % ('fz_gpu_soup_mesh_ex' if rot else 'fz_gpu_soup_mesh',
                         vc, tc, cc, ', '.join(parts)))
            return ('', ('void',), None)

        if nm == 'metal_of':
            if len(args) != 1:
                raise FzError('metal_of takes exactly one array', ln)
            c, t, tmp = self.expr(args[0], env)
            self.need(c, args[0])
            if not (t[0] == 'array' and t[1] in (('int',), ('int64',), ('float',))):
                raise FzError('metal_of wants an int[], int64[] or float[] to put '
                              'on the GPU - not %s' % tname(t), ln,
                              help='`exists metal m = metal_of(xs);`',
                              notes=['only numbers cross the bus; a string or a '
                                     'skeleton has no shape the GPU understands'])
            fn = {'int': 'fz_metal_of_int', 'int64': 'fz_metal_of_i64',
                  'float': 'fz_metal_of_float'}[t[1][0]]
            return self.hold('%s(%s)' % (fn, c), ('metal',))

        if nm == 'metal_len':
            if len(args) != 1:
                raise FzError('metal_len takes exactly one metal', ln)
            c, t, tmp = self.expr(args[0], env)
            self.need(c, args[0])
            if t != ('metal',):
                raise FzError('metal_len wants a metal, not %s' % tname(t), ln)
            if tmp: self.escape(tmp)
            return ('fz_metal_len(%s)' % c, ('int',), None)

        if nm == 'metal_read_into':
            if len(args) != 2:
                raise FzError('metal_read_into takes a metal and an int[] to '
                              'fill', ln, help='`metal_read_into(m, my_int_array)`',
                              notes=['no allocation - the same readback as '
                                     'thaw_int(), written into an array you '
                                     'already own'])
            mc, mt, _ = self.expr(args[0], env)
            self.need(mc, args[0])
            if mt != ('metal',):
                raise FzError('metal_read_into wants a metal first, not %s'
                              % tname(mt), ln)
            dc, dt, _ = self.expr(args[1], env)
            self.need(dc, args[1])
            if dt != ('array', ('int',)):
                raise FzError('metal_read_into wants an int[] to fill, not %s'
                              % tname(dt), ln)
            self.emit('fz_metal_read_into(%s, %s);' % (mc, dc))
            return ('', ('void',), None)

        if nm == 'thaw' or nm.startswith('thaw_'):
            if len(args) != 1:
                raise FzError('%s takes exactly one metal' % nm, ln)
            c, t, tmp = self.expr(args[0], env)
            self.need(c, args[0])
            if t != ('metal',):
                raise FzError('%s wants a metal, not %s' % (nm, tname(t)), ln)
            if tmp: self.escape(tmp)
            if nm == 'thaw':
                if not (want is not None and want[0] == 'array'
                        and want[1] in (('int',), ('int64',), ('float',))):
                    raise FzError('thaw needs to know what to read the metal back '
                                  'as', ln, help='`exists int[] xs = thaw(m);`',
                                  notes=['the destination decides: int[], int64[] '
                                         'or float[]',
                                         'or name it outright: thaw_int(m), '
                                         'thaw_i64(m), thaw_float(m)'])
                et = want[1]
            else:
                et = {'thaw_int': ('int',), 'thaw_i64': ('int64',),
                      'thaw_float': ('float',)}[nm]
            fn = {'int': 'fz_metal_thaw_int', 'int64': 'fz_metal_thaw_i64',
                  'float': 'fz_metal_thaw_float'}[et[0]]
            return self.hold('%s(%s)' % (fn, c), ('array', et))

        # ---- forge
        if len(args) < 2:
            raise FzError('forge takes a procedure and at least one metal', ln,
                          help='`exists metal r = forge(square, m);`')
        a0 = args[0]
        if a0['t'] != 'Var':
            raise FzError('forge takes the NAME of a procedure you wrote, not a '
                          'value', ln, help='`forge(square, m)`')
        pn = a0['name']
        f = self.fn.get(pn)
        if pn in self.fn_over and len(self.fn_over[pn]) > 1:
            raise FzError("'%s' is overloaded - forge needs one body to compile, "
                          "so pick a procedure with a single arity" % pn, ln,
                          notes=['forge reads the C of the procedure you name'])
        if f is None:
            raise FzError("there is no procedure called '%s' to forge with" % pn, ln,
                          help='a kernel is a procedure you wrote, like '
                               '`proc square(int x) -> int`',
                          notes=['it runs once per element, on the GPU'])
        self.vis_ok(f, 'procedure', ln)
        if self.is_generic(f):
            raise FzError("'%s' is generic - forge needs a concrete procedure" % pn, ln)
        into_c = None
        if nm == 'forge_into':
            if len(args) < 3:
                raise FzError('forge_into takes the kernel, the metal to write '
                              'into, then the arguments', ln,
                              help='`forge_into(shade, fb, 960 * 540, tris, ...)`')
            ic, it, _ = self.expr(args[1], env)
            self.need(ic, args[1])
            if it != ('metal',):
                raise FzError('forge_into wants a metal to write into, not %s'
                              % tname(it), ln)
            into_c = ic
            args = [args[0]] + args[2:]
        na, np = len(args) - 1, len(f['params'])
        pt = f['ret']
        if pt not in (('int',), ('int64',), ('float',)):
            raise FzError("a kernel works one number at a time, so '%s' must return "
                          "int, int64 or float - not %s" % (pn, tname(pt)), ln,
                          help='`proc square(int x) -> int`')
        # forge(proc, n, ...) names the work-item count itself.  It is the only
        # way to run a kernel that has no map metal - a per-pixel renderer, say.
        if na not in (np, np - 1, np + 1):
            raise FzError("'%s' takes %d parameter(s), so forge needs %d argument(s) "
                          "- or %d, leaving the last one to be the element index"
                          % (pn, np, np, np - 1), ln,
                          help='`forge(square, m)` for `proc square(int x) -> int`')
        # The first argument decides whether a count is present: it can only be
        # one when the procedure does not take an int first.
        c0, t0, _ = self.expr(args[1], env)
        self.need(c0, args[1])
        counted = (na == np + 1) or (na == np and t0 == ('int',)
                                     and f['params'][0][0] != ('int',))
        if counted:
            if t0 != ('int',):
                raise FzError("forge takes the element count as an int, not %s"
                              % tname(t0), ln,
                              help='`forge(shade, 960 * 540, tris, ...)`')
            nfixed = c0
            na -= 1
        else:
            nfixed = '0'
        ms, gathers, ss, kinds, kargs = [], [], [], [], []
        for i in range(na):
            if i == 0 and not counted:
                c, t = c0, t0
            else:
                a = args[1 + (1 if counted else 0) + i]
                c, t, tmp = self.expr(a, env)
                self.need(c, a)
            pty = f['params'][i][0]
            if pty[0] == 'array':
                # the whole array, read by index from inside the kernel
                if t != ('metal',):
                    raise FzError("'%s' parameter %d is %s, and a gather parameter "
                                  "wants that whole array on the GPU - hand it a "
                                  "metal" % (pn, i + 1, tname(pty)), ln,
                                  help='`forge(shade, metal_of(tris), ...)`')
                if pty[1] not in (('int',), ('int64',), ('float',)):
                    raise FzError("a gather parameter has to be int[], int64[] or "
                                  "float[] - '%s' parameter %d is %s"
                                  % (pn, i + 1, tname(pty)), ln)
                kinds.append(('g', pty[1][0]))
                gathers.append(c)
                kargs.append('{ 1, %s, 0.0, 0 }' % c)
            elif t == ('metal',):
                if pty != pt:
                    raise FzError("'%s' parameter %d is %s, but forge was handed a "
                                  "metal, which only fits %s"
                                  % (pn, i + 1, tname(pty), tname(pt)), ln,
                                  notes=['a metal parameter is one the GPU runs over, '
                                         'element by element'])
                kinds.append(('m',))
                ms.append(c)
                kargs.append('{ 0, %s, 0.0, 0 }' % c)
            elif t in (('int',), ('int64',), ('float',)):
                if pty != t:
                    raise FzError("'%s' parameter %d is %s, but forge was handed %s"
                                  % (pn, i + 1, tname(pty), tname(t)), ln,
                                  notes=['a number argument is passed to the kernel '
                                         'as a scalar, the same for every element'])
                kinds.append(('s', t[0]))
                ss.append((c, t[0]))
                kargs.append('{ %d, 0, %s, %s }'
                             % ({'int': 2, 'int64': 3, 'float': 4}[t[0]],
                                '(double)(%s)' % c if t[0] == 'float' else '0.0',
                                '0' if t[0] == 'float' else '(long long)(%s)' % c))
            else:
                raise FzError('forge takes metals and numbers, not %s' % tname(t), ln,
                              help='put the array on the GPU first: `metal_of(xs)`')
        if not ms and not counted:
            raise FzError("forge needs at least one metal to run over - '%s' was "
                          "given only numbers" % pn, ln,
                          help='to run over a count of your own, pass it first: '
                               '`forge(%s, n, ...)`' % pn)
        if na == np - 1:
            if f['params'][na][0] != ('int',):
                raise FzError("'%s' leaves parameter %d for the element index, so it "
                              "has to be an int - it is %s"
                              % (pn, np, tname(f['params'][na][0])), ln,
                              help='`proc blur(int x, int i) -> int`')
            kinds.append(('i',))
        kn = 'fz_k_%s_%s_%s' % (cname(pn), pt[0], ''.join(
            'm' if k[0] == 'm' else 'x' if k[0] == 'i'
            else 'g' + {'int': 'i', 'int64': 'q', 'float': 'f'}[k[1]] if k[0] == 'g'
            else {'int': 'si', 'int64': 'sq', 'float': 'sf'}[k[1]] for k in kinds))
        self.ksrcs.append((kn, pn, pt, tuple(kinds)))
        tv = self.newtmp('metal')
        if kargs:
            self.emit('FzKArg %s_a[%d] = { %s };'
                      % (tv, len(kargs), ', '.join(kargs)))
        call = ('fz_metal_forge_x(%s, fz_ksrc_%s, %s, %s, %d, %s, %s, %s, %d)'
                % (cstr(kn), kn,
                   {'int': 'FZ_MT_INT', 'int64': 'FZ_MT_I64',
                    'float': 'FZ_MT_FLOAT'}[pt[0]],
                   nfixed, len(kargs), tv + '_a' if kargs else '0',
                   into_c if into_c else '0',
                   cstr(self.srcname()), ln))
        if into_c:
            # forge_into hands the same metal back.  It must not become a
            # temp: a temp is freed at the end of the scope, and freeing the
            # caller's own framebuffer is not what writing to it means.
            self.emit('(void)%s;' % call)
            return (into_c, ('metal',), None)
        self.emit('FzMetal *%s = %s;' % (tv, call))
        self.add_temp(tv, ('metal',))
        return (tv, ('metal',), tv)

    def build_job(self, call, node, env, detached, launch=True, how='horseback'):
        """C for one horseback call.

        The task struct holds the copied arguments, a mutex, a condition and
        the result slot; it IS the job, so the pool hands the same pointer to
        the worker that the waiter later waits on. detached=True is the plain
        `horseback f(x);` form: nobody will ever wait, so the worker frees the
        task and any result itself.

        launch=False builds the job and fills in its arguments but never queues
        it: the handle is a task that exists and has not started. send_off(t)
        starts it; wait(t) starts it and blocks. `task f(x)` and a plain call on
        the right of `exists task` both compile with launch=False, so nothing
        runs until you say so.
        """
        src, ln = self.srcname(), node['line']
        nm = call['name']
        if nm not in self.fn_over:
            raise FzError("%s can only %s a procedure you wrote, and there "
                          "is no procedure called '%s' - wrap it in one"
                          % (how, 'send' if how == 'horseback' else 'build', nm),
                          node['line'])
        f = self.pick_overload(nm, len(call['args']), ln,
                               call.get('col', 0), len(nm))
        self.vis_ok(f, 'procedure', node['line'])
        fields, fills, frees, argv, mapping = [], [], [], [], {}
        for i, (a, (pt, pn, _)) in enumerate(zip(call['args'], f['params'])):
            c, t, tmp = self.expr(a, env)
            self.need(c, a)
            if self.is_trait(pt):
                # a trait parameter carries the concrete type across the
                # boundary, so that is the type the task stores and frees
                self.assignable_ctx(pt, t, node['line'], node.get('col', 0))
                mapping[pt[1]] = t[1]
                efft = t
            else:
                if not self.assignable_ctx(pt, t, node['line'], node.get('col', 0)):
                    raise FzError("parameter '%s' of '%s' is %s, not %s"
                                  % (pn, nm, tname(pt), tname(t)), node['line'])
                c = widen(c, t, pt)
                efft = pt
            if is_owned(efft):
                if tmp is not None and tmp == c:
                    self.escape(tmp)        # a fresh temporary is moved, not copied
                else:
                    dup = self.share_of(c, efft)
                    if dup is None:
                        dup = self.copy_of(c, efft, skel=True)
                    if dup is None:
                        raise FzError("horseback cannot copy a %s into a job - "
                                      "give it a value it can duplicate"
                                      % tname(efft), node['line'])
                    c = dup
                frees.append('    ' + free_stmt('t->a%d' % i, efft))
            fields.append('    %s a%d;' % (ctype(efft), i))
            fills.append((i, c))
            argv.append('t->a%d' % i)
        if mapping:
            f = self.instance_of(f, mapping, node['line'])

        self.jobn += 1
        jn = 'fz_task%d' % self.jobn
        rt = f['ret']
        callc = '%s(%s)' % (f.get('cname', 'fz_' + nm), ', '.join(argv))

        jb = ['typedef struct {',
              '    int detached;',
              '    int launched;',
              '    int done;']
        jb.extend(fields)
        if rt != ('void',):
            jb.append('    %s r;' % ctype(rt))
        jb.append('} %s;' % jn)
        jb.append('static void %s_run(void *p);' % jn)
        jb.append('static void %s_drop(%s *t) {' % (jn, jn))
        if frees:
            # A task dropped before it ever ran still owns the arguments copied
            # into it - the worker would have freed them after the call. Free
            # them here, once, and only if the job never started.
            jb.append('    if (!t->launched) {')
            jb.extend('    ' + f for f in frees)
            jb.append('    }')
        jb.append('    fz_task_free(t);')
        jb.append('}')
        jb.append('static void %s_send(%s *t, const char *f, int ln) {' % (jn, jn))
        jb.append('    if (t->launched) fz_panic("task was already sent off", f, ln);')
        jb.append('    t->launched = 1;')
        jb.append('    fz_pool_submit(%s_run, t);' % jn)
        jb.append('}')
        jb.append('static int %s_done(%s *t) {' % (jn, jn))
        jb.append('    if (!t->launched) return 0;')
        jb.append('    return fz_task_flag(&t->done);')
        jb.append('}')
        jb.append('static void %s_reap(void *p) {' % jn)
        jb.append('    %s *t = (%s *)p;' % (jn, jn))
        if rt != ('void',) and is_owned(rt):
            jb.append('    if (t->done) ' + free_stmt('t->r', rt))
        jb.append('    %s_drop(t);' % jn)
        jb.append('}')
        jb.append('static void %s_run(void *p) {' % jn)
        jb.append('    %s *t = (%s *)p;' % (jn, jn))
        if rt == ('void',):
            jb.append('    %s;' % callc)
        else:
            jb.append('    %s r = %s;' % (ctype(rt), callc))
        jb.extend(frees)
        jb.append('    if (t->detached) {')
        if rt != ('void',) and is_owned(rt):
            jb.append('        ' + free_stmt('r', rt))
        jb.append('        %s_drop(t);' % jn)
        jb.append('        return;')
        jb.append('    }')
        if rt != ('void',):
            jb.append('    t->r = r;')
        jb.append('    fz_task_finish(&t->done);')
        jb.append('}')
        jb.append('static %s %s_wait(%s *t, const char *f, int ln) {'
                  % (ctype(rt), jn, jn))
        # waiting means "I want the result", so an unsent task starts here
        jb.append('    if (!t->launched) %s_send(t, f, ln);' % jn)
        jb.append('    fz_task_wait_flag(&t->done);')
        if rt == ('void',):
            jb.append('    %s_drop(t);' % jn)
        else:
            jb.append('    %s r = t->r;' % ctype(rt))
            jb.append('    %s_drop(t);' % jn)
            jb.append('    return r;')
        jb.append('}')
        # uniform wrappers so this task can live in a task[] array: gwait boxes
        # the result (NULL for void), gdrop blocks and discards it. Both free the
        # underlying task, so a waited or dropped handle is never double-freed.
        jb.append('static void *%s_gwait(void *p) {' % jn)
        if rt == ('void',):
            jb.append('    %s_wait((%s *)p, %s, %d);' % (jn, jn, cstr(src), ln))
            jb.append('    return NULL;')
        else:
            jb.append('    %s *t = (%s *)p;' % (jn, jn))
            jb.append('    %s r = %s_wait(t, %s, %d);' % (ctype(rt), jn, cstr(src), ln))
            jb.append('    %s *box = (%s *)malloc(sizeof(%s));' % (ctype(rt), ctype(rt), ctype(rt)))
            jb.append('    *box = r;')
            jb.append('    return (void *)box;')
        jb.append('}')
        jb.append('static void %s_gdrop(void *p) {' % jn)
        jb.append('    %s *t = (%s *)p;' % (jn, jn))
        # dropping a task that never ran must not run it: discard, do not wait
        jb.append('    if (!t->launched) { %s_drop(t); return; }' % jn)
        if rt == ('void',):
            jb.append('    %s_wait(t, %s, %d);' % (jn, cstr(src), ln))
        else:
            jb.append('    %s r = %s_wait(t, %s, %d);' % (ctype(rt), jn, cstr(src), ln))
            jb.append('    ' + free_stmt('r', rt))
        jb.append('}')
        jb.append('static void %s_gsend(void *p, const char *f, int ln) '
                  '{ %s_send((%s *)p, f, ln); }' % (jn, jn, jn))
        jb.append('static int %s_gdone(void *p) {' % jn)
        jb.append('    %s *t = (%s *)p;' % (jn, jn))
        jb.append('    if (!t->launched) return -1;   /* never sent off */')
        jb.append('    return %s_done(t);' % jn)
        jb.append('}')
        self.jobs.extend(jb)

        tv = self.newtmp('task')
        out = ['%s *%s = (%s *)fz_task_new(sizeof(%s), (fz_task_drop_fn)%s_reap);'
               % (jn, tv, jn, jn, jn),
               '%s->done = 0;' % tv,
               '%s->detached = %d;' % (tv, 1 if detached else 0),
               # an eager job is launched right here, so the flag must be set
               # before the worker can reach _drop; a lazy one stays 0 until
               # send_off or wait starts it
               '%s->launched = %d;' % (tv, 1 if launch else 0)]
        for i, c in fills:
            out.append('%s->a%d = %s;' % (tv, i, c))
        if launch:
            out.append('fz_pool_submit(%s_run, %s);' % (jn, tv))
        return out, ('task', rt, jn), tv

    def box_task(self, c, tt):
        """Put a concrete task (a `fz_taskN *` built by `exists task t = f(x)`)
        into the uniform FzTaskH handle, so it can sit in a task[] next to jobs
        built with `task f(x)`. Without this the array would hold a mix of raw
        task pointers and handles, and wait/pop/forall/free would all read the
        wrong shape. The handle owns the task, so nothing is freed here."""
        jn = tt[2]
        h = self.newtmp('h')
        self.emit('FzTaskH *%s = fz_task_handle(%s, '
                  '(void *(*)(void *))%s_gwait, (void (*)(void *))%s_gdrop, '
                  '(void (*)(void *, const char *, int))%s_gsend, '
                  '(int (*)(void *))%s_gdone);'
                  % (h, c, jn, jn, jn, jn))
        return (h, ('task', tt[1], 'FzTaskH'))


    def hold(self, code, t):
        """put a freshly allocated value in a temp the statement will free"""
        if not is_owned(t):
            return (code, t, None)
        tv = self.newtmp('r')
        self.emit('%s %s = %s;' % (ctype(t), tv, code))
        self.add_temp(tv, t)
        return (tv, t, tv)

    def wait_handle(self, tt, c):
        """wait through a uniform handle: runtime-safe, marks it consumed"""
        rt = tt[1]
        if rt == ('void',):
            self.emit('fz_task_handle_wait_box(%s);' % c)
            return (None, ('void',), None)
        tv = self.newtmp('r')
        self.emit('void *%s_b = fz_task_handle_wait_box(%s);' % (tv, c))
        self.emit('%s %s = *(%s *)%s_b;' % (ctype(rt), tv, ctype(rt), tv))
        self.emit('free(%s_b);' % tv)
        if is_owned(rt):
            self.add_temp(tv, rt)
        return (tv, rt, tv)

    def do_wait(self, a, env):
        """wait(t): blocks for the result, and starts the task if it was built
        but never sent off - asking for the result implies wanting it run."""
        ln, src = a.get('line', 0), self.srcname()
        if a.get('t') == 'Var':
            slot = env.get(a['name'])
            if slot is None or slot[0][0] != 'task':
                raise FzError("'%s' is not a task - only a horseback or task call "
                              "that was given a handle can be waited on" % a['name'], ln)
            tt, c = slot[0], slot[1]
            if tt[2] == 'FzTaskH':
                # a task from a task[] array: the runtime marks the handle
                # consumed, so waiting twice and freeing the array are both safe
                return self.wait_handle(tt, c)
            if len(tt) > 3:
                raise FzError("task '%s' was already waited on" % a['name'], ln)
            holder = env
            while holder is not None and a['name'] not in holder.vars:
                holder = holder.parent
            holder.vars[a['name']] = (tt + ('waited',), c)
            rt, cn = tt[1], tt[2]
            if rt == ('void',):
                self.emit('%s_wait(%s, %s, %d);' % (cn, c, cstr(src), ln))
                return (None, ('void',), None)
            return self.hold('%s_wait(%s, %s, %d)' % (cn, c, cstr(src), ln), rt)
        c, tt, _ = self.expr(a, env)
        self.need(c, a)
        if tt[0] != 'task':
            raise FzError('wait needs a task, not %s' % tname(tt), ln)
        if tt[2] != 'FzTaskH':
            raise FzError('wait needs a task variable: wait(t)', ln)
        return self.wait_handle(tt, c)

    def horseback_parts(self, node, env):
        """Split horseback(...) into either a job to build or a task to send.

        horseback(work, x)  -> a Call node for work(x)
        horseback(t)        -> the task expression t
        """
        args, ln = node['args'], node['line']
        if not args:
            raise FzError('horseback needs a procedure or a task', ln,
                          label='nothing to send',
                          help='horseback(work, x) builds and starts work(x); '
                               'horseback(t) starts a task you stored earlier')
        a0 = args[0]
        if a0.get('t') == 'Var':
            nm = a0['name']
            if nm in self.fn:
                return ({'t': 'Call', 'name': nm, 'args': args[1:], 'line': ln}, None)
            if len(args) == 1:
                slot = env.get(nm)
                if slot is not None and slot[0][0] == 'task':
                    return (None, a0)
                raise FzError("'%s' is not a procedure or a task" % nm, ln,
                              help='name a procedure, or pass a task handle')
        raise FzError('horseback(...) wants a procedure name first', ln,
                      help='horseback(work, x) - the name, not a call')

    def horseback_fn(self, node, env):
        """horseback(...) as a value.  A procedure name starts the job here and
        hands back the handle, so it can be stored and waited on later; a task
        handle is simply started."""
        call, tsk = self.horseback_parts(node, env)
        if tsk is not None:
            # horseback(t) on a task you stored earlier: start it and hand the
            # same handle straight back, so it can be pushed, assigned or
            # returned in one expression. send_off(t) stays a statement.
            c, tt, _ = self.expr(tsk, env)
            self.need(c, tsk)
            src, ln = self.srcname(), node['line']
            if tt[2] == 'FzTaskH':
                self.emit('fz_task_handle_send(%s, %s, %d);' % (c, cstr(src), ln))
            else:
                self.emit('%s_send(%s, %s, %d);' % (tt[2], c, cstr(src), ln))
            return (c, tt, None)
        lines, tt, tv = self.build_job(call, node, env, detached=False)
        for ln in lines:
            self.emit(ln)
        rt, jn = tt[1], tt[2]
        h = self.newtmp('task')
        self.emit('FzTaskH *%s = fz_task_handle(%s, '
                  '(void *(*)(void *))%s_gwait, (void (*)(void *))%s_gdrop, '
                  '(void (*)(void *, const char *, int))%s_gsend, '
                  '(int (*)(void *))%s_gdone);'
                  % (h, tv, jn, jn, jn, jn))
        ht = ('task', rt, 'FzTaskH')
        self.add_temp(h, ht)
        return (h, ht, h)

    def wait_any(self, node, env):
        """wait_any(tasks) or wait_any(a, b, ...): block until one of them has
        finished and say which - the index of the argument that came back.
        -1 when every handle in an array has already been waited on."""
        ln, src = node['line'], self.srcname()
        args = node['args']
        if not args:
            raise FzError('wait_any needs at least one task', ln)
        if len(args) == 1:
            c, t, _ = self.expr(args[0], env)
            self.need(c, args[0])
            if not (t[0] == 'array' and t[1][0] == 'task'):
                raise FzError('wait_any needs a task[], or two or more tasks - it '
                              'takes a single task only as an array', ln)
            tv = self.newtmp('any')
            self.emit('int %s = fz_task_any((FzTaskH **)%s->d, %s->len, %s, %d);'
                      % (tv, c, c, cstr(src), ln))
            return (tv, ('int',), None)
        base = self.newtmp('any')
        objs, fns = [], []
        for i, a in enumerate(args):
            c, t, _ = self.expr(a, env)
            self.need(c, a)
            if t[0] != 'task':
                raise FzError('wait_any argument %d is %s, not a task'
                              % (i + 1, tname(t)), ln)
            fn = '%s_is%d' % (base, i)
            if t[2] == 'FzTaskH':
                body = ('    FzTaskH *h = (FzTaskH *)p;\n'
                        '    if (!h || h->consumed) return 1;\n'
                        '    int v = h->gdone(h->obj);\n'
                        '    if (v < 0) fz_panic("wait_any: a task was never sent off - '
                        'call send_off first", %s, %d);\n'
                        '    return v;' % (cstr(src), ln))
            else:
                body = ('    %s *t = (%s *)p;\n'
                        '    if (!t->launched) fz_panic("wait_any: a task was never sent '
                        'off - call send_off first", %s, %d);\n'
                        '    return %s_done(t);' % (t[2], t[2], cstr(src), ln, t[2]))
            self.jobs.append('static int %s(void *p) {\n%s\n}' % (fn, body))
            objs.append('(void *)%s' % c)
            fns.append(fn)
        tv = self.newtmp('any')
        self.emit('void *%s_o[%d] = { %s };' % (tv, len(objs), ', '.join(objs)))
        self.emit('int (*%s_f[%d])(void *) = { %s };'
                  % (tv, len(fns), ', '.join(fns)))
        self.emit('int %s = fz_pool_wait_any(%d, %s_o, %s_f, %s, %d);'
                  % (tv, len(objs), tv, tv, cstr(src), ln))
        return (tv, ('int',), None)

    def task_method(self, o, ot, nm, node, env):
        ln, src = node['line'], self.srcname()
        if node['args']:
            raise FzError('%s takes no arguments' % nm, ln)
        handle = ot[2] == 'FzTaskH'
        if nm == 'send_off':
            if handle:
                self.emit('fz_task_handle_send(%s, %s, %d);' % (o, cstr(src), ln))
            else:
                self.emit('%s_send(%s, %s, %d);' % (ot[2], o, cstr(src), ln))
            return (None, ('void',), None)
        if nm == 'is_done':
            if handle:
                return ('fz_task_handle_done(%s)' % o, ('bool',), None)
            return ('%s_done(%s)' % (ot[2], o), ('bool',), None)
        if nm == 'wait':
            return self.do_wait(node['obj'], env)
        raise FzError('a task has no procedure %r - it has send_off, is_done and wait'
                      % nm, ln,
                      help=did_you_mean(nm, ['send_off', 'is_done', 'wait']))

    def b_builtin(self, nm, node, env):
        """the b_* bit intrinsics: one C call, width chosen from the argument.

        int is 32 bits, int64 is 64, int128 is 128.  The count comes back as
        int; a value-preserving op (bswap, bitreverse, rotl, pdep, ...) comes
        back as the type it was given.
        """
        ln, fsrc = node['line'], self.srcname()
        arity, kind = BBUILTINS[nm]
        if len(node['args']) != arity:
            raise FzError('%s takes %d argument%s, you gave %d'
                          % (nm, arity, '' if arity == 1 else 's', len(node['args'])),
                          ln,
                          help='`%s(%s)`' % (nm, ', '.join(['x'] * arity)),
                          notes=['the b_ builtins work on int, int64 and int128; '
                                 'b_popcount_bytes takes a bytes'])
        args, types = [], []
        for a in node['args']:
            c, t, tmp = self.expr(a, env)
            self.need(c, a)
            args.append(c); types.append(t)
        if nm == 'b_popcount_bytes':
            if types[0] != ('bytes',):
                raise FzError('b_popcount_bytes needs a bytes, not %s' % tname(types[0]),
                              ln, label=tname(types[0]),
                              help='to count the bits of one number use b_popcount(x)',
                              notes=['for a string write b_popcount_bytes(to_bytes(s))'])
            return ('fz_b_popcount_bytes(%s)' % args[0], ('int',), None)
        if nm in ('b_clmul', 'b_clmul_hi'):
            # a 64x64 carry-less product is 128 bits, so the inputs are 64-bit
            # (an int widens) and the result is int64
            for i, t in enumerate(types):
                if t not in (('int',), ('int64',)):
                    raise FzError('%s needs int or int64, not %s' % (nm, tname(t)),
                                  ln, label=tname(t),
                                  help='a 64x64 carry-less product is 128 bits wide - '
                                       'the widest inputs are int64',
                                  notes=['b_clmul(a, b) is the low 64 bits, '
                                         'b_clmul_hi(a, b) the high 64'])
            call = 'fz_%s64((unsigned long long)(%s), (unsigned long long)(%s))' % (
                nm, args[0], args[1])
            return ('((long long)%s)' % call, ('int64',), None)
        if kind == 'b':
            raise FzError('%s is not a bit intrinsic' % nm, ln)
        for i, t in enumerate(types):
            if t not in (('int',), ('int64',), ('int128',),
                         ('uint',), ('uint64',), ('uint128',)):
                raise FzError('%s needs an integer, not %s' % (nm, tname(t)), ln,
                              label=tname(t),
                              help='the b_ builtins work on int (32), int64 (64), '
                                   'int128 (128), uint (32), uint64 (64) and '
                                   'uint128 (128)',
                              notes=['convert with to_int64(x) or to_int128(x)',
                                     'to count the bits of a string or bytes use '
                                     'b_popcount_bytes(to_bytes(s))'])
        # every operand has to be the same width: a 32-bit value would be
        # measured over 32 bits and a 64-bit one over 64, so mixing them is a
        # question with no single answer
        w = types[0]
        suf, ucast = BIT_WIDTH[w[0]]
        if nm in ('b_rotl', 'b_rotr'):
            # the shift count is an int, not the same width
            if types[1] != ('int',):
                raise FzError('%s needs an int shift count, not %s'
                              % (nm, tname(types[1])), ln, label=tname(types[1]),
                              help='`b_rotl(x, 8)` - the count is masked to the width, '
                                   'so 40 on an int is 8',
                              notes=['the value keeps its own width: int stays 32 bits'])
            call = 'fz_%s%s(%s%s, %s)' % (nm, suf, ucast, args[0], args[1])
        else:
            # a two-argument form widens like arithmetic does: int with int64
            # is measured over 64 bits, int with int128 over 128
            if any(mixed(types[0], t) for t in types[1:]):
                raise mixed_error(types[0], types[1], ln)
            w = max(types, key=lambda t: NUM_RANK[t[0]])
            suf, ucast = BIT_WIDTH[w[0]]
            call = 'fz_%s%s(%s%s' % (nm, suf, ucast, args[0])
            for a in args[1:]:
                call += ', %s%s' % (ucast, a)
            call += ')'
        if kind == 'w':
            return ('((%s)%s)' % (ctype(w), call), w, None)
        return (call, ('int',), None)

    def ternary(self, node, env, want=None):
        """`cond ? a : b` - one C conditional expression.

        The branches widen the way arithmetic does: int with int64 is int64,
        int with float is float. Both have to end up the same type, and only
        one of them is evaluated by the C runtime (a `&&` already relies on
        the same thing). A branch that builds an owned value (a string, a
        bytes, an array) is copied into a fresh temp, so the result owns its
        value the way `s1 + s2` does and both branch temps still free at the
        end of the statement.
        """
        ln = node['line']
        cc, ct, _ = self.expr(node['cond'], env)
        self.need(cc, node['cond'])
        if ct != ('bool',):
            raise FzError('the condition of `cond ? a : b` must be a bool, got %s'
                          % tname(ct), ln, label=tname(ct),
                          help='compare first: `(n == 0) ? 1 : 2`',
                          notes=['a number is not a bool - `n ? a : b` is not a '
                                 'condition, `(n != 0) ? a : b` is',
                                 'the two branches are the values, the condition '
                                 'is the test in front of the `?`'])
        ac, at, _ = self.expr(node['a'], env, want)
        if at == ('void',):
            raise FzError('`cond ? a : b` has to produce a value, and the branch '
                          'after the `?` is void', ln, label='void branch',
                          help='use an `if (cond) { ... } else { ... }` statement '
                               'when there is nothing to pick between',
                          notes=['both branches of `? :` are values of one type, '
                                 'so neither can be a call that returns nothing'])
        bc, bt, _ = self.expr(node['b'], env, want)
        if bt == ('void',):
            raise FzError('`cond ? a : b` has to produce a value, and the branch '
                          'after the `:` is void', ln, label='void branch',
                          help='use an `if (cond) { ... } else { ... }` statement '
                               'when there is nothing to pick between',
                          notes=['both branches of `? :` are values of one type, '
                                 'so neither can be a call that returns nothing'])
        self.need(ac, node['a']); self.need(bc, node['b'])
        num = None if at == bt else numeric(at, bt)
        rt = at if at == bt else ((num,) if num else None)
        if rt is None:
            raise FzError('the branches of `cond ? a : b` must have the same type, '
                          'got %s and %s' % (tname(at), tname(bt)), ln,
                          label='%s and %s' % (tname(at), tname(bt)),
                          help='both sides give one value, so they must agree - '
                               'cast one: `to_int64(x)`, `to_string(x)`',
                          notes=['an int widens to int64 and to float on its own'])
        code = '(%s ? %s : %s)' % (cc, coerce(ac, at, rt), coerce(bc, bt, rt))
        if is_owned(rt):
            cp = self.copy_of(code, rt)
            if cp is None and rt == ('bytes',):
                cp = 'fz_bytes_copy(%s)' % code
            if cp is None:
                raise FzError('`cond ? a : b` cannot produce a %s value' % tname(rt),
                              ln, label=tname(rt),
                              help='this type has no copy, so the two branches '
                                   'cannot be picked between in one expression',
                              notes=['assign it in an if/else instead'])
            return self.hold(cp, rt)
        return (code, rt, None)

    def str_method(self, o, nm, node, env):
        ln, fsrc, args = node['line'], self.srcname(), node['args']

        def one(t, what):
            if len(args) != 1:
                raise FzError('%s takes exactly one %s' % (nm, what), ln)
            c, ct, tmp = self.expr(args[0], env)
            self.need(c, args[0])
            if ct != t:
                raise FzError('%s needs a %s here, not a %s' % (nm, what, tname(ct)), ln)
            return c

        if nm == 'substr':
            if len(args) != 2:
                raise FzError('substr takes a start and an end', ln)
            a, ta, _ = self.expr(args[0], env)
            b, tb, _ = self.expr(args[1], env)
            if ta != ('int',) or tb != ('int',):
                raise FzError('substr takes two ints', ln)
            return self.hold('fz_str_sub(%s, %s, %s, "%s", %d)' % (o, a, b, fsrc, ln), ('string',))
        if nm in ('index_of', 'contains', 'starts_with', 'ends_with'):
            c = one(('string',), 'string')
            fn = {'index_of': 'fz_str_find', 'contains': 'fz_str_has',
                  'starts_with': 'fz_str_starts', 'ends_with': 'fz_str_ends'}[nm]
            t = ('int',) if nm == 'index_of' else ('bool',)
            return ('%s(%s, %s)' % (fn, o, c), t, None)
        if nm in ('upper', 'lower', 'trim', 'copy'):
            if args: raise FzError('%s takes no arguments' % nm, ln)
            if nm == 'trim': return self.hold('fz_str_trim(%s)' % o, ('string',))
            if nm == 'copy': return self.hold('fz_str_copy(%s)' % o, ('string',))
            return self.hold('fz_str_case(%s, %d)' % (o, 1 if nm == 'upper' else 0), ('string',))
        if nm == 'repeat':
            c = one(('int',), 'int count')
            return self.hold('fz_str_repeat(%s, %s, "%s", %d)' % (o, c, fsrc, ln), ('string',))
        if nm == 'to_int':
            if args: raise FzError('to_int takes no arguments', ln)
            return ('fz_str_to_int(%s, "%s", %d)' % (o, fsrc, ln), ('int',), None)
        if nm == 'split':
            c = one(('string',), 'string')
            return self.hold('fz_str_split(%s, %s)' % (o, c), ('array', ('string',)))
        if nm in ('count', 'last_index_of'):
            c = one(('string',), 'string')
            fn = 'fz_str_count' if nm == 'count' else 'fz_str_last_find'
            return ('%s(%s, %s)' % (fn, o, c), ('int',), None)
        if nm in ('strip_prefix', 'strip_suffix'):
            c = one(('string',), 'string')
            fn = 'fz_str_strip_prefix' if nm == 'strip_prefix' else 'fz_str_strip_suffix'
            return self.hold('%s(%s, %s)' % (fn, o, c), ('string',))
        if nm in ('replace', 'replace_first'):
            if len(args) != 2:
                raise FzError('%s takes two strings' % nm, ln)
            two = []
            for i in (0, 1):
                c, ct, tmp = self.expr(args[i], env)
                self.need(c, args[i])
                if ct != ('string',):
                    raise FzError('%s needs strings here, not %s' % (nm, tname(ct)), ln)
                two.append(c)
            fn = 'fz_str_replace' if nm == 'replace' else 'fz_str_replace_first'
            return self.hold('%s(%s, %s, %s)' % (fn, o, two[0], two[1]), ('string',))
        if nm in ('chars', 'lines', 'words', 'reverse', 'capitalize',
                  'is_empty', 'is_digit', 'is_alpha', 'is_space'):
            if args: raise FzError('%s takes no arguments' % nm, ln)
            if nm == 'chars': return self.hold('fz_str_chars(%s)' % o, ('array', ('string',)))
            if nm == 'lines': return self.hold('fz_str_lines(%s)' % o, ('array', ('string',)))
            if nm == 'words': return self.hold('fz_str_words(%s)' % o, ('array', ('string',)))
            if nm == 'reverse': return self.hold('fz_str_reverse(%s)' % o, ('string',))
            if nm == 'capitalize': return self.hold('fz_str_capitalize(%s)' % o, ('string',))
            if nm == 'is_empty': return ('(%s->len == 0)' % o, ('bool',), None)
            fn = {'is_digit': 'fz_pred_digit', 'is_alpha': 'fz_pred_alpha',
                  'is_space': 'fz_pred_space'}[nm]
            return ('fz_str_all(%s, %s)' % (o, fn), ('bool',), None)
        if nm == 'byte_at':
            c = one(('int',), 'int index')
            return ('fz_str_byte_at(%s, %s, "%s", %d)' % (o, c, fsrc, ln), ('int',), None)
        if nm == 'bytes':
            if args: raise FzError('bytes takes no arguments', ln)
            return self.hold('fz_str_bytes(%s)' % o, ('array', ('int',)))
        raise FzError('a string has no procedure %r - it has substr, index_of, '
                      'last_index_of, contains, starts_with, ends_with, upper, lower, '
                      'trim, repeat, copy, to_int, len, split, count, replace, replace_first, '
                      'strip_prefix, strip_suffix, chars, lines, words, reverse, '
                      'capitalize, is_empty, is_digit, is_alpha, is_space, byte_at, bytes' % nm, ln,
                      help=did_you_mean(nm, STR_METHODS),
                      notes=['`len` is a field, not a call: `s.len`, not `s.len()`'])

    def bytes_method(self, o, nm, node, env, oc, ot):
        ln, fsrc, args = node['line'], self.srcname(), node['args']

        def want_int(i, what):
            if len(args) <= i:
                raise FzError('%s needs %s' % (nm, what), ln)
            c, ct, _ = self.expr(args[i], env)
            self.need(c, args[i])
            if ct != ('int',):
                raise FzError('%s needs an int %s, not %s' % (nm, what, tname(ct)), ln,
                              label=tname(ct),
                              help='a byte value is an int from 0 to 255',
                              notes=['convert with to_int() or to_int64() first'])
            return c

        def one_arg(what):
            if len(args) != 1:
                raise FzError('%s takes exactly one %s' % (nm, what), ln)

        def no_args():
            if args:
                raise FzError('%s takes no arguments' % nm, ln)

        if nm == 'push':
            one_arg('byte')
            c = want_int(0, 'byte')
            self.emit('fz_bytes_push(%s, %s, "%s", %d);'
                      % (self.bytes_mut(node['obj'], ot, oc), c, fsrc, ln))
            return (None, ('void',), None)
        if nm == 'pop':
            no_args()
            m = self.bytes_mut(node['obj'], ot, oc)
            return ('fz_bytes_pop(%s, "%s", %d)' % (m, fsrc, ln), ('int',), None)
        if nm == 'clear':
            no_args()
            m = self.bytes_mut(node['obj'], ot, oc)
            self.emit('fz_bytes_clear(%s);' % m)
            return (None, ('void',), None)
        if nm == 'resize':
            one_arg('length')
            c = want_int(0, 'length')
            m = self.bytes_mut(node['obj'], ot, oc)
            self.emit('fz_bytes_resize(%s, %s, "%s", %d);' % (m, c, fsrc, ln))
            return (None, ('void',), None)
        if nm == 'fill':
            one_arg('byte')
            c = want_int(0, 'byte')
            m = self.bytes_mut(node['obj'], ot, oc)
            self.emit('fz_bytes_fill(%s, %s, "%s", %d);' % (m, c, fsrc, ln))
            return (None, ('void',), None)
        if nm == 'reverse':
            no_args()
            m = self.bytes_mut(node['obj'], ot, oc)
            self.emit('fz_bytes_reverse(%s);' % m)
            return (None, ('void',), None)
        if nm == 'copy':
            no_args()
            return self.hold('fz_bytes_copy(%s)' % o, ('bytes',))
        if nm == 'to_string':
            no_args()
            return self.hold('fz_bytes_str(%s)' % o, ('string',))
        if nm == 'find':
            one_arg('byte')
            c = want_int(0, 'byte')
            return ('fz_bytes_find(%s, %s)' % (o, c), ('int',), None)
        if nm == 'slice':
            if len(args) != 2:
                raise FzError('slice takes a start and an end index', ln,
                              help='slice(lo, hi) is the half-open range lo .. hi-1, '
                                   'so slice(0, b.len) is the whole buffer',
                              notes=['the result is a new bytes you own and must free()'])
            lo = want_int(0, 'start index')
            hi = want_int(1, 'end index')
            return self.hold('fz_bytes_slice(%s, %s, %s, "%s", %d)'
                             % (o, lo, hi, fsrc, ln), ('bytes',))
        if nm == 'concat':
            one_arg('bytes')
            c, ct, _ = self.expr(args[0], env)
            self.need(c, args[0])
            if ct != ('bytes',):
                raise FzError('concat needs another bytes, not %s' % tname(ct), ln,
                              label=tname(ct),
                              help='to append one byte write b.push(v)',
                              notes=['to append a string write '
                                     'b.concat(to_bytes(s))'])
            m = self.bytes_mut(node['obj'], ot, oc)
            self.emit('fz_bytes_concat(%s, %s);' % (m, self.materialize(c, ct)))
            return (None, ('void',), None)
        if nm == 'cmp':
            one_arg('bytes')
            c, ct, _ = self.expr(args[0], env)
            self.need(c, args[0])
            if ct != ('bytes',):
                raise FzError('cmp needs another bytes, not %s' % tname(ct), ln,
                              label=tname(ct))
            return ('fz_bytes_cmp(%s, %s)' % (o, self.materialize(c, ct)),
                    ('int',), None)
        if nm == 'show':
            no_args()
            return self.hold('fz_bytes_show(%s)' % o, ('string',))
        raise FzError('a bytes has no procedure %r - it has push, pop, clear, resize, fill, reverse, copy, to_string, find, slice, concat, cmp, show' % nm, ln,
                      help=did_you_mean(nm, BYTES_METHODS),
                      notes=['`len` is a field, not a call: `b.len`, not `b.len()`'])

    def map_method(self, o, t, nm, node, env):
        ln, fsrc, args = node['line'], self.srcname(), node['args']
        ks, vs = map_ksuf(t), map_vsuf(t)

        def arg(i, want, what, own=False):
            if len(args) <= i:
                raise FzError('%s needs a %s' % (nm, what), ln)
            c, ct, tmp = self.expr(args[i], env)
            self.need(c, args[i])
            if not assignable(want, ct):
                raise FzError('%s needs a %s here, not a %s' % (nm, what, tname(ct)), ln)
            if tmp and own: self.escape(tmp)
            return widen(c, ct, want)

        if nm == 'set':
            if len(args) != 2:
                raise FzError('set takes a key and a value', ln)
            # the map copies strings, so it never takes what you passed
            k = arg(0, t[1], tname(t[1]))
            v = arg(1, t[2], tname(t[2]))
            self.emit('fz_map_set_%s_%s(%s, %s, %s);' % (ks, vs, o, k, v))
            return (None, ('void',), None)
        if nm == 'get':
            k = arg(0, t[1], tname(t[1]))
            call = 'fz_map_get_%s_%s(%s, %s)' % (ks, vs, o, k)
            if t[2] == ('string',):
                return self.hold(call, ('string',))
            return (call, t[2], None)
        if nm == 'get_or':
            if len(args) != 2:
                raise FzError('get_or takes a key and a fallback', ln)
            k = arg(0, t[1], tname(t[1]))
            d = arg(1, t[2], tname(t[2]))
            has = 'fz_map_has_%s(%s, %s)' % (ks, o, k)
            got = 'fz_map_get_%s_%s(%s, %s)' % (ks, vs, o, k)
            if t[2] == ('string',):
                return self.hold('(%s ? %s : %s)' % (has, got, d), ('string',))
            return ('(%s ? %s : %s)' % (has, got, d), t[2], None)
        if nm == 'has':
            k = arg(0, t[1], tname(t[1]))
            return ('fz_map_has_%s(%s, %s)' % (ks, o, k), ('bool',), None)
        if nm == 'remove':
            k = arg(0, t[1], tname(t[1]))
            return ('fz_map_remove_%s(%s, %s)' % (ks, o, k), ('bool',), None)
        if nm == 'clear':
            if args: raise FzError('clear takes no arguments', ln)
            self.emit('fz_map_clear(%s);' % o)
            return (None, ('void',), None)
        if nm == 'keys':
            if args: raise FzError('keys takes no arguments', ln)
            return self.hold('fz_map_keys_%s(%s)' % (ks, o), ('array', t[1]))
        if nm == 'values':
            if args: raise FzError('values takes no arguments', ln)
            return self.hold('fz_map_vals_%s(%s)' % (vs, o), ('array', t[2]))
        raise FzError('a map has no procedure %r - it has set, get, get_or, has, remove, '
                      'clear, keys, values, and the field len' % nm, ln,
                      help=did_you_mean(nm, MAP_METHODS),
                      notes=['`len` is a field, not a call: `m.len`'])

    def need(self, c, node):
        if c is None:
            raise FzError('this expression produces no value', node.get('line', 0))
        return c

    # ---- traits (static conformance, no vtables)
    def is_trait(self, t):
        return t[0] == 'class' and t[1] in self.tr

    def is_generic(self, f):
        return bool(f.get('tparams')) or any(self.is_trait(t) for t, _, _ in f['params'])

    def all_fns(self):
        """Every procedure, overloads included, in source order."""
        out = []
        for name in self.fn:
            out.extend(self.fn_over.get(name) or [self.fn[name]])
        return out

    def pick_overload(self, nm, nargs, line, col=0, width=0):
        """The overload of `nm` that takes nargs arguments.  Overloading is
        by count, so this is a lookup, not a search."""
        ovs = self.fn_over.get(nm) or []
        for f in ovs:
            if len(f['params']) == nargs:
                return f
        ars = sorted(len(f['params']) for f in ovs)
        want = ' or '.join(str(a) for a in ars)
        raise FzError("'%s' takes %s argument(s), you gave %d"
                      % (nm, want, nargs), line, col=col, width=width,
                      label='%d given' % nargs,
                      help=('the signature is `%s`' % self.sig_of(ovs[0])
                            if len(ars) == 1 else 'versions are %s'
                            % ', '.join('%s(%s)' % (nm, ', '.join(
                                tname(pt) for pt, _, _ in f['params']))
                                for f in sorted(ovs,
                                                key=lambda f: len(f['params'])))))

    def unify(self, pt, at, m, line, pn='', nm=''):
        """Read type parameters off one argument. `pt` is the declared parameter
        type, `at` the type of the value actually passed."""
        if pt[0] == 'tvar':
            if pt[1] in m:
                if m[pt[1]] != at:
                    raise FzError(
                        "'%s' is asked to be %s and %s in the same call to '%s'"
                        % (pt[1], tname(m[pt[1]]), tname(at), nm), line,
                        help='a type parameter means one type per call',
                        notes=['if you need two different types, write two '
                               'type parameters: `<T, U>`'])
                return
            m[pt[1]] = at
            return
        if pt[0] == 'array' and at[0] == 'array':
            self.unify(pt[1], at[1], m, line, pn, nm)
            return
        if pt[0] == 'map' and at[0] == 'map':
            self.unify(pt[1], at[1], m, line, pn, nm)
            self.unify(pt[2], at[2], m, line, pn, nm)

    def instance_of_tparams(self, f, mapping, line):
        """One concrete copy of a procedure for one set of type arguments."""
        tps = f['tparams']
        tag = '_'.join('%s_%s' % (tp, tname(mapping[tp])) for tp in tps)
        tag = re.sub(r'[^A-Za-z0-9_]', '_', tag)
        short = '%s__%s' % (f['cname'][3:], tag)
        cname_ = 'fz_' + short
        for g in list(self.emitted) + list(self.queue):
            if g.get('cname') == cname_:
                return g
        g = subst_node(f, mapping)
        g['name'] = short
        g['cname'] = cname_
        g.pop('tparams', None)
        self.queue.append(g)
        return g

    def check_conforms(self, skname, trname, line, col=0):
        s, t = self.sk.get(skname), self.tr.get(trname)
        if s is None:
            raise FzError("there is no skeleton called '%s'" % skname, line)
        for want in t['methods']:
            got = None
            for m in s['methods']:
                if m['name'] == want['name']:
                    got = m
            if got is None:
                raise FzError("skeleton '%s' cannot be used as %s - it has no procedure '%s'"
                              % (skname, trname, want['name']), line, col,
                              label='missing `%s`' % want['name'],
                              help='add it to the skeleton: `overt %s(%s): %s { ... }`'
                                   % (want['name'],
                                      ', '.join('%s %s' % (tname(x[0]), x[1])
                                                for x in want['params']),
                                      tname(want['ret'])),
                              notes=['`%s` promises every procedure it lists, and a '
                                     'skeleton has to keep that promise before it can '
                                     'be used as one' % trname])
            if got['ret'] != want['ret']:
                raise FzError("skeleton '%s' cannot be used as %s - '%s' returns %s, "
                              "the trait wants %s"
                              % (skname, trname, want['name'],
                                 tname(got['ret']), tname(want['ret'])), line, col,
                              label='returns %s' % tname(got['ret']),
                              help='change the return type of `%s` to %s, or change '
                                   'what `%s` promises' % (want['name'],
                                                           tname(want['ret']), trname))
            gp = [x[0] for x in got['params']]
            wp = [x[0] for x in want['params']]
            if gp != wp:
                raise FzError("skeleton '%s' cannot be used as %s - '%s' takes (%s), "
                              "the trait wants (%s)"
                              % (skname, trname, want['name'],
                                 ', '.join(tname(x) for x in gp),
                                 ', '.join(tname(x) for x in wp)), line, col,
                              label='parameters differ',
                              help='parameters are matched by position and type; the '
                                   'names do not matter')
            if got.get('vis') == 'hermetic':
                raise FzError("skeleton '%s' cannot be used as %s - '%s' is hermetic"
                              % (skname, trname, want['name']), line,
                              label='hermetic',
                              help='make `%s` overt: a trait is a promise made to '
                                   'the outside world' % want['name'])

    def assignable_ctx(self, dst, src, line, col=0):
        if self.is_trait(dst):
            if src[0] != 'class' or src[1] not in self.sk:
                raise FzError('%s needs a skeleton that fits it, not %s'
                              % (dst[1], tname(src)), line, col)
            self.check_conforms(src[1], dst[1], line, col)
            return True
        return assignable(dst, src)

    def instance_of(self, f, mapping, line):
        traits = [t[1] for t, _, _ in f['params'] if self.is_trait(t)]
        mangle = 'fz_%s__%s' % (f['cname'][3:], '_'.join(mapping[t] for t in traits))
        for g in list(self.emitted) + list(self.queue):
            if g.get('cname') == mangle:
                return g
        g = dict(f)
        g['params'] = [(('class', mapping[t[1]]) if self.is_trait(t) else t, n, l)
                       for t, n, l in f['params']]
        g['cname'] = mangle
        self.queue.append(g)
        return g

    # ---- top level
    def norm_types(self, obj):
        """rewrite ('class', n) to ('choice', n) in place, so live references see it"""
        if isinstance(obj, tuple):
            if len(obj) == 2 and obj[0] == 'class' and obj[1] in self.ch:
                return ('choice', obj[1])
            return tuple(self.norm_types(x) for x in obj)
        if isinstance(obj, list):
            for i in range(len(obj)):
                obj[i] = self.norm_types(obj[i])
            return obj
        if isinstance(obj, dict):
            for k in list(obj.keys()):
                obj[k] = self.norm_types(obj[k])
            return obj
        return obj

    def choice_struct(self, ch):
        out = ['struct Fz%s { int tag; union {' % cname(ch['name'])]
        for v in ch['variants']:
            if not v['fields']:
                continue
            mem = ' '.join('%s %s;' % (ctype(t), n) for t, n, _ in v['fields'])
            out.append('    struct { %s } v_%s;' % (mem, v['name']))
        if len(out) == 1:
            out.append('    char _empty;')
        out.append('} u; };')
        return out

    def choice_free(self, ch):
        """A choice owns the strings in its payload, and nothing else. Only
        strings are freed: they are the one value a variant can hold that has no
        other owner, and since `+=` can grow a string in place, a variant must
        hold its own copy rather than an alias someone else may mutate."""
        n = cname(ch['name'])
        out = ['static void fz_%s_free(Fz%s x) {' % (n, n), '    switch (x.tag) {']
        any_str = False
        for i, v in enumerate(ch['variants']):
            strs = [(t, fn) for t, fn, _ in v['fields'] if t == ('string',)]
            if not strs:
                continue
            any_str = True
            out.append('    case %d:' % i)
            for _t, fn in strs:
                out.append('        fz_str_free(x.u.v_%s.%s);' % (v['name'], fn))
            out.append('        break;')
        out.append('    default: break;')
        out.append('    }')
        out.append('}')
        return out if any_str else []

    def construct(self, chname, vname, args, env, line):
        ch = self.ch[chname]
        idx, var = None, None
        for i, v in enumerate(ch['variants']):
            if v['name'] == vname:
                idx, var = i, v
        if var is None:
            raise FzError("choice '%s' has no variant '%s'" % (chname, vname), line)
        if len(args) != len(var['fields']):
            raise FzError("'%s.%s' takes %d value(s), you gave %d"
                          % (chname, vname, len(var['fields']), len(args)), line)
        parts = []
        for (pt, pn, _), a in zip(var['fields'], args):
            c, t, tmp = self.expr(a, env)
            self.need(c, a)
            if not self.assignable_ctx(pt, t, line):
                raise FzError("'%s.%s' field '%s' is %s, not %s"
                              % (chname, vname, pn, tname(pt), tname(t)), line)
            val = widen(c, t, pt)
            if pt == ('string',):
                # the variant owns this string from now on, so it gets its own
                # copy: the argument may be a temporary, or a local the caller
                # keeps appending to
                val = 'fz_str_copy(%s)' % val
            parts.append('.%s = %s' % (pn, val))
            if tmp and pt != ('string',): self.escape(tmp)
        if parts:
            lit = '(Fz%s){ .tag = %d, .u.v_%s = { %s } }' % (cname(chname), idx, vname, ', '.join(parts))
        else:
            lit = '(Fz%s){ .tag = %d }' % (cname(chname), idx)
        return self.hold(lit, ('choice', chname))

    # ---- nested (encapsulated) traits and choices
    _TYPECONST = ('class', 'choice', 'array', 'map', 'task', 'metal',
                  'int', 'float', 'bool', 'string', 'void')

    def resolve_nested(self):
        """Give every trait/choice nested in a skeleton a dotted name and scope
        its references.

        A nested type is stored as `Skel.Name` so it can share the one flat
        symbol table without colliding with a top-level type of the same simple
        name.  Inside the owning skeleton a bare `Name` means the nested one
        (it shadows any global of that name, exactly like the stdlib shadowing
        rule); outside it, a bare `Name` can never resolve to it.  That is the
        encapsulation: the dotted name is unspellable in source, so a hermetic
        nested type is reachable only from its own skeleton's bodies."""
        # 1. mangle the declarations
        for it in self.items:
            if it['t'] != 'Skeleton':
                continue
            sk = it['name']
            for nd in it.get('traits', []) + it.get('choices', []):
                simple = nd['name']
                nd['name'] = sk + '.' + simple
                nd['owner'] = sk
                nd['simple'] = simple
        # 2. per-skeleton lookup of simple name -> dotted name
        self.nested = {}
        self.hermetic_nested = set()
        for it in self.items:
            if it['t'] != 'Skeleton':
                continue
            m = {}
            for nd in it.get('traits', []) + it.get('choices', []):
                m[nd['simple']] = nd['name']
                self.hermetic_nested.add(nd['name'])
            self.nested[it['name']] = m

        def lookup(name, ctx):
            if ctx is None:
                return None
            return self.nested.get(ctx, {}).get(name)

        def rw_type(t, ctx):
            if not isinstance(t, tuple) or not t:
                return t
            if t[0] == 'class':
                m = lookup(t[1], ctx)
                return ('class', m) if m else t
            if t[0] == 'array':
                return ('array', rw_type(t[1], ctx))
            if t[0] == 'map':
                return ('map', rw_type(t[1], ctx), rw_type(t[2], ctx))
            if t[0] == 'task':
                return ('task', rw_type(t[1], ctx)) + tuple(t[2:])
            return t

        def rw(o, ctx):
            if isinstance(o, tuple):
                if o and isinstance(o[0], str) and o[0] in self._TYPECONST:
                    return rw_type(o, ctx)
                if o and isinstance(o[0], tuple):          # (type, name, line)
                    return (rw_type(o[0], ctx),) + tuple(o[1:])
                return o
            if isinstance(o, list):
                return [rw(x, ctx) for x in o]
            if isinstance(o, dict):
                k = o.get('t')
                # variant construction `Name.Variant(...)` and `Name.Variant`:
                # the base is a Var holding the choice's name.
                if (k in ('MethodCall', 'Field')
                        and isinstance(o.get('obj'), dict)
                        and o['obj'].get('t') == 'Var'):
                    m = lookup(o['obj']['name'], ctx)
                    if m:
                        o['obj'] = dict(o['obj'], name=m)
                for key in list(o.keys()):
                    o[key] = rw(o[key], ctx)
                return o
            return o

        # 3. rewrite with the right skeleton context
        for it in self.items:
            if it['t'] == 'Skeleton':
                sk = it['name']
                it['fields'] = rw(it['fields'], sk)
                it['methods'] = rw(it['methods'], sk)
                if it.get('ctor'):
                    it['ctor'] = rw(it['ctor'], sk)
                for nd in it.get('traits', []):
                    rw(nd, sk)
                for nd in it.get('choices', []):
                    rw(nd, sk)
            else:
                rw(it, None)

        # 4. hoist nested declarations so the normal registration and codegen
        #    passes pick them up as if they were top-level
        hoisted = []
        for it in self.items:
            if it['t'] == 'Skeleton':
                hoisted.extend(it.get('traits', []))
                hoisted.extend(it.get('choices', []))
        self.items = self.items + hoisted

    def generate(self):
        self.resolve_nested()
        for it in self.items:
            if it['t'] == 'Choice':
                if it['name'] in self.ch:
                    raise FzError("choice '%s' is defined twice" % it['name'], it['line'])
                if it['name'] in self.sk:
                    raise FzError("'%s' is both a skeleton and a choice" % it['name'], it['line'])
                self.ch[it['name']] = it
            elif it['t'] == 'Trait':
                if it['name'] in self.tr:
                    raise FzError("trait '%s' is defined twice" % it['name'], it['line'])
                self.tr[it['name']] = it
            elif it['t'] == 'Skeleton':
                if it['name'] in self.sk:
                    raise FzError("skeleton '%s' is defined twice" % it['name'], it['line'])
                self.sk[it['name']] = it
            elif it['t'] == 'Function':
                if it['name'] in ('print', 'println', 'free', 'range', 'args'):
                    raise FzError("'%s' is already taken" % it['name'], it['line'])
                ovs = self.fn_over.setdefault(it['name'], [])
                ar = len(it['params'])
                for o in ovs:
                    if len(o['params']) == ar:
                        raise FzError("'%s' already takes %d argument(s)"
                                      % (it['name'], ar), it['line'],
                                      help='overloading is by argument COUNT: '
                                           'two of the same arity would be the '
                                           'same call',
                                      notes=['first one is on line %d'
                                             % o['line']])
                it['cname'] = proc_cname(it['name']) if not ovs else (
                    '%s__%d' % (proc_cname(it['name']), ar))
                it['overloads'] = len(ovs) + 1
                ovs.append(it)
                self.fn.setdefault(it['name'], it)
            elif it['t'] == 'Global':
                if it['name'] in self.globals:
                    raise FzError("'%s' is declared twice" % it['name'], it['line'],
                                  notes=['first one is on line %d'
                                         % self.globals[it['name']]['line']])
                self.globals[it['name']] = it
            else:
                self.main.append(it['node'])

        # ---- entry point: main() is the program; a program that neither
        #      defines main() nor has any top-level statements does nothing.
        if 'main' not in self.fn and not self.main:
            raise FzError('program does nothing - define main() or write some statements', 1)
        if 'main' in self.fn:
            _m = self.fn['main']
            if _m['params']:
                raise FzError('main() must take no parameters', _m['line'])
            if _m['ret'] != ('void',):
                raise FzError('main() must not return a value', _m['line'])

        self.items = self.norm_types(self.items)
        for it in self.items:
            if it['t'] == 'Skeleton': it['fields'] = it['fields']
        self.check_hermetic_leaks()
        self.analyze_consumes()
        body = []
        self.proc_src = {}          # procedure name -> its generated C lines
        self.ksrcs = []             # (kernel name, proc, elem type, nargs)
        self.generic_methods = {}   # (skel, mname) -> (skel node, method node)
        self.spec_methods = {}      # key -> specialised method node (with cname)
        self.spec_queue = []        # (skelname, method node) awaiting emission
        self.genv = Env()           # file-scope names every body can see
        for g in self.globals.values():
            self.genv.put(g['name'], g['type'])
        for s in self.sk.values(): body.extend(self.skel_bodies(s))
        self.queue = [f for f in self.all_fns() if not self.is_generic(f)]
        while self.queue:
            f = self.queue.pop(0)
            self.emitted.append(f)
            fl = self.fn_body(f)
            self.proc_src[f['cname'][3:]] = fl
            body.extend(fl)
        self.curfile = self.fname
        mainlines = self.main_body()
        while self.queue:
            f = self.queue.pop(0)
            self.emitted.append(f)
            fl = self.fn_body(f)
            self.proc_src[f['cname'][3:]] = fl
            body.extend(fl)
        # monomorphised methods discovered while emitting bodies above
        i = 0
        while i < len(self.spec_queue):
            sk, cm = self.spec_queue[i]; i += 1
            body.extend(self.emit_method(sk, self.sk[sk], cm, cm['cname']))
        body.extend(mainlines)

        self.curfile = self.fname
        # a bare name plus -I at compile time, so the C you emit is portable:
        # put fz_runtime.h next to it, or pass -I wherever it lives.
        head = ['/* generated by flowerzzz from %s - do not edit */' % self.srcname()]
        # FZ_DEFAULT_THREADS must precede the include, or the runtime's
        # fz_thread_want() is compiled before the macro exists.
        dt = getattr(self, 'default_threads', 0)
        if dt:
            head.append('#ifndef FZ_DEFAULT_THREADS')
            head.append('#define FZ_DEFAULT_THREADS %d' % int(dt))
            head.append('#endif')
        head.append('#include "fz_runtime.h"')
        head.append('')
        for s, name in self.lits:
            head.append('static FzString %s = { (char *)%s, %d, 0, 0 };'
                        % (name, cstr(s), len(sbytes(s))))
        head.append('')
        head.extend(self.fwd_decls())
        for g in self.globals.values():
            head.append('static %s v_%s;   /* %s %s */'
                        % (ctype(g['type']), g['name'], g['vis'], g['name']))
        for c in self.ch.values(): head.extend(self.choice_struct(c))
        for c in self.ch.values(): head.extend(self.choice_free(c))
        head.append('')
        for s in self.sk.values(): head.extend(self.skel_struct(s))
        for s in self.sk.values(): head.extend(self.skel_protos(s))
        for cm in self.spec_methods.values():
            n = cm['owner']
            mp = ', '.join(['%s *my' % n] + ['%s v_%s' % (ctype(t), nm) for t, nm, _ in cm['params']])
            head.append('static %s %s(%s);' % (ctype(cm['ret']), cm['cname'], mp))
        for f in self.emitted: head.append(self.fn_proto(f))
        for s in self.sk.values():
            head.append('static void fz_freeelem_%s(void *p) { %s_free((%s *)p); }'
                        % (s['name'], s['name'], s['name']))
            head.append('static void fz_ptrarr_freeelem_%s(void *p) '
                        '{ fz_ptrarr_free((FzPtrArr *)p, fz_freeelem_%s); }'
                        % (s['name'], s['name']))
            if self.copyable(s['name']):
                head.append('static FzPtrArr *fz_ptrarr_copy_%s(FzPtrArr *a) {'
                            ' FzPtrArr *n = fz_ptrarr_new(); if (!a) return n;'
                            ' for (int i = 0; i < a->len; i++)'
                            ' fz_ptrarr_push(n, %s_copy((%s *)a->d[i]));'
                            ' return n; }' % (s['name'], s['name'], s['name']))
        head.append('')
        for kn in self.ksrc_names():
            head.append('static const char *fz_ksrc_%s;' % kn)
        return '\n'.join(head + self.jobs + body + self.ksrc_defs()) + '\n'

    # ---- skeletons
    def skel_struct(self, s):
        out = ['struct %s {' % s['name']]
        for f in s['fields']:
            out.append('    %s f_%s;' % (ctype(f['type']), f['name']))
        if not s['fields']:
            out.append('    char fz_empty;')
        out.append('};')
        return out

    def fwd_decls(self):
        """Forward-typedef every skeleton and choice before any body.

        A choice variant may carry a pointer to a skeleton, and a skeleton
        field may carry a choice, in either declaration order. Without this
        the earlier struct refers to a name C has not seen yet, silently
        reads it as `int`, and the failure surfaces far away - a mismatch
        between `Line *` and `int *` in a union, or garbage on access.
        """
        out = []
        for name in self.sk:
            out.append('typedef struct %s %s;' % (cname(name), cname(name)))
        for name in self.ch:
            out.append('typedef struct Fz%s Fz%s;' % (cname(name), cname(name)))
        return out

    def ctor_params(self, s):
        if s['ctor']: return s['ctor']['params']
        return []

    def skel_protos(self, s):
        n = s['name']
        ps = ', '.join('%s v_%s' % (ctype(t), nm) for t, nm, _ in self.ctor_params(s)) or 'void'
        out = ['static %s *%s_new(%s);' % (n, n, ps),
               'static void %s_free(%s *my);' % (n, n)]
        if self.copyable(n):
            out.append('static %s *%s_copy(%s *my);' % (n, n, n))
        for m in s['methods']:
            if self.is_generic(m):
                continue          # monomorphised copies get their own protos
            mp = ', '.join(['%s *my' % n] + ['%s v_%s' % (ctype(t), nm) for t, nm, _ in m['params']])
            out.append('static %s %s_%s(%s);' % (ctype(m['ret']), n, m['name'], mp))
        return out

    # ---- which parameters does a method take ownership of? ----------------
    # A parameter is borrowed. If the body stores it (into a field or a
    # container) the callee now owns it, so the *caller* must stop freeing the
    # argument. Computing this before emission keeps it independent of the
    # order skeletons happen to be compiled in.
    def _names_in_type(self, t):
        """every skeleton/choice name mentioned anywhere inside a type"""
        if not isinstance(t, tuple) or not t:
            return
        if len(t) == 2 and t[0] in ('class', 'choice') and isinstance(t[1], str):
            yield t[1]
        for x in t[1:]:
            if isinstance(x, tuple):
                for y in self._names_in_type(x):
                    yield y
            elif isinstance(x, list):
                for e in x:
                    for y in self._names_in_type(e):
                        yield y

    def check_hermetic_leaks(self):
        """a overt declaration must not expose a hermetic skeleton.

        A overt procedure is callable from any file that uses this one. If it
        hands out a hermetic type, the caller gets a value it is forbidden to
        name - the type is unspellable on the far side of the boundary. Refuse
        it where the signature is written, not where the stranger calls it.
        """
        def sweep(owner, owner_vis, t, line, home, what):
            if owner_vis != 'overt':
                return
            for nm in self._names_in_type(t):
                s = self.sk.get(nm)
                if s is not None and s.get('vis') == 'hermetic':
                    raise FzError("%s '%s' is overt but exposes hermetic skeleton "
                                  "'%s' - another file could call it and still not be "
                                  "allowed to name the type" % (what, owner, nm),
                                  line, 0, home)
                if nm in self.hermetic_nested:
                    raise FzError("%s '%s' is overt but exposes hermetic %s '%s' - "
                                  "it lives inside a skeleton and only that "
                                  "skeleton's methods may name it"
                                  % (what, owner, 'trait' if nm in self.tr else 'choice',
                                     nm), line, 0, home)
        for s in self.sk.values():
            outer = s['vis']          # a member is only reachable if its skeleton is
            for f in s['fields']:
                sweep('%s.%s' % (s['name'], f['name']),
                      outer if f['vis'] == 'overt' else 'hermetic',
                      f['type'], f['line'], s['file'], 'field')
            ctor = s.get('ctor')
            if ctor:
                for pt, pn, ln in ctor['params']:
                    sweep(s['name'], outer, pt, ln, s['file'],
                          "constructor parameter '%s' of" % pn)
            for m in s['methods']:
                eff = outer if m['vis'] == 'overt' else 'hermetic'
                for pt, pn, ln in m['params']:
                    sweep('%s.%s' % (s['name'], m['name']), eff, pt, ln, s['file'],
                          "parameter '%s' of" % pn)
                sweep('%s.%s' % (s['name'], m['name']), eff, m['ret'], m['line'],
                      s['file'], 'procedure')
        for fn in self.all_fns():
            for pt, pn, ln in fn['params']:
                sweep(fn['name'], fn['vis'], pt, ln, fn['file'],
                      "parameter '%s' of" % pn)
            sweep(fn['name'], fn['vis'], fn['ret'], fn['line'], fn['file'],
                  'procedure')

    def analyze_consumes(self):
        def pnames(params):
            return [nm for _, nm, _ in params]

        def walk(n, hit):
            if isinstance(n, dict):
                if n.get('t') == 'Assign' and isinstance(n.get('target'), dict) \
                        and n['target'].get('t') == 'Field' \
                        and isinstance(n.get('value'), dict) \
                        and n['value'].get('t') == 'Var':
                    hit.add(n['value']['name'])
                for v in n.values():
                    walk(v, hit)
            elif isinstance(n, list):
                for v in n:
                    walk(v, hit)

        sigs = {}       # (skel, method) -> param names
        hits = {}       # (skel, method) -> consumed names
        for sn, sk in self.sk.items():
            meths = [('<init>', self.ctor_params(sk), sk.get('body') or [])]
            for m in sk.get('methods') or []:
                meths.append((m['name'], m.get('params') or [], m.get('body') or []))
            for mn, params, body in meths:
                sigs[(sn, mn)] = pnames(params)
                hit = set()
                walk(body, hit)
                # only a value with no copy is actually taken over; a string
                # or a primitive array is duplicated into the field, so the
                # caller still owns and frees its own copy.
                owned = set(nm for t, nm, _ in params if t[0] in ('class', 'map', 'choice'))
                hits[(sn, mn)] = hit & owned
        # call graph: a parameter handed on to a method that stores it is
        # consumed just the same, so run to a fixpoint
        edges = []
        for sn, sk in self.sk.items():
            meths = [('<init>', sk.get('body') or [])] + \
                    [(m['name'], m.get('body') or []) for m in (sk.get('methods') or [])]
            for mn, body in meths:
                found = []
                def w(n):
                    if isinstance(n, dict):
                        if n.get('t') == 'Call' and n.get('args'):
                            found.append((n['name'], [a.get('name') if isinstance(a, dict) and a.get('t') == 'Var' else None for a in n['args']]))
                        for v in n.values(): w(v)
                    elif isinstance(n, list):
                        for v in n: w(v)
                w(body)
                for callee, args in found:
                    edges.append((sn, mn, callee, args))

        changed = True
        while changed:
            changed = False
            for csn, cmn, callee, args in edges:
                ps = sigs.get((csn, cmn)) or []
                for key in [(k) for k in sigs if k[1] == callee]:
                    cparams = sigs[key]
                    chits = hits[key]
                    for i, a in enumerate(args):
                        if a is None or a not in ps:
                            continue
                        if i < len(cparams) and cparams[i] in chits:
                            if a not in hits[(csn, cmn)]:
                                hits[(csn, cmn)].add(a)
                                changed = True
        self.consumes = hits

    def consumes_arg(self, skel, method, idx):
        h = getattr(self, 'consumes', None)
        if not h:
            return False
        key = (skel, method)
        if key not in h:
            return False
        sk = self.sk.get(skel)
        if sk is None:
            return False
        params = self.ctor_params(sk) if method == '<init>' else \
                 next((m.get('params') or [] for m in (sk.get('methods') or []) if m['name'] == method), [])
        if idx >= len(params):
            return False
        return params[idx][1] in h[key]

    def emit_decl(self, node, ct, c):
        """`T v_name = c;` for a local, or `v_name = c;` when the declaration
        is a hoisted global whose storage already exists at file scope."""
        if node.get('global'):
            self.emit('%s = %s;' % ('v_' + node['name'], c))
        else:
            self.emit('%s v_%s = %s;' % (ct, node['name'], c))

    def begin_fn(self, ret, ctx, params=()):
        """Reset every per-function codegen table.

        A procedure body, a skeleton method, the constructor and fz_main_body
        all go through this. Without it a method inherits the previous one's
        state: an `ensure` captured with the previous method's locals (the C
        backend then emits it with variables that are not in scope), an owned
        array name, a borrow binding, an old() snapshot or a defer.
        """
        self.buf, self.temps, self.ind, self.ret, self.ctx, self.loops = [], [], 1, ret, ctx, 0
        self.loop_kinds = []
        self.for_labels = []
        self.loop_depths = []
        self.loop_temps = []
        self.iter_names = []
        self.moved = {}
        self.owned_arrays = set()
        self.borrowed = set()
        self.ensures = []
        self.old_map = {}
        self.scopes = []
        self.params = {nm for _, nm, _ in params}
        self.param_types = {nm: t for t, nm, _ in params}
        self.result_slot = None
        self.catch_vars = set()

    def emit_method(self, n, s, m, cname_override=None):
        """Emit one method body as a C function returning the lines.

        `cname_override` names a monomorphised copy of a generic method; the
        parameters have already been substituted with the concrete skeleton."""
        out = []
        self.begin_fn(m['ret'], (n, s), m['params'])
        self.curfile = s.get('file', self.fname)
        env = Env(self.genv, cls=n)
        env.vars['my'] = (('class', n), 'my')
        seen = set()
        for t, nm, ln in m['params']:
            if nm in seen: raise FzError("duplicate parameter '%s'" % nm, ln)
            if nm == 'my': raise FzError("a parameter cannot be called 'my'", ln)
            seen.add(nm); env.put(nm, t)
        self._prepare_old(m['body'], env)
        self.block(m['body'], env)
        if m['ret'] == ('void',):
            self.emit_ensures()
            self.emit('return;')
        self.flush()
        mp = ', '.join(['%s *my' % n] + ['%s v_%s' % (ctype(t), nm) for t, nm, _ in m['params']])
        fname = cname_override or ('%s_%s' % (n, m['name']))
        out.append('static %s %s(%s) {' % (ctype(m['ret']), fname, mp))
        out.extend(self.buf)
        out.append('}')
        return out

    def specialise_method(self, skelname, m, mapping, line):
        """Monomorphise a generic method for the concrete skeletons in `mapping`
        (trait name -> skeleton name).  Returns the C function name to call."""
        key = (skelname, m['name'], tuple(sorted(mapping.items())))
        cm = self.spec_methods.get(key)
        if cm is None:
            trait_order = [pt[1] for pt, _, _ in m['params'] if self.is_trait(pt)]
            suffix = '_'.join(mapping[t] for t in trait_order)
            newp = [(('class', mapping[pt[1]]) if self.is_trait(pt) else pt, pn, pl)
                    for pt, pn, pl in m['params']]
            cm = {'name': m['name'], 'params': newp, 'ret': m['ret'],
                  'body': m['body'], 'vis': 'hermetic', 'owner': skelname,
                  'cname': '%s_%s__%s' % (skelname, m['name'], suffix),
                  'line': m['line']}
            self.spec_methods[key] = cm
            self.spec_queue.append((skelname, cm))
        return cm['cname']


    def skel_bodies(self, s):
        out, n = [], s['name']
        self.curfile = s.get('file', self.fname)
        ftypes = {f['name']: f['type'] for f in s['fields']}

        # constructor
        self.begin_fn(None, (n, s), self.ctor_params(s))
        env = Env(self.genv, cls=n)
        env.vars['my'] = (('class', n), 'my')
        for t, nm, _ in self.ctor_params(s):
            if nm in ('my',): raise FzError("a parameter cannot be called 'my'", s['line'])
            env.put(nm, t)
        self.emit('%s *my = (%s *)fz_alloc(sizeof(%s), "%s");' % (n, n, n, n))
        for f in s['fields']:
            if f['init'] is not None:
                c, ct, tmp = self.expr(f['init'], env)
                self.need(c, f['init'])
                if ct != f['type']:
                    raise FzError("field '%s' is %s but its initial value is %s"
                                  % (f['name'], tname(f['type']), tname(ct)), f['line'])
                self.emit('my->f_%s = %s;' % (f['name'], c))
                if tmp: self.escape(tmp)
            elif f['type'] in (('int',), ('bool',)):
                self.emit('my->f_%s = 0;' % f['name'])
            else:
                z = field_zero(f['name'], f['type'])
                if z is not None:
                    self.emit(z)
        if s['ctor']:
            self.block(s['ctor']['body'], env)
        self.flush()
        self.emit('return my;')
        ps = ', '.join('%s v_%s' % (ctype(t), nm) for t, nm, _ in self.ctor_params(s)) or 'void'
        out.append('static %s *%s_new(%s) {' % (n, n, ps))
        out.extend(self.buf)
        out.append('}')

        # methods - a generic one (a trait parameter) is monomorphised on demand
        # instead of being emitted once, so its body sees the concrete skeleton
        # and `s.step()` resolves to a real method.
        for m in s['methods']:
            if self.is_generic(m):
                self.generic_methods[(n, m['name'])] = (s, m)
                continue
            out.extend(self.emit_method(n, s, m))
        # destructor
        out.append('static void %s_free(%s *my) {' % (n, n))
        out.append('    if (!my) return;')
        for f in s['fields']:
            t = f['type']
            if is_owned(t):
                out.append('    ' + free_stmt('my->f_' + f['name'], t))
        out.append('    fz_untrack(my);')
        out.append('    free(my);')
        out.append('}')
        if self.copyable(n):
            out.extend(self.skel_copy_def(s))
        self.ctx = None
        return out

    # ---- functions
    def fn_proto(self, f):
        ps = ', '.join('%s v_%s' % (ctype(t), nm) for t, nm, _ in f['params']) or 'void'
        return 'static %s %s(%s);' % (ctype(f['ret']), f.get('cname', 'fz_' + f['name']), ps)

    def _rewrite_old(self, node, names):
        """replace old(x) with a Var pointing at the entry snapshot __old_x"""
        if isinstance(node, dict):
            if node.get('t') == 'Call' and node.get('name') == 'old':
                args = node.get('args') or []
                if len(args) != 1 or args[0].get('t') != 'Var':
                    raise FzError('old() takes one parameter name', node.get('line', 0))
                names.setdefault(args[0]['name'], node.get('line', 0))
                return {'t': 'Var', 'name': '__old_' + args[0]['name'],
                        'line': node.get('line', 0)}
            return {k: self._rewrite_old(v, names) for k, v in node.items()}
        if isinstance(node, list):
            return [self._rewrite_old(v, names) for v in node]
        return node

    def _prepare_old(self, body, env):
        """snapshot every parameter named in an ensure's old() at entry"""
        names = {}          # name -> the line of the old() that asked for it
        def walk(node):
            if isinstance(node, dict):
                if node.get('t') == 'Ensure':
                    node['cond'] = self._rewrite_old(node['cond'], names)
                for v in node.values():
                    walk(v)
            elif isinstance(node, list):
                for v in node:
                    walk(v)
        walk(body)
        for nm in sorted(names):
            if nm not in self.param_types:
                raise FzError("old(%s): only a parameter can be captured at entry" % nm,
                              names[nm],
                              label='old(%s)' % nm,
                              help='old() snapshots a parameter at entry; for a '
                                   'local take the snapshot yourself before the '
                                   'statement that changes it',
                              notes=['`exists int before = x;` then compare in the '
                                     'ensure: `ensure x >= before;`',
                                     'old() works only inside an ensure'])
            t = self.param_types[nm]
            snap = '__old_' + nm
            self.old_map[nm] = snap
            self.emit('%s v_%s = v_%s;' % (ctype(t), snap, nm))
            env.put(snap, t)

    def fn_body(self, f):
        self.begin_fn(f['ret'], None, f['params'])
        self.curfile = f.get('file', self.fname)
        env = Env(self.genv)
        seen = set()
        for t, nm, ln in f['params']:
            if nm in seen: raise FzError("duplicate parameter '%s'" % nm, ln)
            seen.add(nm); env.put(nm, t)
        self._prepare_old(f['body'], env)
        self.block(f['body'], env)
        if f['ret'] == ('void',):
            self.emit_ensures()
            self.emit('return;')
        self.flush()
        ps = ', '.join('%s v_%s' % (ctype(t), nm) for t, nm, _ in f['params']) or 'void'
        out = ['static %s %s(%s) {' % (ctype(f['ret']), f.get('cname', 'fz_' + f['name']), ps)]
        out.extend(self.buf)
        out.append('}')
        return out

    def main_body(self):
        self.begin_fn(None, None)
        self.curfile = self.fname
        env = Env(self.genv)
        self.scopes = [[]]
        # a global is declared at file scope, so here it only gets its value
        for g in self.globals.values():
            if g['init'] is None:
                continue
            self.curfile = g.get('file', self.fname)
            self.stmt({'t': 'Exists', 'name': g['name'], 'type': g['type'],
                       'init': g['init'], 'line': g['line'],
                       'col': g.get('col', 0), 'global': True}, env)
        self.curfile = self.fname
        for st in self.main:
            self.curfile = st.get('file', self.fname)
            self.stmt(st, env)
        # auto-run main() if it was defined but never called at top level
        if 'main' in self.fn and not any(self._calls_main(st) for st in self.main):
            self.curfile = self.fname
            self.emit('fz_main();')
        self.emit_defers(self.scopes.pop())
        self.flush()
        out = ['static void fz_main_body(void) {']
        out.extend(self.buf)
        out.append('}')
        out.append('int main(int argc, char **argv) { fz_set_args(argc, argv); '
                   'fz_main_body(); fz_pool_shutdown(); fz_leak_report(); return 0; }')
        return out

    def _calls_main(self, node):
        if isinstance(node, dict):
            if node.get('t') == 'Call' and node.get('name') == 'main':
                return True
            return any(self._calls_main(v) for v in node.values())
        if isinstance(node, list):
            return any(self._calls_main(v) for v in node)
        return False

    # ---- statements
    def block(self, node, env):
        inner = Env(env)
        self.scopes.append([])
        for st in node['body']:
            self.stmt(st, inner)
        self.emit_defers(self.scopes.pop())

    def emit_defers(self, defers):
        """run deferred blocks in reverse order, innermost scope first"""
        for d, denv in reversed(defers):
            self.emit('{ /* defer */')
            self.ind += 1
            for st in d['body']['body']:
                self.stmt(st, denv)
            self.flush()
            self.ind -= 1
            self.emit('}')

    def emit_ensures(self):
        for node, env in self.ensures:
            c, ct, tmp = self.expr(node['cond'], env)
            self.need(c, node['cond'])
            if tmp: self.escape(tmp)
            msg = 'ensure failed: %s' % node['text']
            self.emit('if (!(%s)) fz_panic(%s, "%s", %d);'
                      % (c, cstr(msg), self.srcname(), node['line']))
        self.flush()

    def release_loop_temps(self, min_depth):
        """free the owned forall iterators of every loop at or inside
        `min_depth`.  A `return` out of a forall used to leave its range()
        array allocated: the loop only freed it after its body finished."""
        for depth, name, t in reversed(self.loop_temps):
            if depth >= min_depth:
                self.emit(free_stmt(name, t))

    def unwind_defers(self, down_to=0):
        """emit every defer from the innermost scope out to (and including) down_to"""
        for sc in reversed(self.scopes[down_to:]):
            self.emit_defers(list(sc))

    def stmt(self, node, env):
        k = node['t']
        self.temps = []
        self.mark(node)

        if k == 'Block':
            self.emit('{'); self.ind += 1
            self.block(node, env)
            self.ind -= 1; self.emit('}')

        elif k == 'Exists':
            # two `exists` of the same name in one block both emit `v_name`,
            # and C refuses the second - so refuse it here, with the line of
            # the first one
            if node['name'] in env.vars:
                first = env.decl.get(node['name'])
                raise FzError("'%s' is declared twice in this block"
                              % node['name'], node['line'],
                              col=node.get('ncol') or node.get('col', 0),
                              label='redeclared', width=len(node['name']),
                              help='give the second one a different name',
                              notes=['the first one is on line %d' % first
                                     if first else
                                     'both are in the same block, so both would '
                                     'compile to the same C variable'])
            env.decl[node['name']] = node['line']
            t = node['type']
            if t[0] == 'task':
                init = node['init']
                if init is None:
                    raise FzError("a task needs a job: exists task t = work(x);  "
                                  "(it does not start until send_off(t) or wait(t))",
                                  node['line'])
                if init.get('t') == 'HorsebackCall':
                    # horseback(work, x) starts at once and hands back the
                    # handle; horseback(t) hands back the task it was given.
                    call, tsk = self.horseback_parts(init, env)
                    if tsk is None:
                        lines, tt, tv = self.build_job(call, node, env,
                                                       detached=False, launch=True)
                        for ln in lines:
                            self.emit(ln)
                        self.emit_decl(node, tt[2] + ' *', tv)
                    else:
                        c, tt, _ = self.expr(tsk, env)
                        self.need(c, tsk)
                        if tt[0] != 'task':
                            raise FzError("horseback(...) needs a procedure or a task",
                                          init['line'])
                        self.emit_decl(node, ctype(tt), c)
                    env.put(node['name'], tt)
                    self.flush()
                    return
                builds = init.get('t') in ('TaskExpr', 'HorsebackExpr') or (
                    init.get('t') == 'Call' and init.get('name') in self.fn)
                if builds:
                    eager = init['t'] == 'HorsebackExpr'
                    call = init if init['t'] == 'Call' else init['call']
                    lines, tt, tv = self.build_job(
                        call, node, env, detached=False, launch=eager,
                        how='horseback' if eager else 'a task')
                    for ln in lines:
                        self.emit(ln)
                    self.emit_decl(node, tt[2] + ' *', tv)
                else:
                    # already a task: taking one out of a task[] array, say
                    c, tt, _ = self.expr(init, env)
                    self.need(c, init)
                    if tt[0] != 'task':
                        raise FzError("a task is built from a procedure call: "
                                      "exists task t = work(x);  or taken from a "
                                      "task[], not from %s" % tname(tt), node['line'])
                    if is_owned(tt):
                        c = self.unborrow(c, tt, init, node['line'], 'another task')
                    self.emit_decl(node, ctype(tt), c)
                env.put(node['name'], tt)
                self.flush()
                return
            if node['init'] is None:
                if t[0] == 'map':
                    self.emit_decl(node, 'FzMap *',
                                   'fz_map_new(%s, %s)' % (map_kkind(t), map_vkind(t)))
                elif t not in (('int',), ('bool',), ('float',),
                               ('uint',), ('uint64',), ('uint128',)):
                    raise FzError("a %s must be given a value when it exists" % tname(t), node['line'])
                else:
                    self.emit_decl(node, ctype(t),
                                   '0.0' if t == ('float',) else '0')
            else:
                c, ct, tmp = self.expr(node['init'], env, t)
                self.need(c, node['init'])
                # `exists task[] ts = [horseback ...]`: adopt the literal's
                # concrete result type over the declared unbound `task[]` one,
                # so a later wait(t) knows what it returns.
                if (t[0] == 'array' and t[1][0] == 'task' and t[1][1] == ('void',)
                        and ct[0] == 'array' and ct[1][0] == 'task'
                        and ct[1][1] != ('void',)):
                    t = ct
                if not assignable(t, ct):
                    e = FzError("'%s' exists as %s, but you gave it %s"
                                % (node['name'], tname(t), tname(ct)), node['line'],
                                label='%s' % tname(ct),
                                help='`%s` was declared %s, so it takes a %s'
                                     % (node['name'], tname(t), tname(t)))
                    gap = []
                    if ct[0] == 'class' and t[0] == 'class':
                        gap = self.trait_gap(ct[1], t[1])
                    if gap:
                        e.help = (['`%s` cannot be used as `%s` yet:' % (ct[1], t[1])]
                                  + ['  - ' + g for g in gap])
                        e.notes.append('a skeleton becomes usable as a trait once it '
                                       'has every procedure the trait lists, overt, '
                                       'with the same parameters and return type')
                    elif t[0] in ('int', 'float', 'string', 'bool'):
                        e.notes.append('convert it first: `to_string(n)` turns a '
                                       'number into a string')
                    raise e
                c = widen(c, ct, t)
                if is_owned(t) and tmp is None:
                    c = self.unborrow(c, t, node['init'], node['line'], 'another variable')
                self.emit_decl(node, ctype(t), c)
                if tmp: self.escape(tmp)
            env.put(node['name'], t)
            if node.get('nocheck'):
                if t[0] != 'array' and t != ('bytes',):
                    raise FzError('nocheck is only for arrays and bytes, not %s'
                                  % tname(t), node['line'],
                                  help='nocheck drops the bounds check on a[i], '
                                       'so the variable has to be indexable')
                env.mark_nocheck(node['name'])
            if t[0] == 'array' and arr_kind(t) in COW_KINDS:
                self.owned_arrays.add('v_' + node['name'])
            if t == ('bytes',):
                self.owned_arrays.add('v_' + node['name'])
            self.flush()

        elif k == 'Horseback':
            lines, tt, tv = self.build_job(node['call'], node, env, detached=True)
            for ln in lines:
                self.emit(ln)

        elif k == 'HorsebackCallStmt':
            # `horseback(work, x);` as a statement is fire-and-forget, exactly
            # like `horseback work(x);`.  `horseback(t);` starts a stored task.
            call, tsk = self.horseback_parts(node, env)
            if tsk is not None:
                c, t, _ = self.expr({'t': 'Call', 'name': 'send_off',
                                     'args': [tsk], 'line': node['line']}, env)
            else:
                lines, tt, tv = self.build_job(call, node, env, detached=True)
                for ln in lines:
                    self.emit(ln)

        elif k == 'Assign':
            # the target's type is known first, so an empty [] on the right of
            # an assignment has a shape to take
            tgt = node['target']
            want = None
            pre = None
            if tgt['t'] == 'Var':
                _slot = env.get(tgt['name'])
                if _slot is not None:
                    want = _slot[0]
            elif tgt['t'] == 'Field':
                # a field target knows its type as well as a variable does:
                # read the skeleton first so `my.tasks = []` has a shape for
                # the [] to take. The branch below reuses what we read here.
                oc, ot, otmp = self.expr(tgt['obj'], env)
                self.need(oc, tgt['obj'])
                if ot[0] == 'class':
                    _fs = self.field_of(ot[1], tgt['name'], node['line'])
                    self.check_vis(_fs, ot[1], env, node['line'])
                    want = _fs['type']
                    pre = (oc, ot, otmp)
            elif tgt['t'] == 'Index':
                # same for an element: the container says what goes in it
                oc, ot, otmp = self.expr(tgt['obj'], env)
                self.need(oc, tgt['obj'])
                if ot[0] == 'array':
                    want = ot[1]
                elif ot[0] == 'map':
                    want = ot[2]
                pre = (oc, ot, otmp)
            c, ct, tmp = self.expr(node['value'], env, want)
            self.need(c, node['value'])
            alias = node['value'] == tgt          # x = x, d.f = d.f, a[i] = a[i]
            if tgt['t'] == 'Var':
                slot = env.get(tgt['name'])
                if slot is None:
                    raise self.no_name(tgt['name'], node['line'], env,
                                       declaring=True, col=tgt.get('col', 0))
                tt, cn = slot
                if not assignable(tt, ct):
                    raise FzError("cannot put %s into %s '%s'"
                                  % (tname(ct), tname(tt), tgt['name']), node['line'],
                                  label='%s' % tname(ct),
                                  help='`%s` was declared %s, and a variable keeps '
                                       'its type for its whole life'
                                       % (tgt['name'], tname(tt)),
                                  notes=['convert first: `to_string(n)` turns a number '
                                         'into a string'])
                if is_owned(tt) and not alias:
                    if self.is_elem(node['value']) and tmp is None:
                        c = self.unborrow(widen(c, ct, tt), tt, node['value'],
                                          node['line'], 'a variable')
                    elif tmp is not None:
                        self.escape(tmp)      # the variable now owns it
                    else:
                        dup = self.copy_of(widen(c, ct, tt), tt)
                        if dup is not None:
                            c = dup           # a borrowed value is copied
                        elif self.is_var(node['value']):
                            self.mark_moved(node['value'], node['line'])
                    self.emit(free_stmt(cn, tt))
                self.emit('%s = %s;' % (cn, widen(c, ct, tt)))
            elif tgt['t'] == 'Field':
                if pre is not None:
                    oc, ot, otmp = pre
                else:
                    oc, ot, otmp = self.expr(tgt['obj'], env)
                    self.need(oc, tgt['obj'])
                if ot[0] != 'class':
                    raise FzError("only a skeleton has fields", node['line'])
                fs = self.field_of(ot[1], tgt['name'], node['line'])
                self.check_vis(fs, ot[1], env, node['line'])
                if not assignable(fs['type'], ct):
                    raise FzError("field '%s' is %s, not %s"
                                  % (tgt['name'], tname(fs['type']), tname(ct)), node['line'])
                c = widen(c, ct, fs['type'])
                o = self.materialize(oc, ot)
                if is_owned(fs['type']) and not alias:
                    if self.is_elem(node['value']) and tmp is None:
                        c = self.unborrow(c, fs['type'], node['value'],
                                          node['line'], 'a field')
                    elif tmp is not None:
                        self.escape(tmp)      # the field now owns it
                    else:
                        dup = self.copy_of(c, fs['type'])
                        if dup is not None:
                            c = dup           # a borrowed value is copied
                        elif self.is_var(node['value']):
                            self.mark_moved(node['value'], node['line'], 'a field')
                    self.emit(free_stmt('%s->f_%s' % (o, tgt['name']), fs['type']))
                self.emit('%s->f_%s = %s;' % (o, tgt['name'], c))
            elif tgt['t'] == 'Index':
                if pre is not None:
                    oc, ot, otmp = pre
                else:
                    oc, ot, otmp = self.expr(tgt['obj'], env)
                    self.need(oc, tgt['obj'])
                if ot[0] == 'map':
                    if not assignable(ot[2], ct):
                        raise FzError("a %s holds %s, not %s"
                                      % (tname(ot), tname(ot[2]), tname(ct)), node['line'])
                    ic, it_, _ = self.expr(tgt['idx'], env)
                    if not assignable(ot[1], it_):
                        raise FzError("a map key is %s, not %s"
                                      % (tname(ot[1]), tname(it_)), node['line'])
                    o = self.materialize(oc, ot)
                    kc = widen(ic, it_, ot[1])
                    self.emit('fz_map_set_%s_%s(%s, %s, %s);'
                              % (map_ksuf(ot), map_vsuf(ot), o, kc, widen(c, ct, ot[2])))
                    if tmp: self.escape(tmp)
                    self.flush()
                    return
                if ot[0] == 'bytes':
                    if ct != ('int',):
                        raise FzError('a byte holds an int from 0 to 255, not %s'
                                      % tname(ct), node['line'],
                                      label='%s' % tname(ct),
                                      help='bytes elements are ints: write '
                                           '`b[i] = to_int(x)` or `b[i] = 65`',
                                      notes=['a byte value is checked at run time: '
                                             '0 to 255'])
                    ic, it_, _ = self.expr(tgt['idx'], env)
                    if it_ != ('int',):
                        raise FzError("an index must be int, not %s" % tname(it_),
                                      node['line'])
                    o = self.bytes_mut(tgt['obj'], ot, oc)
                    iv = self.materialize(ic, ('int',))
                    self.emit('fz_bytes_put(%s, %s, %s, "%s", %d);'
                              % (o, iv, c, self.srcname(), node['line']))
                    if tmp: self.escape(tmp)
                    self.flush()
                    return
                if ot[0] != 'array':
                    raise FzError("only an array, a bytes or a map can be indexed", node['line'])
                if not assignable(ot[1], ct):
                    raise FzError("array holds %s, not %s" % (tname(ot[1]), tname(ct)), node['line'])
                c = widen(c, ct, ot[1])
                ic, it_, itmp = self.expr(tgt['idx'], env)
                if it_ != ('int',):
                    raise FzError("an index must be int, not %s" % tname(it_), node['line'])
                o = self.prep_mut(tgt['obj'], ot, oc)
                iv = self.materialize(ic, ('int',))
                if idx_nocheck_node(tgt, env):
                    slot = '%s->d[%s]' % (o, iv)
                else:
                    slot = '%s->d[fz_check_index(%s, %s->len, "%s", %d)]' % (
                        o, iv, o, self.srcname(), node['line'])
                if self.is_elem(node['value']) and tmp is None:
                    c = self.unborrow(c, ot[1], node['value'], node['line'], 'an array element')
                if is_owned(ot[1]) and not alias:
                    self.emit(free_stmt(slot, ot[1]))
                self.emit('%s = %s;' % (slot, c))
            else:
                raise FzError('cannot assign to that', node['line'])
            if tmp: self.escape(tmp)
            self.flush()

        elif k == 'Compound':
            tgt, op = node['target'], node['op']
            if tgt['t'] == 'Var':
                slot = env.get(tgt['name'])
                if slot is None:
                    raise self.no_name(tgt['name'], node['line'], env,
                                       declaring=True, col=tgt.get('col', 0))
                tt, lv = slot
            elif tgt['t'] == 'Field':
                oc, ot, _ = self.expr(tgt['obj'], env)
                self.need(oc, tgt['obj'])
                if ot[0] != 'class':
                    raise FzError('only a skeleton has fields', node['line'])
                f = self.field_of(ot[1], tgt['name'], node['line'])
                self.check_vis(f, ot[1], env, node['line'])
                lv = '%s->f_%s' % (self.materialize(oc, ot), tgt['name'])
                tt = f['type']
            elif tgt['t'] == 'Index':
                oc, ot, _ = self.expr(tgt['obj'], env)
                self.need(oc, tgt['obj'])
                if ot[0] == 'bytes':
                    if op not in ('+', '-', '*', '/', '%', '&', '|', '^^', '<<', '>>'):
                        raise FzError('%s= cannot be done to a byte' % op, node['line'],
                                      label='%s= on a byte' % op,
                                      help='a byte takes += -= *= /= %%= and the '
                                           'bitwise forms &= |= ^^= <<= >>=')
                    ic, it_, _ = self.expr(tgt['idx'], env)
                    if it_ != ('int',):
                        raise FzError("an index must be int, not %s" % tname(it_),
                                      node['line'])
                    c, ct, tmp = self.expr(node['value'], env)
                    self.need(c, node['value'])
                    if ct not in (('int',), ('int64',), ('int128',),
                                  ('uint',), ('uint64',), ('uint128',)):
                        raise FzError('a byte holds an int from 0 to 255, not %s'
                                      % tname(ct), node['line'],
                                      label='%s' % tname(ct),
                                      help='the right-hand side of %s= must be an int'
                                           % op)
                    o = self.bytes_mut(tgt['obj'], ot, oc)
                    iv = self.materialize(ic, ('int',))
                    cur = 'fz_bytes_at(%s, %s, "%s", %d)' % (o, iv, self.srcname(), node['line'])
                    if op == '/':
                        val = 'fz_div(%s, (int)(%s), "%s", %d)' % (cur, c, self.srcname(), node['line'])
                    elif op == '%':
                        val = 'fz_mod(%s, (int)(%s), "%s", %d)' % (cur, c, self.srcname(), node['line'])
                    else:
                        cop = {'^^': '^'}.get(op, op)
                        val = '((int)(%s) %s (int)(%s))' % (cur, cop, c)
                    self.emit('fz_bytes_put(%s, %s, %s, "%s", %d);'
                              % (o, iv, val, self.srcname(), node['line']))
                    if tmp: self.escape(tmp)
                    self.flush()
                    return
                if ot[0] != 'array':
                    raise FzError('only an array can be indexed', node['line'])
                ic, it_, _ = self.expr(tgt['idx'], env)
                if it_ != ('int',):
                    raise FzError('an index must be int, not %s' % tname(it_), node['line'])
                o = self.prep_mut(tgt['obj'], ot, oc)
                iv = self.materialize(ic, ('int',))
                if idx_nocheck_node(tgt, env):
                    lv = '%s->d[%s]' % (o, iv)
                else:
                    lv = '%s->d[fz_check_index(%s, %s->len, "%s", %d)]' % (
                        o, iv, o, self.srcname(), node['line'])
                tt = ot[1]
            else:
                raise FzError('cannot assign to that', node['line'])
            c, ct, tmp = self.expr(node['value'], env, tt)
            self.need(c, node['value'])
            if tt == ('bytes',) and op == '+':
                if ct != ('bytes',):
                    raise FzError('cannot append %s to a bytes' % tname(ct), node['line'],
                                  label='%s' % tname(ct),
                                  help='+= on a bytes takes another bytes; for one '
                                       'byte write b.push(v)',
                                  notes=['for a string write b += to_bytes(s)'])
                self.emit('fz_bytes_concat(%s, %s);' % (lv, self.materialize(c, ct)))
            elif tt == ('bytes',):
                raise FzError('%s= cannot be done to a bytes' % op, node['line'],
                              label='%s= on a bytes' % op,
                              help='a bytes takes += (append another bytes) and '
                                   'nothing else',
                              notes=['to fill it write b.fill(0), to resize it '
                                     'b.resize(n)'])
            elif tt == ('string',) and op == '+':
                if ct not in (('string',), ('int',), ('bool',), ('float',),
                              ('int64',), ('uint',), ('uint64',), ('uint128',)):
                    raise FzError('cannot join %s onto a string' % tname(ct), node['line'])
                fn = {('string',): 'fz_str_append_ss', ('int',): 'fz_str_append_si',
                      ('int64',): 'fz_str_append_s64', ('bool',): 'fz_str_append_sb',
                      ('float',): 'fz_str_append_sf',
                      ('uint',): 'fz_str_append_su', ('uint64',): 'fz_str_append_su64',
                      ('uint128',): 'fz_str_append_su128'}[ct]
                # append grows the buffer in place when it can, so a loop of
                # appends is linear rather than quadratic
                self.emit('%s = %s(%s, %s);' % (lv, fn, lv, c))
            elif op in ('&', '|', '^^', '<<', '>>'):
                ints = (('int',), ('int64',), ('int128',),
                        ('uint',), ('uint64',), ('uint128',))
                if op in ('&', '|', '^^') and tt == ('bool',):
                    if ct != ('bool',):
                        raise FzError('%s= on a bool needs a bool, got %s'
                                      % (op, tname(ct)), node['line'],
                                      label='%s= by %s' % (op, tname(ct)),
                                      help='&= |= ^^= work on two bools or on two '
                                           'integers - not on one of each',
                                      notes=['compare first: `flag %s= (x > 0)`' % op])
                    self.emit('%s = (%s) %s (%s);'
                              % (lv, lv, {'&': '&', '|': '|', '^^': '!='}[op], c))
                elif tt not in ints:
                    raise FzError('%s= needs an integer, not %s'
                                  % (op, tname(tt)), node['line'],
                                  label='%s= on %s' % (op, tname(tt)),
                                  help='bitwise assignment works on int, int64 and '
                                       'int128; &= |= ^^= also work on bool')
                elif op in ('<<', '>>'):
                    if ct not in (('int',), ('int64',), ('int128',),
                                  ('uint',), ('uint64',), ('uint128',)):
                        raise FzError('the shift count must be an integer, got %s'
                                      % tname(ct), node['line'],
                                      label='%s= by %s' % (op, tname(ct)),
                                      help='write the count as an int, as in '
                                           '`x %s= 3`' % op)
                    fn = {('int',): ('fz_shl', 'fz_shr'),
                          ('int64',): ('fz_shl64', 'fz_shr64'),
                          ('int128',): ('fz_shl128', 'fz_shr128'),
                          ('uint',): ('fz_shl_u32', 'fz_shr_u32'),
                          ('uint64',): ('fz_shl_u64', 'fz_shr_u64'),
                          ('uint128',): ('fz_shl_u128', 'fz_shr_u128')}[tt]
                    self.emit('%s = %s(%s, (long long)(%s), "%s", %d);'
                              % (lv, fn[0 if op == '<<' else 1], lv, c,
                                 self.srcname(), node['line']))
                else:
                    if ct not in ints:
                        raise FzError('%s= needs an integer on the right, got %s'
                                      % (op, tname(ct)), node['line'],
                                      label='%s= by %s' % (op, tname(ct)),
                                      help='bitwise %s= works on int, int64 and '
                                           'int128 - convert with to_int() or '
                                           'to_int64() first' % op)
                    self.emit('%s = %s %s (%s);'
                              % (lv, lv, {'&': '&', '|': '|', '^^': '^'}[op], c))
            elif tt not in (('int',), ('int64',), ('int128',), ('float',),
                            ('uint',), ('uint64',), ('uint128',)):
                raise FzError('%s= only works on numbers and strings, not %s'
                              % (op, tname(tt)), node['line'],
                              label='%s= on %s' % (op, tname(tt)),
                              help='compound assignment needs a number, a string '
                                   '(+= only) or a bool (&= |= ^^=)')
            elif not assignable(tt, ct):
                raise FzError('cannot put %s into %s' % (tname(ct), tname(tt)),
                              node['line'], label='%s' % tname(ct),
                              help='the container holds %s, so only %s fits'
                                   % (tname(tt), tname(tt)),
                              notes=['an array is fixed to one element type for its '
                                     'whole life'])
            elif tt == ('float',):
                self.emit('%s = %s %s (double)(%s);' % (lv, lv, op, c))
            elif op == '+':
                self.emit('%s = %s + %s;' % (lv, lv, c))
            elif op == '-':
                self.emit('%s = %s - %s;' % (lv, lv, c))
            elif op == '*':
                self.emit('%s = %s * %s;' % (lv, lv, c))
            else:
                if tt == ('int128',):
                    fn = 'fz_i128div' if op == '/' else 'fz_i128mod'
                elif tt == ('int64',):
                    fn = 'fz_i64div' if op == '/' else 'fz_i64mod'
                elif tt == ('uint128',):
                    fn = 'fz_u128div' if op == '/' else 'fz_u128mod'
                elif tt == ('uint64',):
                    fn = 'fz_u64div' if op == '/' else 'fz_u64mod'
                elif tt == ('uint',):
                    fn = 'fz_u32div' if op == '/' else 'fz_u32mod'
                else:
                    fn = 'fz_div' if op == '/' else 'fz_mod'
                self.emit('%s = %s(%s, %s, "%s", %d);'
                          % (lv, fn, lv, c, self.srcname(), node['line']))
            # NOT escape(tmp): a compound assignment only READS the value
            # (fz_concat_ss copies the bytes), so the temporary is still ours
            # to free. Leaving it in self.temps lets flush() release it.
            self.flush()

        elif k == 'ExprStmt':
            c, ct, tmp = self.expr(node['e'], env)
            if c is not None and ct != ('void',):
                self.emit('(void)(%s);' % c)
            self.flush()

        elif k == 'If':
            c, ct, _ = self.expr(node['cond'], env)
            self.need(c, node['cond'])
            if ct != ('bool',):
                raise FzError("if needs a bool, got %s" % tname(ct), node['line'],
                              label='%s, not bool' % tname(ct),
                              help='compare it: `if (x == 0)`, `if (s == "")`, `if (!b)`',
                              notes=['there is no truthiness here - a number is not a '
                                     'condition, and neither is a string',
                                     '`=` assigns, `==` compares'])
            tv = self.newtmp('c')
            self.emit('int %s = %s;' % (tv, c))
            self.flush()
            self.emit('if (%s) {' % tv); self.ind += 1
            self.block(node['then'], env)
            self.ind -= 1; self.emit('}')
            if node['else']:
                self.emit('else {'); self.ind += 1
                self.block(node['else'], env)
                self.ind -= 1; self.emit('}')

        elif k == 'While':
            self.emit('while (1) {'); self.ind += 1
            c, ct, _ = self.expr(node['cond'], env)
            self.need(c, node['cond'])
            if ct != ('bool',):
                raise FzError("while needs a bool, got %s" % tname(ct), node['line'],
                              label='%s, not bool' % tname(ct),
                              help='compare it: `while (x < 10)`, or loop with '
                                   '`forall i in range(0, n)`',
                              notes=['`=` assigns, `==` compares'])
            tv = self.newtmp('c')
            self.emit('int %s = %s;' % (tv, c))
            self.flush()
            self.emit('if (!%s) break;' % tv)
            self.loops += 1
            self.loop_kinds.append('while')
            self.loop_depths.append(len(self.scopes))
            self.block(node['body'], env)
            self.loop_depths.pop()
            self.loop_kinds.pop()
            self.loops -= 1
            self.ind -= 1; self.emit('}')

        elif k == 'For':
            # for (init; cond; step) body.  Emitted as an infinite loop with
            # the condition checked at the top, because the condition may need
            # statements of its own (a call, a length read).  `continue` jumps
            # to a label placed just before the step, so it behaves like C's.
            lbl = self.newtmp('step')
            inner = Env(env)
            ini = node['init']
            if ini is not None and ini['t'] == 'Exists' and env.get(ini['name']) is not None:
                # the counter lives in a scope of its own, but every variable
                # in a procedure compiles to one C name, so shadowing an outer
                # name would be a redefinition in C
                raise FzError("the loop counter '%s' is already declared"
                              % ini['name'], ini['line'],
                              col=ini.get('ncol') or 0,
                              label='already in scope',
                              width=len(ini['name']),
                              help='give it a new name, or reuse the old one: '
                                   '`for (i = 0; i < n; i = i + 1)`')
            self.scopes.append([])
            # a C block of its own, so two loops may each declare `i`
            self.emit('{'); self.ind += 1
            if node['init'] is not None:
                self.stmt(node['init'], inner)
            self.emit('for (;;) {')
            self.ind += 1
            if node['cond'] is not None:
                c, ct, tmp = self.expr(node['cond'], inner)
                self.need(c, node['cond'])
                if ct != ('bool',):
                    raise FzError("for needs a bool condition, got %s" % tname(ct),
                                  node['cond']['line'],
                                  label='%s, not bool' % tname(ct),
                                  help='compare it: `for (exists int i = 0; i < 10; i = i + 1)`')
                tv = self.newtmp('c')
                self.emit('int %s = %s;' % (tv, c))
                if tmp: self.flush()
                self.emit('if (!%s) break;' % tv)
            self.loops += 1
            self.loop_kinds.append('for')
            self.for_labels.append(lbl)
            self.loop_depths.append(len(self.scopes))
            self.block(node['body'], inner)
            self.loop_depths.pop()
            self.for_labels.pop()
            self.loop_kinds.pop()
            self.loops -= 1
            self.ind -= 1
            self.emit('%s: ;' % lbl)
            self.ind += 1
            if node['step'] is not None:
                self.stmt(node['step'], inner)
            self.ind -= 1
            self.emit('}')
            self.ind -= 1
            self.emit('}')
            self.emit_defers(self.scopes.pop())

        elif k == 'Forall':
            c, ct, tmp = self.expr(node['iter'], env)
            self.need(c, node['iter'])
            if ct[0] != 'array':
                raise FzError("forall needs an array, got %s" % tname(ct), node['line'])
            itv = self.newtmp('it')
            self.emit('%s %s = %s;' % (ctype(ct), itv, c))
            if tmp: self.escape(tmp)
            self.flush()
            elem = ct[1]
            idx = self.newtmp('i')
            self.emit('for (int %s = 0; %s < %s->len; %s++) {' % (idx, idx, itv, idx))
            self.ind += 1
            self.emit('%s v_%s = %s%s->d[%s];' % (ctype(elem), node['name'], elem_cast(elem), itv, idx))
            inner = Env(env); inner.put(node['name'], elem)
            self.loops += 1
            self.loop_kinds.append('forall')
            src = node['iter']
            self.iter_names.append(src['name'] if src['t'] == 'Var' else None)
            self.loop_depths.append(len(self.scopes))
            if tmp:
                self.loop_temps.append((len(self.loop_depths), itv, ct))
            self.block(node['body'], inner)
            if tmp:
                self.loop_temps.pop()
            self.loop_depths.pop()
            self.iter_names.pop()
            self.loop_kinds.pop()
            self.loops -= 1
            self.ind -= 1; self.emit('}')
            if tmp: self.emit(free_stmt(itv, ct))

        elif k == 'Return':
            if self.ret is None:
                raise FzError("return outside a procedure", node['line'])
            if node['e'] is None:
                if self.ret != ('void',):
                    raise FzError("this procedure must return %s" % tname(self.ret), node['line'])
                self.flush()
                self.emit_ensures()
                self.unwind_defers()
                self.release_loop_temps(0)
                self.emit('return;')
            else:
                c, ct, tmp = self.expr(node['e'], env, self.ret)
                self.need(c, node['e'])
                if ct != self.ret:
                    if assignable(self.ret, ct) and not is_owned(ct):
                        c = widen(c, ct, self.ret)
                    else:
                        raise FzError("this procedure returns %s, not %s"
                                      % (tname(self.ret), tname(ct)), node['line'])
                if tmp:
                    self.escape(tmp)
                elif ct == ('string',) and (
                        node['e']['t'] in ('Field', 'Index')
                        or (node['e']['t'] == 'Var'
                            and (node['e']['name'] in self.params
                                 or node['e']['name'] in self.borrowed))):
                    # a string we do not own - a parameter, a field, a match
                    # binding, an element - goes back as a copy, or the caller
                    # frees what this frame still holds. A local string is ours
                    # to hand over, and a literal is static, so both go as-is.
                    c = 'fz_str_copy(%s)' % c
                elif is_owned(ct) and (
                        (node['e']['t'] == 'Var' and node['e']['name'] in self.params)
                        or node['e']['t'] in ('Field', 'Index')):
                    # a parameter, a field and an element are all borrowed: hand
                    # the caller its own copy, or freeing the result frees what
                    # the callee still owns
                    dup = self.copy_of(c, ct, skel=True)
                    if dup is not None:
                        cp = self.newtmp('cp')
                        self.emit('%s %s = %s;' % (ctype(ct), cp, dup))
                        c = cp
                # Compute the value BEFORE releasing the temps: the expression
                # may well be built out of them (`return ok(s.substr(...))`),
                # and freeing first hands back a dangling pointer. flush() then
                # frees whatever is left over, which is exactly the ones the
                # value no longer needs.
                self.emit('%s __res = %s;' % (ctype(self.ret), c))
                self.flush()
                self.result_slot = (self.ret, '__res')
                self.emit_ensures()
                self.result_slot = None
                self.unwind_defers()
                self.release_loop_temps(0)
                self.emit('return __res;')

        elif k == 'Break':
            if self.loops == 0: raise FzError('break outside a loop', node['line'])
            self.unwind_defers(self.loop_depths[-1])
            self.release_loop_temps(self.loop_depths[-1])
            self.emit('break;')
        elif k == 'Continue':
            if self.loops == 0: raise FzError('continue outside a loop', node['line'])
            self.unwind_defers(self.loop_depths[-1])
            self.release_loop_temps(self.loop_depths[-1] + 1)
            if self.loop_kinds and self.loop_kinds[-1] == 'for':
                # a plain `continue` would skip the step and spin forever
                self.emit('goto %s;' % self.for_labels[-1])
            else:
                self.emit('continue;')
        elif k == 'Ensure':
            # a postcondition: registered here, checked at every exit
            if not self.release:
                self.ensures.append((node, env))

        elif k == 'Require':
            if self.release:
                return
            c, ct, tmp = self.expr(node['cond'], env)
            self.need(c, node['cond'])
            if ct != ('bool',):
                raise FzError('%s needs a bool, got %s' % (k.lower(), tname(ct)), node['line'])
            if tmp: self.escape(tmp)
            msg = '%s failed: %s' % (k.lower(), node['text'])
            self.emit('if (!(%s)) fz_panic(%s, "%s", %d);'
                      % (c, cstr(msg), self.srcname(), node['line']))
            self.flush()

        elif k == 'Match':
            c, t, tmp = self.expr(node['subj'], env)
            self.need(c, node['subj'])
            if t[0] != 'choice':
                raise FzError('match needs a choice value, not %s' % tname(t), node['line'])
            if tmp: self.escape(tmp)
            ch = self.ch[t[1]]
            sv = self.newtmp('m')
            self.emit('%s %s = %s;' % (ctype(t), sv, c))
            seen = set()
            self.emit('switch (%s.tag) {' % sv)
            self.ind += 1
            for arm in node['arms']:
                idx = None
                var = None
                for i, v in enumerate(ch['variants']):
                    if v['name'] == arm['variant']:
                        idx, var = i, v
                if var is None:
                    raise FzError("choice '%s' has no variant '%s'"
                                  % (ch['name'], arm['variant']), arm['line'])
                if var['name'] in seen:
                    raise FzError("match already handles '%s'" % var['name'], arm['line'])
                seen.add(var['name'])
                if len(arm['binds']) != len(var['fields']):
                    raise FzError("'%s' holds %d value(s), this arm binds %d"
                                  % (var['name'], len(var['fields']), len(arm['binds'])),
                                  arm['line'])
                self.emit('case %d: {' % idx)
                self.ind += 1
                inner = Env(env)
                for (ft, fn, _), bn in zip(var['fields'], arm['binds']):
                    self.emit('%s v_%s = %s.u.v_%s.%s;' % (ctype(ft), bn, sv, var['name'], fn))
                    inner.put(bn, ft)
                    self.borrowed.add(bn)     # owned by the choice, not by us
                self.scopes.append([])
                for st in arm['body']['body']:
                    self.stmt(st, inner)
                self.emit_defers(self.scopes.pop())
                self.flush()
                self.ind -= 1
                self.emit('} break;')
            missing = [v['name'] for v in ch['variants'] if v['name'] not in seen]
            if missing:
                raise FzError("match on '%s' does not handle: %s"
                              % (ch['name'], ', '.join(missing)), node['line'],
                              label='missing %s' % ', '.join(missing),
                              help='add %s to this match: %s'
                                   % ('an arm' if len(missing) == 1 else 'arms',
                                      ' '.join('%s { ... }'
                                               % ('| ' + v if i == 0 else v)
                                               for i, v in enumerate(missing))),
                              notes=['a match on a choice has to cover every '
                                     'variant - that is what makes it total',
                                     '`%s` has: %s'
                                     % (ch['name'],
                                        ', '.join(v['name'] for v in ch['variants']))])
            self.ind -= 1
            self.emit('}')

        elif k == 'Try':
            self.try_n = getattr(self, 'try_n', 0) + 1
            n = self.try_n
            var = node['var']
            self.emit('{')
            self.ind += 1
            self.emit('FzCatch __fzc%d;' % n)
            self.emit('__fzc%d.prev = fz_catch_top;' % n)
            self.emit('fz_catch_top = &__fzc%d;' % n)
            self.emit('if (setjmp(__fzc%d.jb) == 0) {' % n)
            self.ind += 1
            self.block(node['body'], env)
            self.emit('fz_catch_top = __fzc%d.prev;' % n)
            self.ind -= 1
            self.emit('} else {')
            self.ind += 1
            self.emit('fz_catch_top = __fzc%d.prev;' % n)
            cenv = Env(env)
            if var:
                self.emit('FzString __fze%d;' % n)
                self.emit('__fze%d.data = __fzc%d.msg;' % (n, n))
                self.emit('__fze%d.len = (int)strlen(__fzc%d.msg);' % (n, n))
                self.emit('FzString *v_%s = &__fze%d;' % (var, n))
                cenv.put(var, ('string',))
                cenv.decl[var] = node['line']
                self.catch_vars = getattr(self, 'catch_vars', set())
                self.catch_vars.add(var)
            self.block(node['cbody'], cenv)
            if var:
                self.catch_vars.discard(var)
            self.ind -= 1
            self.emit('}')
            self.ind -= 1
            self.emit('}')

        elif k == 'Defer':
            if not self.scopes:
                raise FzError('defer outside a block', node['line'])
            self.scopes[-1].append((node, env))

        else:
            raise FzError('unknown statement %r' % k, node.get('line', 0))

    # ---- lookups
    def field_of(self, skname, fname, line, col=0):
        s = self.sk.get(skname)
        if s is None:
            raise FzError("there is no skeleton called '%s'" % skname, line, col,
                          help=did_you_mean(skname, list(self.sk)))
        for f in s['fields']:
            if f['name'] == fname: return f
        raise FzError("skeleton '%s' has no field '%s'" % (skname, fname), line, col,
                      label='no such field', width=len(fname),
                      help=did_you_mean(fname, [f['name'] for f in s['fields']]),
                      notes=['`%s` has the fields %s'
                             % (skname, ', '.join(f['name'] for f in s['fields']) or '(none)')])

    def method_of(self, skname, mname, line, col=0):
        s = self.sk.get(skname)
        if s is None:
            raise FzError("there is no skeleton called '%s'" % skname, line, col,
                          help=did_you_mean(skname, list(self.sk)))
        for m in s['methods']:
            if m['name'] == mname: return m
        raise FzError("skeleton '%s' has no procedure '%s'" % (skname, mname), line, col,
                      label='no such procedure', width=len(mname),
                      help=did_you_mean(mname, [m['name'] for m in s['methods']]),
                      notes=['`%s` has the procedures %s'
                             % (skname, ', '.join(m['name'] for m in s['methods']) or '(none)')])

    def skel_to_string(self, t, c, node):
        """The printable face of a skeleton.

        print/println/to_string on a skeleton call that skeleton's own
        'to_string(): string'. This is the language's one designated public
        member: it is deliberately exempt from hermetic, because an object
        that cannot be printed from outside is useless, and the class author
        decides what it exposes by writing the body.
        """
        skname = t[1]
        s = self.sk.get(skname)
        if s is None:
            raise FzError("there is no skeleton called '%s'" % skname, node['line'])
        m = next((cand for cand in s['methods'] if cand['name'] == 'to_string'), None)
        if m is None:
            raise FzError("skeleton '%s' cannot be printed - it has no "
                          "'to_string(): string' procedure" % skname, node['line'])
        if m['params']:
            raise FzError("'%s.to_string' must take no arguments to be used by "
                          "print, println or to_string" % skname, node['line'])
        if m['ret'] != ('string',):
            raise FzError("'%s.to_string' must return a string, not %s"
                          % (skname, tname(m['ret'])), node['line'])
        tv, _, _ = self.hold('%s_to_string(%s)' % (skname, c), ('string',))
        return tv


    def vis_ok(self, item, what, line):
        """hermetic declarations belong to one file and are invisible outside it."""
        if item.get('vis') != 'hermetic':
            return
        home = item.get('file', self.fname)
        if home != self.curfile:
            raise FzError("%s '%s' is hermetic - only code in %s may use it"
                          % (what, item['name'], os.path.basename(home)), line)

    def check_vis(self, member, skname, env, line):
        if member.get('vis', 'hermetic') == 'hermetic' and env.clsname() != skname:
            what = 'field' if 'type' in member else 'procedure'
            raise FzError("%s '%s' of skeleton '%s' is hermetic - only %s's own procedures "
                          "may touch it (say overt if you want it open)"
                          % (what, member['name'], skname, skname), line)

    # ---- expressions -> (code, type, owned_temp)
    def expr(self, node, env, want=None):
        """compile an expression.

        `want` is the type the context has already committed to, when it knows
        one - a declared variable, an argument, a return. It exists so that an
        empty [] has something to be: without it there is no element to look at
        and the literal cannot say what it holds.
        """
        k = node['t']

        if k == 'Int':
            v = node['v']
            sfx = node.get('ty')
            if (sfx is None and want is not None and len(want) == 1
                    and want[0] in INT_LIMITS and v <= INT_LIMITS[want[0]]):
                # no suffix, and the context has already said what the literal
                # is: it takes that type when the value fits. This is what
                # lets `exists x: uint64 = 5;` and `f(5)` for a uint64
                # parameter work without writing 5u64 every time.
                sfx = want[0]
            if sfx is not None:
                lim = INT_LIMITS[sfx]
                if v > lim:
                    raise FzError('integer literal %d does not fit in %s' % (v, sfx),
                                  node['line'], label='%s' % sfx,
                                  help='the largest %s is %d' % (sfx, lim),
                                  notes=['give it a suffix that can hold it: '
                                         'i64, i128, u64 or u128'])
                return (int_lit_c(v, sfx), (sfx,), None)
            if v > 170141183460469231731687303715884105727:
                raise FzError('integer literal %d does not fit in int128' % v,
                              node['line'],
                              help='the largest int128 is '
                                   '170141183460469231731687303715884105727')
            if v > 9223372036854775807:
                # too big for a C long long literal, so build it from two halves
                # at compile time: hi << 64 + lo. Still a constant expression.
                return ('(((fz_i128)%dLL << 64) + (fz_i128)%dULL)'
                        % (v >> 64, v & 0xFFFFFFFFFFFFFFFF), ('int128',), None)
            ty = ('int64',) if v > 2147483647 else ('int',)
            return (str(v), ty, None)
        if k == 'Float':
            if node.get('ty') == 'float128':
                return (node['v'] + 'L', ('float128',), None)
            return (node['v'], ('float',), None)
        if k == 'Bool': return ('1' if node['v'] else '0', ('bool',), None)
        if k == 'Str': return (self.lit(node['v']), ('string',), None)
        if k == 'BytesLit':
            # a fresh heap copy of the literal's bytes: `b"..."` is an owned,
            # mutable value, not the read-only static FzString a "..." is
            return self.hold('fz_bytes_from(%s, %d)'
                             % (cstr(node['v']), len(sbytes(node['v']))),
                             ('bytes',))

        if k == 'Var':
            if node['name'] == 'result' and self.result_slot is not None:
                return (self.result_slot[1], self.result_slot[0], None)
            slot = env.get(node['name'])
            if slot is None:
                raise self.no_name(node['name'], node['line'], env,
                                   col=node.get('col', 0))
            return (slot[1], slot[0], None)

        if k == 'HorsebackCall':
            return self.horseback_fn(node, env)

        if k in ('HorsebackExpr', 'TaskExpr'):
            # `horseback f(x)` used as a value is a captured job that starts at
            # once; `task f(x)` is the same job, built and not started. Either
            # way it is wrapped in a uniform handle, so it can be pushed into a
            # task[] array, sent off later and waited on with `wait(t)`.
            eager = k == 'HorsebackExpr'
            lines, tt, tv = self.build_job(node['call'], node, env, detached=False,
                                           launch=eager,
                                           how='horseback' if eager else 'a task')
            for ln in lines:
                self.emit(ln)
            rt, jn = tt[1], tt[2]
            h = self.newtmp('task')
            self.emit('FzTaskH *%s = fz_task_handle(%s, '
                      '(void *(*)(void *))%s_gwait, (void (*)(void *))%s_gdrop, '
                      '(void (*)(void *, const char *, int))%s_gsend, '
                      '(int (*)(void *))%s_gdone);'
                      % (h, tv, jn, jn, jn, jn))
            self.add_temp(h, ('task', rt, 'FzTaskH'))
            return (h, ('task', rt, 'FzTaskH'), h)

        if k == 'Unary':
            c, t, _ = self.expr(node['e'], env)
            self.need(c, node['e'])
            if node['op'] == '!':
                if t != ('bool',):
                    raise FzError('! needs a bool, got %s' % tname(t), node['line'],
                                  label='%s' % tname(t),
                                  help='! negates a bool - compare a number or a '
                                       'string first: `!(x == 0)`, `!(s == "")`')
                return ('(!%s)' % c, ('bool',), None)
            if node['op'] == '~':
                if t not in (('int',), ('int64',), ('int128',),
                             ('uint',), ('uint64',), ('uint128',)):
                    raise FzError('~ needs an integer, got %s' % tname(t), node['line'],
                                  label='%s' % tname(t),
                                  help='~ flips the bits of an int, int64, int128, '
                                       'uint, uint64 or uint128: ~0 is -1, ~x is '
                                       '-(x + 1)',
                                  notes=['convert with to_int() / to_int64() first'])
                # one C operator, one machine instruction: no runtime helper
                return ('(~%s)' % c, t, None)
            if num_rank(t) is None:
                raise FzError('unary - needs a number, got %s' % tname(t), node['line'],
                              label='%s' % tname(t),
                              help='- negates a number: int, int64, int128, float '
                                   'or float128',
                              notes=['convert with to_int() / to_float() first'])
            return ('(-%s)' % c, t, None)

        if k == 'Ternary':
            return self.ternary(node, env, want)
        if k == 'Bin':
            lc, lt, ltmp = self.expr(node['left'], env)
            rc, rt, rtmp = self.expr(node['right'], env)
            self.need(lc, node['left']); self.need(rc, node['right'])
            op = node['op']

            if op == '^':
                num = numeric(lt, rt)
                if num is None:
                    raise mixed_error(lt, rt, node['line']) or FzError(
                        '^ needs two numbers, got %s and %s'
                        % (tname(lt), tname(rt)), node['line'])
                a = coerce(lc, lt, num); b = coerce(rc, rt, num)
                fn = {'int': 'fz_ipowop(%s, %s, __FILE__, __LINE__)',
                      'int64': 'fz_i64pow(%s, %s, __FILE__, __LINE__)',
                      'int128': 'fz_i128pow(%s, %s, __FILE__, __LINE__)',
                      'uint': 'fz_u32pow(%s, %s, __FILE__, __LINE__)',
                      'uint64': 'fz_u64pow(%s, %s, __FILE__, __LINE__)',
                      'uint128': 'fz_u128pow(%s, %s, __FILE__, __LINE__)',
                      'float': 'fz_fpow(%s, %s)',
                      'float128': 'fz_f128_pow(%s, %s)'}[num]
                return (fn % (a, b), (num,), None)

            if op == '+':
                if lt == ('bytes',) or rt == ('bytes',):
                    if lt == ('bytes',) and rt == ('bytes',):
                        return self.hold('fz_bytes_join(%s, %s)' % (lc, rc),
                                         ('bytes',))
                    raise FzError('+ on bytes needs two bytes, got %s and %s'
                                  % (tname(lt), tname(rt)), node['line'],
                                  label='%s + %s' % (tname(lt), tname(rt)),
                                  help='to add one byte write b.push(65), to add a '
                                       'string write b.concat(to_bytes(s))',
                                  notes=['+ makes a new bytes; += appends in place'])
                if lt == ('string',) or rt == ('string',):
                    table = {
                        (('string',), ('string',)): 'fz_concat_ss',
                        (('string',), ('int',)): 'fz_concat_si',
                        (('int',), ('string',)): 'fz_concat_is',
                        (('string',), ('bool',)): 'fz_concat_sb',
                        (('bool',), ('string',)): 'fz_concat_bs',
                        (('string',), ('float',)): 'fz_concat_sf',
                        (('float',), ('string',)): 'fz_concat_fs',
                        (('string',), ('int64',)): 'fz_concat_s64',
                        (('int64',), ('string',)): 'fz_concat_64s',
                        (('string',), ('int128',)): 'fz_concat_s128',
                        (('int128',), ('string',)): 'fz_concat_128s',
                        (('string',), ('float128',)): 'fz_concat_sf128',
                        (('float128',), ('string',)): 'fz_concat_f128s',
                        (('string',), ('uint',)): 'fz_concat_su',
                        (('uint',), ('string',)): 'fz_concat_us',
                        (('string',), ('uint64',)): 'fz_concat_su64',
                        (('uint64',), ('string',)): 'fz_concat_64us',
                        (('string',), ('uint128',)): 'fz_concat_su128',
                        (('uint128',), ('string',)): 'fz_concat_u128s',
                    }
                    fn = table.get((lt, rt))
                    if fn is None:
                        raise FzError('cannot join %s and %s into a string'
                                      % (tname(lt), tname(rt)), node['line'])
                    tmp = self.newtmp('s')
                    self.emit('FzString *%s = %s(%s, %s);' % (tmp, fn, lc, rc))
                    self.add_temp(tmp, ('string',))
                    return (tmp, ('string',), tmp)
                num = numeric(lt, rt)
                if num is None:
                    raise mixed_error(lt, rt, node['line']) or FzError(
                        '+ needs two numbers or a string, got %s and %s'
                        % (tname(lt), tname(rt)), node['line'])
                return ('(%s + %s)' % (coerce(lc, lt, num), coerce(rc, rt, num)), (num,), None)

            if op in ('-', '*'):
                num = numeric(lt, rt)
                if num is None:
                    raise mixed_error(lt, rt, node['line']) or FzError(
                        '%s needs two numbers, got %s and %s' % (op, tname(lt), tname(rt)), node['line'])
                return ('(%s %s %s)' % (coerce(lc, lt, num), op, coerce(rc, rt, num)), (num,), None)

            if op in ('/', '%'):
                num = numeric(lt, rt)
                if num is None:
                    raise mixed_error(lt, rt, node['line']) or FzError(
                        '%s needs two numbers, got %s and %s' % (op, tname(lt), tname(rt)), node['line'])
                if num in ('uint', 'uint64', 'uint128'):
                    fn = {'uint': ('fz_u32div', 'fz_u32mod'),
                          'uint64': ('fz_u64div', 'fz_u64mod'),
                          'uint128': ('fz_u128div', 'fz_u128mod')}[num][0 if op == '/' else 1]
                    return ('%s(%s, %s, "%s", %d)'
                            % (fn, coerce(lc, lt, num), coerce(rc, rt, num),
                               self.srcname(), node['line']), (num,), None)
                if num == 'float':
                    if op == '%':
                        raise FzError('% on floats is not defined - use fmod(x, y)', node['line'])
                    return ('fz_fdiv(%s, %s, "%s", %d)'
                            % (coerce(lc, lt, 'float'), coerce(rc, rt, 'float'),
                               self.srcname(), node['line']), ('float',), None)
                if num == 'float128':
                    if op == '%':
                        raise FzError('% on floats is not defined - use fmod(x, y)', node['line'])
                    return ('fz_f128div(%s, %s, "%s", %d)'
                            % (coerce(lc, lt, 'float128'), coerce(rc, rt, 'float128'),
                               self.srcname(), node['line']), ('float128',), None)
                if num == 'int128':
                    fn = 'fz_i128div' if op == '/' else 'fz_i128mod'
                    return ('%s(%s, %s, "%s", %d)'
                            % (fn, coerce(lc, lt, 'int128'), coerce(rc, rt, 'int128'),
                               self.srcname(), node['line']), ('int128',), None)
                if num == 'int64':
                    fn = 'fz_i64div' if op == '/' else 'fz_i64mod'
                    return ('%s(%s, %s, "%s", %d)'
                            % (fn, coerce(lc, lt, 'int64'), coerce(rc, rt, 'int64'),
                               self.srcname(), node['line']), ('int64',), None)
                fn = 'fz_div' if op == '/' else 'fz_mod'
                return ('%s(%s, %s, "%s", %d)' % (fn, lc, rc, self.srcname(), node['line']),
                        ('int',), None)

            if op in ('==', '!='):
                if lt == ('bytes',) and rt == ('bytes',):
                    e = 'fz_bytes_eq(%s, %s)' % (lc, rc)
                elif lt == ('bytes',) or rt == ('bytes',):
                    raise FzError('cannot compare %s with %s'
                                  % (tname(lt), tname(rt)), node['line'],
                                  label='%s vs %s' % (tname(lt), tname(rt)),
                                  help='bytes compares with bytes only - '
                                       'b == to_bytes("x") or b.to_string() == s')
                elif lt == ('string',) and rt == ('string',):
                    e = 'fz_str_eq(%s, %s)' % (lc, rc)
                elif lt == rt and lt in (('int',), ('bool',)):
                    e = '(%s == %s)' % (lc, rc)
                elif numeric(lt, rt) is not None:
                    m = numeric(lt, rt)
                    e = '(%s == %s)' % (coerce(lc, lt, m), coerce(rc, rt, m))
                else:
                    raise FzError('cannot compare %s with %s'
                                  % (tname(lt), tname(rt)), node['line'],
                                  label='%s vs %s' % (tname(lt), tname(rt)),
                                  help='both sides of a comparison have to be the '
                                       'same kind of thing',
                                  notes=['strings compare with == and !=, and order '
                                         'with < and >',
                                         'a number never compares equal to a string'])
                if op == '!=': e = '(!%s)' % e
                return (e, ('bool',), None)

            if op in ('<', '>', '<=', '>='):
                m = numeric(lt, rt)
                if m is None:
                    raise mixed_error(lt, rt, node['line']) or FzError(
                        '%s needs two numbers, got %s and %s' % (op, tname(lt), tname(rt)), node['line'])
                return ('(%s %s %s)' % (coerce(lc, lt, m), op, coerce(rc, rt, m)), ('bool',), None)

            if op in ('&&', '||'):
                if lt != ('bool',) or rt != ('bool',):
                    raise FzError('%s needs two bools, got %s and %s' % (op, tname(lt), tname(rt)), node['line'],
                                  label='%s and %s' % (tname(lt), tname(rt)),
                                  help='%s combines two conditions - compare first: '
                                       '`if (a > 0 %s b > 0)`' % (op, op),
                                  notes=['a number is not a bool: `x` alone is not a '
                                         'condition, `x != 0` is',
                                         '&& and || short-circuit; & and | on bools '
                                         'do not'])
                return ('(%s %s %s)' % (lc, op, rc), ('bool',), None)

            if op in ('&', '|', '^^'):
                # bool & bool / | / ^^ stay bool, like C's int-promoted bools
                if lt == ('bool',) and rt == ('bool',):
                    cop = {'&': '&', '|': '|', '^^': '!='}[op]
                    return ('(%s %s %s)' % (lc, cop, rc), ('bool',), None)
                num = numeric(lt, rt)
                if num not in ('int', 'int64', 'int128', 'uint', 'uint64', 'uint128'):
                    raise mixed_error(lt, rt, node['line']) or FzError('%s needs two integers, got %s and %s'
                                  % (op, tname(lt), tname(rt)), node['line'],
                                  label='%s on %s and %s'
                                        % (op, tname(lt), tname(rt)),
                                  help='bitwise %s works on int, int64 and int128 '
                                       '(and on two bools); it has no meaning for '
                                       '%s' % (op, 'floats' if num else 'these types'),
                                  notes=['floats have no bit pattern here - use '
                                         'to_int() or to_int64() first',
                                         'use && / || for conditions, & / | / ^^ '
                                         'for bits'])
                cop = {'&': '&', '|': '|', '^^': '^'}[op]
                return ('(%s %s %s)' % (coerce(lc, lt, num), cop,
                                        coerce(rc, rt, num)), (num,), None)

            if op in ('<<', '>>'):
                if lt not in (('int',), ('int64',), ('int128',),
                              ('uint',), ('uint64',), ('uint128',)):
                    raise FzError('%s needs an integer on the left, got %s'
                                  % (op, tname(lt)), node['line'],
                                  label='%s of %s' % (op, tname(lt)),
                                  help='a shift moves the bits of an int, int64, '
                                       'int128, uint, uint64 or uint128 - nothing '
                                       'else has bits',
                                  notes=['convert with to_int() or to_int64() first',
                                         'an unsigned left side gives a logical '
                                         'shift: zeros come in at the top'])
                if rt not in (('int',), ('int64',), ('int128',),
                              ('uint',), ('uint64',), ('uint128',)):
                    raise FzError('the shift count must be an integer, got %s'
                                  % tname(rt), node['line'],
                                  label='%s as a shift count' % tname(rt),
                                  help='write the count as an int, as in `x %s 3`' % op,
                                  notes=['a shift count is a whole number of bits'])
                fn = {'int': ('fz_shl', 'fz_shr'),
                      'int64': ('fz_shl64', 'fz_shr64'),
                      'int128': ('fz_shl128', 'fz_shr128'),
                      'uint': ('fz_shl_u32', 'fz_shr_u32'),
                      'uint64': ('fz_shl_u64', 'fz_shr_u64'),
                      'uint128': ('fz_shl_u128', 'fz_shr_u128')}[lt[0]]
                return ('%s(%s, (long long)(%s), "%s", %d)'
                        % (fn[0] if op == '<<' else fn[1], lc, rc,
                           self.srcname(), node['line']), (lt[0],), None)

            raise FzError('unknown operator %r' % op, node['line'])

        if k == 'Field':
            if node['obj']['t'] == 'Var' and node['obj']['name'] in self.ch:
                return self.construct(node['obj']['name'], node['name'], [], env, node['line'])
            oc, ot, otmp = self.expr(node['obj'], env)
            self.need(oc, node['obj'])
            if ot[0] == 'string':
                if node['name'] == 'len':
                    return ('%s->len' % self.materialize(oc, ot), ('int',), None)
                raise FzError('a string has no field %r - only len'
                              % node['name'], node['line'],
                              col=node.get('col', 0), width=len(node['name']),
                              label='no such field',
                              help=did_you_mean(node['name'], ['len'])
                                   or '`len` is the only field a string has',
                              notes=['`len` is a field, not a call: `s.len`'])
            if ot[0] == 'bytes':
                if node['name'] == 'len':
                    return ('%s->len' % self.materialize(oc, ot), ('int',), None)
                raise FzError('a bytes has no field %r - only len'
                              % node['name'], node['line'],
                              col=node.get('col', 0), width=len(node['name']),
                              label='no such field',
                              help=did_you_mean(node['name'], ['len'])
                                   or '`len` is the only field a bytes has',
                              notes=['`len` is a field, not a call: `b.len`'])
            if ot[0] == 'array':
                if node['name'] == 'len':
                    o = self.materialize(oc, ot)
                    return ('%s->len' % o, ('int',), None)
                raise FzError('an array has no field %r'
                              % node['name'], node['line'],
                              col=node.get('col', 0), width=len(node['name']),
                              label='no such field',
                              help=did_you_mean(node['name'], ['len'])
                                   or '`len` is the only field an array has',
                              notes=['`len` is a field, not a call: `a.len`'])
            if ot[0] == 'map':
                if node['name'] == 'len':
                    return ('%s->len' % self.materialize(oc, ot), ('int',), None)
                raise FzError('a map has no field %r - only len'
                              % node['name'], node['line'],
                              col=node.get('col', 0), width=len(node['name']),
                              label='no such field',
                              help=did_you_mean(node['name'], ['len'])
                                   or '`len` is the only field a map has',
                              notes=['`len` is a field, not a call: `m.len`'])
            if ot[0] != 'class':
                raise FzError('%s has no fields' % tname(ot), node['line'],
                              col=node.get('col', 0), width=len(node['name']),
                              label='no fields at all',
                              notes=['only a skeleton has fields; this is a %s'
                                     % tname(ot)])
            f = self.field_of(ot[1], node['name'], node['line'],
                              node.get('col', 0))
            self.check_vis(f, ot[1], env, node['line'])
            o = self.materialize(oc, ot)
            return ('%s->f_%s' % (o, node['name']), f['type'], None)

        if k == 'Index':
            oc, ot, _ = self.expr(node['obj'], env)
            self.need(oc, node['obj'])
            if ot[0] == 'map':
                ic, it_, _ = self.expr(node['idx'], env)
                if not assignable(ot[1], it_):
                    raise FzError('a map key is %s, not %s' % (tname(ot[1]), tname(it_)), node['line'])
                o = self.materialize(oc, ot)
                kc = widen(ic, it_, ot[1])
                call = 'fz_map_get_%s_%s(%s, %s)' % (map_ksuf(ot), map_vsuf(ot), o, kc)
                if ot[2] == ('string',):
                    return self.hold(call, ('string',))
                return (call, ot[2], None)
            if ot[0] not in ('array', 'string', 'bytes'):
                raise FzError('only an array, a string, a bytes or a map can be indexed, not %s'
                              % tname(ot), node['line'])
            ic, it_, _ = self.expr(node['idx'], env)
            if it_ != ('int',):
                raise FzError('an index must be int, not %s' % tname(it_), node['line'])
            o = self.materialize(oc, ot)
            nc = idx_nocheck_node(node, env)
            if ot == ('bytes',):
                if nc:
                    return ('((int)%s->d[%s])' % (o, ic), ('int',), None)
                return ('fz_bytes_at(%s, %s, "%s", %d)'
                        % (o, ic, self.srcname(), node['line']), ('int',), None)
            if ot == ('string',):
                return self.hold('fz_str_char(%s, %s, "%s", %d)'
                                 % (o, ic, self.srcname(), node['line']), ('string',))
            e = ot[1]
            if nc:
                return ('%s%s->d[%s]' % (elem_cast(e), o, ic), e, None)
            return ('%s%s->d[fz_check_index(%s, %s->len, "%s", %d)]'
                    % (elem_cast(e), o, ic, o, self.srcname(), node['line']), e, None)

        if k == 'ArrayLit':
            if not node['elems']:
                if want is not None and want[0] == 'array':
                    at = want
                    tv = self.newtmp('a')
                    self.emit(arr_new(at, tv))
                    self.add_temp(tv, at)
                    return (tv, at, tv)
                raise FzError('cannot tell what type an empty [] is - '
                              'give it a value, or declare the type it goes into',
                              node['line'])
            # the declared element type, when it is an integer, is the want
            # each element sees - that is what lets `exists uint64[] v = [1, 2]`
            # read the literals as uint64 without a suffix on every one
            hint = None
            if (want is not None and want[0] == 'array' and len(want[1]) == 1
                    and want[1][0] in INT_LIMITS):
                hint = want[1]
            first = self.expr(node['elems'][0], env, hint)
            self.need(first[0], node['elems'][0])
            elem = first[1]
            # `task[]` as a declared type says nothing about the result, so it
            # must not overwrite the concrete one the elements already carry
            if (want is not None and want[0] == 'array' and assignable(want[1], elem)
                    and not (want[1][0] == 'task' and len(want[1]) > 1
                             and want[1][1] == ('void',)
                             and elem[0] == 'task' and elem[1] != ('void',))):
                elem = want[1]
            # a task[] always holds uniform FzTaskH handles, whatever shape the
            # first element happened to have
            if elem[0] == 'task' and len(elem) > 2 and elem[2] != 'FzTaskH':
                elem = ('task', elem[1], 'FzTaskH')
            at = ('array', elem)
            tv = self.newtmp('a')
            self.emit(arr_new(at, tv))
            for i, el in enumerate(node['elems']):
                c, t, tmp = first if i == 0 else self.expr(el, env, hint)
                if i != 0:
                    self.need(c, el)
                if t[0] == 'task' and len(t) > 2 and t[2] != 'FzTaskH':
                    c, t = self.box_task(c, t)
                    tmp = None
                if t != elem:
                    if assignable(elem, t) and not is_owned(t):
                        c = widen(c, t, elem)
                    else:
                        raise FzError('this array is %s but element %d is %s'
                                      % (tname(elem), i, tname(t)), node['line'])
                # the array keeps the pointer it is given, so a value that already
                # has an owner must be copied in (or moved, if it cannot be copied)
                if self.is_elem(el) and tmp is None:
                    c = self.unborrow(c, elem, el, node['line'], 'an array')
                else:
                    borrowed = self.is_var(el)
                    dup = self.copy_of(c, elem) if (is_owned(elem) and borrowed) else None
                    if dup is not None:
                        c = dup
                    elif is_owned(elem) and borrowed:
                        if tmp: self.escape(tmp)
                        self.mark_moved(el, node['line'], 'an array')
                if arr_kind(at) == 'arr':
                    self.emit('fz_arrarr_push(%s, (void *)%s);' % (tv, c))
                else:
                    self.emit('fz_%sarr_push(%s, %s);' % (arr_kind(at), tv, c))
                if tmp and dup is None: self.escape(tmp)
            self.add_temp(tv, at)
            return (tv, at, tv)

        if k == 'New':
            s = self.sk.get(node['name'])
            if s is None:
                raise FzError("there is no skeleton called '%s'" % node['name'],
                              node['line'],
                              help=did_you_mean(node['name'], list(self.sk)),
                              notes=['a skeleton is declared with `overt skeleton '
                                     'Name { ... }` or `hermetic skeleton Name { ... }`'])
            self.vis_ok(s, 'skeleton', node['line'])
            params = self.ctor_params(s)
            if len(node['args']) != len(params):
                raise FzError("'%s' takes %d argument(s), you gave %d"
                              % (node['name'], len(params), len(node['args'])),
                              node['line'], col=node.get('col', 0),
                              label='%d given' % len(node['args']),
                              width=len(node['name']),
                              help='the constructor is `new %s(%s)`'
                                   % (node['name'],
                                      ', '.join('%s %s' % (tname(x[0]), x[1])
                                                for x in params)),
                              notes=['arguments are matched by position and every '
                                     'one of them is required'])
            argv = []
            for a, (pt, pn, _) in zip(node['args'], params):
                c, t, tmp = self.expr(a, env)
                self.need(c, a)
                if not assignable(pt, t):
                    raise FzError("parameter '%s' of '%s' is %s, not %s"
                                  % (pn, node['name'], tname(pt), tname(t)), node['line'])
                argv.append((widen(c, t, pt), tmp))
            tv = self.newtmp('n')
            self.emit('%s *%s = %s_new(%s);' % (node['name'], tv, node['name'], ', '.join(c for c, _ in argv)))
            for _, tmp in argv:
                if tmp: self.escape(tmp)
            self.add_temp(tv, ('class', node['name']))
            return (tv, ('class', node['name']), tv)

        if k == 'MethodCall':
            rcv = node['obj']
            if rcv['t'] == 'Var' and rcv['name'] in self.ch:
                return self.construct(rcv['name'], node['name'], node['args'], env, node['line'])
            oc, ot, _ = self.expr(node['obj'], env)
            self.need(oc, node['obj'])
            o = self.materialize(oc, ot)
            nm = node['name']
            ln, fsrc = node['line'], self.srcname()
            if ot[0] == 'task':
                return self.task_method(o, ot, nm, node, env)
            if ot == ('string',):
                return self.str_method(o, nm, node, env)
            if ot == ('bytes',):
                return self.bytes_method(o, nm, node, env, oc, ot)
            if ot[0] == 'map':
                return self.map_method(o, ot, nm, node, env)
            if ot[0] == 'array':
                kind, et = arr_kind(ot), ot[1]
                cast = elem_cast(et)
                args = node['args']

                def want(i, t, what, own=False):
                    if len(args) <= i:
                        raise FzError('%s needs a %s' % (nm, what), ln)
                    c, ct, tmp = self.expr(args[i], env)
                    self.need(c, args[i])
                    if not assignable(t, ct):
                        raise FzError('%s needs a %s here, not a %s' % (nm, what, tname(ct)), ln)
                    # own=True means the callee takes the pointer, so keep it alive;
                    # otherwise the temp is freed at the end of the statement as usual.
                    if tmp and own: self.escape(tmp)
                    return widen(c, ct, t)

                if nm == 'push':
                    if len(args) != 1:
                        raise FzError('push takes exactly one value', ln)
                    o = self.prep_mut(node['obj'], ot, oc)
                    c, ct = self.elem_into(args[0], et, 'push', ln, env)
                    if ct[0] == 'task' and len(ct) > 2 and ct[2] != 'FzTaskH':
                        c, ct = self.box_task(c, ct)
                    self.refine_task_array(env, node['obj'], ct)
                    self.emit('fz_%sarr_push(%s, %s);' % (kind, o, c))
                    return (None, ('void',), None)
                if nm == 'insert':
                    if len(args) != 2:
                        raise FzError('insert takes an index and a value', ln)
                    o = self.prep_mut(node['obj'], ot, oc)
                    ic = want(0, ('int',), 'int index')
                    c, ct = self.elem_into(args[1], et, 'insert', ln, env)
                    if ct[0] == 'task' and len(ct) > 2 and ct[2] != 'FzTaskH':
                        c, ct = self.box_task(c, ct)
                    self.refine_task_array(env, node['obj'], ct)
                    self.emit('fz_%sarr_insert(%s, %s, %s, "%s", %d);' % (kind, o, ic, c, fsrc, ln))
                    return (None, ('void',), None)
                if nm == 'pop':
                    if args: raise FzError('pop takes no arguments', ln)
                    o = self.prep_mut(node['obj'], ot, oc)
                    return self.hold('%sfz_%sarr_pop(%s)' % (cast, kind, o), et)
                if nm in ('remove', 'remove_at'):
                    if len(args) != 1:
                        raise FzError('%s takes one index' % nm, ln)
                    o = self.prep_mut(node['obj'], ot, oc)
                    ic = want(0, ('int',), 'int index')
                    return self.hold('%sfz_%sarr_remove(%s, %s, "%s", %d)'
                                     % (cast, kind, o, ic, fsrc, ln), et)
                if nm == 'clear':
                    if args: raise FzError('clear takes no arguments', ln)
                    o = self.prep_mut(node['obj'], ot, oc)
                    self.emit('fz_%sarr_clear(%s);' % (kind, o))
                    return (None, ('void',), None)
                if nm == 'reverse':
                    if args: raise FzError('reverse takes no arguments', ln)
                    o = self.prep_mut(node['obj'], ot, oc)
                    self.emit('fz_%sarr_reverse(%s);' % (kind, o))
                    return (None, ('void',), None)
                if nm == 'contains':
                    c = want(0, et, tname(et))
                    return ('fz_%sarr_has(%s, %s)' % (kind, o, c), ('bool',), None)
                if nm == 'index_of':
                    c = want(0, et, tname(et))
                    return ('fz_%sarr_find(%s, %s)' % (kind, o, c), ('int',), None)
                if nm == 'sort':
                    if args: raise FzError('sort takes no arguments', ln)
                    if et not in (('int',), ('int64',), ('int128',), ('float',),
                                  ('float128',), ('string',),
                                  ('uint',), ('uint64',), ('uint128',)):
                        raise FzError('sort() needs an int[], a float[] or a string[], not %s'
                                      % tname(ot), ln)
                    o = self.prep_mut(node['obj'], ot, oc)
                    self.emit('fz_%sarr_sort(%s);' % (arr_kind(ot), o))
                    return (None, ('void',), None)
                if nm in ('sum', 'avg', 'min', 'max'):
                    if args: raise FzError('%s takes no arguments' % nm, ln)
                    if kind == 'int':
                        rt = ('int',)
                        call = 'fz_intarr_%s(%s)' % (nm, o)
                    elif kind == 'i64':
                        rt = ('int64',)
                        call = 'fz_i64arr_%s(%s)' % (nm, o)
                    elif kind == 'float':
                        rt = ('float',)
                        call = 'fz_floatarr_%s(%s)' % (nm, o)
                    elif kind == 'i128':
                        rt = ('int128',)
                        call = 'fz_i128arr_%s(%s)' % (nm, o)
                    elif kind == 'f128':
                        rt = ('float128',)
                        call = 'fz_f128arr_%s(%s)' % (nm, o)
                    elif kind == 'u32':
                        rt = ('uint',)
                        call = 'fz_u32arr_%s(%s)' % (nm, o)
                    elif kind == 'u64':
                        rt = ('uint64',)
                        call = 'fz_u64arr_%s(%s)' % (nm, o)
                    elif kind == 'u128':
                        rt = ('uint128',)
                        call = 'fz_u128arr_%s(%s)' % (nm, o)
                    else:
                        raise FzError('%s() needs an int[] or a float[], not %s'
                                      % (nm, tname(ot)), ln)
                    if nm in ('min', 'max'):
                        call = 'fz_%sarr_%s(%s, "%s", %d)' % (kind, nm, o, fsrc, ln)
                    return (call, rt, None)
                if nm == 'join' and kind == 'str':
                    c = want(0, ('string',), 'string separator')
                    return self.hold('fz_str_join(%s, %s)' % (o, c), ('string',))
                if nm in ('first', 'last'):
                    if args: raise FzError('%s takes no arguments' % nm, ln)
                    if kind == 'ptr':
                        raise FzError('%s() needs a value element - a skeleton element would '
                                      'come back borrowed' % nm, ln)
                    return self.hold('%sfz_%sarr_%s(%s, "%s", %d)'
                                     % (cast, kind, nm, o, fsrc, ln), et)
                if nm == 'slice':
                    if kind == 'ptr':
                        raise FzError('slice() needs a value element - a skeleton element would '
                                      'come back shared', ln)
                    lo = want(0, ('int',), 'int start')
                    hi = want(1, ('int',), 'int end')
                    return self.hold('fz_%sarr_slice(%s, %s, %s, "%s", %d)'
                                     % (kind, o, lo, hi, fsrc, ln), ot)
                if nm == 'count':
                    c = want(0, et, tname(et))
                    return ('fz_%sarr_count(%s, %s)' % (kind, o, c), ('int',), None)
                if nm == 'concat':
                    if kind == 'ptr':
                        raise FzError('concat() needs a value element - a skeleton element '
                                      'would come back shared', ln)
                    c = want(0, ot, tname(ot))
                    return self.hold('fz_%sarr_concat(%s, %s)' % (kind, o, c), ot)
                if nm == 'copy':
                    if kind == 'ptr':
                        raise FzError('copy() needs a value element - a skeleton element '
                                      'would come back shared', ln)
                    if args: raise FzError('copy takes no arguments', ln)
                    return self.hold('fz_%sarr_copy(%s)' % (kind, o), ot)
                if nm == 'fill':
                    o = self.prep_mut(node['obj'], ot, oc)
                    c = want(0, et, tname(et))
                    self.emit('fz_%sarr_fill(%s, %s);' % (kind, o, c))
                    return (None, ('void',), None)
                if nm == 'unique':
                    if kind not in ('int', 'i64', 'str'):
                        raise FzError('unique() needs an int[] or a string[], not %s' % tname(ot), ln)
                    return self.hold('fz_%sarr_unique(%s)' % (kind, o), ot)
                if nm == 'shuffle':
                    if kind not in ('int', 'i64', 'str'):
                        raise FzError('shuffle() needs an int[] or a string[], not %s' % tname(ot), ln)
                    self.emit('fz_%sarr_shuffle(%s);' % (kind, o))
                    return (None, ('void',), None)
                if nm == 'binary_search':
                    if kind == 'int':
                        c = want(0, ('int',), 'int')
                        return ('fz_intarr_bsearch(%s, %s)' % (o, c), ('int',), None)
                    if kind == 'i64':
                        c = want(0, ('int64',), 'int64')
                        return ('fz_i64arr_bsearch(%s, %s)' % (o, c), ('int',), None)
                    if kind == 'u32':
                        c = want(0, ('uint',), 'uint')
                        return ('fz_u32arr_bsearch(%s, %s)' % (o, c), ('int',), None)
                    if kind == 'u64':
                        c = want(0, ('uint64',), 'uint64')
                        return ('fz_u64arr_bsearch(%s, %s)' % (o, c), ('int',), None)
                    if kind == 'u128':
                        c = want(0, ('uint128',), 'uint128')
                        return ('fz_u128arr_bsearch(%s, %s)' % (o, c), ('int',), None)
                    if kind == 'str':
                        c = want(0, ('string',), 'string')
                        return ('fz_strarr_bsearch(%s, %s)' % (o, c), ('int',), None)
                    raise FzError('binary_search() needs a sorted int[] or string[], not %s' % tname(ot), ln)
                raise FzError('an array has no procedure %r - it has push, pop, insert, '
                              'remove, remove_at, clear, reverse, contains, index_of, sort, len, '
                              'first, last, slice, count, concat, copy, fill, unique, '
                              'shuffle, binary_search, join, sum, avg, min, max' % nm, ln,
                              help=did_you_mean(nm, ARR_METHODS),
                              notes=['`len` is a field, not a call: `a.len`'])
            if ot[0] != 'class':
                raise FzError('%s has no procedures' % tname(ot), node['line'])
            m = self.method_of(ot[1], nm, node['line'], node.get('col', 0))
            self.check_vis(m, ot[1], env, node['line'])
            if self.is_generic(m):
                # a method with a trait parameter is monomorphised per concrete
                # argument skeleton, so its body sees real methods, not the
                # abstract trait.  Nested traits are only reachable here.
                argv, mapping = [], {}
                for i, (a, (pt, pn, _)) in enumerate(zip(node['args'], m['params'])):
                    c, t, tmp = self.expr(a, env)
                    self.need(c, a)
                    if self.is_trait(pt):
                        if t[0] != 'class' or t[1] not in self.sk:
                            raise FzError("parameter '%s' of '%s' is %s, not a skeleton"
                                          % (pn, nm, tname(pt)), node['line'])
                        self.check_conforms(t[1], pt[1], node['line'])
                        if pt[1] in mapping and mapping[pt[1]] != t[1]:
                            raise FzError("cannot call '%s' - trait '%s' would need to be "
                                          "both '%s' and '%s' in one call"
                                          % (nm, pt[1], mapping[pt[1]], t[1]), node['line'])
                        mapping[pt[1]] = t[1]
                        cpt = ('class', t[1])
                    else:
                        if not assignable(pt, t):
                            raise FzError("parameter '%s' of '%s' is %s, not %s"
                                          % (pn, nm, tname(pt), tname(t)), node['line'])
                        cpt = pt
                    cw = widen(c, t, cpt)
                    if self.consumes_arg(ot[1], nm, i):
                        if self.is_elem(a) and tmp is None:
                            cw = self.unborrow(cw, cpt, a, node['line'], 'this method')
                        elif tmp is not None:
                            self.escape(tmp)
                        elif isinstance(a, dict) and a.get('t') == 'Var':
                            self.mark_moved(a['name'], ot[1], node['line'])
                    argv.append((cw, tmp))
                fname = self.specialise_method(ot[1], m, mapping, node['line'])
                call = '%s(%s)' % (fname, ', '.join([o] + [c for c, _ in argv]))
                if m['ret'] == ('void',):
                    self.emit('%s;' % call)
                    return (None, ('void',), None)
                return self.hold(call, m['ret'])

            if len(node['args']) != len(m['params']):
                raise FzError("'%s' takes %d argument(s), you gave %d"
                              % (nm, len(m['params']), len(node['args'])), node['line'],
                              label='%d given' % len(node['args']),
                              help='the signature is `%s`' % self.sig_of(m),
                              notes=['a procedure of `%s` is called on a value: '
                                     '`d.%s(...)`' % (ot[1], nm)])
            argv = []
            for i, (a, (pt, pn, _)) in enumerate(zip(node['args'], m['params'])):
                c, t, tmp = self.expr(a, env)
                self.need(c, a)
                if not assignable(pt, t):
                    raise FzError("parameter '%s' of '%s' is %s, not %s"
                                  % (pn, nm, tname(pt), tname(t)), node['line'])
                cw = widen(c, t, pt)
                # a parameter is borrowed, so the caller normally keeps its
                # argument and frees it after the call. When the body stores
                # the parameter, though, the callee owns it: hand it over
                # instead of freeing memory it is still pointing at.
                if self.consumes_arg(ot[1], nm, i):
                    if self.is_elem(a) and tmp is None:
                        cw = self.unborrow(cw, pt, a, node['line'], 'this method')
                    elif tmp is not None:
                        self.escape(tmp)
                    elif isinstance(a, dict) and a.get('t') == 'Var':
                        self.mark_moved(a['name'], ot[1], node['line'])
                argv.append((cw, tmp))
            call = '%s_%s(%s)' % (ot[1], nm, ', '.join([o] + [c for c, _ in argv]))

            if m['ret'] == ('void',):
                self.emit('%s;' % call)
                return (None, ('void',), None)
            return self.hold(call, m['ret'])

        if k == 'Call':
            nm = node['name']
            if nm == 'wait':
                if len(node['args']) != 1:
                    raise FzError("wait takes one task: wait(t)", node['line'])
                return self.do_wait(node['args'][0], env)
            if nm in ('send_off', 'is_done'):
                if len(node['args']) != 1:
                    raise FzError('%s takes one task: %s(t)' % (nm, nm), node['line'])
                a = node['args'][0]
                if a.get('t') == 'Var':
                    slot = env.get(a['name'])
                    if slot is None or slot[0][0] != 'task':
                        raise FzError("'%s' is not a task" % a['name'], node['line'])
                    tt, c = slot[0], slot[1]
                else:
                    c, tt, _ = self.expr(a, env)
                    self.need(c, a)
                    if tt[0] != 'task':
                        raise FzError('%s needs a task, not %s' % (nm, tname(tt)), node['line'])
                src, ln = self.srcname(), node['line']
                if tt[2] == 'FzTaskH':
                    if nm == 'send_off':
                        self.emit('fz_task_handle_send(%s, %s, %d);'
                                  % (c, cstr(src), ln))
                        return (None, ('void',), None)
                    return ('fz_task_handle_done(%s)' % c, ('bool',), None)
                if nm == 'send_off':
                    self.emit('%s_send(%s, %s, %d);' % (tt[2], c, cstr(src), ln))
                    return (None, ('void',), None)
                return ('%s_done(%s)' % (tt[2], c), ('bool',), None)
            if nm == 'horseback':
                return self.horseback_fn(node, env)
            if nm == 'wait_any':
                return self.wait_any(node, env)
            if nm == 'args':
                if node['args']:
                    raise FzError('args() takes no arguments', node['line'])
                tv = self.newtmp('args')
                self.emit('FzStrArr *%s = fz_args();' % tv)
                at = ('array', ('string',))
                self.add_temp(tv, at)
                return (tv, at, tv)
            if nm == 'print':
                if len(node['args']) != 1:
                    raise FzError('print takes exactly one value', node['line'])
                c, t, tmp = self.expr(node['args'][0], env)
                self.need(c, node['args'][0])
                fn = {('int',): 'fz_print_int', ('int64',): 'fz_print_int64',
                      ('int128',): 'fz_print_i128',
                      ('uint',): 'fz_print_uint', ('uint64',): 'fz_print_uint64',
                      ('uint128',): 'fz_print_u128',
                      ('bool',): 'fz_print_bool', ('string',): 'fz_print_str',
                      ('float',): 'fz_print_float',
                      ('float128',): 'fz_print_f128'}.get(t)
                if fn is None and t[0] == 'class':
                    self.emit('fz_print_str(%s);' % self.skel_to_string(t, c, node))
                    return (None, ('void',), None)
                if fn is None and t == ('bytes',):
                    raise FzError('cannot print a bytes', node['line'],
                                  label='bytes',
                                  help='print b.to_string() for the raw bytes, or '
                                       'b.show() for a quoted, escaped form',
                                  notes=['a bytes is arbitrary binary - it has no '
                                         'printable form of its own'])
                if fn is None:
                    raise FzError('cannot print a %s' % tname(t), node['line'])
                self.emit('%s(%s);' % (fn, c))
                return (None, ('void',), None)
            if nm == 'println':
                if len(node['args']) != 1:
                    raise FzError('println takes exactly one value', node['line'])
                c, t, tmp = self.expr(node['args'][0], env)
                self.need(c, node['args'][0])
                fn = {('int',): 'fz_println_int', ('int64',): 'fz_println_int64',
                      ('int128',): 'fz_println_i128',
                      ('uint',): 'fz_println_uint', ('uint64',): 'fz_println_uint64',
                      ('uint128',): 'fz_println_u128',
                      ('bool',): 'fz_println_bool', ('string',): 'fz_println_str',
                      ('float',): 'fz_println_float',
                      ('float128',): 'fz_println_f128'}.get(t)
                if fn is None and t[0] == 'class':
                    self.emit('fz_println_str(%s);' % self.skel_to_string(t, c, node))
                    return (None, ('void',), None)
                if fn is None and t == ('bytes',):
                    raise FzError('cannot print a bytes', node['line'],
                                  label='bytes',
                                  help='print b.to_string() for the raw bytes, or '
                                       'b.show() for a quoted, escaped form',
                                  notes=['a bytes is arbitrary binary - it has no '
                                         'printable form of its own'])
                if fn is None:
                    raise FzError('cannot print a %s' % tname(t), node['line'])
                self.emit('%s(%s);' % (fn, c))
                return (None, ('void',), None)
            if nm == 'to_string':
                if len(node['args']) != 1:
                    raise FzError('to_string takes exactly one value', node['line'])
                a = node['args'][0]
                c, t, tmp = self.expr(a, env)
                self.need(c, a)
                fn = {('int',): 'fz_str_of_int', ('int64',): 'fz_str_of_int64',
                      ('int128',): 'fz_str_of_i128',
                      ('uint',): 'fz_str_of_uint', ('uint64',): 'fz_str_of_uint64',
                      ('uint128',): 'fz_str_of_u128',
                      ('bool',): 'fz_str_of_bool', ('string',): 'fz_str_copy',
                      ('float',): 'fz_str_of_float',
                      ('float128',): 'fz_str_of_f128',
                      ('bytes',): 'fz_bytes_str'}.get(t)
                if fn is None and t[0] == 'class':
                    # the object is borrowed, not consumed: leave tmp on the
                    # free list, only the returned string is ours.
                    tv = self.skel_to_string(t, c, node)
                    return (tv, ('string',), tv)
                if fn is None:
                    raise FzError('cannot turn a %s into a string' % tname(t), node['line'])
                if tmp and t == ('string',):
                    # the argument is already a fresh owned string this
                    # statement holds a temp for: hand that temp back instead
                    # of copying it and dropping the original on the floor.
                    # (a bytes temp is read, not consumed - leave it on the
                    # free list so the statement still releases it)
                    return (tmp, t, tmp)
                return self.hold('%s(%s)' % (fn, c), ('string',))
            if nm == 'free':
                if len(node['args']) != 1:
                    raise FzError('free takes exactly one value', node['line'])
                a = node['args'][0]
                if a['t'] == 'Var' and a['name'] in getattr(self, 'catch_vars', ()):
                    raise FzError("'%s' is the message bound by catch - it is owned by "
                                  "the try statement, not by you" % a['name'],
                                  node['line'],
                                  help='copy it if you want to keep it:  '
                                       'exists string kept = "" + %s;' % a['name'])
                if a['t'] == 'Var' and a['name'] in self.iter_names:
                    raise FzError("cannot free '%s' while forall is walking it - "
                                  "the loop still needs the array" % a['name'], node['line'])
                self.moved_check(a, node['line'], 'free')
                c, t, tmp = self.expr(a, env)
                self.need(c, a)
                handle = t[0] == 'task' and len(t) > 2 and t[2] == 'FzTaskH'
                if t[0] == 'task' and not handle:
                    raise FzError('free() takes a task handle from a task[], not a '
                                  'named task - a named task is freed when main ends',
                                  node['line'])
                if not handle and t[0] not in ('array', 'class', 'map', 'metal') \
                        and t not in (('string',), ('bytes',)):
                    raise FzError('free() only works on a string, a bytes, an array, a map, a '
                                  'skeleton, a metal or a task handle - %s is not '
                                  'owned by anything' % tname(t), node['line'])
                self.emit(free_stmt(c, t))
                # Assigning to an owned variable releases whatever it held, so a
                # freed variable that is still pointing at the old block gets
                # freed a second time by the next assignment. Null it here and
                # the release becomes a no-op. Without this,
                #     free(buf); buf = "";   // double free
                if a['t'] == 'Var':
                    self.emit('%s = NULL;' % c)
                if tmp: self.escape(tmp)
                return (None, ('void',), None)
            if nm == 'range':
                if len(node['args']) not in (2, 3):
                    raise FzError('range takes a start, a stop, and an optional step',
                                  node['line'],
                                  help='range(0, 10) or range(0, 10, 2) or range(10, 0, -1)')
                lo, lt, _ = self.expr(node['args'][0], env)
                hi, ht, _ = self.expr(node['args'][1], env)
                self.need(lo, node['args'][0]); self.need(hi, node['args'][1])
                if lt != ('int',) or ht != ('int',):
                    raise FzError('range takes two ints', node['line'])
                tv = self.newtmp('r')
                if len(node['args']) == 3:
                    st, stt, _ = self.expr(node['args'][2], env)
                    self.need(st, node['args'][2])
                    if stt != ('int',):
                        raise FzError('the range step must be an int', node['line'])
                    self.emit('FzIntArr *%s = fz_range3(%s, %s, %s, __FILE__, __LINE__);'
                              % (tv, lo, hi, st))
                else:
                    self.emit('FzIntArr *%s = fz_range(%s, %s);' % (tv, lo, hi))
                at = ('array', ('int',))
                self.add_temp(tv, at)
                return (tv, at, tv)
            f = None
            if nm in self.fn_over:
                f = self.pick_overload(nm, len(node['args']), node['line'],
                                       node.get('col', 0), len(nm))
            if f is not None:
                self.vis_ok(f, 'procedure', node['line'])
            if f is None and nm == 'fail':
                if len(node['args']) != 1:
                    raise FzError('fail takes exactly one message', node['line'],
                                  help='`fail("something went wrong")`')
                a = node['args'][0]
                c, t, tmp = self.expr(a, env, ('string',))
                self.need(c, a)
                if t != ('string',):
                    raise FzError('fail needs a string message, not %s' % tname(t),
                                  node['line'],
                                  help='build it with to_string(...) or `"..." + x`')
                self.emit('fz_throw_str(%s, "%s", %d);'
                          % (c, self.srcname(), node['line']))
                return (None, ('void',), None)
            if f is None and nm in METAL_BUILTINS:
                return self.metal_call(nm, node, env, want)
            if f is None and nm in BBUILTINS:
                return self.b_builtin(nm, node, env)
            if f is None and (nm in STDLIB or nm in FSTDLIB):
                if nm.startswith('gfx_'):
                    GFX_USED.append(nm)
                if nm.startswith('net_'):
                    NET_USED.append(nm)
                spec = STDLIB.get(nm) or FSTDLIB[nm]
                if len(node['args']) != len(spec['args']):
                    raise FzError("'%s' takes %d argument(s), you gave %d"
                                  % (nm, len(spec['args']), len(node['args'])),
                                  node['line'],
                                  label='%d given' % len(node['args']),
                                  help='`%s(%s)`'
                                       % (nm, ', '.join(tname(x) for x in spec['args'])),
                                  notes=['`%s` is a builtin: it is always in scope, '
                                         'and a procedure you write with the same name '
                                         'shadows it' % nm])
                sargv, stypes = [], []
                for a, pt in zip(node['args'], spec['args']):
                    c, t, tmp = self.expr(a, env, pt)
                    self.need(c, a)
                    sargv.append((c, tmp)); stypes.append(t)
                # if any argument is a float and a float overload exists, take it
                def _has_float(t):
                    return t == ('float',) or (t[0] == 'array' and t[1] == ('float',))
                if nm in FSTDLIB and any(_has_float(t) for t in stypes) \
                        and len(FSTDLIB[nm]['args']) == len(stypes):
                    spec = FSTDLIB[nm]
                elif nm in STDLIB and len(STDLIB[nm]['args']) == len(stypes):
                    spec = STDLIB[nm]
                # to_int is polymorphic in the same spirit as to_string: a
                # float truncates, a string parses. Without this the only way
                # to turn a string into an int is the method s.to_int(), and
                # the error below used to claim the free function existed for
                # strings when it did not.
                if nm == 'to_int' and len(stypes) == 1 and stypes[0] == ('string',):
                    return self.hold('fz_str_to_int(%s, "%s", %d)'
                                     % (sargv[0][0], self.srcname(), node['line']),
                                     ('int',))
                # to_int narrows a wider number back to int (wraps like C int).
                if nm == 'to_int' and len(stypes) == 1 and stypes[0] in (
                        ('int64',), ('int128',), ('float',), ('float128',),
                        ('uint',), ('uint64',), ('uint128',)):
                    return self.hold('((int)(%s))' % sargv[0][0], ('int',))
                # to_float widens int64/int128/float128 to double directly.
                if nm == 'to_float' and len(stypes) == 1 and stypes[0] in (
                        ('int64',), ('int128',), ('float128',),
                        ('uint',), ('uint64',), ('uint128',)):
                    return self.hold('((double)(%s))' % sargv[0][0], ('float',))
                if nm == 'to_float' and len(stypes) == 1 and stypes[0] == ('string',):
                    return self.hold('fz_str_to_float(%s, "%s", %d)'
                                     % (sargv[0][0], self.srcname(), node['line']),
                                     ('float',))
                # ---- the 128-bit conversions, before the generic path so a
                # wide value is never silently routed through a double.
                if nm == 'to_int128' and len(stypes) == 1:
                    t0, c0 = stypes[0], sargv[0][0]
                    if t0 in (('int',), ('int64',), ('int128',),
                              ('uint',), ('uint64',), ('uint128',)):
                        return self.hold('((fz_i128)(%s))' % c0, ('int128',))
                    if t0 in (('float',), ('float128',)):
                        return self.hold('fz_f128_to_i128((long double)(%s), "%s", %d)'
                                         % (c0, self.srcname(), node['line']), ('int128',))
                    if t0 == ('string',):
                        return self.hold('fz_str_to_i128(%s, "%s", %d)'
                                         % (c0, self.srcname(), node['line']), ('int128',))
                    raise FzError('to_int128 needs a number or a string, not %s'
                                  % tname(t0), node['line'])
                if nm == 'to_float128' and len(stypes) == 1:
                    t0, c0 = stypes[0], sargv[0][0]
                    if t0 in (('int',), ('int64',), ('int128',), ('float',), ('float128',),
                              ('uint',), ('uint64',), ('uint128',)):
                        return self.hold('((long double)(%s))' % c0, ('float128',))
                    if t0 == ('string',):
                        return self.hold('fz_str_to_f128(%s, "%s", %d)'
                                         % (c0, self.srcname(), node['line']), ('float128',))
                    raise FzError('to_float128 needs a number or a string, not %s'
                                  % tname(t0), node['line'])
                # to_int64 is polymorphic: int/int64 widen, float truncates,
                # string parses. It is the way up into the 64-bit range.
                if nm == 'to_int64' and len(stypes) == 1:
                    t0 = stypes[0]; c0 = sargv[0][0]
                    if t0 in (('int',), ('int64',)):
                        return self.hold('((long long)(%s))' % c0, ('int64',))
                    if t0 in (('float',), ('float128',)):
                        return self.hold('((long long)(%s))' % c0, ('int64',))
                    if t0 in (('int128',), ('uint',), ('uint64',), ('uint128',)):
                        return self.hold('((long long)(%s))' % c0, ('int64',))
                    if t0 == ('string',):
                        return self.hold('fz_str_to_int64(%s, "%s", %d)'
                                         % (c0, self.srcname(), node['line']), ('int64',))
                    raise FzError("to_int64 needs an int, int64, float or string, not %s"
                                  % tname(t0), node['line'])
                # ---- to_uint / to_uint64 / to_uint128: the way into the
                # unsigned range. Signed to unsigned wraps like C's cast
                # (to_uint64(-1) is 18446744073709551615), which is why it
                # has to be asked for by name.
                if nm in ('to_uint', 'to_uint64', 'to_uint128') and len(stypes) == 1:
                    t0 = stypes[0]; c0 = sargv[0][0]
                    want_ty, ct0, strfn = {
                        'to_uint': ('uint', 'unsigned int', 'fz_str_to_uint'),
                        'to_uint64': ('uint64', 'unsigned long long', 'fz_str_to_uint64'),
                        'to_uint128': ('uint128', 'fz_u128', 'fz_str_to_u128')}[nm]
                    if t0 == ('string',):
                        return self.hold('%s(%s, "%s", %d)'
                                         % (strfn, c0, self.srcname(), node['line']),
                                         (want_ty,))
                    if t0 in (('float',), ('float128',)) and want_ty == 'uint128':
                        return self.hold('fz_f128_to_u128((long double)(%s), "%s", %d)'
                                         % (c0, self.srcname(), node['line']), (want_ty,))
                    if t0 in (('int',), ('int64',), ('int128',), ('float',), ('float128',),
                              ('uint',), ('uint64',), ('uint128',)):
                        return self.hold('((%s)(%s))' % (ct0, c0), (want_ty,))
                    raise FzError('%s needs a number or a string, not %s'
                                  % (nm, tname(t0)), node['line'])
                sargv2 = []
                for (c, tmp), pt, t in zip(sargv, spec['args'], stypes):
                    if not assignable(pt, t):
                        hint = ''
                        if nm == 'to_int' and t == ('string',):
                            hint = " - for a string write s.to_int()"
                        elif nm == 'to_int' and t == ('int',):
                            hint = ' - it is already an int'
                        raise FzError("argument %d of '%s' must be %s, not %s%s"
                                      % (len(sargv2) + 1, nm, tname(pt),
                                         tname(t), hint), node['line'])
                    sargv2.append((widen(c, t, pt), tmp))
                sargv = sargv2
                scall = spec['tmpl'] % tuple(c for c, _ in sargv)
                # parameters are borrowed, not retained: the argument temp
                # stays registered and the statement flush frees it after the call

                if spec['ret'] == ('void',):
                    self.emit('%s;' % scall)
                    return (None, ('void',), None)
                return self.hold(scall, spec['ret'])
            if f is None:
                raise FzError("there is no procedure called '%s'" % nm, node['line'],
                              help=did_you_mean(nm, list(self.fn) + list(STDLIB)
                                                + list(FSTDLIB)),
                              notes=['a procedure is declared with `overt name(int a): int { ... }`',
                                     'the builtins are always in scope: abs, min, max, '
                                     'clamp, sqrt, pow, random, seed, print, println, '
                                     'to_string, free, range, args'])
            if len(node['args']) != len(f['params']):
                raise FzError("'%s' takes %d argument(s), you gave %d"
                              % (nm, len(f['params']), len(node['args'])), node['line'],
                              col=node.get('col', 0),
                              label='%d given' % len(node['args']),
                              width=len(nm),
                              help='the signature is `%s`' % self.sig_of(f))
            argv, mapping = [], {}
            tps = f.get('tparams') or []
            seen_types = []
            for a, (pt, pn, _) in zip(node['args'], f['params']):
                # a trait parameter and a type parameter both refuse to be a
                # hint: the argument decides, and the hint would be a guess
                vague = self.is_trait(pt) or has_tvar(pt)
                c, t, tmp = self.expr(a, env, None if vague else pt)
                self.need(c, a)
                seen_types.append(t)
                if self.is_trait(pt):
                    # a trait parameter: the concrete skeleton picks the instance
                    self.assignable_ctx(pt, t, node['line'], node.get('col', 0))
                    mapping[pt[1]] = t[1]
                    argv.append((c, tmp))
                elif has_tvar(pt):
                    self.unify(pt, t, mapping, node['line'], pn, nm)
                    argv.append((c, tmp))
                else:
                    if not self.assignable_ctx(pt, t, node['line'], node.get('col', 0)):
                        raise FzError("parameter '%s' of '%s' is %s, not %s"
                                      % (pn, nm, tname(pt), tname(t)), node['line'])
                    argv.append((widen(c, t, pt), tmp))
            if tps:
                missing = [tp for tp in tps if tp not in mapping]
                if missing:
                    raise FzError("cannot tell what '%s' is in the call to '%s'"
                                  % (missing[0], nm), node['line'],
                                  col=node.get('col', 0),
                                  help="nothing in the argument list mentions it",
                                  notes=['a type parameter is read off the arguments, '
                                         'so at least one parameter has to use it',
                                         'for example `%s<T>(T x)` is called with a value'
                                         % nm])
                # every parameter now has a concrete type, and unification
                # already made it match the argument it was read from
                f = self.instance_of_tparams(f, mapping, node['line'])
            elif mapping:
                f = self.instance_of(f, mapping, node['line'])
            call = '%s(%s)' % (f.get('cname', 'fz_' + nm), ', '.join(c for c, _ in argv))
            # parameters are borrowed, not retained: the argument temp
            # stays registered and the statement flush frees it after the call

            if f['ret'] == ('void',):
                self.emit('%s;' % call)
                return (None, ('void',), None)
            return self.hold(call, f['ret'])

        raise FzError('unknown expression %r' % k, node.get('line', 0))


def expand_uses(items, fname, seen=None, stack=None, mods=None):
    """splice every use'd file's items in place, once, with cycle detection.

    A module's identity is its file name, not its absolute path: the same
    library reached through two different roots (a project-local copy and the
    installed `lib/`, say) is one module and is spliced once. The first
    resolution wins, which keeps the documented "the including file's own
    directory always wins" shadowing rule. Two same-named files with different
    contents are reported, since silently dropping the second one would hide a
    stale copy.
    """
    seen = set() if seen is None else seen
    stack = [] if stack is None else stack
    mods = {} if mods is None else mods
    out = []
    for it in items:
        if it['t'] != 'Use':
            out.append(it)
            continue
        base = os.path.dirname(os.path.abspath(fname))
        raw = it['path']
        path = raw
        if not os.path.isabs(raw):
            # searched in order: next to the including file, then the
            # installed/repo library roots, then FZPATH
            found = None
            for root in use_roots(base):
                cand = os.path.realpath(os.path.join(root, raw))
                if os.path.exists(cand):
                    found = cand
                    break
            path = found if found is not None else os.path.realpath(os.path.join(base, raw))
        else:
            path = os.path.realpath(path)
        if path in stack:
            chain = ' -> '.join(os.path.basename(p) for p in stack + [path])
            raise FzError('use cycle: %s' % chain, it['line'])
        mod = os.path.basename(path)
        if path in seen or mod in mods:
            first = mods.get(mod)
            if first and first != path:
                try:
                    same = (open(first, 'rb').read() == open(path, 'rb').read())
                except OSError:
                    same = True
                if not same:
                    sys.stderr.write(
                        "fz: warning: module '%s' is already included from %s; "
                        "ignoring %s (the two copies differ)\n"
                        % (mod, first, path))
            continue
        if not os.path.exists(path):
            raise FzError("use cannot find '%s'" % it['path'], it['line'])
        try:
            src = open(path, encoding='utf-8').read()
        except OSError as e:
            raise FzError("use cannot read '%s': %s" % (it['path'], e.strerror), it['line'])
        seen.add(path)
        mods[mod] = path
        sub = Parser(lex(src, path), path).parse_program()
        out.extend(expand_uses(sub, path, seen, stack + [path], mods))
    return out



# ---------------------------------------------------------------- audit
class Auditor:
    """a quiet static pass: unreachable statements, unused locals, dropped owners.

    It never changes what the compiler emits - it only says what it noticed.
    """

    OWNING = {'split', 'join', 'replace', 'pad_left', 'pad_right', 'read_line',
              'read_all', 'to_string', 'concat'}

    def __init__(self, items, fname):
        self.items, self.fname = items, fname
        self.notes = []          # (kind, line, col, msg, file, help, notes, label)
        self.scopes = []
        self.params = set()      # parameters of the body being walked, still unread
        self.owner = None
        self.curfile = fname
        self._src = {}           # file -> lines, read once, for caret placement

    def lines_of(self, f):
        if f not in self._src:
            try:
                self._src[f] = open(f, encoding='utf-8').read().splitlines()
            except (OSError, TypeError):
                self._src[f] = []
        return self._src[f]

    def col_of(self, line, name, fallback=0):
        """the column the name actually sits at on that line.

        A statement node records where the statement starts, which is `exists`
        rather than the variable - pointing the caret at the name is worth the
        one string search.
        """
        src = self.lines_of(self.curfile)
        if 0 < line <= len(src):
            # whole words only: `find('x')` would land inside `exists`
            m = re.search(r'\b%s\b' % re.escape(name), src[line - 1])
            if m:
                return m.start() + 1
        return fallback

    def note(self, kind, line, col, msg, help=None, notes=None, label=None,
             width=1):
        """a warning is a message plus the thing to do about it"""
        self.notes.append((kind, line, col or 0, msg, self.curfile,
                           _as_list(help), _as_list(notes), label, width))

    def run(self):
        # Top-level statements share ONE scope for the whole file. Resetting it
        # per statement made every variable look unused to every later statement.
        self.scopes = [{}]
        # `overt`/`hermetic` globals belong to the file, not to the line they
        # are written on: declare every one of them before any body is walked,
        # so a procedure above the global can still use it.
        self.global_names = {}
        for it in self.items:
            if it['t'] != 'Global':
                continue
            self.curfile = it.get('file', self.fname)
            self.global_names[it['name']] = self.curfile
            self.walk_stmt({'t': 'Exists', 'name': it['name'], 'type': it['type'],
                            'init': it['init'], 'line': it['line'],
                            'col': it.get('col', 0)})
        for it in self.items:
            self.curfile = it.get('file', self.fname)
            if it['t'] == 'Global':
                continue
            if it['t'] == 'Function':
                saved = self.scopes
                self.walk_block(it['body'], params=[p[1] for p in it['params']],
                                owner=it['name'])
                self.scopes = saved
            elif it['t'] == 'Skeleton':
                saved = self.scopes
                for m in it['methods']:
                    self.walk_block(m['body'], params=[p[1] for p in m['params']],
                                    owner='%s.%s' % (it['name'], m['name']))
                self.scopes = saved
                self.dead_hermetic(it)
            elif it['t'] == 'Stmt':
                self.walk_stmt(it['node'])
        self.close_scope(0)
        return self.notes

    def dead_hermetic(self, sk):
        """a hermetic procedure no other member calls can never run."""
        herm = [m for m in sk['methods'] if m.get('vis') == 'hermetic']
        if not herm:
            return

        def calls_in(body):
            found = set()

            def walk(x):
                if isinstance(x, dict):
                    if x.get('t') == 'MethodCall':
                        found.add(x['name'])
                    for v in x.values():
                        walk(v)
                elif isinstance(x, list):
                    for v in x:
                        walk(v)
            walk(body)
            return found

        bodies = [(m['name'], calls_in(m['body'])) for m in sk['methods']]
        if sk.get('ctor'):
            bodies.append(('<init>', calls_in(sk['ctor']['body'])))
        for m in herm:
            reachable = set()
            for owner, names in bodies:
                if owner != m['name']:
                    reachable |= names
            if m['name'] not in reachable:
                self.note('warn', m['line'], m.get('col', 0),
                          "'%s.%s' is hermetic and nothing else in '%s' calls it - "
                          "only its own body could, so it can never run"
                          % (sk['name'], m['name'], sk['name']),
                          help="make it `overt` if outside code should call it, or "
                               "call it from another procedure of '%s'" % sk['name'],
                          notes=['`hermetic` is private to the skeleton: no other '
                                 'skeleton and no free procedure may call it'],
                          label='never called')

    def close_scope(self, line=0):
        if not self.scopes:
            return
        scope = self.scopes.pop()
        for name, (ln, used, col, _cf) in scope.items():
            if name.startswith('_'):
                continue        # a leading underscore says "on purpose"
            if not used:
                _sv = self.curfile
                self.curfile = _cf or _sv
                self.note('warn', ln, self.col_of(ln, name, col),
                          "'%s' is declared but never used" % name,
                          help='delete the declaration, or use the value',
                          notes=['an `exists` with no reader still runs its '
                                 'initializer and still owns whatever it holds'],
                          label='never read', width=len(name))
                self.curfile = _sv

    def walk_block(self, blk, params=(), owner=None):
        # a procedure body opens a scope of its own; a nested block opens one on
        # top of what is already there, so outer names stay visible and can be
        # reported as shadowed
        is_body = bool(params) or owner is not None
        if is_body:
            self.params = set(params)   # still never read
            self.owner = owner
        self.scopes.append({})
        for p in params:
            self.scopes[-1][p] = (blk['line'], 1, 0, self.curfile)
        dead = False
        for st in blk['body']:
            if dead:
                self.note('warn', st.get('line', 0), st.get('col', 0),
                          'this statement can never run - the block already ended',
                          help='delete it, or move it above the `return`, `break` '
                               'or `continue` that ends the block early',
                          label='unreachable')
                continue
            self.walk_stmt(st)
            if st['t'] in ('Return', 'Break', 'Continue'):
                dead = True
        for p in (sorted(self.params) if is_body else []):
            if p.startswith('_'):
                continue
            self.note('warn', blk['line'], self.col_of(blk['line'], p, 0),
                      "parameter '%s' is never used" % p,
                      help="drop '%s' from the signature, or read it - every caller "
                           "has to pass it either way" % p,
                      notes=['it is part of the signature of `%s`'
                             % (self.owner or 'this procedure')],
                      label='never read', width=len(p))
        if is_body:
            self.params, self.owner = set(), None
        self.close_scope(blk['line'])

    def declare(self, name, line, col):
        if not self.scopes:
            return
        for outer in self.scopes[:-1]:
            if name in outer:
                if (name in getattr(self, 'global_names', {})
                        and self.global_names[name] != self.curfile):
                    break        # another file's global - shadowing it is normal
                self.note('warn', line, self.col_of(line, name, col),
                          "'%s' shadows the '%s' declared on line %d"
                          % (name, name, outer[name][0]),
                          help='rename one of them - from this line on, the outer '
                               "'%s' can no longer be reached" % name,
                          notes=['shadowing is legal, and is almost never what was '
                                 'meant inside one procedure'],
                          label='shadows', width=len(name))
                break
        self.scopes[-1][name] = (line, 0, col, self.curfile)

    def use(self, name):
        self.params.discard(name)
        for sc in reversed(self.scopes):
            if name in sc:
                ln, _, col, cf = sc[name]
                sc[name] = (ln, 1, col, cf)
                return

    def walk_stmt(self, n):
        if n is None:
            return
        k = n['t']
        if k == 'Exists':
            if n.get('init') is not None:
                self.walk_expr(n['init'])
            self.declare(n['name'], n['line'], n.get('col', 0))
        elif k == 'Assign':
            self.walk_expr(n['value'])
            if n['target']['t'] == 'Var':
                self.use(n['target']['name'])
            else:
                self.walk_expr(n['target'])
        elif k == 'Compound':
            self.walk_expr(n['value'])
            self.walk_expr(n['target'])
        elif k == 'Return':
            if n.get('e') is not None:
                self.walk_expr(n['e'])
        elif k == 'ExprStmt':
            self.dropped(n['e'])
            self.walk_expr(n['e'])
        elif k == 'If':
            self.walk_expr(n['cond'])
            self.walk_block(n['then'])
            els = n.get('else')
            if els is not None:
                if els['t'] == 'Block':
                    self.walk_block(els)
                else:
                    self.scopes.append({})
                    self.walk_stmt(els)
                    self.close_scope(els.get('line', 0))
        elif k == 'While':
            self.walk_expr(n['cond'])
            self.walk_block(n['body'])
        elif k == 'Forall':
            self.walk_expr(n['iter'])
            self.scopes.append({})
            self.declare(n['name'], n['line'], n.get('col', 0))
            self.walk_block(n['body'])
            self.close_scope(n['line'])
        elif k == 'Match':
            self.walk_expr(n['subj'])
            for arm in n['arms']:
                self.scopes.append({})
                for b in arm['binds']:
                    self.declare(b, arm['line'], 0)
                self.walk_block(arm['body'])
                self.close_scope(arm['line'])
        elif k == 'Block':
            self.walk_block(n)
        elif k == 'Free':
            self.walk_expr(n['e'])
        else:
            # a statement kind this pass does not model: still walk the blocks
            # and expressions inside it, so nothing looks unused by accident
            for v in n.values():
                if isinstance(v, dict):
                    if v.get('t') == 'Block':
                        self.walk_block(v)
                    elif 't' in v:
                        self.walk_expr(v)
                elif isinstance(v, list):
                    for x in v:
                        if not isinstance(x, dict):
                            continue
                        if x.get('t') == 'Block':
                            self.walk_block(x)
                        elif 't' in x:
                            self.walk_expr(x)

    # free functions that hand back memory you have to free
    OWNS_CALL = {'split', 'join', 'replace', 'pad_left', 'pad_right', 'read_line',
                 'read_all', 'to_string', 'concat'}
    # procedures that hand back memory you have to free
    OWNS_METHOD = {'substr', 'upper', 'lower', 'trim', 'repeat', 'copy',
                   'replace', 'replace_first', 'strip_prefix', 'strip_suffix',
                   'capitalize', 'chars', 'lines', 'words', 'split',
                   'slice', 'unique', 'keys', 'values'}
    # note: 'reverse' is deliberately absent - it returns a new string but mutates
    # an array in place, and this pass has no types to tell the two apart

    def dropped(self, e):
        """a call that hands back memory, thrown away, is a leak waiting to happen"""
        if e is None:
            return
        k = e.get('t')
        if k == 'Call' and e['name'] in self.OWNS_CALL:
            self.note('warn', e.get('line', 0), e.get('col', 0),
                      "the result of '%s' is thrown away - it is owned, so free it"
                      % e['name'],
                      help="either hold it: `exists string s = %s(...);` and free it "
                           "later, or free it on the spot: `free(%s(...));`"
                           % (e['name'], e['name']),
                      notes=['this allocates, and nothing keeps the pointer - the '
                             'block is gone for good'], label='leaked')
        elif k == 'MethodCall' and e['name'] in self.OWNS_METHOD:
            self.note('warn', e.get('line', 0), e.get('col', 0),
                      "the result of .%s() is thrown away - it is owned, so free it"
                      % e['name'],
                      help="free it on the spot: `free(x.%s(...));`, or keep it in a "
                           "variable" % e['name'],
                      notes=['`.%s()` builds a new string; the receiver is untouched'
                             % e['name']], label='leaked')

    def walk_expr(self, e):
        if e is None:
            return
        k = e['t']
        if k == 'Var':
            self.use(e['name'])
        elif k == 'Call':
            for a in e['args']:
                self.walk_expr(a)
        elif k == 'Bin':
            self.walk_expr(e['left'])
            self.walk_expr(e['right'])
        elif k == 'Un':
            self.walk_expr(e['e'])
        elif k == 'Ternary':
            self.walk_expr(e['cond'])
            self.walk_expr(e['a'])
            self.walk_expr(e['b'])
        elif k == 'MethodCall':
            self.walk_expr(e['obj'])
            for a in e['args']:
                self.walk_expr(a)
        elif k == 'Field':
            self.walk_expr(e['obj'])
        elif k == 'New':
            for a in e['args']:
                self.walk_expr(a)
        elif k == 'Index':
            self.walk_expr(e['obj'])
            self.walk_expr(e['idx'])
        elif k == 'ArrayLit':
            for x in e['elems']:
                self.walk_expr(x)
        else:
            # an expression kind this pass does not model (`horseback`,
            # `wait`, a cast): walk its children anyway, or a name read only
            # inside it is reported as never read
            for v in e.values():
                if isinstance(v, dict):
                    self.walk_expr(v)
                elif isinstance(v, list):
                    for x in v:
                        if isinstance(x, dict):
                            self.walk_expr(x)


def compile_source(src, fname):
    toks = lex(src, fname)
    items = Parser(toks, fname).parse_program()
    items = expand_uses(items, fname)
    return Compiler(items, fname).generate()


VERSION = '8.5.8'

USAGE = """flowerzzz %s - a small static language that compiles to readable C

usage: fz FILE [options]
       fz fmt [--check|--diff] [--tabs|--spaces N] FILE...
       fz build [TARGET...] [--clean|--list] [-- FLAGS...]
       fz search QUERY [--audit]
       fz repl [--history FILE] [--no-history] [--cc CC]
       fz pkg add|list|help|remove|path|export|import ...

  -o, --output PATH   write the generated C here (default: FILE with .c)
      --threads N     bake a default pool size into the binary (env FZ_THREADS
                      overrides it at run time; default: one per core)
      --emit-c        compile to C only; print the C path, do not invoke gcc
      --check         compile to C and type-check, but do not invoke gcc
      --run           build and immediately run the program
                        (anything after -- is passed to the program; read it
                         inside main() with args(), which is a string[])
      --tokens        print the token stream and stop
      --ast           print the parse tree and stop
      --gfx           link SDL2 and enable the gfx_* builtins
      --net           enable the net_* builtins and link the socket layer
      --debug         build with -g and emit #line markers, so gdb and
                      sanitizer reports name the .fz file and line
      --audit         report unused locals, dead code and dropped owners
      --explain CODE  explain a diagnostic, e.g. --explain FZ0003
  -W, --no-warn       silence every warning
      --release       compile require/ensure out (contracts vanish)
      --opt LEVEL     gcc optimisation: 0, 1, 2, 3 or s (default: 2)
      -j N            compile N translation units in parallel (default 0 =
                      one unit). The generated program is sliced into N
                      files and compiled at once, so a big project builds
                      in a fraction of the wall time on a multi-core box.
      --native        pass -march=native: tune for this exact CPU
                      (best with --opt 3; the binary runs here, not elsewhere)
      --asan          build with address/UB sanitisers (debugging)
      --cc CC         C compiler to use (default: $FZ_CC, else gcc)
      --tcc           shorthand for --cc tcc; links fast, does not optimise
      --include DIR   add DIR to the `use` search path (repeatable)
  -h, --help          this text
  -v, --version       version

examples:
  fz hello.fz --run
  fz dog.fz --ast
  fz app.fz --audit --run
  fz app.fz --opt 3 --run        # fastest
  fz app.fz --run -- a b         # pass a b to the program (see args())
  fz app.fz --opt s              # smallest binary
  fz app.fz --tcc --run          # fastest build, slower program
  fz dog.fz --emit-c && less dog.c

  fz fmt app.fz                  # re-indent and re-space in place
  fz fmt --check src/            # exit 1 if anything would change (CI)
  fz fmt --diff app.fz           # show what it would do, change nothing
  fz fmt --spaces=4 app.fz       # indent with 4 spaces (default is a tab)

docs: man fz
""" % VERSION


def dump_tokens(toks):
    out = ['%-6s %-30s %s' % ('KIND', 'VALUE', 'LINE'),
           '-' * 52]
    for kind, val, line in toks:
        if kind == 'STR':
            v = '"%s"' % val.replace('\\', '\\\\').replace('\n', '\\n').replace('\t', '\\t')
        elif kind == 'EOF':
            v = '<end of file>'
        else:
            v = val
        out.append('%-6s %-30s %d' % (kind, v, line))
    return '\n'.join(out)


def _kind(n):
    if 't' in n:
        return n['t']
    if 'vis' in n and 'params' not in n and 'init' in n:
        return 'FieldDecl'
    if 'vis' in n and 'params' in n and 'ret' in n:
        return 'MethodDecl'
    if 'params' in n and 'body' in n:
        return 'CtorDecl'
    return '?'


def _label(n):
    k = _kind(n)
    if k == 'Skeleton':
        return 'Skeleton %s' % n['name']
    if k == 'Function':
        ps = ', '.join('%s %s' % (tname(t), nm) for t, nm, _ in n['params']) or ''
        return 'Function %s(%s) -> %s' % (n['name'], ps, tname(n['ret']))
    if k == 'CtorDecl':
        ps = ', '.join('%s %s' % (tname(t), nm) for t, nm, _ in n['params']) or ''
        return 'Constructor(%s)' % ps
    if k == 'MethodDecl':
        ps = ', '.join('%s %s' % (tname(t), nm) for t, nm, _ in n['params']) or ''
        return 'Method %s %s(%s) -> %s' % (n['vis'], n['name'], ps, tname(n['ret']))
    if k == 'FieldDecl':
        return 'Field %s %s : %s' % (n['vis'], n['name'], tname(n['type']))
    if k == 'Block':
        return 'Block'
    if k == 'Exists':
        return 'Exists %s %s' % (tname(n['type']), n['name'])
    if k == 'Forall':
        return 'Forall %s in ...' % n['name']
    if k == 'Int':
        return 'Int %d' % n['v']
    if k == 'Bool':
        return 'Bool %s' % ('true' if n['v'] else 'false')
    if k == 'Str':
        return 'Str "%s"' % n['v'].replace('\n', '\\n')
    if k == 'Var':
        return 'Var %s' % n['name']
    if k == 'Bin':
        return 'Bin %s' % n['op']
    if k == 'Ternary':
        return 'Ternary ? :'
    if k == 'Unary':
        return 'Unary %s' % n['op']
    if k == 'Call':
        return 'Call %s(...)' % n['name']
    if k == 'New':
        return 'New %s(...)' % n['name']
    if k == 'Field':
        return 'Field .%s' % n['name']
    if k == 'MethodCall':
        return 'MethodCall .%s(...)' % n['name']
    if k == 'ArrayLit':
        return 'ArrayLit [%d]' % len(n['elems'])
    if k == 'ExprStmt':
        return 'ExprStmt'
    return k


def _kids(n):
    k = _kind(n)
    if k == 'Skeleton':
        out = []
        if n['ctor']:
            out.append(n['ctor'])
        out.extend(n['fields'])
        out.extend(n['methods'])
        return out
    if k in ('Function', 'CtorDecl', 'MethodDecl'):
        return [n['body']]
    if k == 'Block':
        return n['body']
    if k == 'FieldDecl':
        return [n['init']] if n['init'] else []
    if k == 'Exists':
        return [n['init']] if n['init'] else []
    if k == 'Assign':
        return [n['target'], n['value']]
    if k == 'ExprStmt':
        return [n['e']]
    if k == 'If':
        return [n['cond'], n['then']] + ([n['else']] if n['else'] else [])
    if k == 'While':
        return [n['cond'], n['body']]
    if k == 'Forall':
        return [n['iter'], n['body']]
    if k == 'Return':
        return [n['e']] if n['e'] else []
    if k == 'Bin':
        return [n['left'], n['right']]
    if k == 'Ternary':
        return [n['cond'], n['a'], n['b']]
    if k == 'Unary':
        return [n['e']]
    if k == 'Call':
        return n['args']
    if k == 'New':
        return n['args']
    if k == 'MethodCall':
        return [n['obj']] + n['args']
    if k == 'Field':
        return [n['obj']]
    if k == 'Index':
        return [n['obj'], n['idx']]
    if k == 'ArrayLit':
        return n['elems']
    return []


def dump_ast(items):
    lines = []

    def walk(n, prefix, last):
        lines.append(prefix + ('`- ' if last else '|- ') + _label(n))
        kids = [c for c in _kids(n) if c]
        sub = prefix + ('   ' if last else '|  ')
        for i, c in enumerate(kids):
            walk(c, sub, i == len(kids) - 1)

    flat = [it['node'] if it.get('t') == 'Stmt' else it for it in items]
    for i, it in enumerate(flat):
        walk(it, '', i == len(flat) - 1)
    return '\n'.join(lines)



# ---------------------------------------------------------------------------
# parallel compilation (-j N)
#
# The generated program is a single translation unit: every procedure is
# `static`, and gcc spends ~90% of its time in opt/codegen with no single
# dominant pass, so there is nothing for a second core to do.  To get a real
# speedup the unit is sliced into N files and compiled at once.
#
# That needs two things done carefully:
#
#   1. the program's procedures lose `static` and gain prototypes, so they can
#      live in different TUs;
#   2. the runtime header's file-scope static *state* (223 objects: the alloc
#      registry, the triangle-soup buffer, the queue, the rng) has to become
#      one shared copy.  Left alone, every TU would get its own allocator
#      buckets and the program segfaults within a second.  So the runtime is
#      emitted twice: once with the `static` dropped (the state TU, which owns
#      the definitions) and once with `extern` (what the part TUs include).
#
# Everything else - typedefs, structs, choice/skel helpers, job trampolines -
# stays in the shared header, unchanged.
# ---------------------------------------------------------------------------

_PART_PROTO = re.compile(r'^static\s+(.+?)\b([A-Za-z_]\w*)\s*\(([^;]*)\)\s*;$')
_PART_DATA = re.compile(r'^static\s+(.+?)\b([A-Za-z_]\w*)\s*(\[[^\]]*\])?\s*(=.*)?;$')
_PART_FNDEF = re.compile(r'^[\w\s\*]+?\b([A-Za-z_]\w*)\s*\([^;]*\)\s*\{')
_PART_DECL = re.compile(r'^(.*?[\s\*])([A-Za-z_]\w*)\s*(\[[^\]]*\])?\s*(=.*)?$')
_PART_MORE = re.compile(r'^\s*\**\s*([A-Za-z_]\w*)\s*(\[[^\]]*\])?\s*(=.*)?$')


def _c_clean(line, state=0):
    """Blank out string/char literals and comments, so braces can be counted."""
    out = []; i = 0; n = len(line)
    while i < n:
        if state == 1:
            j = line.find('*/', i)
            if j < 0:
                return ''.join(out), 1
            i = j + 2; state = 0; continue
        c = line[i]
        if c == '/' and i + 1 < n and line[i + 1] == '*':
            state = 1; i += 2; continue
        if c == '/' and i + 1 < n and line[i + 1] == '/':
            break
        if c in '"\'':
            q = c; i += 1
            while i < n:
                if line[i] == '\\':
                    i += 2; continue
                if line[i] == q:
                    i += 1; break
                i += 1
            out.append(' '); continue
        out.append(c); i += 1
    return ''.join(out), state


def _c_stmt_end(s):
    """Index of the ';' that ends this declaration, ignoring inner ones."""
    depth = 0; i = 0; n = len(s)
    while i < n:
        c = s[i]
        if c in '"\'':
            q = c; i += 1
            while i < n:
                if s[i] == '\\':
                    i += 2; continue
                if s[i] == q:
                    i += 1; break
                i += 1
            continue
        if c in '([{':
            depth += 1
        elif c in ')]}':
            depth -= 1
        elif c == ';' and depth == 0:
            return i
        i += 1
    return n


def _c_split_commas(stmt):
    """Split a declarator list at top-level commas."""
    out = []; cur = []; depth = 0; i = 0; n = len(stmt)
    while i < n:
        c = stmt[i]
        if c in '"\'':
            q = c; cur.append(c); i += 1
            while i < n:
                cur.append(stmt[i])
                if stmt[i] == '\\':
                    i += 1
                    if i < n:
                        cur.append(stmt[i])
                elif stmt[i] == q:
                    i += 1; break
                i += 1
            continue
        if c in '([{':
            depth += 1
        elif c in ')]}':
            depth -= 1
        if c == ',' and depth == 0:
            out.append(''.join(cur)); cur = []; i += 1; continue
        cur.append(c); i += 1
    out.append(''.join(cur))
    return out


def _is_fn_def(first):
    clean = _c_clean(first)[0].strip()
    return bool(_PART_FNDEF.match(clean)) and ';' not in clean.split('{')[0]


def _split_program(src, nparts):
    """Slice a generated program into (header, data, [part, ...])."""
    lines = src.split('\n')
    items = []; cur = []; depth = 0; st = 0
    for ln in lines:
        cl, st = _c_clean(ln, st)
        if depth == 0 and ln.strip() and not ln[0].isspace():
            if cur:
                items.append(cur)
            cur = []
        cur.append(ln)
        depth += cl.count('{') - cl.count('}')
    if cur:
        items.append(cur)

    protos = set()
    for it in items:
        m = _PART_PROTO.match(_c_clean(it[0])[0].strip())
        if m and not _is_fn_def(it[0]):
            protos.add(m.group(2))

    header = []; body = []; data = []
    for it in items:
        clean = _c_clean(it[0])[0].strip()
        if _is_fn_def(it[0]):
            txt = list(it)
            if txt[0].startswith('static '):
                txt[0] = txt[0][7:]
            body.append(txt)
            m = _PART_FNDEF.match(clean)
            if m and m.group(1) not in protos:
                sig = txt[0]
                header.append([sig[:sig.index('{')].rstrip() + ';'])
            continue
        m = _PART_PROTO.match(clean)
        if m:
            header.append([re.sub(r'^static\s+', '', it[0])])
            continue
        m = _PART_DATA.match(clean)
        if m and '(' not in clean.split(';')[0]:
            decl = clean[len('static '):].rstrip()
            if '=' in decl:
                decl = decl[:decl.index('=')].rstrip()
            if decl.endswith(';'):
                decl = decl[:-1].rstrip()
            header.append(['extern ' + decl + ';'])
            d = list(it)
            d[0] = re.sub(r'^static\s+', '', d[0])
            data.append(d)
            continue
        header.append(it)

    body.sort(key=lambda x: -len(x))
    parts = [[] for _ in range(nparts)]
    loads = [0] * nparts
    for it in body:
        k = loads.index(min(loads))
        parts[k].append(it)
        loads[k] += len(it)

    flat = lambda lst: '\n'.join('\n'.join(x) for x in lst)
    return flat(header), flat(data), [flat(p) for p in parts]


def _split_runtime(src):
    """-> (state_src, extern_src) for the runtime header.

    state_src keeps the file-scope static data as external definitions, so one
    TU owns them; extern_src declares the same names for every other TU.
    Functions, prototypes and typedefs are left exactly as they are.
    """
    lines = src.split('\n')
    state = []; ext = []
    i = 0; n = len(lines)
    while i < n:
        ln = lines[i]
        clean = _c_clean(ln)[0].strip()
        m = None
        if ln.startswith('static ') and not _is_fn_def(ln):
            m = _PART_DATA.match(clean)
            if m and '(' in clean.split(';')[0]:
                m = None
        if not m:
            state.append(ln); ext.append(ln); i += 1; continue

        block = [ln]; j = i; bd = 0
        while True:
            cl = _c_clean(block[-1])[0]
            bd += cl.count('{') - cl.count('}')
            if bd == 0 and ';' in cl:
                break
            if j + 1 >= n:
                break
            j += 1; block.append(lines[j])
        stmt = ' '.join(block)
        stmt = stmt[stmt.index('static ') + 7:]
        stmt = stmt[:_c_stmt_end(stmt)].strip()

        decls = _c_split_commas(stmt)
        d0 = _PART_DECL.match(decls[0])
        if not d0:
            state.append(ln); ext.append(ln); i = j + 1; continue
        prefix = d0.group(1)
        names = [(d0.group(2), d0.group(3) or '')]
        for d in decls[1:]:
            dm = _PART_MORE.match(d)
            if dm:
                names.append((dm.group(1), dm.group(2) or ''))
        for nm, dims in names:
            ext.append('extern %s%s%s;' % (prefix, nm, dims))
        state.append(re.sub(r'^static\s+', '', block[0]))
        state.extend(block[1:])
        i = j + 1
    return '\n'.join(state), '\n'.join(ext)


def compile_parallel(ccargs, cpath, csrc, jobs):
    """Compile csrc as `jobs` translation units at once, then link.

    ccargs is the single-TU command line; the compile flags are lifted from it
    and the link step reuses the same flags minus the source.
    """
    d = os.path.dirname(os.path.abspath(cpath))
    stem = os.path.splitext(os.path.basename(cpath))[0]
    rpath = os.path.join(d, 'fz_runtime.h')
    if not os.path.exists(rpath):
        rpath = RUNTIME
    hdr, data, parts = _split_program(csrc, jobs)
    state_src, ext_src = _split_runtime(open(rpath).read())

    files = []
    def w(name, text):
        p = os.path.join(d, name)
        with open(p, 'w') as fh:
            fh.write(text)
        files.append(p)
        return p

    w('fz_runtime_split.h', ext_src)
    w('fz_runtime_state.h', state_src)
    hpath = w(stem + '.h',
              '#pragma once\n' + hdr.replace('"fz_runtime.h"',
                                              '"fz_runtime_split.h"') + '\n')
    srcs = [w(stem + '_state.c', '#include "fz_runtime_state.h"\n'),
            w(stem + '_data.c', '#include "%s.h"\n%s\n' % (stem, data))]
    for k, p in enumerate(parts):
        srcs.append(w('%s_p%d.c' % (stem, k),
                      '#include "%s.h"\n%s\n' % (stem, p)))

    # compile flags: everything in ccargs except the source, the -o and the
    # link-only bits
    flags = []
    drop_next = False
    for a in ccargs[1:]:
        if drop_next:
            drop_next = False
            continue
        if a in ('-o', '-Wl,-dynamic-linker'):
            drop_next = True
            continue
        if a == cpath or a.startswith('-l'):
            continue
        flags.append(a)

    objs = []
    procs = []
    for s in srcs:
        o = s[:-2] + '.o'
        objs.append(o)
        procs.append(subprocess.Popen([ccargs[0]] + flags + ['-c', s, '-o', o],
                                      stdout=subprocess.PIPE,
                                      stderr=subprocess.PIPE, text=True))
    err = ''
    for p in procs:
        out, e = p.communicate()
        err += e
    if any(p.returncode != 0 for p in procs):
        return 1, err

    link = [ccargs[0], '-o', ccargs[ccargs.index('-o') + 1]] + objs + \
           [a for a in ccargs[1:] if a.startswith('-l') or a.startswith('-Wl,')]
    r = subprocess.run(link, capture_output=True, text=True)
    if r.returncode != 0:
        return 1, r.stderr
    for f in files + objs:
        try:
            os.remove(f)
        except OSError:
            pass
    return 0, err


def main():
    argv = sys.argv[1:]
    if not argv or argv[0] in ('-h', '--help'):
        sys.stdout.write(USAGE)
        return 0
    if argv[0] in ('-v', '--version'):
        print('flowerzzz %s' % VERSION)
        return 0

    if argv[0] == 'fmt':
        import fzfmt
        return fzfmt.main(argv[1:])

    if argv[0] == 'repl':
        import fzrepl
        return fzrepl.main(argv[1:])

    if argv[0] == 'build':
        import fzbuild
        return fzbuild.main(argv[1:])

    ap = argparse.ArgumentParser(prog='fz', add_help=False)
    ap.add_argument('file', nargs='?')
    ap.add_argument('-o', '--output')
    ap.add_argument('--emit-c', action='store_true')
    ap.add_argument('--check', action='store_true')
    ap.add_argument('--run', action='store_true')
    ap.add_argument('--tokens', action='store_true')
    ap.add_argument('--ast', action='store_true')
    ap.add_argument('--audit', action='store_true',
                    help='print the warnings and a count of them (warnings are on by default)')
    ap.add_argument('-W', '--no-warn', action='store_true',
                    help='silence every warning')
    ap.add_argument('--explain', metavar='CODE',
                    help='explain a diagnostic code, e.g. --explain FZ0002')
    ap.add_argument('--vocab', action='store_true',
                    help='print the language vocabulary (keywords, types, builtins, libs) as JSON and exit')
    ap.add_argument('--include', action='append', default=[], metavar='DIR',
                    help='add DIR to the `use` search path (repeatable)')
    ap.add_argument('--release', action='store_true', help='compile contracts out')
    ap.add_argument('-j', '--jobs', type=int, default=0, metavar='N',
                    help='compile N translation units in parallel '
                         '(0 = one unit, the default)')
    ap.add_argument('--threads', type=int, default=0,
                    help='cap the horseback worker pool (default: one per core)')
    ap.add_argument('--gfx', action='store_true',
                    help='link SDL2 and enable the gfx builtins')
    ap.add_argument('--net', action='store_true',
                    help='enable the net builtins and link the socket layer')
    ap.add_argument('--debug', action='store_true',
                    help='build with -g and emit #line markers naming the .fz source')
    ap.add_argument('--asan', action='store_true',
                    help='build with address/undefined sanitisers')
    ap.add_argument('--opt', choices=['0', '1', '2', '3', 's'], default='2',
                    help='gcc optimisation level (default: 2)')
    ap.add_argument('--native', action='store_true',
                    help='pass -march=native: tune for this exact CPU '
                         '(pair it with --opt 3)')
    ap.add_argument('--cc', metavar='CC',
                    help='C compiler to use (default: $FZ_CC, else gcc). '
                         'tcc is supported and links far faster.')
    ap.add_argument('--tcc', action='store_true',
                    help='shorthand for --cc tcc: use TinyCC. Links a small '
                         'program in roughly a fourteenth of the time gcc does, '
                         'at the cost of no optimisation.')
    ap.add_argument('-h', '--help', action='store_true')
    ap.add_argument('-v', '--version', action='store_true')
    _raw = argv
    _progargs = []
    if '--' in _raw:
        _k = _raw.index('--')
        _progargs = _raw[_k + 1:]
        _raw = _raw[:_k]
    a, _extras = ap.parse_known_args(_raw)
    del INCLUDE_DIRS[:]
    INCLUDE_DIRS.extend(a.include)
    progargs = _extras + _progargs
    # --threads is baked into the generated C as FZ_DEFAULT_THREADS (see
    # codegen). We do NOT export FZ_THREADS here: that would let the build-time
    # flag beat a runtime FZ_THREADS override, inverting the precedence.

    if a.explain:
        sys.stdout.write(explain(a.explain) + '\n')
        return 0
    if a.vocab:
        import json as _json
        _libdir = os.path.join(os.path.dirname(os.path.abspath(__file__)), 'lib')
        _libs = {}
        if os.path.isdir(_libdir):
            for _fn in sorted(os.listdir(_libdir)):
                if not _fn.endswith('.fz'):
                    continue
                _stem = _fn[:-3]
                _names = []
                try:
                    _src = open(os.path.join(_libdir, _fn), encoding='utf-8').read()
                except OSError:
                    _src = ''
                for _m in re.finditer(r'^\s*(?:overt|hermetic)\s+(?:skeleton|choice|trait)\s+(\w+)', _src, re.M):
                    _names.append(_m.group(1))
                for _m in re.finditer(r'^\s*(?:overt|hermetic)\s+(\w+)\s*\(', _src, re.M):
                    if _m.group(1) not in ('skeleton', 'choice', 'trait'):
                        _names.append(_m.group(1))
                _libs[_stem] = sorted(n for n in set(_names) if not n.startswith('_') and not n.startswith('fz_'))
        _types = ['int', 'int64', 'int128', 'float', 'float128', 'bool', 'string',
                  'bytes', 'void', 'map', 'task']
        _builtins = sorted(set(STDLIB) | set(FSTDLIB) | set(BBUILTINS))
        sys.stdout.write(_json.dumps({
            'version': VERSION,
            'keywords': sorted(KEYWORDS),
            'types': _types,
            'builtins': _builtins,
            'libs': _libs,
        }) + '\n')
        return 0
    if not a.file:
        ap.error('no input file (fz FILE, or --explain CODE)')

    try:
        src = open(a.file).read()
    except FileNotFoundError:
        sys.stderr.write("fz: no such file '%s'\n" % a.file)
        return 1
    except IsADirectoryError:
        sys.stderr.write("fz: '%s' is a directory\n" % a.file)
        return 1

    # ---- front-end only modes
    try:
        toks = lex(src, a.file)
        items = Parser(toks, a.file).parse_program()
        # ---- warnings: the audit pass runs on every compile now, not only
        #      under --audit. It never changes what is emitted, so a warning
        #      can never be the reason a build fails.
        if not a.no_warn or a.audit:
            try:
                notes = Auditor(expand_uses(items, a.file), a.file).run()
            except Exception:
                notes = []      # a warning must never take a build down with it
            notes.sort(key=lambda n: (n[4] or '', n[1], n[2]))
            for kind, ln, col, msg, fn, helps, extra, label, width in notes:
                sys.stderr.write(format_warning(msg, ln, col, fn, a.file,
                                                help=helps, notes=extra,
                                                label=label, width=width) + '\n')
            if a.audit and notes:
                sys.stderr.write('%d warning(s) generated\n' % len(notes))
    except FzError as e:
        sys.stderr.write(format_error(e, a.file) + '\n')
        code = error_code(e.msg)
        if code != 'FZ0000':
            sys.stderr.write('fz: for more about this, try `fz --explain %s`\n'
                             % code)
        return 1

    if a.tokens:
        print(dump_tokens(toks))
        return 0
    if a.ast:
        print(dump_ast(items))
        return 0

    # ---- code generation
    if a.debug:
        DEBUG_LINES.append(1)       # the emitter checks this while it runs
    comp = None
    try:
        items = expand_uses(items, a.file)
        comp = Compiler(items, a.file)
        comp.release = a.release
        comp.default_threads = a.threads
        csrc = comp.generate()
    except FzError as e:
        # an error raised while compiling a use'd file has no file of its own
        # on the exception; it belongs to whatever item was being compiled
        if e.fname is None and comp is not None:
            e.fname = getattr(comp, 'curfile', None)
        sys.stderr.write(format_error(e, a.file) + '\n')
        code = error_code(e.msg)
        if code != 'FZ0000':
            sys.stderr.write('fz: for more about this, try `fz --explain %s`\n'
                             % code)
        return 1

    cpath = a.output or os.path.splitext(a.file)[0] + '.c'
    # `fz x.fz -o prog` means "call the binary prog", but the C has to land
    # somewhere too. Without a source suffix the two paths coincide and gcc
    # dies with "input file is the same as output file", so give the C its
    # own name and let the binary keep the one the user asked for.
    if os.path.splitext(cpath)[1].lower() not in ('.c', '.h'):
        cpath += '.c'
    with open(cpath, 'w') as fh:
        fh.write(csrc)
    _sync_runtime_header(cpath)

    if a.emit_c:
        print(cpath)
        return 0
    if a.check:
        print('%s: ok' % a.file)
        return 0

    binp = os.path.abspath(os.path.splitext(cpath)[0])

    # A file with a double extension - notes.fz.bak, old.fz.old - has a stem
    # that is itself a source file: splitext('notes.fz.bak') is ('notes.fz',
    # '.bak'), so the binary would land exactly on notes.fz and destroy it.
    # Refuse rather than eat someone's source.
    # Refuse if that path already holds something that is not a previous build.
    # An ELF is our own last binary and is safe to replace; anything else -
    # notably a source file - is somebody's work.
    if os.path.abspath(binp) != os.path.abspath(a.file) and os.path.exists(binp):
        try:
            with open(binp, 'rb') as fh:
                magic = fh.read(4)
        except OSError:
            magic = b''
        if magic != b'\x7fELF':
            sys.stderr.write(
                "fz: refusing to overwrite %s with the compiled binary\n"
                "    its name collides with the output name derived from %s\n"
                "    (a double extension makes the stems overlap).\n"
                "    pass -o NAME to put the binary somewhere else.\n"
                % (os.path.basename(binp), os.path.basename(a.file)))
            return 1
    # -O<level>: 's' means size, digits mean speed. -lm is required because the
    # runtime's fz_fsqrt/fz_fpow call into libm; -O2 used to hide that by
    # dead-stripping them, so any program that actually used them failed to link.
    optflag = '-Os' if a.opt == 's' else '-O' + a.opt
    if a.debug and a.opt not in ('0', 'g'):
        # a debug build you cannot set a breakpoint in is a debug build that
        # lied to you: -O2 inlines the procedure away. Keep the symbols useful.
        optflag = '-Og'
    # -fwrapv: the language says int is 32-bit two's complement and wraps, but
    # signed overflow is undefined in C, so without this gcc is free to assume
    # it never happens and delete the wrap out from under a hash or an LCG.
    # --gfx is the only thing that pulls in a third-party library. Without it
    # the link line is unchanged, so ordinary programs stay dependency-free.
    if GFX_USED and not a.gfx:
        sys.stderr.write(
            "fz: %s uses the graphics builtins (%s) but was not built with --gfx\n"
            "    rebuild with:  fz %s --gfx --run\n"
            % (a.file, ', '.join(sorted(set(GFX_USED))), a.file))
        return 1
    gfxflags = ['-DFZ_GFX', '-lSDL2'] if a.gfx else []
    if NET_USED and not a.net:
        sys.stderr.write(
            "fz: %s uses the network builtins (%s) but was not built with --net\n"
            "    rebuild with:  fz %s --net --run\n"
            % (a.file, ', '.join(sorted(set(NET_USED))), a.file))
        return 1
    netflags = ['-DFZ_NET'] if a.net else []
    dbgflags = ['-g'] if a.debug else []
    # --asan: address + undefined-behaviour sanitisers, so a heap overflow or a
    # use-after-free is caught at the point it happens instead of corrupting the
    # alloc registry. Debug symbols kept so the report names a line.
    asanflags = (['-fsanitize=address,undefined', '-fno-omit-frame-pointer', '-g']
                 if a.asan else [])
    # --native: let gcc pick the instruction set of the CPU it is running on.
    # The binary then runs here and only here - AVX-512 or whatever this box
    # has - so it is a build flag, not a distribution flag.
    nativeflags = []
    if a.native:
        nativeflags = ['-march=native']
    # explicit --cc beats --tcc, which beats the environment, which beats gcc.
    cc = a.cc or ('tcc' if a.tcc else None) or os.environ.get('FZ_CC') or 'gcc'
    if os.path.basename(cc).startswith('tcc'):
        if a.native:
            sys.stderr.write('fz: --native is a gcc flag; tcc ignores it\n')
        # TinyCC: no warning flags to speak of, no optimiser, and it defaults to
        # the glibc loader path (/lib/ld-linux.so.2). Point it at the musl loader
        # that actually exists on this system, or the binary will not exec.
        loader = []
        for cand in ('/lib/ld-musl-i386.so.1', '/lib/ld-musl-x86_64.so.1',
                     '/lib/ld-musl-x86.so.1'):
            if os.path.exists(cand):
                loader = ['-Wl,-dynamic-linker,' + cand]
                break
        ccargs = ([cc, '-std=c11', '-I', os.path.dirname(RUNTIME),
                   '-o', binp, cpath, '-lm'] + loader + gfxflags)
    else:
        ccargs = ([cc, optflag] + nativeflags + ['-fwrapv', '-std=c11',
                   '-Wall', '-Wextra',
                   '-Wno-unused-parameter', '-Wno-unused-variable',
                   '-Wno-unused-but-set-variable', '-Wno-unused-function',
                   '-I', os.path.dirname(RUNTIME),
                   '-o', binp, cpath, '-lm'] + gfxflags + netflags
                  + dbgflags + asanflags)
    if a.jobs > 1 and not a.asan and not a.tcc and cc.endswith(('gcc', 'cc', 'clang')):
        rc, cerr = compile_parallel(ccargs, cpath, csrc, a.jobs)
        if rc != 0:
            sys.stderr.write('fz: the C backend refused this\n' + cerr)
            return 1
        # gcc's diagnostics are captured, not shown, on a clean build - same as
        # the single-unit path. With N parts the same header warning would
        # otherwise arrive N times over.
        r = None
    else:
        r = subprocess.run(ccargs, capture_output=True, text=True)
        if r.returncode != 0:
            sys.stderr.write('fz: the C backend refused this\n' + r.stderr)
            return 1
    if a.run:
        return subprocess.run([binp] + progargs).returncode
    print(binp)
    return 0


if __name__ == '__main__':
    sys.exit(main())
