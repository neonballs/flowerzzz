# flowerzzz slim 4.1.0

One executable. Compiler, formatter and search in a single file, with no
Python installation required on the target machine.

This is the same code as the full flowerzzz 4.1.0 release — nothing was
rewritten. The compiler (`flowerzzz.py`), formatter (`fzfmt.py`) and search
(`fzsearch.py`) are packaged into one ELF binary by PyInstaller, which embeds
a CPython interpreter and the standard library it needs. You do not install
Python; you run `fz-slim`.

## What's inside

| component | how to reach it |
|---|---|
| compiler | `fz-slim FILE.fz` |
| formatter | `fz-slim fmt FILE.fz` |
| search | `fz-slim search NAME` |

Also bundled, and found automatically at runtime: the C runtime header
(`fz_runtime.h`), all 18 standard libraries (`use "mathx.fz"` and friends work
by bare name), the search index, and the two man pages.

## Tasks you hold (4.1.0)

`horseback` sends a job immediately. Dropping the keyword builds the job and
starts nothing, so a fan-out can be planned before any core is spent:

```bash
cat > jobs.fz <<'EOF'
overt square(int n) : int { return n * n; }

overt main() {
	exists task[] jobs = [];
	forall i in range (0, 4) { jobs.push(task square(i)); }
	forall t in jobs { send_off(t); }

	exists int seen = 0;
	while (seen < jobs.len) {
		exists int k = wait_any(jobs);
		println(to_string(wait(jobs[k])));
		seen = seen + 1;
	}
	free(jobs);
}
EOF
fz-slim jobs.fz --run
```

`wait_any` reports whichever job finished first, `-1` once the array is
drained. `t.is_done()` peeks without blocking, and `wait(t)` starts an unsent
task before blocking on it. Full details in `man fz` under HORSE.

## Install

```bash
install -m 0755 fz-slim ~/.local/bin/fz
mkdir -p ~/.local/share/man/man1 ~/.local/share/man/man7
install -m 0644 man/fz.1     ~/.local/share/man/man1/
install -m 0644 man/fzlib.7  ~/.local/share/man/man7/
mandb -q
```

Nothing else is needed. `gcc` (or `tcc`, with `--tcc`) must still be on PATH,
because `fz` compiles to C and then calls a C compiler — that is the whole
point of the language.

## Use

```bash
fz examples/dog.fz --run      # compile and run
fz examples/dog.fz --emit-c   # stop at C, print the .c path
fz fmt --check src/           # format check a tree
fz search split               # what does split() take and return?
fz search --audit             # do the man pages still match the compiler?
fz --explain FZ0003           # what does this diagnostic mean?
```

Everything documented in `man fz` and `man fzlib` behaves identically to the
full release, including `--gfx` (still needs SDL2 at link time), `--release`,
`--asan`, `--threads` and horseback.

## Differences from the full release

* **Startup cost.** A PyInstaller onefile binary unpacks its embedded archive
  to a temporary directory on each run, so the first invocation is slower than
  the script version. Expect roughly a few hundred milliseconds.
* **Size.** ~10 MB, versus ~300 KB of Python source. That is the interpreter.
* **`make install` is not used.** The binary is self-contained; copy it
  somewhere on PATH. The `man/` pages are separate files and must be copied
  if you want `man fz` to work.
* **No `fzide`.** The editor, the examples tree and the test suite are not in
  this package. Download the full tarball if you want those.

## Building it yourself

```bash
pip install pyinstaller
make slim          # -> dist/fz-slim
```

`make slim` packages the tracked tree as-is. It does not modify the compiler,
the formatter or the search tool.

## Verification

Built and tested on Arch Linux, x86-64, Python 3.14:

* `fz-slim -v` -> `flowerzzz 4.1.0`
* compiles and runs `examples/dog.fz`
* `fz-slim fmt` reformats a file identically to the script version
* `fz-slim search --audit` -> `69 builtins, 298 library procedures, 242 names
  in the man pages — clean`, with `HOME` empty and no source tree present
* `use "mathx.fz"` resolves from the bundle, `gcd(84, 30)` -> `6`
* `ldd` shows no `libpython`: only libc, libz, libdl, libpthread

flowerzzz is a small statically-typed language that compiles to plain readable
C. You own what you allocate, and the compiler tells you when you're wrong.
