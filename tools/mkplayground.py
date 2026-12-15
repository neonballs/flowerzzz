#!/usr/bin/env python3
"""mkplayground - build the single-file browser playground for the current
flowerzzz version.

Everything it embeds is read live from the checkout: flowerzzz.py,
runtime/fz_runtime.h, every lib/*.fz, the fzbridge/fzrun pair in
tools/webplay/, and the preset programs.  Bump VERSION in flowerzzz.py, run
this again, and the HTML is current.

    python3 tools/mkplayground.py            # -> playground.html (repo root)
    python3 tools/mkplayground.py -o out.html
"""

import argparse
import json
import os
import re
import sys

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.dirname(HERE)
SRC = os.path.join(HERE, 'webplay')

# examples that are safe and quick in the tree-walking interpreter (fzrun).
# mandel_* are too slow under Pyodide; shellmix/taskgraph/xor use host features.
EXAMPLE_PRESETS = [
    'tour.fz',
    'showcase.fz',
    'loopkinds.fz',
    'strings.fz',
    'textstats.fz',
    'maps.fz',
    'grid.fz',
    'proof.fz',
    'inventory.fz',
    'loops.fz',
    'hello.fz',
]


def read(path):
    with open(path, 'r', encoding='utf-8') as f:
        return f.read()


def version_of(compiler_src):
    m = re.search(r"^VERSION\s*=\s*'([^']+)'", compiler_src, re.M)
    if not m:
        sys.exit('mkplayground: VERSION not found in flowerzzz.py')
    return m.group(1)


def js_literal(obj):
    """JSON as a JS object literal, safe inside <script>."""
    s = json.dumps(obj, ensure_ascii=False)
    return s.replace('</', '<\\/')


def build(out_path):
    compiler = read(os.path.join(ROOT, 'flowerzzz.py'))
    version = version_of(compiler)

    files = {
        '/work/flowerzzz.py': compiler,
        '/work/fzrun.py': read(os.path.join(SRC, 'fzrun.py')),
        '/work/fzbridge.py': read(os.path.join(SRC, 'fzbridge.py')),
        '/work/fz_runtime.h': read(os.path.join(ROOT, 'runtime', 'fz_runtime.h')),
    }
    libdir = os.path.join(ROOT, 'lib')
    libs = sorted(f for f in os.listdir(libdir) if f.endswith('.fz'))
    for f in libs:
        files['/work/lib/' + f] = read(os.path.join(libdir, f))

    presets = {}
    for f in sorted(os.listdir(os.path.join(SRC, 'presets'))):
        if f.endswith('.fz'):
            presets[f] = read(os.path.join(SRC, 'presets', f))
    for f in EXAMPLE_PRESETS:
        p = os.path.join(ROOT, 'examples', f)
        if os.path.isfile(p):
            presets[f] = read(p)
        else:
            sys.stderr.write('mkplayground: warning: example %s missing, skipped\n' % f)

    if 'tour.fz' not in presets:
        sys.exit('mkplayground: tour.fz preset is required (the page opens on it)')

    tpl = read(os.path.join(SRC, 'template.html'))
    html = (tpl
            .replace('__VERSION__', version)
            .replace('/*__FILES__*/', js_literal(files))
            .replace('/*__PRESETS__*/', js_literal(presets)))

    for marker in ('__VERSION__', '/*__FILES__*/', '/*__PRESETS__*/'):
        if marker in html:
            sys.exit('mkplayground: template marker left behind: ' + marker)

    with open(out_path, 'w', encoding='utf-8') as f:
        f.write(html)

    print('flowerzzz %s playground -> %s' % (version, out_path))
    print('  %d files embedded (%d libs), %d presets, %.0f KB'
          % (len(files), len(libs), len(presets), len(html) / 1024.0))


def main():
    ap = argparse.ArgumentParser(description=__doc__,
                                 formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument('-o', '--out', default=os.path.join(ROOT, 'playground.html'),
                    help='output HTML path (default: <repo>/playground.html)')
    a = ap.parse_args()
    build(os.path.abspath(a.out))


if __name__ == '__main__':
    main()
