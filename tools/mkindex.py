#!/usr/bin/env python3
"""Build index.json for `fz search`.

Two sources, on purpose:

  * the compiler (flowerzzz.py) is authoritative for *what exists* - the
    STDLIB dict, and the method names it lists in its own "has no procedure"
    errors, so a builtin cannot be documented that does not compile and a
    builtin that compiles cannot go missing;
  * the man pages are authoritative for *what it means* - the tbl rows.

`fz search --audit` reports where the two disagree, which is how a stale man
page stops being silent.
"""
import json
import os
import re
import sys

sys.path.insert(0, os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
from fzsearch import (clean, parse_tbl_rows, parse_br_lists,  # noqa: E402
                      parse_lib_procs)

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.dirname(HERE)


def load_compiler():
    sys.path.insert(0, ROOT)
    import flowerzzz
    return flowerzzz


def method_lists(src):
    """The compiler names every method of a type in its own error message."""
    out = {}
    for typ, pat in [
        ('string', r"a string has no procedure %r - it has (.*?)' % nm"),
        ('map', r"a map has no procedure %r - it has (.*?)' % nm"),
        ('array', r"an array has no procedure %r - it has (.*?)' % nm"),
        ('bytes', r"a bytes has no procedure %r - it has (.*?)' % nm"),
    ]:
        m = re.search(pat, src, re.S)
        if not m:
            continue
        blob = ' '.join(m.group(1).split())
        blob = blob.replace('and the field len', '')
        names = [w.strip().strip(',') for w in blob.split(',')]
        out[typ] = [w for w in names if w and re.fullmatch(r'[a-z_][a-z0-9_]*', w)]
    return out


TYPES = {
    'int': ('whole number, 64-bit', []),
    'float': ('64-bit floating point, fmod and friends', []),
    'bool': ('true or false', []),
    'string': ('UTF-8 text, owned; frees with free()', []),
    'bytes': ('a mutable byte buffer, owned; frees with free()', []),
    'array': ('growable list of one element type', []),
    'map': ('key -> value, string keys', []),
    'void': ('no value', []),
    'task': ('handle to a horseback call, collected with wait()', []),
    'metal': ('a block of memory on the GPU, filled by metal_of, run by forge', []),
}


# One line per keyword, so `fz search` can find the words you write in the
# language itself and not only the procedures you call. The compiler's KEYWORDS
# set is authoritative for what exists; this table only explains it. A keyword
# with no entry here still gets indexed, just with an empty meaning.
KEYWORD_DOC = {
    'skeleton': 'a type with fields and methods',
    'metal': 'a block of memory on the GPU, made by metal_of and run by forge',
    'exists': 'declare a variable',
    'forall': 'loop over a collection, or over range(a, b)',
    'in': 'the collection in a forall',
    'my': 'this object, inside a method',
    'overt': 'public field or method',
    'hermetic': 'private field or method',
    'if': 'branch',
    'else': 'the other branch',
    'while': 'loop while a condition holds',
    'for': 'the C loop: for (exists int i = 0; i < n; i = i + 1)',
    'return': 'leave a procedure with a value',
    'new': 'make a skeleton',
    'free': 'release an owned value',
    'true': 'the true bool',
    'false': 'the false bool',
    'void': 'no value',
    'int': 'whole number',
    'bool': 'true or false',
    'string': 'UTF-8 text, owned',
    'float': '64-bit floating point',
    'range': 'range(a, b) counts a .. b-1; range(a, b, step) adds a step',
    'print': 'write without a newline',
    'println': 'write with a newline',
    'break': 'leave the loop now',
    'continue': 'skip to the next turn of the loop',
    'to_string': 'render a value as text',
    'defer': 'run a block on the way out',
    'require': 'precondition, checked on entry',
    'ensure': 'postcondition, checked on exit',
    'use': 'pull in a module from lib/',
    'trait': 'an interface a skeleton can conform to',
    'choice': 'a tagged union',
    'match': 'branch on a choice',
    'map': 'key -> value table',
    'horseback': 'send a call to a worker thread and carry on; horseback(f, x) returns the handle',
    'task': 'the handle to a horseback call, collected with wait()',
    'wait': 'block until a task finishes and take its result',
}


def main():
    fz = load_compiler()
    src = open(os.path.join(ROOT, 'flowerzzz.py'), encoding='utf-8').read()

    rows = []
    for man in ('fz.1', 'fzlib.7'):
        p = os.path.join(ROOT, 'man', man)
        if os.path.exists(p):
            rows.extend(parse_tbl_rows(p))

    byname = {}
    for r in rows:
        byname.setdefault(r['name'], []).append(r)

    doc = getattr(fz, 'DOC', {})

    def meaning(owner, name):
        """the compiler's one-liner wins; the man page fills in where it has one"""
        m = doc.get((owner, name))
        if m:
            return m
        for r in byname.get(name, []):
            if r.get('meaning'):
                return r['meaning']
        return ''

    entries = []

    # ---- keywords, so the language's own words are searchable too
    for name in sorted(getattr(fz, 'KEYWORDS', ())):
        entries.append({
            'kind': 'keyword',
            'name': name,
            'owner': 'keyword',
            'sig': name,
            'meaning': KEYWORD_DOC.get(name, ''),
            'where': 'man/fz.1',
        })

    # ---- builtins, from the compiler
    for name, d in fz.STDLIB.items():
        ret = type_str(d['ret'])
        args = ', '.join(type_str(t) for t in d['args'])
        row = byname.get(name, [{}])[0]
        entries.append({
            'kind': 'procedure',
            'name': name,
            'owner': 'global',
            'sig': '%s %s(%s)' % (ret, name, args),
            'meaning': meaning('global', name),
            'section': row.get('section', ''),
            'file': row.get('file', ''),
            'returns': ret,
            'args': [type_str(t) for t in d['args']],
        })

    # ---- blacksmith builtins: real builtins, but they generate a kernel from
    # a procedure instead of filling in a C template, so they live in their own
    # table rather than in STDLIB.
    METAL_SIG = {
        'metal_of': 'metal metal_of(int[] or int64[] or float[])',
        'forge': 'metal forge(proc, metal, ...)',
        'thaw': 'T[] thaw(metal)',
        'thaw_int': 'int[] thaw_int(metal)',
        'thaw_i64': 'int64[] thaw_i64(metal)',
        'thaw_float': 'float[] thaw_float(metal)',
        'metal_len': 'int metal_len(metal)',
        'metal_device': 'string metal_device()',
    }
    for name in getattr(fz, 'METAL_BUILTINS', ()):
        row = byname.get(name, [{}])[0]
        entries.append({
            'kind': 'procedure',
            'name': name,
            'owner': 'global',
            'sig': METAL_SIG.get(name, name + '(...)'),
            'meaning': meaning('global', name),
            'section': row.get('section', ''),
            'file': row.get('file', ''),
            'returns': '',
            'args': [],
        })

    # ---- the b_* bit intrinsics: polymorphic over int/int64/int128, so they
    # are not STDLIB rows either; the compiler owns the signatures.
    BB_SIG = {
        'b_clz': 'int b_clz(int or int64 or int128)',
        'b_ctz': 'int b_ctz(int or int64 or int128)',
        'b_popcount': 'int b_popcount(int or int64 or int128)',
        'b_ffs': 'int b_ffs(int or int64 or int128)',
        'b_bitwidth': 'int b_bitwidth(int or int64 or int128)',
        'b_bswap': 'T b_bswap(T)',
        'b_bitreverse': 'T b_bitreverse(T)',
        'b_rotl': 'T b_rotl(T, int n)',
        'b_rotr': 'T b_rotr(T, int n)',
        'b_pdep': 'T b_pdep(T x, T mask)',
        'b_pext': 'T b_pext(T x, T mask)',
        'b_clmul': 'int64 b_clmul(int64 a, int64 b)',
        'b_clmul_hi': 'int64 b_clmul_hi(int64 a, int64 b)',
        'b_popcount_bytes': 'int b_popcount_bytes(bytes)',
    }
    for name in getattr(fz, 'BBUILTINS', ()):
        row = byname.get(name, [{}])[0]
        entries.append({
            'kind': 'procedure',
            'name': name,
            'owner': 'global',
            'sig': BB_SIG.get(name, name + '(...)'),
            'meaning': meaning('global', name),
            'section': row.get('section', ''),
            'file': row.get('file', ''),
            'returns': '',
            'args': [],
        })

    # ---- task builtins: a task handle is a compiler-only type, so these carry
    # their own signatures rather than living in STDLIB.
    TASK_SIG = {
        'send_off': 'void send_off(task)',
        'is_done': 'bool is_done(task)',
        'wait_any': 'int wait_any(task[] or task, ...)',
    }
    for name in getattr(fz, 'TASK_BUILTINS', ()):
        row = byname.get(name, [{}])[0]
        entries.append({
            'kind': 'procedure',
            'name': name,
            'owner': 'global',
            'sig': TASK_SIG.get(name, name + '(...)'),
            'meaning': meaning('global', name),
            'section': row.get('section', ''),
            'file': row.get('file', ''),
            'returns': '',
            'args': [],
        })

    # ---- methods, from the compiler's own error strings
    for typ, names in method_lists(src).items():
        for nm in names:
            # a method may share a name with a global procedure (min, split,
            # count, len). Only take a man row that is actually about this
            # type, or the row for `min(int,int)` would be shown as `array.min`.
            row = {}
            for r in byname.get(nm, []):
                sig = r.get('sig', '').lower()
                if sig.startswith(typ) or (typ + '.') in sig:
                    row = r
                    break
            entries.append({
                'kind': 'method',
                'name': nm,
                'owner': typ,
                'sig': row.get('sig', ''),
                'meaning': meaning(typ, nm),
                'section': row.get('section', ''),
                'file': row.get('file', ''),
                'returns': '',
                'args': [],
            })

    # ---- the bundled libraries: read lib/*.fz, which documents itself with a
    # comment above every procedure. fzlib.7 supplies the section headings.
    libs = {}
    libdir = os.path.join(ROOT, 'lib')
    if os.path.isdir(libdir):
        for fn in sorted(os.listdir(libdir)):
            if not fn.endswith('.fz'):
                continue
            lib = fn[:-3]
            for proc in parse_lib_procs(os.path.join(libdir, fn)):
                libs.setdefault(lib, []).append(proc['name'])
                entries.append({
                    'kind': proc.get('kind', 'procedure'),
                    'name': proc['name'],
                    'owner': lib,
                    'sig': proc['sig'],
                    'meaning': proc['meaning'],
                    'section': lib,
                    'file': 'lib/%s.fz' % lib,
                    'returns': proc['sig'].split()[0],
                    'args': [],
                })

    # ---- man rows that describe neither: free procedures from libraries
    known = {(e['name'], e['owner']) for e in entries}
    for r in rows:
        if any(r['name'] == e['name'] for e in entries):
            continue
        owner = 'lib' if r['file'] == 'fzlib.7' else 'global'
        entries.append({
            'kind': 'procedure', 'name': r['name'], 'owner': owner,
            'sig': r['sig'], 'meaning': r['meaning'],
            'section': r['section'], 'file': r['file'],
            'returns': '', 'args': [],
        })

    # len is a property, not a call: s.len, not s.len()
    for e in entries:
        if e['name'] == 'len':
            e['property'] = True
            e['sig'] = '%s.len' % e['owner']

    seen, uniq = set(), []
    for e in entries:
        k = (e['name'], e['owner'], e['sig'])
        if k in seen:
            continue
        seen.add(k)
        uniq.append(e)

    types = {}
    for t, (desc, _) in TYPES.items():
        types[t] = {'desc': desc, 'members': []}
    for e in uniq:
        if e['owner'] in types:
            types[e['owner']]['members'].append(e['name'])

    # int, float and bool have no methods: what you can do to them is the set
    # of procedures that take or return one, so list those instead.
    for t in ('int', 'float', 'bool'):
        if types[t]['members']:
            continue
        for e in uniq:
            if e['owner'] != 'global':
                continue
            if t in e['args'] or e['returns'] == t:
                types[t]['members'].append(e['name'])
    types['global'] = {'desc': 'always in scope, no declaration needed',
                       'members': [e['name'] for e in uniq if e['owner'] == 'global']}
    for lib, names in libs.items():
        types[lib] = {'desc': 'library: use "%s.fz";' % lib, 'members': names}
    types.pop('lib', None)

    idx = {
        'version': fz.VERSION,
        'generated_from': ['flowerzzz.py', 'man/fz.1', 'man/fzlib.7'],
        'entries': sorted(uniq, key=lambda e: (e['owner'], e['name'])),
        'types': types,
    }
    out = sys.argv[1] if len(sys.argv) > 1 else os.path.join(ROOT, 'index.json')
    with open(out, 'w') as f:
        json.dump(idx, f, indent=1)
    print('index: %d entries, %d types -> %s' % (len(uniq), len(types), out))


def type_str(t):
    if isinstance(t, tuple):
        if t[0] == 'array':
            return type_str(t[1]) + '[]'
        if len(t) == 1:
            return t[0]
        return '%s<%s>' % (t[0], ','.join(type_str(x) for x in t[1:]))
    return str(t)


if __name__ == '__main__':
    main()
