#!/usr/bin/env python3
"""Build the release artifact.

  flowerzzz-<ver>.tar.gz    everything: fz, the compiler, the runtime, the
                            bundled libraries, the man pages, the editor, the
                            playground, the examples and the full test suite.

One artifact, no variants. It is built from an explicit manifest rather than
`git archive`, so what ships is a decision and not a side effect.
`assignments/` is coursework and is excluded by name.
"""
import hashlib
import os
import shutil
import subprocess
import sys
import tarfile

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
DIST = os.path.join(ROOT, 'dist')

# never shipped, in any artifact
NEVER = {'assignments', 'dist', '.git', '__pycache__', '.vscode', '.idea'}

# the release: everything, for users and for testing
FILES = [
    'fz', 'flowerzzz.py', 'fzsearch.py', 'fzfmt.py', 'index.json', 'Makefile',
    'README.md', 'CHANGELOG.md', 'playground2beta.html',
]
DIRS = ['lib', 'man', 'runtime', 'editor', 'playground',
        'examples', 'tests', 'docs', 'tools']


def version():
    for line in open(os.path.join(ROOT, 'flowerzzz.py'), encoding='utf-8'):
        if line.startswith('VERSION'):
            return line.split('=', 1)[1].strip().strip("'\"")
    raise SystemExit('release: no VERSION in flowerzzz.py')


def commit():
    try:
        return subprocess.check_output(['git', 'rev-parse', '--short', 'HEAD'],
                                       cwd=ROOT, text=True).strip()
    except Exception:
        return 'unknown'


def stage(files, dirs, stage_dir):
    """copy an explicit manifest into a staging directory"""
    os.makedirs(stage_dir, exist_ok=True)
    for rel in files:
        src = os.path.join(ROOT, rel)
        if not os.path.exists(src):
            raise SystemExit('release: missing %s' % rel)
        dst = os.path.join(stage_dir, rel)
        os.makedirs(os.path.dirname(dst), exist_ok=True)
        shutil.copy2(src, dst)
    for rel in dirs:
        src = os.path.join(ROOT, rel)
        if not os.path.isdir(src):
            continue
        for base, subdirs, names in os.walk(src):
            subdirs[:] = [d for d in subdirs if d not in NEVER]
            for n in names:
                if n.endswith(('.c', '.o', '.pyc')) or n in NEVER:
                    continue
                s = os.path.join(base, n)
                r = os.path.relpath(s, ROOT)
                # a compiled test binary is extensionless; the source beside
                # it is not. Filter by extension, never by name prefix — the
                # sources are literally called t_*.fz.
                if r.startswith('tests/') and not n.endswith(('.fz', '.sh')):
                    continue
                if r.startswith('examples/') and not n.endswith('.fz'):
                    continue
                d = os.path.join(stage_dir, r)
                os.makedirs(os.path.dirname(d), exist_ok=True)
                shutil.copy2(s, d)


def write_manifest(stage_dir, kind, ver, sha):
    lines, total, count = [], 0, 0
    for base, _, names in os.walk(stage_dir):
        for n in sorted(names):
            p = os.path.join(base, n)
            rel = os.path.relpath(p, stage_dir)
            if rel == 'MANIFEST.txt':
                continue
            size = os.path.getsize(p)
            total += size
            count += 1
            lines.append('%8d  %s' % (size, rel))
    body = ['flowerzzz %s — %s artifact' % (ver, kind),
            'commit %s' % sha,
            '',
            '%d files, %.1f KiB' % (count, total / 1024.0),
            '',
            '%8s  %s' % ('bytes', 'path'),
            '%8s  %s' % ('-' * 8, '-' * 40)]
    open(os.path.join(stage_dir, 'MANIFEST.txt'), 'w').write(
        '\n'.join(body + lines) + '\n')
    return count, total


def tarball(stage_dir, out_path):
    parent = os.path.dirname(stage_dir)
    name = os.path.basename(stage_dir)
    with tarfile.open(out_path, 'w:gz') as tf:
        tf.add(stage_dir, arcname=name)
    return os.path.getsize(out_path)


def sha256(path):
    h = hashlib.sha256()
    with open(path, 'rb') as f:
        for chunk in iter(lambda: f.read(1 << 20), b''):
            h.update(chunk)
    return h.hexdigest()


def build():
    ver, sha = version(), commit()
    os.makedirs(DIST, exist_ok=True)
    for old in os.listdir(DIST):
        p = os.path.join(DIST, old)
        if old.startswith('flowerzzz-'):
            shutil.rmtree(p) if os.path.isdir(p) else os.remove(p)

    stage_dir = os.path.join(DIST, 'flowerzzz-%s' % ver)
    stage(FILES, DIRS, stage_dir)
    count, total = write_manifest(stage_dir, 'release', ver, sha)
    out = stage_dir + '.tar.gz'
    packed = tarball(stage_dir, out)

    with open(os.path.join(DIST, 'SHA256SUMS'), 'w') as f:
        f.write('%s  %s\n' % (sha256(out), os.path.basename(out)))

    print()
    print('  flowerzzz %s  (%s)' % (ver, sha))
    print('  %-40s %5d files  %8.1fK raw  %8.1fK packed'
          % (os.path.basename(out), count, total / 1024.0, packed / 1024.0))
    print('  dist/SHA256SUMS')
    print()
    return out


if __name__ == '__main__':
    build()
