"""fz repl — an interactive flowerzzz session with history.

flowerzzz is a whole-program compiler: there is no interpreter to poke at, so
the repl is built out of the compiler itself.  Every line you type is appended
to a program, the program is rebuilt and run, and only the output of the new
statement is shown.  That is what makes state survive between prompts:

    fz> exists int x = 5;
    fz> x = x + 1;
    fz> x
    6

The replay is honest about its cost: earlier statements run again every time
(a `println` from line 3 is hidden, but a `write_file` from line 3 happens
again).  Put side effects at the end, or use `:save` and run the result as a
program.

What you can type
    a statement       exists int x = 5;   println(x);   for (...) { ... }
    an expression     1 + 2  ->  printed as 3 (wrapped in println for you)
    a declaration     overt add(int a) : int { return a + 1; }   (hoisted out
                      of main, so a skeleton or a procedure you define stays
                      defined)
    a use             use "strx.fz";      (hoisted to the top of the program)
    a command         :help  :quit  :clear  :src  :save FILE  :history
    a history entry   !12   !-3   !!

History
    Every line is kept in ~/.local/share/flowerzzz/repl_history (or
    $FZ_REPL_HISTORY, or --history FILE), read at start-up and written on
    every entry, so the up-arrow works across sessions as well as inside one.

Multi-line input
    An unbalanced `{` or `(` keeps reading at the `..>` prompt until it closes.
"""

import json
import os
import re
import shutil
import subprocess
import sys
import tempfile

try:
    import readline
except Exception:          # a python built without readline still repls
    readline = None

import flowerzzz as F

MARK = '__fzrepl_output_mark__'
PROMPT = 'fz> '
CONT_PROMPT = '..> '
RUN_TIMEOUT = 30

# first word -> the line is a statement, not an expression to echo
STMT_WORDS = {
    'exists', 'overt', 'hermetic', 'if', 'else', 'for', 'forall', 'while',
    'return', 'defer', 'free', 'use', 'match', 'try', 'catch', 'require',
    'ensure', 'break', 'continue', 'println', 'print', 'skeleton', 'trait',
    'choice', 'wait', 'send_off', 'horseback',
}

USAGE = """fz repl - an interactive flowerzzz session

usage: fz repl [options]

  --history FILE   keep the history here (default: ~/.local/share/flowerzzz/repl_history)
  --no-history     do not read or write a history file at all
  --cc CC          C compiler to use (default: tcc if installed, else gcc)
  -h, --help       this text

At the prompt: :help for commands, :quit or Ctrl-D to leave.
"""


def history_path():
    """Where the history lives.  XDG first, so a clean $HOME can take it."""
    env = os.environ.get('FZ_REPL_HISTORY')
    if env:
        return os.path.expanduser(env)
    base = os.environ.get('XDG_DATA_HOME') or os.path.expanduser('~/.local/share')
    return os.path.join(base, 'flowerzzz', 'repl_history')


def _strip_comments(text):
    """Remove // and /* */ comments, leaving string literals alone.  A line
    that is nothing but a comment has nothing to compile."""
    out = []
    i, n = 0, len(text)
    in_str = False
    while i < n:
        c = text[i]
        if in_str:
            out.append(c)
            if c == '\\' and i + 1 < n:
                out.append(text[i + 1]); i += 2; continue
            if c == '"':
                in_str = False
            i += 1
            continue
        if c == '"':
            in_str = True; out.append(c); i += 1; continue
        if text.startswith('//', i):
            j = text.find('\n', i)
            if j < 0:
                break
            i = j
            continue
        if text.startswith('/*', i):
            j = text.find('*/', i + 2)
            if j < 0:
                break
            i = j + 2
            continue
        out.append(c); i += 1
    return ''.join(out)


def _classify(t):
    """Is this entry a bare expression to echo, or a statement to run?

    Guessing from the text is not good enough: `ra++` and `ra` look alike, and
    `x;` compiles fine as a discarded statement.  So parse it with the real
    parser: an entry whose body is one ExprStmt that is not a call is an
    expression, and gets wrapped in println.  Anything else - a call, an
    assignment, a declaration, a loop - is a statement.
    """
    body = t if t.endswith((';', '}')) else t + ';'
    src = 'overt main() : void {\n' + body + '\n}\n'
    try:
        items = F.Parser(F.lex(src, '<repl>'), '<repl>').parse_program()
        for it in items:
            if it.get('t') == 'Function' and it.get('name') == 'main':
                stmts = it['body'].get('body', [])
                if len(stmts) == 1 and stmts[0].get('t') == 'ExprStmt':
                    if stmts[0]['e'].get('t') == 'Call':
                        return 'call'   # echo it if it returns something
                    return 'expr'
                return 'stmt'
    except Exception:
        return 'stmt'      # let the normal path report the error
    return 'stmt'


def _dedent(text):
    """Strip the common leading whitespace from a multi-line entry, so a
    block typed at the continuation prompt re-indents cleanly."""
    lines = text.splitlines()
    indents = [len(l) - len(l.lstrip()) for l in lines if l.strip()]
    if not indents:
        return text
    cut = min(indents)
    return '\n'.join(l[cut:] if l.strip() else l for l in lines)


def _first_word(s):
    m = re.match(r'\s*([A-Za-z_][A-Za-z0-9_]*)', s)
    return m.group(1) if m else ''


def _balanced(text):
    """True when every { and ( opened outside a string has been closed.

    Deliberately not a parser: it only decides whether to keep reading at the
    `..>` prompt.  A brace inside a string literal does not count.
    """
    depth = 0
    in_str = False
    i = 0
    while i < len(text):
        c = text[i]
        if in_str:
            if c == '\\':
                i += 2
                continue
            if c == '"':
                in_str = False
        elif c == '"':
            in_str = True
        elif c == '/' and i + 1 < len(text) and text[i + 1] == '/':
            j = text.find('\n', i)
            i = len(text) if j < 0 else j
            continue
        elif c in '{(':
            depth += 1
        elif c in '})':
            depth -= 1
        i += 1
    return depth <= 0


def strip_leak_report(err):
    """Drop the leak report a repl run always earns: a session that declares
    `exists int[] a = [...]` and never frees it is normal here, and the report
    would be printed after every single line."""
    out, skipping = [], False
    for ln in err.splitlines():
        if 'leaked allocation(s)' in ln:
            skipping = True
            continue
        if skipping:
            if ln.startswith(' ') or ln.startswith('\t'):
                continue
            skipping = False
        out.append(ln)
    return '\n'.join(out)


class Session:
    """The accumulated program: a prelude of `use`s, top-level declarations,
    and the statements that make up main's body."""

    def __init__(self, cc=None):
        self.prelude, self.decls, self.body = [], [], []
        self.dir = tempfile.mkdtemp(prefix='fzrepl-')
        self.src = os.path.join(self.dir, 'repl.fz')
        self.cpath = os.path.join(self.dir, 'repl.c')
        self.binp = os.path.join(self.dir, 'repl.bin')
        self.cc = cc or ('tcc' if shutil.which('tcc') else 'gcc')

    # ---------------------------------------------------------------- source
    def program(self, body_extra=()):
        out = []
        if self.prelude:
            out += list(self.prelude) + ['']
        if self.decls:
            out += list(self.decls) + ['']
        out.append('overt main() : void {')
        for st in self.body:
            out += ['    ' + ln for ln in _dedent(st).splitlines()]
        for ln in body_extra:
            out.append('    ' + ln)
        out.append('}')
        return '\n'.join(out) + '\n'

    def source(self):
        return self.program()

    # ---------------------------------------------------------------- build
    def _ccargs(self):
        runtime_dir = os.path.dirname(F.RUNTIME)
        if os.path.basename(self.cc).startswith('tcc'):
            args = [self.cc, '-std=c11', '-I', runtime_dir, '-o', self.binp,
                    self.cpath, '-lm']
            for cand in ('/lib/ld-musl-i386.so.1', '/lib/ld-musl-x86_64.so.1',
                         '/lib/ld-musl-x86.so.1'):
                if os.path.exists(cand):
                    args.append('-Wl,-dynamic-linker,' + cand)
                    break
            return args
        return [self.cc, '-O0', '-fwrapv', '-std=c11', '-w', '-I', runtime_dir,
                '-o', self.binp, self.cpath, '-lm']

    def _compile(self, src):
        with open(self.src, 'w') as fh:
            fh.write(src)
        toks = F.lex(src, self.src)
        items = F.Parser(toks, self.src).parse_program()
        items = F.expand_uses(items, self.src)
        comp = F.Compiler(items, self.src)
        csrc = comp.generate()
        with open(self.cpath, 'w') as fh:
            fh.write(csrc)
        F._sync_runtime_header(self.cpath, quiet=True)
        r = subprocess.run(self._ccargs(), capture_output=True, text=True)
        if r.returncode != 0:
            raise RuntimeError('the C backend refused this:\n' + r.stderr.strip())

    def _run(self):
        try:
            r = subprocess.run([self.binp], capture_output=True, text=True,
                               stdin=subprocess.DEVNULL, timeout=RUN_TIMEOUT)
        except subprocess.TimeoutExpired:
            return '', 'timed out after %ds' % RUN_TIMEOUT, 1
        return r.stdout, r.stderr, r.returncode

    # ---------------------------------------------------------------- eval
    def _attempt_body(self, stmt):
        """Compile and run with `stmt` appended after a marker; return
        (new_output, stderr, rc).  Raises F.FzError on a compile error."""
        src = self.program(['println("%s");' % MARK] + stmt.splitlines())
        self._compile(src)
        out, err, rc = self._run()
        i = out.rfind(MARK)
        if i >= 0:
            out = out[i + len(MARK):]
            if out.startswith('\n'):
                out = out[1:]
        return out, err, rc

    def _error_text(self, exc, block_line, original=''):
        text = F.format_error(exc, self.src)
        # the frame is the session program; report the line within the entry
        # the user just typed rather than the line in the rebuilt whole
        rel = (exc.line - block_line + 1) if exc.line else 0
        if rel > 0:
            gen = ''
            m = re.search(r'^ \d+ \| (.*)$', text, flags=re.M)
            if m:
                gen = m.group(1)
            shift = len(gen) - len(gen.lstrip()) if gen else 0
            # a wrapped entry (`println(x)`) puts the column off by the length
            # of the prefix on its first line
            prefix = 0
            if rel == 1 and original:
                cand = getattr(self, '_last_cand', '') or ''
                cfirst = cand.splitlines()[0] if cand else ''
                idx = cfirst.find(original.splitlines()[0].strip())
                if idx > 0:
                    prefix = idx
            col = max(1, (exc.col or 1) - shift - prefix)
            text = text.replace('%s:%d:%d' % (self.src, exc.line, exc.col or 1),
                                '<repl>:%d:%d' % (rel, col))
            text = text.replace('%s:%d:' % (self.src, exc.line),
                                '<repl>:%d:%d' % (rel, col))
            olines = original.splitlines() or ['']
            oline = olines[rel - 1] if 0 < rel <= len(olines) else olines[0]
            text = re.sub(r'^ \d+ \|.*$', lambda mm: ' %d | %s' % (rel, oline),
                          text, count=1, flags=re.M)
            cut = shift + prefix
            if cut:
                # the frame now shows the entry as typed, which has `cut` fewer
                # columns of decoration: pull the caret back to match
                text = re.sub(r'^( *\| )( *)(\^)',
                              lambda mm: mm.group(1)
                              + mm.group(2)[cut:] + mm.group(3),
                              text, count=1, flags=re.M)
        else:
            text = text.replace(self.src, '<repl>')
        return text

    def _block_start(self, kind):
        """1-based line number in the generated program where `extra_lines`
        begin (so an error can be renumbered relative to what was typed)."""
        out = []
        if self.prelude:
            out += list(self.prelude) + ['']
        if self.decls:
            out += list(self.decls) + ['']
        out.append('overt main() : void {')
        if kind == 'prelude':
            return 1
        if kind == 'decls':
            return len(self.prelude) + (2 if self.prelude else 0) + 1
        for st in self.body:
            out += ['    ' + ln for ln in st.splitlines()]
        return len(out) + 2

    def _keep(self, kind, text):
        (self.prelude if kind == 'prelude' else
         self.decls if kind == 'decls' else self.body).append(text)

    def _try(self, kind, cand):
        """Try one candidate.  On success keep it and return
        ('ok', output, stderr, rc); on a compile error return
        ('err', FzError, block_line)."""
        block_line = self._block_start(kind)
        self._last_block = block_line
        self._last_cand = cand
        if kind == 'body':
            # the marker goes in front of the new statement, and the statement
            # is not in self.body yet - so only its own output follows it
            try:
                self._compile(self.program(['println("%s");' % MARK]
                                           + cand.splitlines()))
            except F.FzError as e:
                return ('err', e, block_line)
            except RuntimeError as e:
                return ('cerr', str(e), block_line)
            out, err, rc = self._run()
            i = out.rfind(MARK)
            if i >= 0:
                out = out[i + len(MARK):]
                if out.startswith('\n'):
                    out = out[1:]
            if rc == 0:
                self.body.append(cand)
            return ('ok', out, strip_leak_report(err), rc)
        self._keep(kind, cand)
        try:
            self._compile(self.program())
        except F.FzError as e:
            self._keep_pop(kind)
            return ('err', e, block_line)
        except RuntimeError as e:
            self._keep_pop(kind)
            return ('cerr', str(e), block_line)
        out, err, rc = self._run()
        if rc != 0:
            self._keep_pop(kind)
        return ('ok', '', strip_leak_report(err), rc)

    def _keep_pop(self, kind):
        lst = (self.prelude if kind == 'prelude' else
               self.decls if kind == 'decls' else self.body)
        if lst:
            lst.pop()

    def submit(self, text):
        """Evaluate one entry.  Returns the text to print (may be '')."""
        t = text.strip()
        if not t:
            return ''
        t = _strip_comments(t).strip()
        if not t:
            return ''          # a comment on its own: nothing to do

        if t.startswith('use ') or _first_word(t) in ('overt', 'hermetic'):
            kind = 'prelude' if t.startswith('use ') else 'decls'
            cands = [t] if t.endswith((';', '}')) else [t + ';']
            for c in cands:
                r = self._try(kind, c)
                if r[0] == 'ok':
                    return '' if r[2] == '' else r[2]
                return self._render_failure(r, t)
            return ''

        # The parser decides: a bare expression is echoed, a statement runs.
        # `ra++` is a statement; `ra` is an expression; `f(x);` is a call - and
        # a call is echoed when it returns something, run plainly when it does
        # not (println("hi") would not survive being wrapped in println).
        kind = _classify(t)
        stmt = t if t.endswith((';', '}')) else t + ';'
        if kind in ('expr', 'call'):
            r = self._try('body', 'println(%s);' % t.rstrip(';').rstrip())
            if r[0] == 'ok':
                if r[3] != 0:
                    # compiled, ran, failed: _try did not keep it
                    msg = r[2].strip() or 'the program exited %d' % r[3]
                    return self._runtime_text(msg)
                return r[1] + (r[2] + '\n' if r[2] else '')
            if kind == 'call':
                r = self._try('body', stmt)     # a void call: just run it
                if r[0] == 'ok':
                    if r[3] != 0:
                        msg = r[2].strip() or 'the program exited %d' % r[3]
                        return self._runtime_text(msg)
                    return r[1] + (r[2] + '\n' if r[2] else '')
            return self._render_failure(r, t)
        r = self._try('body', stmt)
        if r[0] == 'ok':
            if r[3] != 0:
                msg = r[2].strip() or 'the program exited %d' % r[3]
                return self._runtime_text(msg)
            return r[1] + (r[2] + '\n' if r[2] else '')
        return self._render_failure(r, t)

    def _runtime_text(self, msg):
        """A runtime error names a line in the rebuilt program; map it back to
        the line the user just typed."""
        blk = getattr(self, '_last_block', 0)
        msg = msg.replace(self.src, '<repl>')
        if blk:
            msg = re.sub(r'repl\.fz:(\d+)',
                         lambda m: '<repl>:%d' % max(1, int(m.group(1)) - blk + 1),
                         msg)
        return msg

    def _render_failure(self, r, original=''):
        kind, payload, block_line = r
        if kind == 'err':
            return self._error_text(payload, block_line, original)
        return payload

    # ---------------------------------------------------------------- misc
    def reset(self):
        self.prelude, self.decls, self.body = [], [], []

    def save(self, path):
        with open(os.path.expanduser(path), 'w') as fh:
            fh.write(self.program())
        return path

    def cleanup(self):
        shutil.rmtree(self.dir, ignore_errors=True)


HELP = """commands
  :help            this list
  :quit, :q        leave (Ctrl-D does the same)
  :clear, :reset   forget every statement and start a new session
  :src             print the program built so far
  :save FILE       write that program to FILE as a runnable .fz
  :history         number the history entries
  :delete          empty the history file

what you can type
  a statement      exists int x = 5;   println(x);   for (...) { ... }
  an expression    1 + 2  (printed for you - it becomes println(1 + 2))
  a declaration    overt add(int a) : int { return a + 1; }
  a use            use "strx.fz";
  a history entry  !12   !-3   !!   (shell-style, on this session's history)

every entry rebuilds and re-runs the whole session, so state survives - but so
do side effects: an earlier println is hidden, an earlier write_file is not."""


def _load_history(path):
    """Read the history file into readline (for the up-arrow) and return the
    entries.  One JSON string per line, so a multi-line entry survives."""
    entries = []
    try:
        with open(path, encoding='utf-8') as fh:
            for ln in fh:
                ln = ln.rstrip('\n')
                if not ln:
                    continue
                try:
                    entries.append(json.loads(ln))
                except ValueError:
                    entries.append(ln)
    except OSError:
        pass
    if readline is not None:
        for e in entries:
            readline.add_history(e)
        try:
            readline.set_history_length(2000)
        except Exception:
            pass
    return entries


def _save_history(path, entries):
    try:
        d = os.path.dirname(os.path.abspath(path))
        if d and not os.path.isdir(d):
            os.makedirs(d, exist_ok=True)
        with open(path, 'w', encoding='utf-8') as fh:
            for e in entries[-2000:]:
                fh.write(json.dumps(e) + '\n')
    except OSError:
        pass


def _expand_bang(line, hist):
    """`!12` / `!-3` / `!!` -> the history entry, or None if not a bang."""
    if not line.startswith('!') or line.startswith('!='):
        return None
    if not hist:
        return None
    arg = line[1:].strip()
    try:
        if arg == '' or arg == '!':
            return hist[-1]
        n = int(arg)
    except ValueError:
        return None
    n = len(hist) + n if n < 0 else n - 1
    if 0 <= n < len(hist):
        return hist[n]
    return None


def main(argv=None):
    argv = list(sys.argv[1:] if argv is None else argv)
    hist = history_path()
    use_history = True
    cc = None
    while argv:
        a = argv.pop(0)
        if a in ('-h', '--help'):
            sys.stdout.write(USAGE)
            return 0
        if a == '--no-history':
            use_history = False
        elif a == '--history' and argv:
            hist = argv.pop(0)
        elif a == '--cc' and argv:
            cc = argv.pop(0)
        else:
            sys.stderr.write('fz repl: unknown option %s\n' % a)
            sys.stderr.write(USAGE)
            return 2

    hist_entries = _load_history(hist) if use_history else []
    if readline is not None and not sys.stdin.isatty():
        pass

    sess = Session(cc)
    sys.stdout.write('flowerzzz %s repl - :help for commands, Ctrl-D to leave\n'
                     % F.VERSION)
    sys.stdout.write('built with %s\n' % sess.cc)
    sys.stdout.flush()

    try:
        while True:
            try:
                line = input(PROMPT)
            except EOFError:
                sys.stdout.write('\n')
                break
            except KeyboardInterrupt:
                sys.stdout.write('^C\n')
                continue

            buf = line
            while not _balanced(buf):
                try:
                    more = input(CONT_PROMPT)
                except EOFError:
                    break
                except KeyboardInterrupt:
                    buf = ''
                    sys.stdout.write('^C\n')
                    break
                buf += '\n' + more
            if not buf.strip():
                continue

            t = buf.strip()
            if t.startswith(':'):
                cmd, _, rest = t[1:].partition(' ')
                cmd = cmd.lower()
                if cmd in ('q', 'quit', 'exit'):
                    break
                if cmd in ('h', 'help', '?'):
                    sys.stdout.write(HELP + '\n')
                elif cmd in ('c', 'clear', 'reset'):
                    sess.reset()
                    sys.stdout.write('session cleared\n')
                elif cmd in ('src', 'show', 'program'):
                    sys.stdout.write(sess.source())
                elif cmd == 'save':
                    if not rest.strip():
                        sys.stdout.write('usage: :save FILE.fz\n')
                    else:
                        p = sess.save(rest.strip())
                        sys.stdout.write('wrote %s\n' % p)
                elif cmd == 'history':
                    if not hist_entries:
                        sys.stdout.write('(no history)\n')
                    for i, it in enumerate(hist_entries, 1):
                        sys.stdout.write('%4d  %s\n' % (i, it.replace('\n', ' ')))
                elif cmd == 'delete':
                    hist_entries = []
                    if readline is not None:
                        readline.clear_history()
                    try:
                        os.remove(hist)
                    except OSError:
                        pass
                    sys.stdout.write('history emptied\n')
                else:
                    sys.stdout.write('unknown command :%s - try :help\n' % cmd)
                continue

            if t.startswith('!') and not t.startswith('!='):
                banged = _expand_bang(t, hist_entries)
                if banged is None:
                    sys.stdout.write('no such history entry: %s\n' % t)
                    continue
                sys.stdout.write('-> %s\n' % banged.replace('\n', ' '))
                t = banged.strip()
                buf = t
                if t.startswith(':'):
                    continue

            if use_history:
                hist_entries.append(buf.strip())
                if readline is not None and not sys.stdin.isatty():
                    readline.add_history(buf.strip())
                _save_history(hist, hist_entries)

            out = sess.submit(t)
            if out:
                sys.stdout.write(out)
                if not out.endswith('\n'):
                    sys.stdout.write('\n')
            sys.stdout.flush()
    finally:
        if use_history:
            _save_history(hist, hist_entries)
        sess.cleanup()
    return 0


if __name__ == '__main__':
    sys.exit(main())
