"""fzbuild — `fz build`: one project, many executables.

A flowerzzz project is a directory with a `flowerzzz.toml` in it:

    [project]
    name    = "greeter"
    out     = "bin"                 # binaries land in ./bin/<target>
    include = ["lib", "src"]        # extra `use` roots, searched in order

    [target.hello]
    entry = "src/hello.fz"

    [target.server]
    entry  = "src/server.fz"
    flags  = ["--net", "--opt", "3"]

Every target is compiled *independently*: its own `use` tree, its own
type-check, its own single C file, its own binary. Nothing is linked between
targets and no two targets share memory at runtime — `bin/hello` and
`bin/server` are separate programs that happen to be built by one command.

That is deliberate. `use` splices source into one translation unit, so a target
with two entry files would collide on `main()`; the build file refuses that
rather than let gcc emit a duplicate-symbol error. One entry per target.

The heavy lifting is delegated: each target is a subprocess running the same
`fz FILE -o OUT` path a human would type. That keeps per-target global state
(GFX_USED, DEBUG_LINES, ...) from leaking between targets, and means a build
can never change how any single file compiles.
"""

import os
import subprocess
import sys

try:
    import tomllib
except ImportError:                       # pragma: no cover - py < 3.11
    tomllib = None

MANIFEST = 'flowerzzz.toml'
HERE = os.path.dirname(os.path.abspath(__file__))
COMPILER = os.path.join(HERE, 'flowerzzz.py')


class BuildError(Exception):
    pass


def _load(path):
    if tomllib is None:
        raise BuildError('fz build needs Python 3.11+ (tomllib); '
                         'run it with a newer python3')
    try:
        with open(path, 'rb') as fh:
            return tomllib.load(fh)
    except FileNotFoundError:
        raise BuildError('no %s here (run fz build from the project root)' % MANIFEST)
    except tomllib.TOMLDecodeError as e:
        raise BuildError('%s: %s' % (MANIFEST, e))


def _targets(doc, root):
    """-> [(name, entry_abs, flags)] with validation, in file order."""
    proj = doc.get('project') or {}
    include = proj.get('include') or []
    out = proj.get('out') or 'bin'
    outdir = out if os.path.isabs(out) else os.path.join(root, out)

    raw = doc.get('target') or {}
    if not raw:
        raise BuildError('%s defines no [target]' % MANIFEST)

    seen_entries, targets = {}, []
    for name, spec in raw.items():
        if not isinstance(spec, dict):
            raise BuildError('target %r must be a table: [target %s]' % (name, name))
        entry = spec.get('entry')
        if not entry:
            raise BuildError('target %r has no entry = "file.fz"' % name)
        epath = entry if os.path.isabs(entry) else os.path.join(root, entry)
        epath = os.path.abspath(epath)
        if not os.path.isfile(epath):
            raise BuildError('target %r: entry %r does not exist' % (name, entry))
        if epath in seen_entries:
            raise BuildError('targets %r and %r share the entry %r; each target '
                             'needs its own entry file (one main() per binary)'
                             % (seen_entries[epath], name, entry))
        seen_entries[epath] = name
        flags = spec.get('flags') or []
        if not isinstance(flags, list):
            raise BuildError('target %r: flags must be a list of strings' % name)
        targets.append((name, epath, [str(f) for f in flags]))
    return targets, outdir, [os.path.join(root, d) if not os.path.isabs(d)
                             else d for d in include]


def _binpath(outdir, name):
    # a target name is a file name; keep it to one path component
    safe = name.replace(os.sep, '_').replace('/', '_')
    if safe != name:
        sys.stderr.write('fz build: target %r -> %r\n' % (name, safe))
    return os.path.join(outdir, safe)


def _build_one(name, entry, flags, outdir, include, extra, quiet):
    binp = _binpath(outdir, name)
    cmd = [sys.executable, COMPILER, entry, '-o', binp]
    for d in include:
        cmd += ['--include', d]
    cmd += list(flags) + list(extra)
    if not quiet:
        sys.stdout.write('  %-14s %s\n' % (name, os.path.basename(entry)))
        sys.stdout.flush()
    if quiet:
        r = subprocess.run(cmd, stdout=subprocess.DEVNULL)
    else:
        r = subprocess.run(cmd)
    return binp if r.returncode == 0 else None


USAGE = """fz build — compile every [target] in flowerzzz.toml

  fz build                 build all targets into ./bin
  fz build NAME ...        build only the named targets
  fz build --clean         remove the output dir first, then build all
  fz build --list          list targets and their entry files
  fz build -- <flags>      pass flags to every target (e.g. -- --release)
"""


def main(argv):
    if argv and argv[0] in ('-h', '--help'):
        sys.stdout.write(USAGE)
        return 0

    # flags after `--` are forwarded to each target compile
    extra = []
    if '--' in argv:
        k = argv.index('--')
        extra = argv[k + 1:]
        argv = argv[:k]

    clean = '--clean' in argv
    listonly = '--list' in argv
    quiet = '-q' in argv or '--quiet' in argv
    names = [a for a in argv if not a.startswith('-')]

    root = os.getcwd()
    try:
        doc = _load(os.path.join(root, MANIFEST))
        targets, outdir, include = _targets(doc, root)
    except BuildError as e:
        sys.stderr.write('fz build: %s\n' % e)
        return 1

    if listonly:
        for name, entry, flags in targets:
            sys.stdout.write('%-16s %s%s\n' % (
                name, os.path.relpath(entry, root),
                ('  ' + ' '.join(flags)) if flags else ''))
        return 0

    if names:
        known = {n for n, _, _ in targets}
        unknown = [n for n in names if n not in known]
        if unknown:
            sys.stderr.write('fz build: no such target: %s (have: %s)\n'
                             % (', '.join(unknown), ', '.join(sorted(known))))
            return 1
        targets = [t for t in targets if t[0] in names]

    if clean:
        import shutil
        if os.path.isdir(outdir):
            shutil.rmtree(outdir)
            if not quiet:
                sys.stdout.write('removed %s\n' % os.path.relpath(outdir, root))

    os.makedirs(outdir, exist_ok=True)

    if not quiet:
        sys.stdout.write('building %d target(s) -> %s\n'
                         % (len(targets), os.path.relpath(outdir, root)))

    built, failed = [], []
    for name, entry, flags in targets:
        b = _build_one(name, entry, flags, outdir, include, extra, quiet)
        (built if b else failed).append((name, b))

    if not quiet:
        sys.stdout.write('\n%d ok, %d failed\n' % (len(built), len(failed)))
        for name, b in built:
            sys.stdout.write('  ok    %s\n' % b)
        for name, _ in failed:
            sys.stdout.write('  FAIL  %s\n' % name)
    return 0 if not failed else 1


if __name__ == '__main__':
    sys.exit(main(sys.argv[1:]))
