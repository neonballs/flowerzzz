"""fz pkg - the flowerzzz user-library manager.

    fz pkg add FILE.fz [--name NAME]   install a library into the user lib dir
    fz pkg list                        what is installed
    fz pkg remove NAME                 delete one
    fz pkg path                        print the directory
    fz pkg export [OUT.zip]            bundle every user lib into a zip
    fz pkg import ZIP                  restore a bundle

WHERE PACKAGES LIVE. Not in the install tree. `make uninstall` is
`rm -rf $(DATADIR)`, so anything stored beside the shipped libraries would be
destroyed by an uninstall and could be clobbered by a future install step that
decides to clean up. Packages live in

    $FZ_PKG_DIR, else ${XDG_DATA_HOME:-~/.local/share}/fz/packages

which no install or uninstall target ever touches. flowerzzz.py's use_roots()
puts that directory on the search path right after HERE/lib, so
`use "mylib.fz"` finds <dir>/mylib.fz with no flags and no FZPATH.

NAMES. The file stem is the module name: foo.fz is `use "foo.fz"`. A package whose
name collides with a shipped library (lib/*.fz) is refused, because a silent
shadow of the standard library is a bug you find three projects later. Use
--name to install it under a different name instead.
"""

import hashlib
import importlib.util
import os
import re
import sys
import zipfile
from datetime import datetime

HERE = os.path.dirname(os.path.abspath(__file__))


def pkg_dir():
    env = os.environ.get('FZ_PKG_DIR')
    if env:
        return os.path.abspath(os.path.expanduser(env))
    data = os.environ.get('XDG_DATA_HOME') or os.path.expanduser('~/.local/share')
    return os.path.join(data, 'fz', 'packages')


def compiler_path():
    for cand in (os.path.join(HERE, 'flowerzzz.py'),
                 os.path.join(HERE, '..', 'share', 'flowerzzz', 'flowerzzz.py'),
                 os.path.join(HERE, '..', 'lib', 'flowerzzz', 'flowerzzz.py')):
        if os.path.isfile(cand):
            return os.path.abspath(cand)
    return None


def shipped_paths():
    """Map stem -> path for every shipped library, first root winning."""
    out = {}
    roots = [os.path.join(HERE, 'lib')]
    cp = compiler_path()
    if cp:
        roots.append(os.path.join(os.path.dirname(cp), 'lib'))
    for r in roots:
        if not os.path.isdir(r):
            continue
        for f in sorted(os.listdir(r)):
            if f.endswith('.fz'):
                stem = f[:-3]
                if stem not in out:
                    out[stem] = os.path.join(r, f)
    return out


def shipped_dir():
    for r in (os.path.join(HERE, 'lib'),
              os.path.join(os.path.dirname(compiler_path() or ''), 'lib')):
        if os.path.isdir(r):
            return r
    return os.path.join(HERE, 'lib')


def line_count(path):
    try:
        with open(path, 'r', encoding='utf-8', errors='replace') as fh:
            return sum(1 for _ in fh)
    except OSError:
        return 0


def print_table(rows, indent='  '):
    """rows: list of (name, lines, summary). Aligned, no wrapping."""
    if not rows:
        return
    nw = max(len(r[0]) for r in rows)
    lw = max(len(str(r[1])) for r in rows)
    print('%s%-*s  %*s  %s' % (indent, nw, 'NAME', lw, 'LINES', 'SUMMARY'))
    for name, lines, summary in rows:
        print('%s%-*s  %*d  %s' % (indent, nw, name, lw, lines, summary))


def shipped_names():
    """Stems of the libraries that ship with fz, from every install root."""
    names = set()
    roots = [os.path.join(HERE, 'lib')]
    cp = compiler_path()
    if cp:
        roots.append(os.path.join(os.path.dirname(cp), 'lib'))
    for r in roots:
        if os.path.isdir(r):
            for f in os.listdir(r):
                if f.endswith('.fz'):
                    names.add(f[:-3])
    return names


def installed():
    d = pkg_dir()
    if not os.path.isdir(d):
        return []
    return sorted(f[:-3] for f in os.listdir(d)
                  if f.endswith('.fz') and os.path.isfile(os.path.join(d, f)))


def validate_parse(path):
    """Parse the file. Raises on a syntax error; does NOT require main().

    `fz --check` cannot be used here: a library is a module, it has no main, and
    --check exits 1 for that. Parsing alone is the right gate for a library and
    it is what catches the typo before the file is installed.
    """
    cp = compiler_path()
    if not cp:
        return  # cannot validate; the caller warns
    spec = importlib.util.spec_from_file_location('fz_compiler', cp)
    mod = importlib.util.module_from_spec(spec)
    sys.dont_write_bytecode = True
    spec.loader.exec_module(mod)
    with open(path, 'r', encoding='utf-8') as fh:
        src = fh.read()
    toks = mod.lex(src, path)
    mod.Parser(toks, path).parse_program()


def first_doc_line(path, stem=''):
    """First // line that is not a bare shebang or blank - used by `list`.

    Strips the two conventions the repo uses: "lib/foo.fz - text" and
    "foo - text", so the column shows the description and not the name twice.
    """
    try:
        with open(path, 'r', encoding='utf-8') as fh:
            for _ in range(12):
                line = fh.readline()
                if not line:
                    break
                s = line.strip()
                if s.startswith('//'):
                    body = s[2:].strip()
                    # skip the "lib/name.fz - " and "name - " conventions
                    if ' - ' in body:
                        head = body.split(' - ', 1)[0].strip()
                        if head.endswith('.fz') or (stem and head == stem):
                            body = body.split(' - ', 1)[1].strip()
                    if body:
                        return body
                elif s:
                    break
    except OSError:
        pass
    return ''


def die(msg, code=1):
    sys.stderr.write('fz pkg: %s\n' % msg)
    sys.exit(code)


MIN_DOC_LINES = 2


def doc_block(path):
    """The leading // comment block of a library, as a list of text lines.

    A library documents itself at the top of the file. This is the single
    source of truth for `fz pkg help`, `fz pkg list`, and the install gate,
    so what a user reads in help is exactly what the author wrote.
    """
    out = []
    try:
        with open(path, 'r', encoding='utf-8', errors='replace') as fh:
            for line in fh:
                st = line.strip()
                if st.startswith('//'):
                    body = st[2:]
                    if body.startswith(' '):
                        body = body[1:]
                    out.append(body.rstrip())
                elif st == '' and not out:
                    continue
                elif st == '' and out:
                    out.append('')
                    continue
                else:
                    break
    except OSError:
        pass
    while out and out[-1] == '':
        out.pop()
    return out


def doc_problems(path):
    """Why this file fails the documentation gate, or [] if it passes."""
    block = doc_block(path)
    probs = []
    if not block:
        probs.append('no leading // comment block - the first lines of the file '
                     'must document it')
        return probs
    text = [l for l in block if l.strip()]
    if len(text) < MIN_DOC_LINES:
        probs.append('header has %d line(s); at least %d are required '
                     '(a summary plus a note on how to use it)'
                     % (len(text), MIN_DOC_LINES))
    return probs


PUBLIC_RE = re.compile(
    r'^[ \t]*(overt|hermetic)[ \t]+'
    r'(?:(skeleton|choice|trait)[ \t]+)?'
    r'(\w+)'
    r'(?:[ \t]*<[^>]*>)?'
    r'(?:[ \t]*(\[\]))?'
    r'[ \t]*(\([^)]*\))?'
    r'[ \t]*(?::[ \t]*([^\{\n;]+))?'
    r'[ \t]*(\w+)?',
)

CONTAINER_KINDS = ('skeleton', 'choice', 'trait')


def _strip_code(line):
    """Drop string literals and a trailing // comment, so braces in either
    cannot throw off the depth count."""
    out = []
    i = 0
    n = len(line)
    while i < n:
        ch = line[i]
        if ch == '"':
            i += 1
            while i < n:
                if line[i] == '\\':
                    i += 2
                    continue
                if line[i] == '"':
                    i += 1
                    break
                i += 1
            out.append(' ')
            continue
        if ch == '/' and i + 1 < n and line[i + 1] == '/':
            break
        out.append(ch)
        i += 1
    return ''.join(out)


def _sig(vis, kind, name, arr, params, ret, field):
    if kind:
        return '%s %s %s' % (vis, kind, name)
    if params is not None:
        text = '%s %s%s' % (vis, name, ' '.join(params.split()))
        if ret:
            text += ' : ' + ' '.join(ret.split())
        return text
    # A field: `hermetic string label;` - type, then the name.
    text = '%s %s%s' % (vis, name, arr or '')
    if field:
        text += ' ' + field
    return text


def public_api(path):
    """Public declarations, nested by containment.

    Returns a list of (depth, text) pairs. Depth 0 is file scope; a member of
    a skeleton, choice or trait is depth 1, and so on. This is what lets
    `fz pkg help` show which procedures and fields belong to which type
    instead of flattening them into one list.
    """
    try:
        with open(path, 'r', encoding='utf-8', errors='replace') as fh:
            lines = fh.readlines()
    except OSError:
        return []

    out = []
    seen = set()
    depth = 0
    # Each entry: [name, depth_of_body] where depth_of_body is the brace depth
    # a declaration must sit at to count as a direct member of this container.
    stack = []

    for raw in lines:
        code = _strip_code(raw)
        at = depth
        stripped = code.strip()

        m = PUBLIC_RE.match(code)
        if m:
            vis, kind, name, arr, params, ret, field = m.groups()
            member_depth = stack[-1][1] if stack else 0
            if at == member_depth and name != 'main':
                text = _sig(vis, kind, name, arr, params, ret, field)
                key = (len(stack), text)
                if key not in seen:
                    seen.add(key)
                    out.append((len(stack), text))
                if kind in CONTAINER_KINDS:
                    # Body begins one level in from here.
                    stack.append([name, at + 1])

        # Update depth, popping containers whose body has closed.
        opens = code.count('{')
        closes = code.count('}')
        depth += opens - closes
        while stack and depth < stack[-1][1]:
            stack.pop()

    return out


def resolve_lib(name):
    """Find a library by name: installed first, then shipped. Returns a path."""
    if name.endswith('.fz'):
        name = name[:-3]
    cand = os.path.join(pkg_dir(), name + '.fz')
    if os.path.isfile(cand):
        return cand, 'user'
    roots = [os.path.join(HERE, 'lib')]
    cp = compiler_path()
    if cp:
        roots.append(os.path.join(os.path.dirname(cp), 'lib'))
    for r in roots:
        c = os.path.join(r, name + '.fz')
        if os.path.isfile(c):
            return c, 'shipped'
    return None, None


def cmd_help(argv):
    if argv and argv[0].startswith('-') and argv[0] not in ('-h', '--help'):
        die('unknown option %s' % argv[0])
    if not argv or argv[0] in ('-h', '--help'):
        print('usage: fz pkg help NAME')
        print()
        print('Prints a library\'s documentation and its public API.')
        print('Without NAME, lists every library and its summary.')
        print()
        shipped = shipped_paths()
        user = installed()
        if shipped:
            print('standard libraries (%d):' % len(shipped))
            for n in sorted(shipped):
                p = shipped[n]
                print('  %-10s %s' % (n, first_doc_line(p, n)[:66]))
        if user:
            print()
            print('user packages (%d):' % len(user))
            d = pkg_dir()
            for n in user:
                p = os.path.join(d, n + '.fz')
                print('  %-10s %s' % (n, first_doc_line(p, n)[:66]))
        print()
        print('examples:')
        print('  fz pkg help csvx        full docs and public API of a library')
        print('  fz pkg add mylib.fz     install a library so `use "mylib.fz";` works')
        print('  fz pkg list             standard libraries plus installed packages')
        return 0

    name = argv[0]
    path, origin = resolve_lib(name)
    if not path:
        die("no library named '%s'.\n"
            "        See what is available:  fz pkg help" % name)

    block = doc_block(path)
    api = public_api(path)

    summary = first_doc_line(path, name) or '(no summary)'
    print('%s  [%s]' % (name, origin))
    print('=' * max(len(name) + len(origin) + 4, 40))
    print()
    if block:
        for line in block:
            print(('  ' + line).rstrip())
    else:
        print('  (this library has no documentation header)')
    print()
    print('PUBLIC API')
    if not api:
        print('  (no public declarations found)')
    for lvl, text in api:
        print('  ' + '    ' * lvl + text)
    print()
    print('source: %s' % path)
    print('use:    use "%s.fz";' % name)
    return 0


def cmd_add(argv):
    name_override = None
    files = []
    i = 0
    while i < len(argv):
        a = argv[i]
        if a in ('--name', '-n'):
            if i + 1 >= len(argv):
                die('--name needs a value')
            name_override = argv[i + 1]
            i += 2
            continue
        if a.startswith('-'):
            die('unknown option %s' % a)
        files.append(a)
        i += 1

    if len(files) != 1:
        die('usage: fz pkg add FILE.fz [--name NAME]')
    src = files[0]
    if not os.path.isfile(src):
        die('no such file: %s' % src)
    if not src.endswith('.fz'):
        die('%s is not a .fz file' % src)

    name = name_override or os.path.basename(src)[:-3]
    if not name or not all(c.isalnum() or c == '_' for c in name):
        die('bad package name %r - letters, digits and _ only' % name)
    if name != name.lower():
        sys.stderr.write('fz pkg: warning: %r has capitals; use statements are case-sensitive\n' % name)

    shipped = shipped_names()
    if name in shipped:
        die("'%s' collides with a library that ships with fz (lib/%s.fz).\n"
            "        Install it under another name:  fz pkg add %s --name %s_custom"
            % (name, name, src, name))

    dest_dir = pkg_dir()
    dest = os.path.join(dest_dir, name + '.fz')
    if os.path.exists(dest):
        die("'%s' is already installed at %s\n"
            "        Remove it first:  fz pkg remove %s" % (name, dest, name))

    try:
        validate_parse(src)
    except Exception as e:  # noqa: BLE001 - report the parser's message verbatim
        die('%s does not parse, refusing to install:\n%s' % (src, e))

    probs = doc_problems(src)
    if probs:
        die('%s is undocumented, refusing to install:\n'
            '        - %s\n'
            '\n'
            '        A library must document itself at the top of the file so\n'
            '        `fz pkg help %s` can explain it. Start the file with:\n'
            '\n'
            '          // %s.fz - one line saying what this does.\n'
            '          //\n'
            '          // use "%s.fz";\n'
            '          // A paragraph on when to reach for it and what it\n'
            '          // returns. Mention anything the caller must free.\n'
            % (src, '; '.join(probs), name, name, name))

    os.makedirs(dest_dir, exist_ok=True)
    with open(src, 'rb') as r, open(dest, 'wb') as w:
        w.write(r.read())

    lines = sum(1 for _ in open(dest, 'r', encoding='utf-8', errors='replace'))
    print('installed %s  (%d lines)  ->  %s' % (name, lines, dest))
    print('use it with:   use "%s.fz";' % name)


def cmd_list(argv):
    want = 'all'
    for a in argv:
        if a in ('--std', '--shipped', '--stdlib'):
            want = 'std'
        elif a in ('--user', '--installed'):
            want = 'user'
        elif a in ('-h', '--help'):
            print('usage: fz pkg list [--std | --user]')
            print()
            print('Lists the standard libraries that ship with fz and any')
            print('packages you installed with `fz pkg add`.')
            return 0
        else:
            die('usage: fz pkg list [--std | --user]')

    shipped = shipped_paths()
    user = installed()
    d = pkg_dir()
    total = 0

    if want in ('all', 'std') and shipped:
        print('STANDARD LIBRARIES (%d)' % len(shipped))
        print('  %s' % shipped_dir())
        rows = []
        for n in sorted(shipped):
            p = shipped[n]
            rows.append((n, line_count(p), first_doc_line(p, n)[:64]))
        print_table(rows)
        total += len(shipped)

    if want in ('all', 'user'):
        if want == 'all':
            print()
        if user:
            print('USER PACKAGES (%d)' % len(user))
            print('  %s' % d)
            rows = []
            for n in user:
                p = os.path.join(d, n + '.fz')
                note = first_doc_line(p, n)[:64]
                if n in shipped:
                    note = '(shadows the standard library) ' + note
                rows.append((n, line_count(p), note))
            print_table(rows)
            total += len(user)
        else:
            print('no user packages installed.')
            print('directory: %s' % d)

    if total:
        print()
        print('%d librar%s. `fz pkg help NAME` for docs, `use "NAME.fz";` in code.'
              % (total, 'y' if total == 1 else 'ies'))
    return 0


def cmd_remove(argv):
    if len(argv) != 1:
        die('usage: fz pkg remove NAME')
    name = argv[0]
    if name.endswith('.fz'):
        name = name[:-3]
    p = os.path.join(pkg_dir(), name + '.fz')
    if not os.path.exists(p):
        die("'%s' is not installed (see: fz pkg list)" % name)
    os.remove(p)
    print('removed %s' % name)


def cmd_path(argv):
    if argv:
        die('usage: fz pkg path')
    print(pkg_dir())


def cmd_export(argv):
    out = argv[0] if argv else 'fz-packages-%s.zip' % datetime.now().strftime('%Y%m%d')
    names = installed()
    if not names:
        die('nothing to export - no user packages installed')
    d = pkg_dir()
    manifest = ['# fz user packages', 'exported: %s' % datetime.now().isoformat(timespec='seconds'),
                'packages: %d' % len(names), '']
    with zipfile.ZipFile(out, 'w', zipfile.ZIP_DEFLATED) as z:
        for n in names:
            p = os.path.join(d, n + '.fz')
            z.write(p, n + '.fz')
            with open(p, 'rb') as fh:
                digest = hashlib.sha256(fh.read()).hexdigest()[:16]
            manifest.append('%s  %s' % (n, digest))
        z.writestr('MANIFEST.txt', '\n'.join(manifest) + '\n')
    print('exported %d package%s to %s' % (len(names), '' if len(names) == 1 else 's', out))
    print('restore with:  fz pkg import %s' % out)


def cmd_import(argv):
    if len(argv) != 1:
        die('usage: fz pkg import ZIP')
    zpath = argv[0]
    if not os.path.isfile(zpath):
        die('no such file: %s' % zpath)
    d = pkg_dir()
    shipped = shipped_names()
    added, skipped = [], []
    with zipfile.ZipFile(zpath) as z:
        members = [m for m in z.namelist()
                   if m.endswith('.fz') and '/' not in m and not m.startswith('.')]
        if not members:
            die('%s contains no .fz files at the top level' % zpath)
        os.makedirs(d, exist_ok=True)
        for m in sorted(members):
            name = m[:-3]
            if name in shipped:
                skipped.append('%s (collides with shipped library)' % name)
                continue
            dest = os.path.join(d, name + '.fz')
            if os.path.exists(dest):
                skipped.append('%s (already installed)' % name)
                continue
            with z.open(m) as r, open(dest, 'wb') as w:
                w.write(r.read())
            try:
                validate_parse(dest)
                added.append(name)
            except Exception as e:  # noqa: BLE001
                os.remove(dest)
                skipped.append('%s (does not parse: %s)' % (name, e))
    for n in added:
        print('installed %s' % n)
    for s in skipped:
        print('skipped %s' % s)
    if not added:
        # Idempotent restore: if everything was already present, that is success,
        # not failure. Only a run that left nothing usable exits nonzero.
        if any('already installed' in s for s in skipped) and \
                len(skipped) == len([s for s in skipped if 'already installed' in s]):
            print('nothing to do - all packages already installed')
            return
        die('nothing imported', 1)


COMMANDS = {
    'add': cmd_add, 'list': cmd_list, 'remove': cmd_remove, 'rm': cmd_remove,
    'path': cmd_path, 'export': cmd_export, 'import': cmd_import,
    'help': cmd_help, 'show': cmd_help, 'info': cmd_help,
}


def main(argv):
    # `help` with no argument prints the command list; `help NAME` and
    # `help --list` reach cmd_help so a library's own docs can be shown.
    if not argv or argv[0] in ('-h', '--help'):
        print(__doc__.strip())
        return 0
    if argv[0] == 'help' and len(argv) == 1:
        print(__doc__.strip())
        print()
        shipped = shipped_paths()
        user = installed()
        if shipped:
            print('standard libraries (%d) - fz pkg help NAME for docs:' % len(shipped))
            for n in sorted(shipped):
                print('  %-10s %s' % (n, first_doc_line(shipped[n], n)[:66]))
        if user:
            print()
            print('user packages (%d) in %s:' % (len(user), pkg_dir()))
            for n in user:
                p = os.path.join(pkg_dir(), n + '.fz')
                note = first_doc_line(p, n)[:66]
                if n in shipped:
                    note = '(shadows the standard library) ' + note
                print('  %-10s %s' % (n, note))
        print()
        print('examples:')
        print('  fz pkg help jsonx       docs and public API of one library')
        print('  fz pkg list             standard libraries and installed packages')
        print('  fz pkg add mylib.fz     install so `use "mylib.fz";` works')
        return 0
    cmd = argv[0]
    fn = COMMANDS.get(cmd)
    if not fn:
        die('unknown command %r (try: add, list, remove, path, export, import, '
            'help)' % cmd)
    return fn(argv[1:]) or 0


if __name__ == '__main__':
    sys.exit(main(sys.argv[1:]))
