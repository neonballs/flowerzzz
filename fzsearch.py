#!/usr/bin/env python3
"""fz search — the language, indexed.

    fz search               every data type, and how much you can do with it
    fz search string        everything you can do to a string
    fz search split         one entry, in full
    fz search -a            flat A-Z
    fz search --audit       where the man pages disagree with the compiler

The index is built from the compiler (what exists) and the man pages (what it
means), so it cannot describe a builtin that does not compile.
"""
import json
import re
import os
import sys

BOLD = '\033[1m'
DIM = '\033[2m'
CYAN = '\033[36m'
GREEN = '\033[32m'
YELLOW = '\033[33m'
OFF = '\033[0m'


def colour(on):
    global BOLD, DIM, CYAN, GREEN, YELLOW, OFF
    if not on:
        BOLD = DIM = CYAN = GREEN = YELLOW = OFF = ''


def find_index():
    here = os.path.dirname(os.path.abspath(__file__))
    for cand in (os.path.join(here, 'index.json'),
                 os.path.join(here, '..', 'index.json'),
                 os.path.expanduser('~/.local/share/flowerzzz/index.json')):
        if os.path.exists(cand):
            return cand
    return None


def load(path):
    with open(path) as f:
        return json.load(f)


def width():
    try:
        return min(os.get_terminal_size().columns, 100)
    except OSError:
        return 90


def wrap(text, indent, w=None):
    w = w or width()
    words, line, out = text.split(), '', []
    for word in words:
        if len(line) + len(word) + 1 > w - indent:
            out.append(line)
            line = word
        else:
            line = (line + ' ' + word).strip()
    if line:
        out.append(line)
    return ('\n' + ' ' * indent).join(out)


def _man_lines(path):
    """Open a man page, plain or gzipped."""
    if path.endswith('.gz'):
        import gzip
        return gzip.open(path, 'rt', encoding='utf-8', errors='replace')
    return open(path, encoding='utf-8', errors='replace')


def parse_tbl_rows(path):
    """Every `Name<TAB>Signature<TAB>Meaning` row in a roff file, with section."""
    rows, section, in_tbl = [], '', False
    for line in _man_lines(path):
        line = line.rstrip('\n')
        if line.startswith('.SS '):
            section = clean(line[4:])
        if line.strip() in ('.TS',):
            in_tbl = True
            continue
        if line.strip() == '.TE':
            in_tbl = False
            continue
        if not in_tbl:
            continue
        if '\t' not in line:
            continue
        parts = line.split('\t')
        if len(parts) < 2:
            continue
        name, sig = clean(parts[0]).strip(), clean(parts[1]).strip()
        meaning = clean('\t'.join(parts[2:])).strip() if len(parts) > 2 else ''
        if not name or name in ('Name', '') or set(name) <= {'_'}:
            continue
        # a signature column always calls something; anything else is an
        # example table that happens to be tab-separated
        if '(' not in sig and name != 'len':
            continue
        rows.append({'name': name, 'sig': sig, 'meaning': meaning,
                     'section': section, 'file': os.path.basename(path)})
    return rows


def clean(s):
    """roff -> plain text, enough for a terminal table."""
    s = s.replace('\\-', '-').replace('\\&', '')
    s = re.sub(r'\\f[BIRP]', '', s)
    s = re.sub(r'\\f\(..', '', s)
    s = s.replace('\\(aq', "'").replace('\\(dq', '"')
    s = s.replace('\\(em', '—').replace('\\(en', '–')
    s = s.replace('\\(bu', '*').replace('\\(<=', '<=').replace('\\(>=', '>=')
    s = s.replace('\\e', '\\').replace('\\ ', ' ')
    s = re.sub(r'\\s[-+]?\d', '', s)
    return s


def parse_lib_procs(path):
    """Procedures a library declares, with the comment line above each as its
    meaning. The libs document themselves this way, so the index does not have
    to guess."""
    out, comment, skel = [], '', None
    raw_lines = open(path, encoding='utf-8', errors='replace').read().split('\n')
    # A signature may wrap across lines: a parameter list can be long and the
    # compiler does not care where the newlines fall. Fold such a signature onto
    # one line so the single regex below still sees a complete declaration.
    # The tell is an unbalanced '(' with no statement terminator - a call like
    # `require(a.len == b.len);` closes its parens on the same line.
    SIG_START = re.compile(r'^\s*(?:(?:overt|hermetic)\s+)?[A-Za-z_][A-Za-z0-9_]*\s*\(')
    folded, buf = [], None
    for line in raw_lines:
        if buf is None:
            if (SIG_START.match(line) and ';' not in line
                    and line.count('(') > line.count(')')):
                buf = line.rstrip()
                continue
            folded.append(line)
        else:
            buf = buf + ' ' + line.strip()
            if buf.count('(') <= buf.count(')'):
                folded.append(buf)
                buf = None
    if buf is not None:
        folded.append(buf)
    for raw in folded:
        stripped = raw.strip()
        if stripped.startswith('//'):
            comment = stripped.lstrip('/').strip()
            continue
        if not stripped:
            comment = ''
            continue
        ms = re.match(r'^(?:(?:overt|hermetic)\s+)?skeleton\s+([A-Za-z_][A-Za-z0-9_]*)', raw)
        if ms:
            skel = ms.group(1)
            comment = ''
            continue
        if raw.startswith('}'):
            skel = None
            comment = ''
            continue
        if skel:
            mf = re.match(r'^\s*(?:overt|hermetic)\s+'
                          r'([A-Za-z_][A-Za-z0-9_]*(?:\[\])?)\s+'
                          r'([A-Za-z_][A-Za-z0-9_]*)\s*;', raw)
            if mf:
                out.append({'name': mf.group(2),
                            'sig': '%s %s.%s' % (mf.group(1), skel, mf.group(2)),
                            'meaning': comment, 'kind': 'field'})
                comment = ''
                continue
        # top-level procedures and skeleton methods alike; methods are indented
        m = re.match(r'^\s*(?:(?:overt|hermetic)\s+)?([A-Za-z_][A-Za-z0-9_]*)\s*\(([^)]*)\)\s*:\s*'
                     r'([A-Za-z_][A-Za-z0-9_]*(?:\[\])?)', raw)
        if m:
            name, params, ret = m.group(1), m.group(2).strip(), m.group(3)
            out.append({'name': name,
                        'sig': '%s %s(%s)' % (ret, name, params),
                        'meaning': comment, 'kind': 'procedure'})
        comment = ''
    return out


def parse_br_lists(path):
    """fzlib.7 documents each library as `.BR name ,` runs under a `.SS lib`.

    Those become the lib entries, with the library name as the owner, so
    `fz search strx` is a real query rather than a guess.
    """
    out, section, inside = [], '', False
    lines = [l.strip() for l in _man_lines(path)]
    for i, line in enumerate(lines):
        if line.startswith('.SH '):
            # only the library listing is a list of procedures; `.BR` is also
            # used for emphasis in the prose, which is not a name at all
            inside = clean(line[4:]).strip().upper().startswith('THE LIBRARIES')
            section = ''
            continue
        if line.startswith('.SS '):
            section = clean(line[4:]).strip() if inside else ''
            continue
        if not inside or not line.startswith('.BR ') or not section:
            continue
        rest = line[4:].strip()
        nm = rest.rstrip(',').strip()
        # prose emphasis is `.BR gfx ,` in the middle of a sentence; a list
        # item is followed by another `.BR` item or by the word `and`
        nxt = lines[i + 1] if i + 1 < len(lines) else ''
        if not (nxt.startswith('.BR ') or nxt.startswith('and ')):
            continue
        if not re.fullmatch(r'[a-z_][a-z0-9_]*', nm):
            continue
        out.append({'name': nm, 'lib': section})
    return out


# ---------------------------------------------------------------- matching
def score(query, name):
    """lower is better; None means no match"""
    q, n = query.lower(), name.lower()
    if q == n:
        return 0
    if n.startswith(q):
        return 1
    if q in n:
        return 2
    # subsequence: s_p_l_i_t matches split
    it = iter(n)
    if all(c in it for c in q):
        return 3
    return None


# ---------------------------------------------------------------- views
def view_types(idx):
    print()
    print(BOLD + '  flowerzzz %s — what you can search' % idx['version'] + OFF)
    print()
    types = idx['types']
    core = ['int', 'float', 'bool', 'string', 'array', 'map', 'global']
    libs = sorted(t for t in types if t not in core)
    order = [t for t in core if t in types] + libs
    w = max(len(t) for t in order) + 2
    for i, t in enumerate(order):
        if i == len([x for x in core if x in types]):
            print('  %slibraries%s' % (DIM, OFF))
            print()
        info = types[t]
        n = len(info['members'])
        if t in libs:
            label = '%d procedures' % n
        else:
            label = '%d thing%s' % (n, '' if n == 1 else 's') if n else 'operators only'
        print('  %s%s%s  %s' % (CYAN, t.ljust(w), OFF, info['desc']))
        print('  %s%s%s%s' % (' ' * w, DIM, label, OFF))
        print()
    print('  %sfz search <type>%s   everything on that type' % (DIM, OFF))
    print('  %sfz search <name>%s   one entry, in full' % (DIM, OFF))
    print('  %sfz search -a%s       the whole index, A to Z' % (DIM, OFF))
    print()


def view_type(idx, typ):
    info = idx['types'].get(typ)
    if info is None:
        return None
    byname = {}
    for e in idx['entries']:
        byname.setdefault(e['name'], []).append(e)
    members = []
    for nm in info['members']:
        cands = byname.get(nm) or []
        pick = (next((c for c in cands if c['owner'] == typ), None)
                or next((c for c in cands if c['owner'] == 'global'), None)
                or (cands[0] if cands else None))
        if pick is not None:
            members.append(pick)
    print()
    print('  %s%s%s  %s%s%s' % (BOLD, typ, OFF, DIM, info['desc'], OFF))
    print()
    if not members:
        if typ == 'task':
            print('  no procedures of its own — make one with `horseback f(x)`')
            print('  and collect it with `wait(t)`.')
        else:
            print('  no procedures of its own — you get at it with operators,')
            print('  comparisons and the type tests on %s.' % typ)
        print()
        return True
    nw = max(len(e['name']) for e in members) + 2
    for e in members:
        note = e['meaning']
        if not note:
            # an undocumented library procedure still shows its signature
            note = '%s%s%s' % (DIM, e['sig'] or 'see man fzlib.7', OFF)
        if e.get('property'):
            note = '%s (a property, no parentheses)%s' % (note, DIM)
        print('  %s%s%s  %s' % (GREEN, e['name'].ljust(nw), OFF, note))
        if e['owner'] != typ:
            print('  %s%s%s%s' % (' ' * nw, DIM, e['sig'], OFF))
    print()
    return True


def view_entry(idx, e):
    print()
    if e.get('property'):
        sig = e['sig']
    else:
        sig = e['sig'] or ('%s.%s(...)' % (e['owner'], e['name'])
                           if e['kind'] == 'method' else '%s(...)' % e['name'])
    owner = '' if e['owner'] in ('global', 'lib') else ' %s(on %s)%s' % (DIM, e['owner'], OFF)
    print('  %s%s%s%s  %s%s%s' % (BOLD, e['name'], OFF, owner, CYAN, sig, OFF))
    if e['meaning']:
        print('  ' + wrap(e['meaning'], 2))
    if e.get('returns'):
        own = '  (you own it — free() it)' if e['returns'] in (
            'string', 'string[]', 'int[]', 'float[]', 'bool[]') else ''
        print('  %sreturns%s  %s%s' % (DIM, OFF, e['returns'], own))
    if e.get('args'):
        print('  %stakes%s     %s' % (DIM, OFF, ', '.join(e['args'])))
    if e.get('section'):
        print('  %sman%s      %s — %s' % (DIM, OFF, e['file'], e['section']))
    print()


def view_all(idx):
    print()
    cur = None
    nw = max(len(e['name']) for e in idx['entries']) + 2
    for e in sorted(idx['entries'], key=lambda x: (x['name'], x['owner'])):
        if e['owner'] != cur:
            cur = e['owner']
            print('  %s%s%s' % (CYAN, cur, OFF))
        print('  %s%s%s  %s' % (GREEN, e['name'].ljust(nw), OFF, e['meaning']))
    print()


def shape(sig):
    """return type and argument count, so `int f(int)` compares to `int f(int)`"""
    m = re.match(r'\s*([A-Za-z_][A-Za-z0-9_]*(?:\[\])?)\s+[A-Za-z_][A-Za-z0-9_.]*\s*\((.*)\)', sig or '')
    if not m:
        return None
    args = m.group(2).strip()
    n = 0 if not args else len([a for a in args.split(',')])
    return (m.group(1).replace(' ', ''), n)


def find_man(root):
    """Where the man pages live: beside the index in a source tree, or in the
    prefix's man tree once installed."""
    out = []
    for base in (os.path.join(root, 'man'), root):
        for f, sub in (('fz.1', 'man1'), ('fzlib.7', 'man7')):
            p = os.path.join(base, f)
            if os.path.exists(p):
                out.append((f, p))
            elif os.path.exists(p + '.gz'):
                out.append((f, p + '.gz'))
    if out:
        return out
    for prefix in (os.path.expanduser('~/.local/share/man'),
                   '/usr/local/share/man', '/usr/share/man'):
        found = []
        for f, sub in (('fz.1', 'man1'), ('fzlib.7', 'man7')):
            p = os.path.join(prefix, sub, f)
            if os.path.exists(p):
                found.append((f, p))
            elif os.path.exists(p + '.gz'):
                found.append((f, p + '.gz'))
        if found:
            return found
    return []


def view_audit(idx, root):
    """The point of the whole exercise: drift becomes visible."""
    man_rows, man_files, man_paths = {}, [], find_man(root)
    if not man_paths:
        print('\n  %saudit: no man pages found - install them, or run from the source tree%s\n'
              % (YELLOW, OFF))
        return 2
    for f, p in man_paths:
        man_files.append(f)
        for r in parse_tbl_rows(p):
            man_rows.setdefault(r['name'], r['section'])
        if f == 'fzlib.7':      # the .BR runs are library procedure lists
            for r in parse_br_lists(p):
                man_rows.setdefault(r['name'], r['lib'])
    man_rows.pop('Name', None)

    # Globals must be in the man page. Library procedures document themselves
    # in lib/*.fz, so for them the check is the other way round: a name the
    # man page lists must actually exist, or the page is lying.
    globals_ = {e['name'] for e in idx['entries'] if e['owner'] in ('global', 'lib')}
    libnames = {e['name'] for e in idx['entries']
                if e['owner'] not in ('global', 'lib', 'int', 'float', 'bool',
                                      'string', 'array', 'map', 'void')}
    all_names = {e['name'] for e in idx['entries']}
    undocumented = sorted(globals_ - set(man_rows))
    phantom = sorted(set(man_rows) - all_names)

    # A name can be right while its type is wrong. Compare what the man page
    # claims with what the compiler actually accepts.
    man_sig = {}
    for f, p in man_paths:
        for r in parse_tbl_rows(p):
            if r['sig']:
                man_sig.setdefault(r['name'], r['sig'])
    compiler_sig = {e['name']: e['sig'] for e in idx['entries']
                    if e['sig'] and e['owner'] in ('global', 'lib')}
    mismatched = []
    for name in sorted(set(man_sig) & set(compiler_sig)):
        a, b = shape(man_sig[name]), shape(compiler_sig[name])
        if a and b and a != b:
            mismatched.append((name, man_sig[name], compiler_sig[name]))

    print()
    print('  %saudit%s  index built from %s' % (BOLD, OFF, ', '.join(idx['generated_from'])))
    print('  %s          checked against %s%s' % ('', ', '.join(man_files), OFF))
    print()
    print('  %s%d builtins, %d library procedures, %d names in the man pages%s'
          % (DIM, len(globals_), len(libnames), len(man_rows), OFF))
    if undocumented:
        print('\n  %sin the compiler, not in the man pages%s (%d)'
              % (YELLOW, OFF, len(undocumented)))
        for n in undocumented:
            print('    %s' % n)
    if phantom:
        print('\n  %sin the man pages, not in the compiler%s (%d) — these are lies'
              % (YELLOW, OFF, len(phantom)))
        for n in phantom:
            print('    %s' % n)
    if mismatched:
        print('\n  %swrong signature in the man page%s (%d)' % (YELLOW, OFF, len(mismatched)))
        for name, claim, real in mismatched:
            print('    %-14s man says  %s' % (name, claim))
            print('    %-14s really    %s' % ('', real))
    if not undocumented and not phantom and not mismatched:
        print('\n  %sclean — every builtin is documented, typed right, and every row is real%s'
              % (GREEN, OFF))
    print()
    return 1 if phantom else 0


# ---------------------------------------------------------------- main
def main(argv):
    colour(sys.stdout.isatty())
    path = find_index()
    if path is None:
        sys.stderr.write('fz search: no index.json — run `make install`, or '
                         '`python3 tools/mkindex.py` in the source tree\n')
        return 1
    idx = load(path)

    if not argv:
        view_types(idx)
        return 0

    root = os.path.dirname(path)

    if argv[0] in ('-a', '--all', 'list'):
        view_all(idx)
        return 0
    if argv[0] == '--audit':
        return view_audit(idx, root)
    if argv[0] in ('-h', '--help'):
        sys.stdout.write(__doc__)
        return 0

    query = ' '.join(argv).strip()

    if query in idx['types']:
        view_type(idx, query)
        return 0

    hits = [(score(query, e['name']), e) for e in idx['entries']]
    hits = [(s, e) for s, e in hits if s is not None]
    hits.sort(key=lambda se: (se[0], len(se[1]['name']), se[1]['name']))

    if not hits:
        print('\n  nothing matches %r' % query)
        near = [e['name'] for e in idx['entries'] if score(query, e['name'][:1]) is not None][:0]
        print('  try `fz search -a` for the whole index\n')
        return 1

    exact, seen = [], set()
    for s, e in hits:
        if s > 2:
            continue
        k = (e['owner'], e['name'])
        if k in seen:
            continue
        seen.add(k)
        exact.append(e)
    if exact:
        for e in exact[:4]:
            view_entry(idx, e)
        if len(exact) > 4:
            print('  %s... and %d more, narrow it down%s\n' % (DIM, len(exact) - 4, OFF))
        return 0

    # loose: a short list to pick from
    print()
    nw = max(len(e['name']) for _, e in hits[:20]) + 2
    for s, e in hits[:20]:
        print('  %s%s%s  %s%s%s  %s' % (GREEN, e['name'].ljust(nw), OFF,
                                        DIM, ('%s.' % e['owner']).ljust(9), OFF, e['meaning']))
    if len(hits) > 20:
        print('  %s... %d more%s' % (DIM, len(hits) - 20, OFF))
    print()
    return 0


if __name__ == '__main__':
    sys.exit(main(sys.argv[1:]))
