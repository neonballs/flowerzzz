# Changelog

## 1.4.0 — multidimensional arrays

**Nested arrays.** `int[][]`, `string[][]`, `Dog[][]`, and `int[][][]` now
compile and run. `parse_type` already nested, so the work was in the back end:
a new runtime container `FzArrArr` holds `void *` children plus a function
pointer that knows how to free one of them, which makes the nesting recursive
and the element type irrelevant to the container. `fz_arrarr_free` frees every
child, so `free(grid)` on a `Dog[][]` frees the outer array, every inner array,
and every dog in them.

The free function is chosen by the *element's* type, not the container's — a
`int[][]` holds `int[]`, so its element freer is `fz_intarr_freeelem`, not the
nested one. Getting that wrong was the one bug in the first cut, and it
segfaulted on `free()` rather than at compile time.

Indexing chains as you'd expect (`g[1][2]`, `cube[0][1][0]`), `forall` walks
inner rows (`forall row in g { forall v in row { ... } }`), and the full array
API works on nested arrays: `len push pop insert remove clear reverse
contains index_of`. `sort()` and `print()` still refuse a nested array — there
is no defensible order or rendering for a 2D array, and guessing would be worse
than saying so.

## 1.3.0 — floats and the shell

**Floats.** A real second numeric type. `3.0` is a float, `3` is an int, and
int widens to float automatically while float never narrows — `to_int(x)` is
how you say you meant it. Float division, float comparisons, float struct
fields, `float[]` with the full array API including `sort()`, and float
overloads of `abs min max clamp sqrt pow`. `%` is refused on floats; use
`fmod`. Division by zero on floats aborts instead of producing infinity.

**Process and files.** `exec(cmd)` runs a command through `/bin/sh` with
stderr merged into stdout and returns it as an owned string; `status()` gives
the exit code of that call. Also `env(name)`, `read_file(path)` and
`write_file(path, text)`.

## 1.2.0 - standard library

Built-in procedures: math (abs, min, max, clamp, sign, sqrt, pow, random, seed),
strings (split, join, replace, pad_left, pad_right, compare), arrays (sum, avg,
min_of, max_of) and io (read_line, read_int).

## 1.1.0 — 2026-12-07

"complete the language". No syntax was removed; three things that used to
compile and misbehave now either work or are refused.

### Fixed

- **Calls returning an owned value no longer leak.** `print(make())`,
  `t.label()` in an expression, `arr.pop()` on a `string[]` — the value is now
  materialised into a temporary and freed at the end of the statement. Before,
  the call was inlined and the allocation was simply lost.
- **Assigning over an owned value frees the old one.** `s = "new"` frees the
  previous string instead of orphaning it. Self-assignment (`s = s`) and any
  structurally identical target/value pair are detected and left alone, so no
  double free.
- **`+=` on a string frees the string it replaces.** `s += "x"` used to allocate
  a new string and drop the old one on the floor.
- **Compound assignment evaluates its target once.** `arr[f()] += 1` used to
  call `f()` twice, because the parser desugared it by duplicating the target
  subtree. It is now a `Compound` node whose target is resolved to an lvalue
  once, before the right-hand side runs.
- **`free(xs)` inside `forall x in xs` is now a compile error**, not a
  use-after-free the runtime could not catch.

### Added

- **Strings:** `.len`, indexing `s[i]`, `.substr(a, b)`, `.index_of(sub)`,
  `.contains(sub)`, `.starts_with(sub)`, `.ends_with(sub)`, `.upper()`,
  `.lower()`, `.trim()`, `.repeat(n)`, `.to_int()`, and `to_string(x)`.
- **Arrays:** `.insert(i, v)`, `.remove(i)` (returns the element), `.clear()`,
  `.reverse()`, `.contains(v)`, `.index_of(v)`, `.sort()` for `int[]`.
- **Arrays of skeletons** — `Dog[]` works: literals, `push`, `pop`, `forall`,
  indexing, and `free(dogs)` which frees every skeleton inside.
- Five new tests (16 total), including `t_clean`, which asserts the leak report
  is silent.

### Changed

- **A procedure with no return type now returns `void`**, not `bool`. A function
  that answers a question should say `: bool` and mean it.
- `-Wunused-function` noise from the runtime and the generated per-class free
  helpers is silenced.

## 1.0.0 — 2026-12-04

First release: `exists`, `skeleton` / `hermetic` / `whory` / `my`, procedures
with static types, `if` / `while` / `forall`, `break` / `continue`, strings,
growable arrays, a manual memory model with an allocation registry, and a leak
report at exit.
