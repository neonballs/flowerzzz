# flowerzzz

A small statically-typed language that compiles to **plain readable C**.
No templates, no destructors, no hidden control flow. You own what you allocate,
and the compiler tells you when you're wrong.

Current version: **8.5.8**.  See `CHANGELOG.md` for what landed when.

```bash
fz examples/dog.fz --run          # compile + run
fz examples/dog.fz --emit-c       # write the C file only, do not invoke gcc
fz examples/dog.fz --check        # compile to C and type-check, no gcc
fz examples/dog.fz --asan --run   # build with address/UB sanitisers
fz examples/dog.fz --gfx --run    # link SDL2 and enable graphics builtins
fz gfxview                        # open the 3D box editor (examples/editor.fz)
                                  #   wasd/qe fly, tab mouse-look, 1/2/3 tools, o/l save/load
fz examples/dog.fz --tcc --run    # link with TinyCC: ~14x faster, no -O
fz examples/dog.fz --tokens       # dump the token stream
fz examples/dog.fz --ast          # dump the parse tree
fz examples/dog.fz                # compile, print the binary path
fz fmt examples/dog.fz            # format to the house style
fz search split                   # look up a builtin without opening the man page
fz repl                           # interactive session, with history
fz build                          # build every [target] in flowerzzz.toml -> ./bin
fz build server -- --release      # one target, extra flags forwarded
```

**Documentation:** `man fz` for the compiler, `man fzlib` for the libraries,
`docs/LIBS.md` for the API reference, `docs/INTERNALS.md` for how the
compiler works (lexer, parser, checker, C emitter, runtime).

If `man fz` says nothing, the page is not installed:
```bash
cp man/fz.1 ~/.local/share/man/man1/ && cp man/fzlib.7 ~/.local/share/man/man7/ && mandb -q
```

## Contents

- [Formatting: `fz fmt`](#formatting-fz-fmt)
- [Looking things up: `fz search`](#looking-things-up-fz-search)
- [Interactive: `fz repl`](#interactive-fz-repl)
- [Editor](#editor)
- [Vocabulary as JSON: `fz --vocab`](#vocabulary-as-json-fz---vocab)
- [Keywords & Syntax](#keywords--syntax)
- [A whole program](#a-whole-program)
- [Procedures](#procedures)
- [Types](#types)
- [Printing a skeleton: `to_string`](#printing-a-skeleton-to_string)
- [Maps (`map[K, V]`)](#maps-mapk-v)
- [Floats](#floats)
- [Conditional value: `cond ? a : b` (6.4.0)](#conditional-value-cond--a--b-640)
- [Bitwise operators (6.1.0)](#bitwise-operators-610)
- [Bit intrinsics (6.3.0)](#bit-intrinsics-630)
- [Bytes (6.2.0)](#bytes-620)
- [Strings](#strings)
- [Memory & Ownership](#memory--ownership)
- [Standard Library](#standard-library)
- [Diagnostics & Warnings](#diagnostics--warnings)
- [Loops](#loops)
- [Threads: `horseback`](#threads-horseback)
- [One project, many executables — `fz build`](#one-project-many-executables--fz-build)
- [The GPU: `blacksmith`](#the-gpu-blacksmith)
- [3D in one object: `fz3d2`](#3d-in-one-object-fz3d2)
- [Games and 3D, lower level: `--gfx`, the canvas, and `fz3d`](#games-and-3d-lower-level---gfx-the-canvas-and-fz3d)
- [Textures in `fz3d`: `Texture`, `box_uv`, `render_mesh_tex`](#textures-in-fz3d-texture-box_uv-render_mesh_tex)
- [Post-processing: the `gfx_post_*` chain](#post-processing-the-gfx_post_-chain)
- [Post on your own framebuffer: `gfx_post_fb`](#post-on-your-own-framebuffer-gfx_post_fb)
- [A real project: Lantern Hollow](#a-real-project-lantern-hollow)
- [`lib/audiox.fz` — audio: oscillators, envelopes, WAV](#libaudioxfz--audio-oscillators-envelopes-wav)
- [`lib/fzparticles.fz` — particles](#libfzparticlesfz--particles)
- [`lib/fzgoodui.fz` — frosted-glass 2D UI](#libfzgooduifz--frosted-glass-2d-ui)
- [Rendering performance (8.5.0)](#rendering-performance-850)
- [Cleanup & Contracts](#cleanup--contracts)
- [Try and catch (5.0.0)](#try-and-catch-500)
- [Modules, Traits & Sum Types](#modules-traits--sum-types)
- [Generics (`4.5.0`)](#generics-450)
- [Debugging the generated C (`4.5.0`)](#debugging-the-generated-c-450)
- [Fast builds: `--opt 3 --native` (6.9.0)](#fast-builds---opt-3---native-690)
- [Parallel builds: `-j N` (8.5.7)](#parallel-builds--j-n-857)
- [Reading stdin: `eof()` and `read_all()` (8.5.8)](#reading-stdin-eof-and-read_all-858)
- [Servers (`4.5.0`)](#servers-450)
- [Standard Libraries (`lib/`)](#standard-libraries-lib)
- [Your own libraries: `fz pkg`](#your-own-libraries-fz-pkg)
- [What's not in v8.5.1](#whats-not-in-v851)
- [Repository Layout](#repository-layout)

## Formatting: `fz fmt`

```sh
fz fmt app.fz            # rewrite in place
fz fmt --check src/      # exit 1 if anything would change — what CI runs
fz fmt --diff app.fz     # show the diff, touch nothing
fz fmt --spaces=4 app.fz # indent with 4 spaces instead of a tab
fz fmt --tabs app.fz     # force tabs (the default)
```

The house style is **one tab per level**, K&R braces, spaced binary operators,
and tight member access. That default can be overridden two ways:

* **per run** — `--tabs` or `--spaces N` / `--spaces=N` (1 to 16). The flag always wins.
* **per project** — a `.fzfmt` file in the directory or any parent of it:

```
# .fzfmt
spaces 4
```

`tab`, `tabs`, `spaces 4`, `spaces=4`, and a bare `4` are all understood. It is
found by walking up from the file being formatted, so you state your indent once
at the top of a project. An unrecognised line is ignored rather than fatal.

`fz fmt` is a *normaliser*: it fixes indentation, spacing, and blank-line hygiene while leaving every
statement on the line you put it on so it never deletes comments or chosen line breaks. It is idempotent (`format(format(x)) == format(x)`).

Operators are spaced only when binary, so `-x`, `!ok` and `~mask` stay tight
while `a - b`, `a & b` and `a << 2` open up, and `/* ... */` block comments
pass through intact.

## Looking things up: `fz search`

```bash
fz search               # every data type, and how much you can do with it
fz search string        # everything you can do to a string
fz search array         # push, pop, sort, slice, binary_search, ...
fz search split         # one entry, in full: signature, meaning, ownership
fz search strx          # one library's procedures
fz search srt           # fuzzy/subsequence match: finds sort
fz search -a            # the whole index, A to Z
```

`fz search split` prints the signature, what it means, what it returns, whether
you own the result, and which man section covers it:

```
  split  string[] split(string, string)
  cut a string on a separator, into an owned array
  returns  string[]  (you own it — free() it)
  takes     string, string
  man      fz.1 — Strings
```

The index is built from two sources:

* **the compiler** (`flowerzzz.py`) is authoritative for *what exists*;
* **the man pages and `lib/*.fz`** are authoritative for *what it means*.

### `fz search --audit`

`fz search --audit` cross-checks `index.json` against `man/fz.1` and `man/fzlib.7` to catch documentation drift:

```
  audit  index built from flowerzzz.py, man/fz.1, man/fzlib.7
            checked against fz.1, fzlib.7

  163 builtins, 982 library procedures, 426 names in the man pages

  clean — every builtin is documented, typed right, and every row is real
```

It reports builtins missing from the man pages, phantom entries in the man pages that do not exist in the compiler, and signature mismatches.
The counts grow with every release; what matters is the last line reading `clean`.

## Interactive: `fz repl`

flowerzzz has no interpreter, so the repl is the compiler in a loop: every line
you type is appended to a program, the program is rebuilt and run, and only
the new line's output is shown.  That is what makes state survive between
prompts.

```
$ fz repl
fz> exists int x = 5;
fz> x = x + 1;
fz> x
6
fz> overt add(int a) : int { return a + 1; }
fz> add(41)
42
```

An entry that parses as an expression is echoed for you - `1 + 2` is wrapped
as `println(1 + 2)` and prints `3`, and a call is echoed when it returns
something.  A statement is a statement: `ra++` increments, `x = 5` assigns, a
`for` loop runs.  A line that is only a comment is a no-op.  A line beginning
`use` is hoisted to the top of the program; one beginning `overt` or `hermetic`
is hoisted out of `main` as a top-level declaration, so a skeleton or a
procedure you define stays defined.  An unbalanced `{` or `(` keeps reading at
the `..>` prompt until it closes.

Because the whole session is replayed, state persists but side effects repeat:
an earlier `println` is hidden, an earlier `write_file` is not.

Commands, entered at the prompt:

| command | what it does |
|---|---|
| `:help` | list the commands |
| `:quit`, `:q` | leave (Ctrl-D does the same) |
| `:clear`, `:reset` | forget every statement and start again |
| `:src` | print the program built so far |
| `:save FILE` | write that program to FILE as a runnable `.fz` |
| `:history` | number the history entries |
| `:delete` | empty the history file |

History lives in `~/.local/share/flowerzzz/repl_history` (or
`$FZ_REPL_HISTORY`, or `--history FILE`), one entry per line, and is read at
start-up and written on every entry, so the up-arrow works across sessions as
well as inside one.  `!12`, `!-3` and `!!` re-run a history entry, shell
style; a multi-line block is kept as one entry.

The child program is built with `tcc` when it is installed and `gcc`
otherwise, so the C compiler is the one part of the loop you can feel.  A run
that takes longer than 30 seconds is killed, and the child does not inherit the
terminal's input, so a program that calls `read_line` sees end of file.

## Editor

`editor/fzide` is a modal editor for flowerzzz — one Python file, no dependencies
beyond `curses`. `make install` puts `fzide` on `PATH` next to `fz`; or run it
straight from the checkout:

```bash
./editor/fzide examples/tour.fz
```

F5 builds and runs, errors jump to the offending line, `K` shows the docs for the
word under the cursor, and completion pops up **as you type** (or on `Ctrl-Space`) from your buffers,
the file's own symbols, and the compiler's full vocabulary. That vocabulary is not hard-coded:
fzide runs `fz --vocab` at startup, so completion always matches the installed
compiler. See `editor/README.md` for the key map.

Copy and paste talk to the system clipboard: `y`/`d`/`c`/`x` emit an OSC 52
sequence, and `Ctrl-V` pastes the system clipboard in any mode. A paste lands
verbatim — no auto-indent, tabs kept, one undo step.

## Vocabulary as JSON: `fz --vocab`

```bash
fz --vocab | jq .types        # every type name
fz --vocab | jq .builtins     # every builtin procedure
fz --vocab | jq .libs.jsonx   # a library's public names
```

`fz --vocab` prints the language vocabulary as JSON — keywords, types, builtins,
and the public names of every `lib/*.fz` library. It is what fzide and other
tooling consume to stay in sync with the compiler.

---

## Keywords & Syntax

| concept | flowerzzz |
|---|---|
| class | `skeleton` |
| private | `hermetic` |
| public | `overt` |
| `this` | `my` |
| declare a variable | `exists` |
| loop over a collection | `forall x in ...` |
| counting loop | `forall i in range(a, b)` → `a … b-1` |
| counting loop with a step | `forall i in range(a, b, step)` |
| the loop from C | `for (exists int i = 0; i < n; i++)` |
| exponent | `2 ^ 10` → `1024` (right-associative, tighter than `*`) |
| conditional value | `cond ? a : b` — `(n == 0) ? 1 : b_bitwidth(n)` |
| bitwise AND / OR / XOR | `a & b`, `a \| b`, `a ^^ b` (`^` is exponent, so XOR is `^^`) |
| bitwise NOT | `~a` → `-(a + 1)` |
| shifts | `a << b`, `a >> b` (arithmetic on signed types) |
| compound bitwise | `&=`, `\|=`, `^^=`, `<<=`, `>>=` |
| hex / binary / octal literals | `0xFF`, `0b1010_1010`, `0o755` |
| a byte buffer | `bytes` — `b"..."`, `b[i]`, `b.push(v)`, `b.len` |
| a one-instruction bit operation | `b_clz(x)`, `b_popcount(x)`, `b_pdep(x, m)` |
| run code on block exit | `defer { ... }` |
| run a call on a worker thread | `horseback f(x);` or `horseback(f, x);` |
| collect its result later | `exists task t = horseback(f, x);` … `wait(t)` |
| start a stored task | `horseback(t)` — same as `send_off(t)` |
| collect many, wait in bulk | `task[] ts = []; ts.push(horseback f(x));` … `wait(t)` |
| build a task without starting it | `exists task t = f(x);` … `send_off(t)` |
| ask whether a task has finished | `t.is_done()` |
| take whichever finished first | `wait_any(ts)` |
| precondition / postcondition | `require e;` / `ensure e;` |
| import a file | `use "path.fz";` |
| interface | `trait Name { sig; }` |
| tagged union | `choice Name { Variant(...); }` |
| inspect a union | `match (x) { Variant(a) => ... }` |

Every declaration requires explicit visibility (`overt` or `hermetic`) — **there is no default**. A field, procedure, or skeleton without `overt` or `hermetic` is a compile error. Constructors must be `overt`.

## A whole program

```java
overt skeleton Dog {
    hermetic int age;          // sealed
    overt string name;         // open

    overt Dog(string n) {      // constructors take no return type
        my.name = n;
        my.age = 0;
    }

    overt birthday() : void {
        my.age = my.age + 1;
    }

    overt describe() : string {
        return my.name + " is " + my.age;
    }
}

exists Dog d = new Dog("Rex");
d.birthday();
exists string line = d.describe();
println(line);                   // Rex is 1
free(line);
free(d);
```

## Procedures

```java
overt add(int a, int b) : int {
    return a + b;
}
```

No `fn` or `func` keyword — visibility, name, parameters, a colon, a return type, and a body. **Omit the colon and return type, and the return type defaults to `void`**.

A procedure is emitted into C as `fz_<name>`, the same namespace the runtime header fills. If you name a procedure after something the runtime already owns (`total`, `alloc`, `live`, …), it is quietly stepped aside to `fz_u_<name>`; nothing is reserved and the program builds (5.4.0).

### Overloading (6.8.0)

One name can be several procedures, as long as they take **different numbers of
arguments**. A call picks the one whose arity matches — there is nothing to
disambiguate, because the count is the whole key.

```flowerzzz
overt greet() : void { println("hello"); }
overt greet(string who) : void { println("hello, " + who); }
overt greet(string who, int n) : void { ... }

greet();          // greet()
greet("tamsin");  // greet(string)
greet("hey", 2);  // greet(string, int)
```

* **Overloading is by argument count only.** Two procedures with the same arity
  are a compile error, even if their parameter types differ — the compiler does
  not choose on types, so it will not silently pick one.
* The set can mix generic and non-generic procedures, `overt` and `hermetic`
  ones, and procedures called before they are declared.
* Inside a body, a call to the name is resolved by arity as usual, so a
  procedure can recurse through its own overload set.
* Each overload is a separate C function: the first keeps `fz_<name>`, the rest
  are `fz_<name>__<arity>`. `fz_<name>__<T>` is already the generic
  instantiation suffix, so a generic overload named `first` becomes
  `fz_first__2__T_int` — no collision.
* Calling with an arity that no version has lists the versions that exist:

  ```
  error[FZ0003]: 'f' takes 1 or 2 argument(s), you gave 3
     = help: versions are f(int), f(int, int)
  ```
* `horseback(work, ...)` / `task t = work(...)` pick the overload by the
  argument count too. `forge` does not: it compiles one body to OpenCL, so
  naming an overloaded procedure there is an error.

## Types

`int` · `int64` · `int128` · `uint` · `uint64` · `uint128` · `float` · `float128` · `bool` · `string` · `void` · `T[]` · `map[K, V]` · `task` · any `skeleton`, `choice`, or `trait`.

### Unsigned integers and number suffixes (6.6.0)

`uint` (32 bits), `uint64` (64) and `uint128` (128) are the unsigned side: no
sign bit, so `>>` shifts zeros in at the top and `/` is a plain unsigned
divide. A suffix written straight after a literal says what type it is:

| suffix | type | | suffix | type |
|---|---|---|---|---|
| `i`, `i32` | `int` | | `u`, `u32` | `uint` |
| `i64` | `int64` | | `u64` | `uint64` |
| `i128` | `int128` | | `u128` | `uint128` |
| `f`, `f64` | `float` | | `f128` | `float128` |

```flowerzzz
exists uint64 top = 1u64 << 63;      // 9223372036854775808
println(top >> 60);                  // 8
println(0xFFFF_FFFFu);               // 4294967295
println(1u128 << 127);               // 170141183460469231731687303715884105728
exists uint64[] v = [3, 1, 2];       // the literals take the declared type
v.sort(); println(v.sum());          // 6
println(to_int64(0xFFFFFFFFFFFFFFFFu64));   // -1
```

* `_` is allowed inside decimal literals too: `1_000_000u64`.
* A suffixed literal is range-checked against its type; `4294967296u` is a
  compile error, not a silent wrap.
* A bare literal still picks `int` / `int64` / `int128` by size, and also
  takes the type the context has already committed to when the value fits:
  `exists uint64 a = 5;` needs no suffix.
* Signed and unsigned never convert into each other on their own —
  `int64 + uint64` is a compile error that names `to_int64` / `to_uint64`.
  An unsigned value does widen to `float` / `float128`. `to_uint64(-1)` is
  `18446744073709551615`, the same wrap C's cast gives.
* `uint[]`, `uint64[]` and `uint128[]` arrays have the full method set, and
  `print`, `println`, `to_string`, `"..." + x`, `s += x`, `b_*` and `to_uint` /
  `to_uint64` / `to_uint128` all accept them.

### `int` vs `int64`

`int` is a 32-bit signed integer and wraps at 2,147,483,647. `int64` is a
64-bit signed integer (`long long` in C) and reaches **9,223,372,036,854,775,807**
(~9.22 quintillion) — enough to count into the quintillions.

```flowerzzz
exists int64 people = 8000000000000000000;   // 8 quintillion
people = people + 1;
println(people);                             // 8000000000000000001
println(9223372036854775807);                // the int64 ceiling
```

The widening order is `int -> int64 -> int128 -> float -> float128`. A value
climbs that ladder automatically everywhere; it never slides back down without
an explicit `to_int`, `to_int64`, or `to_float`. A literal too large for 32 bits
is typed `int64` on its own, one too large for 64 bits is typed `int128`, and
one past 2^127-1 is a compile error. **Overflow wraps silently**, exactly like
`int` — there is no runtime trap. `int64[]`, `int128[]` and `float128[]` arrays
have the full method set (`push`, `pop`, `sort`, `sum`, `avg`, `min`, `max`, …).

### `int128` and `float128` (5.0.0)

`int128` is a signed 128-bit integer. It reaches
**170,141,183,460,469,231,731,687,303,715,884,105,727** in both directions — big
enough for a squared 64-bit value, or nanoseconds since the epoch several times
over.

```flowerzzz
exists int128 big = 170141183460469231731687303715884105727;
println(big);                       // 170141183460469231731687303715884105727
println(big / 1000000000000000000); // 170141183460469231731
exists int128 m = 1000000000000000000;
println(m * m);                     // 1000000000000000000000000000000000000
```

`float128` is `long double` underneath: 80-bit extended on x86-64, 128-bit quad
on aarch64. On x86-64 that is about **18 significant decimal digits** where a
`double` gives you 15.

```flowerzzz
exists float128 f = 1.0;
for (exists int i = 0; i < 20; i = i + 1) { f = f / 3.0; }
println(f);   // 2.86797199079244131346e-10  - a double stops at ...4413e-10
```

Division and modulo by zero abort with a message on both types, and that message
is catchable. `--cc tcc` refuses to build `int128` code: TinyCC has no 128-bit
integer, and the compiler would rather say so than hand you a 64-bit lie.

### Converting between strings and numbers (5.0.0)

Every rung of the ladder has a parser and a formatter, and they all take a
string:

| from | `to_int` | `to_int64` | `to_int128` | `to_float` | `to_float128` |
|---|---|---|---|---|---|
| `int` | yes | yes | yes | yes | yes |
| `int64` | yes | yes | yes | yes | yes |
| `int128` | yes | yes | yes | yes | yes |
| `float` | yes | - | yes | yes | yes |
| `float128` | yes | - | yes | yes | yes |
| `string` | yes | yes | yes | yes | yes |

Going *down* truncates toward zero (`to_int(3.99)` is `3`); going *up* is exact
unless the target is narrower than the value, which is why `to_int64` of a huge
`int128` wraps like any other narrowing cast. `to_string(x)` handles every one
of them, and so do `print`, `println`, and `+`.

```flowerzzz
println(to_string(to_int128("123456789012345678901234567890")));
println(to_string(to_float128("3.14159265358979323846")));
println(to_string(to_int128(to_string(170141183460469231731687303715884105727))));
```

A string that is not a number aborts with a message you can catch — it does not
silently give you zero.

### Arrays (`T[]`)

Arrays are growable and may hold any type, including skeletons (`Dog[]`) and nested arrays (`int[][]`). An empty array literal `[]` infers its element type from context (declaration, argument, return, or the target of an assignment — a variable, a field `d.xs = []`, or an element `grid[i] = []`); a bare `[]` with no type context is a compile error.

* **Indexing & properties:** `arr[i]` (bounds-checked at runtime), `arr.len`.
* **Unchecked indexing:** `exists nocheck int[] a = ...;` drops the bounds check on `a[i]` for that one array only — reads, writes and `+=` all go straight to the element. Every other array keeps its check. A `nocheck` index out of range is undefined behaviour, not a panic. `bytes` accepts it too.
* **Mutation:** `arr.push(v)`, `arr.pop()`, `arr.insert(i, v)`, `arr.remove(i)`, `arr.clear()`, `arr.reverse()`, `arr.fill(v)`, `arr.sort()` (on `int[]`, `int64[]`, `float[]`, or `string[]`), `arr.shuffle()` (on `int[]`, `int64[]`, or `string[]`).
* **Queries & copies:** `arr.contains(v)`, `arr.index_of(v)`, `arr.count(v)`, `arr.first()`, `arr.last()`, `arr.slice(a, b)`, `arr.concat(other)`, `arr.copy()`, `arr.unique()` (on `int[]` or `string[]`), `arr.binary_search(v)` (on sorted `int[]` or `string[]`), `arr.join(sep)` (on `string[]`).
* **Numeric aggregates:** `arr.sum()`, `arr.avg()`, `arr.min()`, `arr.max()` (on `int[]`, `int64[]`, and `float[]`).

`first`, `last`, `min`, and `max` abort on an empty array. `first`, `last`, `slice`, `concat`, and `copy` are rejected on arrays of skeletons to prevent aliasing owned pointers.

## Printing a skeleton: `to_string`

`print`, `println`, and `to_string(x)` accept `int`, `int64`, `bool`, `string`, `float`, or any `skeleton` that defines `overt to_string() : string`:

```java
overt skeleton Dog {
    hermetic string name;
    hermetic int age;
    overt Dog(string n, int a) { my.name = n; my.age = a; }
    overt to_string() : string {
        return my.name + " the dog, age " + to_string(my.age);
    }
}

exists Dog d = new Dog("Rex", 4);
println(d);                     // Rex the dog, age 4
exists string s = to_string(d); // owned string; must be freed
free(s);
free(d);
```

`to_string` must take no arguments, return `string`, and be `overt`. Calling `print` or `println` on a skeleton frees the temporary string returned by `to_string`; calling `to_string(d)` directly transfers ownership of the returned string to you.

`free(x)` on a skeleton recursively frees its `string`, array, `map`, and nested skeleton fields.

`print` does not flush. A prompt written with no trailing newline can sit in the
buffer while the program blocks in `read_line()`, and on a piped or redirected
stdout it may not appear at all until the program exits. `flush()` pushes
whatever is buffered on stdout out immediately:

```java
overt main() {
    print("name: ");
    flush();                        // the prompt is on screen before we block
    exists string s = read_line();
    println("hello " + s);
    free(s);
}
```

`flush()` takes no arguments and returns nothing. `println` already flushes for
you; you only need `flush()` after a bare `print` that must be visible now.

## Maps (`map[K, V]`)

Keys must be `int` or `string`. Values may be `int`, `bool`, `float`, or `string` (arrays, maps, and `void` cannot be map values).

```java
exists map[string, int] tally;   // no initialiser: creates an empty map
tally.set("the", 1);
tally["cat"] = 3;                // m[k] = v is sugar for set
println(tally["the"]);             // 1
println(tally.get("nope"));        // 0     - zero value (or runtime behaviour per runtime)
println(tally.get_or("nope", -1)); // -1
println(tally.has("cat"));         // true
println(tally.len);                // 2

forall k in tally.keys() {       // keys() returns a fresh string[] you own
    println(k + " -> " + tally[k]);
}
free(tally);
```

Map methods: `set(k, v)`, `get(k)`, `get_or(k, fallback)`, `has(k)`, `remove(k)`, `clear()`, `keys()`, `values()`, and field `len`. String keys and values are copied into the map; `keys()` and `values()` return freshly allocated arrays that you own and must `free`.

## Floats

A float literal requires a fractional part (`3.0` is `float`, `3` is `int`).

```java
exists float r = 2.5;
exists float area = 3.14159 * r * r;

println(7 / 2);          // 3      integer division
println(7 / 2.0);        // 3.5    float division
println(to_int(3.9));    // 3      truncates toward zero
println(to_float(7));    // 7.0    explicit widening
println(to_int64(7));    // 7      into the 64-bit range
println(to_int(5000000000)); // 705032704   int64 -> int wraps
println(2.0 ^ 0.5);      // 1.4142135623731  exponent (5.6.0)
```

**`^` is exponentiation (5.6.0).** Right-associative and tighter than `*`, so `2 ^ 3 ^ 2` is 512 and `-2 ^ 2` is -4. It works on `int`, `int64`, `int128`, `float` and `float128`; a negative exponent on an integer type is a runtime error with the source line, not a silent 0 — use a float if you want the fraction.

**Trigonometry lives in the standard library, in radians.** `sin`, `cos`,
`tan`, their inverses `asin`, `acos`, `atan`, `atan2(y, x)`, the hyperbolics
`sinh`, `cosh`, `tanh`, plus `hypot(a, b)`, `exp`, `log`, `log2`, `log10`,
`pi()`, `deg(r)` and `rad(d)`. An `int` argument widens for free, so `sin(0)`
is legal and returns a float. A value outside a domain aborts with the source
line (`asin(2.0)`, `log(0.0)`) rather than returning a NaN that only shows up
three operations later.

```java
println(round_at(sin(pi() / 2.0), 6));   // 1
println(round_at(deg(pi()), 6));         // 180
println(round_at(hypot(3.0, 4.0), 6));   // 5
```

**`int` widens to `float` automatically. `float` never narrows to `int` implicitly** — use `to_int(x)`, `round(x)`, `floor(x)`, `ceil(x)`, or `trunc(x)`. `%` is disallowed on floats; use `fmod(x, y)`.

**Moving between integer widths.** `to_int64(x)` takes an `int`, `int64`, `float`
(truncates toward zero), or `string` (parses) and yields an `int64`. `to_int(x)`
takes a `float`, `int64`, or `string` and yields an `int`; from `int64` it wraps
like a C `int` (5000000000 → 705032704). `to_float(x)` widens either integer
width to `double`. `int`→`int64` also happens automatically; the only conversions
you must write out are the ones that *narrow*.

### String escapes

Five escapes: `\n`, `\t`, `\r`, `\"`, `\\`, `\0`. Plus `\xNN` for an
arbitrary byte:

```java
println("\x41\x42\x43");     // ABC
println("\xC3\xA9");          // é — its two UTF-8 bytes
println(to_string("\x00\x00".len));  // 2 — NUL is data, not a terminator
```

`\xNN` is **one byte, not one code point**. `\xff` is the single byte 0xFF,
not the two bytes of U+00FF; write multi-byte characters as their UTF-8 bytes.
A lone byte that isn't valid UTF-8 is allowed and preserved exactly through
compilation. It needs exactly two hex digits — `"\x4"` is an error, and so is
`"\xZZ"`.

## Conditional value: `cond ? a : b` (6.4.0)

A value picked by a test, in one expression:

```java
exists int bits = (n == 0) ? 1 : b_bitwidth(n);
exists string kind = (n > 0) ? "up" : "down";
println((3 > 2) ? "yes" : "no");
println(to_string(b_clz((n > 0) ? n : 1)));
```

- the test in front of the `?` must be a `bool` — `n ? a : b` is a compile
  error that says to write `(n != 0) ? a : b`
- the two branches must agree on a type; an `int` widens to `int64` or `float`
  on its own, the way it does in arithmetic
- both branches are **values** — a `void` call is not one, so use `if` / `else`
  when there is nothing to pick between
- right-associative: `(n < 0) ? 0 : (n == 0) ? 1 : 2` nests in the last branch
- looser than `||`, tighter than `=`, so `exists int x = a > b ? a : b;` needs
  no extra parentheses

**Ownership.** A branch that builds an owned value — a string, a `bytes`, an
array — is copied into the result, which is owned the way `s1 + s2` is: free it
or hand it on. A branch that is already a variable is borrowed, not moved.

```java
exists string s = (flag) ? "a" + b : "c";
free(s);
```

## Bitwise operators (6.1.0)

```java
exists int a = 12;
exists int b = 10;

println(a & b);        // 8      AND
println(a | b);        // 14     OR
println(a ^^ b);       // 6      XOR
println(~a);           // -13    NOT — every bit flipped, so ~x == -(x + 1)
println(a << 2);       // 48     shift left
println(a >> 2);       // 3      shift right
println(-8 >> 1);      // -4     arithmetic: the sign bit is kept
println(0xFF & 0x0F);  // 15     hex literal
println(0b1010 | 0b0101); // 15  binary literal
```

**XOR is `^^`, not `^`.** `^` was already exponentiation (see Floats), and
`2 ^ 3` has meant `8` since 5.6.0 — so the exclusive-or got the doubled form.
There is no other collision: `~`, `<<` and `>>` are free, and `&&` / `||` stay
logical.

**Types.** Both sides are `int`, `int64` or `int128`, and the result keeps the
wider width — `int64 << 40` stays `int64`. The shift count is always an `int`.
`&`, `|` and `^^` also accept two `bool` and give a `bool` back; they do **not**
short-circuit (that is what `&&` and `||` are for). Floats have no bit pattern
here, so `1.5 & 3` is a compile error that tells you to convert with `to_int()`
or `to_int64()` first.

**Precedence follows C**, loosest to tightest: `||`, `&&`, `|`, `^^`, `&`,
`== !=`, `< > <= >=`, `<< >>`, `+ -`, `* / %`, then unary `~` and `-`. So:

```java
println(1 + 2 << 3);     // 24   + binds tighter than <<
println(1 << 4 | 3);     // 19   << binds tighter than |
println(6 ^^ 3 & 5);     // 7    & binds tighter than ^^
println(255 & ~15);      // 240  ~ binds tightest
```

**A shift never stops the program — bits past the width are dropped.** A count
at or above the width of the type (32, 64, 128) gives `0` for `<<` and a sign
fill for `>>` (0 when the value is non-negative, -1 when it is negative), and
a negative count moves nothing. A left shift goes through the unsigned type so
a signed overflow is not undefined behaviour.

```java
println(1 << 40);     // 0   every bit shifted out
println(-1 << 40);    // 0
println(-1 >> 40);    // -1  the sign fills the whole word
println(7 >> 40);     // 0
println(1 << -1);     // 1   a negative count moves nothing
```

**Compound forms** — `&=`, `|=`, `^^=`, `<<=`, `>>=` — resolve their target
once, exactly like `+=`, so `arr[f()] <<= 2` calls `f` once. On a `bool`,
`&=` / `|=` / `^^=` need a `bool` on the right; the shift-assign forms need an
integer.

**Literals.** `0xFF` (hex), `0b1010_1010` (binary) and `0o755` (octal), with
`_` allowed anywhere after the prefix as a separator. They are ordinary `int`
literals, so they widen to `int64` / `int128` like any other — `exists int64
big = 0xFFFFFFFFFF;` is fine. A bad digit is a lexer error that names the base
and the legal digits.

**Formatting.** `fz fmt` treats every one of these as a binary operator except
`~`, which hugs its operand: `~a` and `~15`, but `a & b` and `a << 2`. The
formatter round-trips the whole family unchanged.

## Bit intrinsics (6.3.0)

Operations that look at the whole width of a register at once. Pure bitwise
code needs `O(log W)` steps for these; the silicon does them in one. They are
built in, named `b_*`, and take `int` (32 bits), `int64` (64) or `int128`
(128) — the width follows the argument.

```java
exists int a = 8;
println(to_string(b_clz(a)));          // 28
println(to_string(b_ctz(a)));          // 3
println(to_string(b_popcount(255)));   // 8
println(to_string(b_ffs(12)));         // 3
println(to_string(b_bitwidth(255)));   // 8
println(to_string(b_bswap(a)));        // 134217728
println(to_string(b_bitreverse(1)));   // -2147483648
println(to_string(b_rotl(1, 31)));     // -2147483648
println(to_string(b_pdep(3, 0x0f0f0f0f)));          // 3
println(to_string(b_pext(0x0f0f0f0f, 0x0f0f0f0f))); // 65535
```

| call | hardware | returns |
|---|---|---|
| `b_clz(x)` | LZCNT | leading zeros; the width when `x` is 0 |
| `b_ctz(x)` | TZCNT | trailing zeros; the width when `x` is 0 |
| `b_popcount(x)` | POPCNT | number of set bits |
| `b_ffs(x)` | BSF / CTZ | 1-based index of the lowest set bit, 0 when none |
| `b_bitwidth(x)` | — | bits needed to write `x`, 0 for 0 |
| `b_bswap(x)` | BSWAP | bytes swapped: 4, 8 or 16 of them |
| `b_bitreverse(x)` | RBIT | every bit reversed |
| `b_rotl(x, n)` / `b_rotr(x, n)` | ROL / ROR | rotate; `n` is masked to the width |
| `b_pdep(x, mask)` | BMI2 PDEP | deposit the low bits of `x` into the mask positions |
| `b_pext(x, mask)` | BMI2 PEXT | gather the masked bits into the low bits |
| `b_clmul(a, b)` | PCLMULQDQ | carry-less 64×64 multiply, low 64 bits |
| `b_clmul_hi(a, b)` | PCLMULQDQ | carry-less 64×64 multiply, high 64 bits |
| `b_popcount_bytes(b)` | POPCNT per byte | set bits in a whole `bytes` buffer |

**The widths.** `int` is measured over 32 bits, `int64` over 64, `int128`
over 128. A two-argument form widens like arithmetic does — `b_pdep(3,
0x0f0f0f0f0f0f0f0f)` is measured over 64 bits because the mask is `int64`. The
shift count of `b_rotl` / `b_rotr` is always an `int` and is masked, so a
rotation by 40 on an `int` is a rotation by 8. The result of a value-preserving
op (`bswap`, `bitreverse`, `rotl`, `pdep`, …) is the type it was given; the
counts come back as `int`.

**Zero and negatives are defined, never undefined.** The counts return the
width on zero (`b_clz(0)` is 32) and `b_ffs` / `b_bitwidth` return 0. A signed
value is measured over its two's-complement bits, so `b_popcount(-1)` is 32 and
`b_clz(-1)` is 0.

**Portability.** Each intrinsic is a compiler builtin where GCC has one
(`__builtin_clz`, `__builtin_popcount`, `__builtin_bswap64`, …) and the
hardware-only ones (`pdep`/`pext`, `clmul`) go through a target-attributed
helper behind a one-time `__builtin_cpu_supports` probe, with a portable
fallback for CPUs that do not have BMI2 or PCLMUL. The same binary runs
everywhere.

**Compile-time dispatch (6.9.1).** When the build names a CPU — `--native`, or
`--cc` with your own `-march=` — `__BMI2__` / `__PCLMUL__` are set, the
intrinsic is called directly and the probe and the fallback loop are dead code
the compiler removes. That matters in a loop: a per-call probe costs a branch
and pins a register, and the 64-iteration fallback pins the rest, so `acc` gets
spilled to the stack. `--opt 3 --native` on the 250M-iteration bit benchmark
goes 2.59s → 0.64s with no probe left in the disassembly.

**Shadowing.** A user procedure named `b_clz` (or any other `b_` name) shadows
the builtin, the way a procedure shadows a `STDLIB` entry.

## Bytes (6.2.0)

`bytes` is a growable, mutable buffer of raw bytes 0–255 — the type to reach
for when a string is the wrong shape: binary data, a network frame, a file, a
hash. It is owned like a string: one `free` releases the header and the
buffer.

```java
exists bytes b = b"hi\x41";   // a literal: 3 bytes, owned
println(to_string(b.len));    // 3
println(to_string(b[0]));     // 104   'h' — indexing gives an int
b[0] = 72;                    // 'H'
b.push(33);                   // '!'  append
println(b.to_string());       // HiA!
println(b.show());            // b"HiA!"  quoted, escaped
free(b);
```

**Literals.** `b"..."` is a literal the way `"..."` is: same escapes, same
`\xNN` handling — but the value is a fresh `bytes` you own, so you can write
to it. `to_bytes(s)` copies a string's bytes, and `to_string(b)` or
`b.to_string()` gives a string back.

**Indexing.** `b[i]` reads a byte as an `int`, `b[i] = v` writes one. Both are
checked at run time: an index outside `0 .. b.len-1` or a value outside
0–255 stops the program with the source line, never a silent wrap. `b.len` is
a field, not a call.

**Methods.** `push(v)` `pop()` `clear()` `resize(n)` `fill(v)` `reverse()`
`copy()` `to_string()` `find(v)` `slice(lo, hi)` `concat(other)` `cmp(other)`
`show()`. `slice` and `copy` return a fresh `bytes` you own; the rest mutate
in place.

```java
exists bytes z = bytes_new(4);   // four zero bytes
z.fill(0x2e);                    // "...."
z.resize(6);                     // grows with zeros
exists bytes c = z.slice(1, 3);
c.reverse();
println(to_string(z.find(0x2e)));  // 0
```

**Operators.** `+` makes a new `bytes` from two, `+=` appends in place,
`==` / `!=` compare byte by byte. `+` with anything but another `bytes` is a
compile error that points at `push` / `to_bytes`.

**Not an array.** There is no `bytes[]` — a `bytes` is already a byte array,
and `b[i]` never allocates. For separate buffers use a skeleton or a
`map[int, bytes]`. `println(b)` is refused: print `b.to_string()` for the raw
bytes or `b.show()` for the escaped form.

## Strings

`+` concatenates a `string` with a `string`, `int`, `bool`, or `float`. `==` and `!=` compare string contents.

* **Indexing & length:** `s.len`, `s[i]` (returns a newly allocated 1-byte `string` that must be freed), `s.byte_at(i)` (returns raw byte `0`–`255` as an `int` without allocating).
* **Search & predicates:** `s.index_of(sub)`, `s.last_index_of(sub)`, `s.contains(sub)`, `s.starts_with(sub)`, `s.ends_with(sub)`, `s.count(sub)`, `s.is_empty()`, `s.is_digit()`, `s.is_alpha()`, `s.is_space()`.
* **Transformations (return new owned strings):** `s.substr(start, len)`, `s.upper()`, `s.lower()`, `s.trim()`, `s.repeat(n)`, `s.copy()`, `s.replace(a, b)`, `s.replace_first(a, b)`, `s.strip_prefix(p)`, `s.strip_suffix(p)`, `s.reverse()`, `s.capitalize()`.
* **Splitting & conversions:** `s.split(sep)`, `s.words()`, `s.lines()`, `s.chars()`, `s.bytes()`, `s.to_int()`.

Free functions `split`, `join`, `replace`, `pad_left`, `pad_right`, `compare`, and `char(n)` are also available.

## Memory & Ownership

There is no garbage collector and no automatic destructors:

* Strings, arrays, maps, and skeletons are owned heap allocations; `int`, `float`, `bool`, and `choice` values are unowned.
* `free(x)` releases a value and everything it owns recursively (and sets local variables to `NULL` so subsequent reassignment does not double-free).
* Skeleton fields of type `string`, `T[]`, and `map[K, V]` are automatically initialized to empty, usable containers on `new`.
* Every allocation is tracked by the runtime; any unfreed allocations are reported at exit:

```
flowerzzz: 4 leaked allocation(s) - you forgot free():
  string.body at 0x5600b2afd0d0
  string at 0x5600b2afd090
  int[].body at 0x5600b2afd050
  int[] at 0x5600b2afd010
```

### Copy vs. Move

* Assigning or inserting an owned `string` or primitive array **copies** it, leaving the original variable valid.
* Assigning or inserting a `skeleton` **moves** ownership; freeing the original variable afterward produces a compile-time error (`FZ0003`/`FZ0006`).
* Returning a borrowed parameter, field, or element returns a deep copy when copyable.

Copying is the safe default, but it has one sharp edge that is easy to fall into.

#### The assignment-copy trap

Because `a = b` **copies** rather than moves, a temporary that you assign *into* something
is not transferred — it is duplicated, and the temporary is left orphaned with no name
to `free()`:

```fz
exists string acc = "";
forall i in range(0, 20) {
    exists string piece = "x" + to_string(i);   // owned temporary
    exists string next  = acc + piece;          // owned temporary (2 allocations)
    free(acc);
    free(piece);
    acc = next;                                 // COPIES next — next is now orphaned
}
println(acc);
free(acc);
```

`next` is never freed, and after the loop ends you have no reference to it. The runtime
reports **two entries per iteration** — the `string` struct and its `string.body` buffer:

```
flowerzzz: 40 leaked allocation(s) - you forgot free():
  string.body at 0x55c1...   <- one pair per loop iteration
  string at 0x55c1...
  ...
```

This is the single most common cause of a large leak report from a loop that "looks
like it frees everything".

**Fix: append in place with `+=`.** It grows the existing buffer instead of building a
new string, so there is no temporary to orphan — and it is amortised O(1) per append
rather than O(n), which matters for long strings:

```fz
exists string acc = "";
forall i in range(0, 20) {
    exists string piece = "x" + to_string(i);
    acc += piece;          // appended into acc's own buffer, no temp
    free(piece);
}
println(acc);
free(acc);
```

The same rule applies to any owned value: **if you want to hand a temporary to another
variable, do not assign — mutate in place (`+=`) or use the value directly in the
expression that consumes it.** Assignment is for values you intend to keep using at
both names.

#### Freeing a literal is a no-op

String literals are compile-time `static` data, not heap allocations, so they carry an
`owned` flag of `0` and `free()` on one returns immediately. This is why a variable that
*starts* as a literal and is only sometimes replaced with an owned value can be freed
unconditionally:

```fz
exists string ch = " ";      // points at static data, owned = 0
if (j % 3 == 1) { ch = "o"; }   // owned copy, owned = 1
free(ch);                    // frees only in the second case; harmless otherwise
```

That is correct and idiomatic — just do not rely on `free()` to catch a mistake there,
because it silently does nothing when the value is still a literal.

## Standard Library

Built-in procedures are always in scope (and can be shadowed by user procedures of the same name):

```java
// I/O
print(x)                       // int, bool, string, float, or skeleton with to_string()
println(x)                     // same, with trailing newline
read_line() -> string          // owned
read_int() -> int
args() -> string[]             // CLI arguments (excluding argv[0]), owned

// Mathematics (int versions; abs, min, max, clamp, sqrt, pow also have float overloads)
abs(x)  min(a,b)  max(a,b)  clamp(v,lo,hi)  sign(x)
clamp_idx(i,n)  wrap_idx(i,n)  // hold an index in 0..n-1 (clamp) / fold it round (wrap)
sqrt(x)  pow(b,e)  random(lo,hi)  seed(n)
sin(x)  cos(x)  tan(x)  asin(x)  acos(x)  atan(x)  atan2(y,x)   // radians, float in/out
sinh(x) cosh(x) tanh(x) hypot(a,b)  exp(x)  log(x)  log2(x)  log10(x)
pi() -> float   deg(r) -> float   rad(d) -> float              // asin/acos abort outside [-1,1]; logs abort on x <= 0

// Conversions & rounding
to_int(float|string) -> int    to_float(int) -> float       fmod(float, float) -> float
round(x) -> int   floor(x) -> int   ceil(x) -> int   trunc(x) -> int
round_to(x, step) -> int       round_at(x, digits) -> float

// Strings & arrays
split(s, sep) -> string[]      join(arr, sep) -> string     replace(s, from, to) -> string
pad_left(s, n, pad) -> string  pad_right(s, n, pad) -> string
compare(a, b) -> int           char(n) -> string
sum(arr)  avg(arr)  min_of(arr)  max_of(arr)   // sum/avg take int[] or float[]; min_of/max_of take int[]

// Process & files
exec(cmd) -> string            // runs via /bin/sh, stdout+stderr merged (owned)
status() -> int                // exit code of last exec
exit(code) -> void             // terminate immediately
env(name) -> string            // value or "" (owned)
read_file(path) -> string      // aborts if unreadable (owned)
write_file(path, text) -> int  // bytes written, or -1

// Threads
pool_threads() -> int          // size of the horseback worker pool (env > --threads > nproc)
sleep(ms) -> void              // park the CALLING thread for ms milliseconds
```

`sleep(ms)` suspends only the thread that calls it. On the main thread the
program waits; inside a `horseback` body one worker naps while every other
worker keeps running its queue — so three jobs that each `sleep(500)` finish in
about half a second, not one and a half. It uses `nanosleep` and re-enters if a
signal interrupts it, so it never returns early. `sleep(0)` yields once instead
of blocking, which keeps a `while (1) { sleep(0); ... }` loop from starving the
pool. Negative values are treated as zero.

Optional SDL2 graphics builtins, enabled when compiling with `--gfx`:
`gfx_begin`, `gfx_clear`, `gfx_rect`, `gfx_pixel`, `gfx_line`, `gfx_present`,
`gfx_now`, `gfx_delay`, `gfx_key`, `gfx_key_down` (a key held right now, not
just the key-down event), `gfx_mouse_x`, `gfx_mouse_y`, `gfx_mouse_btn`,
`gfx_width`, `gfx_height`, `gfx_fullscreen`, `gfx_is_fullscreen`,
`gfx_quit`, `gfx_end`.  The name is `gfx_quit`, not `gfx_should_quit` (that is
the C function behind it) and it returns an **int**: `0` keep going, `1` quit.
Every `gfx_*` predicate is int 0/1, so `while (gfx_quit() == 0)`, never
`while (!gfx_quit())` — there is no truthiness and that is FZ0003.  The logical canvas size is fixed at
`gfx_begin`, so a fullscreen window scales and letterboxes the frame and mouse
coordinates stay in canvas space.

## Diagnostics & Warnings

Errors and warnings include diagnostic codes (`FZ0001`–`FZ0008`), source spans, carets, and suggestions (`did you mean ...?`). Use `fz --explain CODE` (e.g., `fz --explain FZ0003`) for detailed explanations. An error in a file pulled in with `use` names that file in the `-->` line, not the file that imported it.

| code | category |
| --- | --- |
| `FZ0001` | syntax — missing, doubled, or out-of-order tokens |
| `FZ0002` | names — unknown, duplicated, or invalid member access |
| `FZ0003` | types — type mismatch or moved value misuse |
| `FZ0004` | declared type — a value is not the type it was declared as (usually a skeleton that does not satisfy a trait) |
| `FZ0005` | matching — non-exhaustive `match` on a `choice` |
| `FZ0006` | ownership — leaked or double-freed value |
| `FZ0007` | contracts — `require` or `ensure` failed at runtime |
| `FZ0008` | warnings — unused locals/params, unreachable code, shadowing, dropped owned results, dead `hermetic` methods |

Warnings run on every build without blocking compilation (`-W` / `--no-warn` silences them; `--audit` prints a warning count).

## Loops

Three of them, and they do not overlap.

```java
forall item in xs { ... }                  // walk an array, in order
forall i in range(0, 10) { ... }           // 0 1 2 3 4 5 6 7 8 9
forall i in range(0, 10, 2) { ... }        // 0 2 4 6 8
forall i in range(10, 0, -1) { ... }       // 10 9 8 7 6 5 4 3 2 1
for (exists int i = 0; i < n; i++) { ... }         // ++ and -- work in the step
for (exists int i = 0; i < n; i = i + 1) { ... }
```

**`range` takes a step (4.2.0).** A third argument is added to the counter each pass. A positive step counts up while the counter is below the bound, a negative one counts down while it is above, and a step of `0` aborts at run time with the source line — there is no way to spin forever. A stepped range is an ordinary `int[]`, so it can be stored, indexed and freed like any other.

**`for` (4.2.0)** is the loop from C, for when the counter is doing more than walking a list. The three slots are `init; cond; step` and any of them may be empty:

```java
for (exists int i = 0; i < s.len; i++) { ... }       // ++ and -- work in the step
for (exists int i = 0; i < s.len; i = i + 1) { ... }
for (; read_more(); ) { ... }                       // a while loop, spelled long
exists int i = 0;
for (i = 0; i < n; i = i + 1) { ... }               // reuse a counter you own
```

The condition must be a `bool`. `init` declares its counter in a scope of its own, so the name does not escape the loop — and because every variable in a procedure compiles to one C name, a counter cannot shadow an outer one (the compiler says so instead of letting C fail). The step runs before the next test, and `continue` runs the step first, so a `for` loop cannot spin forever because of a skipped increment. The step may be `i++`, `++i`, `i--`, a field or an element (`my.count++`, `arr[j]++`), or any assignment — the increment was always a statement, it just was not an expression the step slot accepted until 5.6.0. `x = i++` is still refused: `++` is a statement, not a value.

## Threads: `horseback`

`horseback` dispatches a user-defined procedure call to a worker thread pool. Size precedence: the `FZ_THREADS` environment variable (runtime) beats a default baked in with `--threads N` (build time), which beats one worker per core. `pool_threads()` reads the count before the pool starts, so a program can size its work to the pool:

```java
overt square(int n) : int { return n * n; }

println(to_string(pool_threads()));       // e.g. 8: env > --threads > nproc
horseback square(5);                      // fire-and-forget; result freed automatically
exists task t = horseback square(7);      // capture handle
println(to_string(wait(t)));              // blocks until complete -> 49
```

Arguments are handled by kind. `string`, maps and copyable skeletons are deep-copied into the job, so the caller keeps its own value. **Arrays are shared, not copied (5.2.0):** the job gets the same buffer behind a reference count, and the first owner to mutate it copy-on-writes — so a read-only job pays no copy at all, and a job that only reads still sees the snapshot it was sent even if the caller keeps going. Each `task` handle may only be waited on once. At program exit, `main` drains all queued jobs and joins workers before printing the leak report.

**Arrays are shared into a job, copy-on-write on the first mutation (5.2.0).** Passing an array to `horseback` used to deep-copy every element. It no longer does:

```java
overt sum_all(int[] xs) : int {
        exists int s = 0;
        forall x in xs { s = s + x; }
        return s;
}

exists int[] a = [1, 2, 3, 4, 5];
exists task t = horseback sum_all(a); // shared: no copy, just a refcount bump
a.push(6);
a.push(7);                            // first write clones a's buffer for main
println(to_string(a.len));            // 7  - main owns its own copy now
println(to_string(wait(t)));          // 15 - the job still reads 5 elements
```

Reads never copy. The clone happens only when someone mutates an array that another owner still holds, and only for arrays you own outright — a local `exists` array or a struct field. A borrowed parameter or a `forall`/match binding mutates in place (reference semantics), the same as any ordinary call, so writing to an array argument from a job changes the caller's array. Don't have two threads write the same array at once unless that is what you mean: the refcount is atomic, the elements are not.

**The task runtime, rewritten (7.5.0).** A task is now one bump off a slab, not
`calloc` + `malloc` + a mutex init + a condvar init + a registry insert. The
task struct is preceded by a small header carrying its size class and its drop
function, so `fz_task_free(t)` recovers everything in O(1) — the old registry
was a singly-linked list walked on every unlink, which is what made a
200,000-task array quadratic and hang.

The done flag is one `int` published with a release store and read with an
acquire load. There is no per-task mutex, no condvar and no futex wake on the
common path: `wait (t)` spins on the flag, and if the job is still sitting in
the queue it runs it *itself* rather than paying for a wake-up. Only when the
queue is empty and a worker genuinely holds the job does the waiter yield the
core. Workers likewise spin briefly before sleeping, and stay out of the way
while a waiter is helping with a short queue. The result: 200,000 one-call
tasks submit and wait in about 0.2 s on 20 threads, and a nested
`horseback` + `wait` still makes progress on a one-thread pool.

The codegen is unchanged from your side — `horseback`, `send_off`, `wait`,
`task<T>`, `task[]` all behave exactly as documented above. `fz_pool_wait_done`
is still in the runtime so binaries built by an older compiler keep running.


**Naming a task's result type (5.5.0).** `task<T>` writes a task's result type where only `task` used to be allowed. A bare `task` in a type position means `task of void`, so a `task[]` field, parameter or return type could never say what it carried: push a `task of int` in, get a `task of void` back, and `wait` had nothing to hand over (`error[FZ0003]: this expression produces no value`). Now the whole chain keeps the type:

```java
overt skeleton Pool {
        hermetic task<int>[] jobs;                     // the field knows
        overt Pool() { my.jobs = []; }
        overt put(task<int>[] j) : void { my.jobs = j; }
        overt run() : task<int>[] { return my.jobs; }  // and so does the way out
}

exists task<int>[] st = p.run();
forall t in st { println(wait(t)); }                   // yields int
```

`task<T>[]` and a bare `task[]` are different types, so passing one where the other is expected is an error rather than a silent void. A `task[]` local still refines itself from its first `push`, and `task<int>` is rejected for result types with no value to box (a nested task, array, map or `void`).

**Tasks in arrays (3.8.9).** A `horseback` expression is itself a value, so tasks can be gathered into a `task[]` and waited on in a loop. The array element type tracks the job's result type, so `wait(t)` returns it directly:

```java
overt square(int n) : int { return n * n; }

exists task[] jobs = [];
forall i in range(0, 4) {
        jobs.push(horseback square(i));       // each call is a live task
}
exists int[] results = [];
forall t in jobs {
        results.push(wait(t));                // blocks, yields int
}
println(results.len);                         // 4

free(results);
free(jobs);                                   // waits for and discards anything unwaited
```

All tasks in one array must share a result type (`task[]` holding `int` jobs is a distinct type from one holding `string` jobs), so `wait` is fully typed. Waiting through the array marks that handle consumed; freeing the array afterwards only frees the wrappers, never a task twice. Freeing a `task[]` that still holds unwaited jobs blocks until they finish, then discards their results.

**Storing a job, then sending it later (5.1.0).** `exists task t = f(x)` builds the job but does not start it, so a whole pool can be built up front. `send_off(t)` starts one and returns nothing; `horseback(t)` starts one and gives you the handle back, which is what you want when the job is going into a queue:

```java
exists task www = work(i);
tasksf.push(www);                  // parked, not running

exists task[] running = [];
while (tasksf.len != 0) {
    exists task next = tasksf.pop();
    running.push(horseback(next));  // start it, keep the handle
}
```

`horseback work(x)` still builds and starts a fresh job in one step. Sending the same task twice aborts with "task was already sent off" — which includes `horseback` on something `horseback f(x)` already started.

**A task[] holds handles, whatever you push into it (5.0.2).** `horseback f(x)` and `task f(x)` are already handles. A task *variable* — `exists task t = f(x)` — is a concrete job, and pushing it boxes it into the same uniform handle, so the two forms mix freely:

```java
exists task[] jobs = [];

exists task first = square(2);          // a variable, still unsent
jobs.push(first);                       // boxed on the way in
jobs.push(task square(3));              // lazy handle
forall t in jobs { send_off(t); }       // start both
println(to_string(wait(jobs[0])));      // 4 - by index
println(to_string(wait_any(jobs)));     // 0 or 1 - whichever finished first
free(jobs);

exists task[] live = [];
live.push(horseback square(4));         // already started, so no send_off
println(to_string(wait(live[0])));      // 16
free(live);
```

`push`, `insert` and array literals (`task[] jobs = [first];`) all box for you, and the element type keeps the job's result type — so `wait(jobs[i])`, `pop()` and `remove(i)` all return the value directly. A `task[]` stores the uniform handle, so an element taken back out with `pop()` or `remove(i)` is still a task: `send_off(jobs.pop())`, `wait(jobs[i])`, `wait_any(jobs)` and a `task[]` field all work, including when the job returns nothing. One rule still bites: `horseback` **starts** the job, so `send_off` on it afterwards aborts with "task was already sent off". Use `task f(x)` for anything you intend to send later.

**Building a task without starting it (4.1.0).** A plain call on the right of `exists task` builds the job and stops there. `horseback` is the verb — it means *send it now* — so dropping it means the job exists and has not begun:

```java
overt square(int n) : int { return n * n; }
overt noisy() : void { println("ran"); }

exists task a = square(7);        // built, not running
exists task b = square(9);        // built, not running
exists task c = noisy();          // built, not running

println(to_string(a.is_done()));  // false - nothing has started
send_off(a);                      // now a is queued
println(to_string(wait(a)));      // 49
println(to_string(wait(b)));      // 81 - wait starts an unsent task
println(to_string(c.is_done()));  // false - c never runs, and never prints
```

The same handle is an expression, `task f(x)`, so an array can hold jobs that are all still waiting to go. Three rules keep laziness from being a trap:

* `wait(t)` on a task that was never sent off **starts it first**. Asking for the result implies wanting it run, so lazy is only ever a decision about *when* to spend the cores, never a way to lose work.
* `send_off(t)` twice **aborts**. A second send is a scheduling bug, not a silent no-op.
* A task that is dropped without ever running is freed **without running**. `free(jobs)` on an array of unsent tasks discards them; it does not quietly launch them.

`send_off` and `is_done` are methods too (`t.send_off()`, `t.is_done()`), and the free-function forms work on array elements: `send_off(jobs[0])`.

**Fan-in with `wait_any` (4.1.0).** `wait(t)` is a fence: it blocks on that one task, so waiting in order means a slow job at the front holds up results already finished behind it. `wait_any` returns whichever job came back first:

```java
overt crunch(int i) : int { return i * i; }

exists task[] jobs = [];
forall i in range(0, 8) {
        jobs.push(task crunch(i));            // built, not started
}
forall t in jobs { send_off(t); }             // start them all

exists int done = 0;
while (done < jobs.len) {
        exists int i = wait_any(jobs);        // index of a finished job
        if (i < 0) { break; }                 // -1: everything collected
        println(to_string(wait(jobs[i])));    // collect that one
        done = done + 1;
}

free(jobs);
```

`wait_any` over a `task[]` returns an index into the array, or `-1` once every handle has been waited on — that `-1` is how the loop knows to stop. With separate handles, `wait_any(a, b)` returns `0` or `1`. It never launches anything: a task that was never sent off makes it abort rather than wait forever, because a hang is the worst possible way to find that typo. It also does not cancel the losers — the tasks you did not collect keep running and still need a `wait` or a `free`.

`remove(i)` on any array hands back the element it took out and shifts the rest down, so a fan-out queue can be drained in any order:

```java
overt crunch(int i) : int { return i * i; }

exists task[] pending = [];
forall i in range(0, 3) { pending.push(task crunch(i)); }
forall t in pending { send_off(t); }

exists task t = pending.remove(0);
println(to_string(wait(t)));      // 0
free(t);
free(pending);                    // waits for and discards the other two
```

**`horseback` as a function (4.2.0).** The keyword form sends and forgets. The call form is the same verb spelled the way the other task builtins are spelled, so it can stand where a value stands:

```java
overt work(int n) : int { return n * n; }

exists task h = horseback(work, 9);   // starts now, handle held
println("held");                      // this runs while work() does
println(to_string(wait(h)));          // 81

exists task lazy = task work(4);      // built, not started
horseback(lazy);                      // start it, later
println(to_string(wait(lazy)));       // 16
```

`horseback(proc, args)` builds the job, starts it, and hands back the handle, so the work begins now and the result is collected later. `horseback(t)` takes a handle instead and starts a task you built earlier — the same thing as `send_off(t)`, spelled the long way, for code where "horseback" reads better than "send_off". Used as a statement, `horseback(work, 9);` is fire-and-forget, exactly like the keyword form. The procedure is *named*, not called: `horseback(work, 9)`, never `horseback(work(9))`.

## One project, many executables — `fz build`

`use` splices source into a single translation unit with one `main()`, so a
project that ships several programs (a server, a CLI, a tool) can't be one
compile. `fz build` reads a `flowerzzz.toml` and compiles each `[target]`
**independently**: its own `use` tree, its own type-check, its own binary.
Nothing is linked between targets, and no two binaries share memory at run
time — they are separate programs built by one command.

```toml
[project]
name    = "greeter"
out     = "bin"                 # binaries land in ./bin/<target>
include = ["lib", "src"]        # extra `use` roots, searched in order

[target.hello]
entry = "src/hello.fz"

[target.counter]
entry = "src/counter.fz"

[target.server]
entry = "src/server.fz"
flags = ["--release", "--opt", "3"]   # per-target compiler flags
```

```bash
fz build                 # build every target into ./bin
fz build server          # just one
fz build --clean         # wipe ./bin first
fz build --list          # show targets and entries
fz build -- --net        # forward flags to every target
```

- `include` removes the `use "../lib/x.fz"` path juggling: a plain
  `use "shared.fz"` searches each include dir in order before the defaults.
- `flags` takes any normal `fz` flag (`--release`, `--opt N`, `--net`, `--gfx`,
  `--threads N`, ...). Flags after `--` on the command line are appended to
  every target.
- Each target must have its own `entry`: two targets pointing at the same file
  are rejected, because each binary needs exactly one `main()`.
- A target that fails to compile does not stop the others; the build still
  exits non-zero so CI catches it.

## The GPU: `blacksmith`

`horseback` puts a procedure on a thread pool. `blacksmith` puts the same
procedure on the graphics card. You write it once, as an ordinary procedure,
and `forge` runs it over a block of device memory — one call per element, all
at the same time.

A **`metal`** is a block of memory living on the GPU. It is an owned value, so
it obeys the same rules as an array: you `free` it, the leak report counts it,
and `metal[]` works exactly like `task[]`.

```java
overt square(int x) : int { return x * x; }

exists int[] xs = [1, 2, 3, 4, 5];

exists metal m  = metal_of(xs);          // upload  -> 5 elements on the card
exists metal r  = forge(square, m);      // run square over every element
exists int[] out = thaw(r);              // download

println(out[4]);                          // 25
println(to_string(metal_len(r)));         // 5
```

| call | |
|---|---|
| `metal_of(a)` | upload an `int[]`, `int64[]` or `float[]`; the element kind is remembered |
| `forge(proc, m, ...)` | run `proc` once per element, return a **new** metal of the result |
| `thaw(m)` | download as whatever array the destination declares |
| `thaw_int(m)`, `thaw_i64(m)`, `thaw_float(m)` | download when there is no declaration to read |
| `metal_len(m)` | element count |
| `metal_device()` | the card's name, or why there isn't one |

`forge` takes the element type from the procedure, so it never has to be
stated: `proc half(float x) -> float` means a float kernel. A kernel procedure
takes at least one metal parameter and returns the same type it works in
(`int`, `int64` or `float`) — the GPU has no way to hand a value back in a
different shape. After the metals it may take **numbers**, and it may end with
an **index**; both are described below.

Two metals in, one out, works the same way:

```java
overt pair(int a, int b) : int { return a * 100 + b; }

exists metal mx = metal_of(x);
exists metal my = metal_of(y);
exists metal r  = forge(pair, mx, my);   // element-wise: r[i] = pair(x[i], y[i])
```

All the metals given to one `forge` must be the same length and the same
element kind, checked when the launch happens.

### Scalar arguments and the element index

A number after the metals is a **scalar**: it is passed to the kernel as a
kernel argument, the same value for every element, and it is not copied to the
card per element. `forge(scale, m, 10)` runs `scale(x, 10)` over the metal, and
`forge(mix, m, 10)` leaves the last parameter for the index.

If the procedure has one more parameter than `forge` was given arguments, the
leftover one is the **element index** `i` — the position the kernel is running
at. It has to be `int`, and it has to be last:

```java
overt addidx(int x, int i) : int { return x + i; }   // forge(addidx, m) -> 1 3 5

overt mix(int x, int k, int i) : int { return x * k + i; }
exists metal r = forge(mix, m, 10);                  // 10, 21, 32
```

The index is what makes a kernel able to look at its neighbours instead of
just its own element. `clamp_idx(i, n)` holds an index inside `0 .. n-1` — a
stencil that would read off the edge repeats the edge texel —
and `wrap_idx(i, n)` folds it round the other way, for a toroidal grid:

```java
overt edge(int x, int i) : int { return clamp_idx(i - 1, 3); }   // 0 0 1
overt torus(int x, int i) : int { return wrap_idx(i + 1, 3); }   // 1 2 0
```

Both are plain host builtins too, so the same expression works in a loop.

**Metals in arrays (4.0.0).** A `forge` expression is a value, so results
stack up in a `metal[]` and download in a loop:

```java
exists metal[] anvil = [];
anvil.push(forge(square, m));
anvil.push(forge(cube, m));

forall i in range(0, anvil.len) {
        exists int[] got = thaw(anvil[i]);
        forall v in got { print(to_string(v) + " "); }
        println("");
        free(got);
}
free(anvil);        // frees each metal in the array
```

### What a kernel may do

The procedure is compiled twice: once for the host, and once as OpenCL C for
the device. That second copy is only arithmetic — `+ - * / %`, comparisons,
`while`, `if`, calls to other procedures you wrote, and the float helpers
`sqrt`, `pow`, `abs`, `min`, `max`, `clamp`. Reaching for a string, a map, a
skeleton or `print` is a **compile error**, not a runtime surprise:

```
error[FZ0003]: 'chatty' uses a string, and the GPU has no strings -
               a kernel is arithmetic on int, int64 and float
```

Division and modulo by zero return `0` on the device. A kernel cannot panic
mid-flight — there is no `fz:` line to print — so a zero divisor is treated as
a bad input and yields zero rather than taking the card down.

### Two things worth knowing

**`int64` divides on the host, not the card.** Addition, multiplication and
comparison of `int64` in a kernel work. Division and `%` do not: Intel's shader
compiler miscompiles 64-bit divide — silently returning `0`, or taking the whole
driver down with an internal error — so `fz` refuses it at compile time instead
of handing you a wrong number. Use `int`, which is 32-bit and perfectly happy on
the GPU, or divide on the host and forge the result.

**Float is single precision on the device.** fz's `float` is a C `double` on
the host; the Arc and most consumer cards have no fp64 at all. A float metal is
32-bit, so a kernel computes in single precision and the values are widened
back on the way out. Everything else about `float` is unchanged.

**No libOpenCL at link time.** `fz` `dlopen`s the ICD loader the first time a
program actually forges something. A machine with no driver still compiles and
runs every program that never says `forge`; only the one that asks gets
`fz: no OpenCL platform - is a driver installed?`. On Arch that is
`ocl-icd` plus `intel-compute-runtime` for an Arc.

### The same procedure, three engines

`examples/threeways.fz` writes one procedure — `crunch(x)`, a 2,000-iteration
integer loop — and runs it three ways over the same 2,000,000 inputs: a plain
`while` loop, sixteen `horseback` jobs, and one `forge` kernel. It times each
with `date +%s%N` and prints the ratios, so the numbers are reproducible rather
than remembered:

```
fz --run examples/threeways.fz          # 2,000,000 elements
fz --run examples/threeways.fz 200000   # smaller: the GPU's fixed cost shows
```

Measured on an Arc A750, all three producing the identical checksum
(`-161699020`):

| | |
|---|---|
| one core | 9.18 s |
| `horseback`, 20 workers | 0.78 s |
| `forge`, one kernel | 0.035 s |

| comparison | |
|---|---|
| threads vs one core | 11.7x |
| gpu vs one core | 258.7x |
| gpu vs threads | 21.9x |

The `forge` figure is the whole round trip: `metal_of` upload, kernel compile,
execution, and `thaw` download. On a workload this small the fixed cost is a
real share of it — run the 200,000-element version and the ratio against one
core falls to about 107x, because the launch overhead does not shrink with the
data. Above roughly a million elements it stops mattering. Below about ten
thousand, `horseback` is the better tool.

The clock itself costs something: `now_ns()` shells out to `date`, so each stamp
carries about 1.6 ms of overhead. That is invisible next to nine seconds on one
core and worth remembering next to a 35 ms GPU run.

## 3D in one object: `fz3d2`

`fz3d2` is the short way to do 3D in flowerzzz. One `World` owns the window,
the renderer, the camera, the clock and the geometry — boxes, meshes, props,
and one collider entry per box and prop that you are free to test against. You
build a scene by calling verbs, then run one loop:

```java
use "fz3d2.fz";   // found in the installed lib dir, no path needed

overt main() : void {
    exists World w = new World(960, 600, "world");
    w.enable_look();                                      // the mouse turns the camera
    w.set_sky(28, 34, 52);

    w.add_floor(40.0, 70, 74, 86);                        // a floor, top at y=0
    w.add_box(0.0, 0.5, 2.0, 1.0, 1.0, 1.0, 200, 90, 90); // a crate
    w.add_wall(0.0, 10.0, 20.0, 3.0, 120, 130, 150);

    while (w.tick()) { w.show(); }                        // that is the whole loop

    w.close();
    free(w);
}
```

```
fz world.fz --gfx --run
```

That is a 3D room: a floor, four walls, a few crates, a lit sky and a camera you
can look around with. **Drag with the mouse** to turn the view, **escape** quits.
No matrix was multiplied and no keycode was typed. `examples/world.fz` is this
program with a moving box.

There is **no player body, no gravity and no built-in walk** in `fz3d2` — those
were removed. `World` keeps a collider (`Entity3D`) in step with every box and
prop for you, in `w.solids` / `w.prop_solids`, but nothing in the library moves
a body or resolves a hit. Driving the camera, and deciding what you bump into,
is the caller's job; `fz3d.fz` has `push_out_of()` and `move_and_slide()` for
the collision half of it.

`use "fz3d2.fz"` pulls in `gfx.fz` and `fz3d.fz` itself, so it is the only line
you need — the "there is no skeleton called 'Canvas'" error is what happens when
you `use "fz3d.fz"` alone, because `fz3d.fz` deliberately does not depend on
`gfx.fz`.

### The loop is `while (w.tick()) { w.show(); }`

`tick()` starts the frame and returns a real `bool` — `false` when the window
closed, escape was pressed, or the canvas never opened. In order it does: measure
`dt`, sync the colliders, apply mouse-look if it is on, clear the screen.
Then you draw anything extra, then `show()` draws every box you added, presents,
and sleeps `frame_ms` (nothing, by default — vsync does the pacing).

| field | default | what it does |
|---|---|---|
| `w.dt` | measured | seconds since the last tick, clamped to 0.1 |
| `w.elapsed` | measured | seconds since the World was built |
| `w.frames` | counted | frames since the World was built |
| `w.frame_ms` | `0` | extra sleep per frame; vsync already paces you, so `33` for a hard 30 fps |
| `w.mouse_look` | `false` | true = the mouse turns the camera — see `enable_look()` |
| `w.mouse_locked` | `false` | true = the pointer is captured |
| `w.mouse_sens_x`, `w.mouse_sens_y` | `0.0025` | radians per pixel; negative inverts |
| `w.pitch_limit` | `1.5` | how far up or down the camera may look, radians |
| `w.roll_limit` | `0.6` | roll is clamped to +-this, radians |
| `w.shadows`, `w.ao` | `true` | shadow map and ambient occlusion passes |
| `w.post_on` | `false` | full-frame grade; `post_vig`, `post_contrast`, `post_sat`, `post_bloom` tune it |
| `w.use_gpu` | on if a GPU exists | render on the OpenCL tile rasteriser — see [The GPU path](#the-gpu-path) |
| `w.cull` | `true` | skip objects wholly outside the view frustum; never skips a shadow caster |

There are no movement fields any more — no `speed`, `gravity`, `fly`,
`eye_height`, `on_ground`, `vy` or `auto_physics`. The camera is the only thing
`fz3d2` moves for you, and only when mouse-look is on.

### Building the world

Every `add_*` returns the index of the thing in `w.boxes`, so you can reach back
in and change it. **A box is drawn by `show()` and gets a collider entry of the
same index in `w.solids`.** Nothing tests it for you — it is there for your own
collision code, and `solid = false` parks that entry far below the world so a
test against it never hits.

| call | notes |
|---|---|
| `w.add_box(x, y, z, w, h, d, r, g, b)` | centred at `(x, y, z)`, **full** size |
| `w.add_floor(size, r, g, b)` | a slab `size` x `size` whose top surface is at `y = 0` |
| `w.add_wall(x, z, w, h, r, g, b)` | stands on `y = 0`, `w` wide and `h` tall |

```java
exists int crate = w.add_box(0.0, 0.5, 2.0, 1.0, 1.0, 1.0, 200, 90, 90);
w.boxes[crate].y = 3.0;             // move it; the collider follows on the next tick
w.boxes[crate].visible = false;     // hide it (still solid)
w.boxes[crate].solid = false;       // no collider (still drawn)
w.boxes[crate].r = 255;             // recolour it; the mesh cache rebuilds
```

Size is the **full** size. A `1 x 1 x 1` box is the same as `make_cube()`,
because the cube mesh runs `-1..1` and the draw scale is half the size. There is
no half-extent to remember anywhere in the API.

Boxes are plain numbers, and `tick()` copies them onto a parallel collider array
every frame, so the picture and the colliders cannot drift apart. That also means
`w.boxes[id].solid = false` parks the collider at `y = -100000` rather than
removing it — indices never shift, so an id you saved stays good forever.

### Meshes: everything that is not a box

A `Box` is a box. A **`Prop`** is any mesh — an `.obj` or an `.stl` — placed in
the world. Same deal as a box: plain numbers you write, and `tick()` copies them
onto a collider for you.

```java
exists int crate = w.add_mesh("assets/crate.obj", 190, 140, 90);  // load once
exists int id    = w.add_prop(crate, 0.0, 0.5, 3.0, 1.0);         // place it
w.props[id].ry   = 0.8;        // spin it; drawn next frame
w.props[id].y    = 2.0;        // move it; the collider follows
```

| call | notes |
|---|---|
| `w.add_mesh(path, r, g, b)` | load `.obj` or `.stl`, tint it, return a mesh id (`-1` if unreadable) |
| `w.add_mesh_fit(path, size, r, g, b)` | the same, recentred and scaled so its longest side is `size` |
| `w.add_prop(mesh, x, y, z, scale)` | put a mesh in the world; returns the prop id in `w.props` |
| `w.add_model(path, x, y, z, size, r, g, b)` | load + fit + place in one call — the shortest path |
| `w.set_prop_box(id, hw, hh, hd)` | give the prop a collider, **half** extents, and make it solid |
| `w.draw_mesh(mesh, x, y, z, scale, yaw)` | one mesh **for this frame only** — not stored, not solid |
| `w.move_prop(id, dx, dy, dz)` | nudge a prop by a delta |

A mesh is **geometry, not a thing in the world**: load it once, place it as many
times as you like. Props are **not solid** until `set_prop_box()` gives them a
collider — a `Prop` with `solid = true` and its own entry in `w.prop_solids`,
the same deal as a box: a collider for your own code, nothing more. `w.props[id].solid = false` turns the collider off without hiding the model,
and `w.props[id].visible = false` hides it without turning the collider off.

`add_mesh_fit` and `add_model` normalise the file: centred on the origin, longest
side scaled to `size` world units. Use them when you do not know what units the
file was authored in — then a prop's `scale` of `1.0` is the size you asked for.
`add_mesh` leaves the geometry exactly as authored, in its own units.

```java
exists int house = w.add_model("assets/house.obj", 0.0, 0.0, 8.0, 3.0, 200, 200, 210);
w.set_prop_box(house, 1.5, 1.5, 1.5);   // now it has a collider (half extents)

while (w.tick()) {
    w.draw_mesh(crate, 0.0, 1.0, 2.0, 0.5, 0.7);   // a floating coin, per frame
    w.show();
}
```

`show()` draws every visible box first, then every visible prop. Props do not
have their own colour field — the tint is baked into the mesh when it is loaded,
so one mesh is one colour; load the file again for a different colour.

### One-liners you would otherwise keep writing

| call | notes |
|---|---|
| `w.move_box(id, dx, dy, dz)` / `w.place_box(id, x, y, z)` | move a box by a delta or straight to a point |
| `w.move_prop(id, dx, dy, dz)` | move a prop by a delta |
| `w.set_sky_hex(0x203040)` | `set_sky()` from one hex number |
| `w.elapsed` | seconds since the World was built |
| `w.sync_solids()` | copy every box and prop onto its collider now; `tick()` does it too |
| `w.teleport(x, y, z)` | put the camera at a point |

```java
if (w.cam.y < 0.5) {
    w.teleport(0.0, 5.0, 0.0);        // fell off the floor: put the camera back
}
```

There are no `*_player` helpers (`overlaps_player`, `dist_to_player`,
`slide_all`) — with no body to measure from, those went out with the player.
Write your own against `w.solids` / `w.prop_solids`; `fz3d.fz` has
`push_out_of()` for the box-vs-box part.

### Drawing

| call | notes |
|---|---|
| `w.show()` | draws every visible box, presents, sleeps — the end of the frame |
| `w.draw_box(x, y, z, w, h, d, r, g, b)` | one box **for this frame only** — not in the world, not solid |
| `w.draw_box_yaw(x, y, z, w, h, d, yaw, r, g, b)` | the same, spun by `yaw` radians about +Y |
| `w.text(s, x, y, scale, r, g, b)` | HUD text, screen pixels, over everything |
| `w.rect(x, y, w, h, r, g, b)` | filled screen rectangle, for panels and bars |
| `w.set_sky(r, g, b)` | the clear colour |
| `w.set_light(x, y, z)` | sun direction; changes every surface at once |
| `w.set_fov(deg)` | 60–75 is normal, 100 is a fisheye |

`draw_box` allocates nothing, so a moving thing costs one call per frame:

```java
exists float t = 0.0;
while (w.tick()) {
    t = t + w.dt;
    w.draw_box_yaw(0.0, 2.0, 6.0, 0.6, 0.6, 0.6, t, 255, 255, 255);  // spinning
    w.text("fps " + to_string(to_int(1.0 / w.dt)), 8, 8, 1, 255, 255, 255);
    w.show();
}
```

Colours are `0..255` ints and the cube mesh for each colour is built once and
cached, so drawing a hundred boxes of three colours makes three meshes. There is
**nothing to free** — you never receive a `Mesh`, a `Mat4` or a `Vec3` from this
library, and `free(w)` releases all of it, loaded meshes included.

### Input: names, not numbers

| call | when |
|---|---|
| `w.held("w")` | every frame the key is down — movement |
| `w.pressed("space")` | the one frame it went down — toggles |
| `w.mouse_down()` / `w.mouse_left()` / `w.mouse_right()` | while held |

Names are `"a"`..`"z"`, `"0"`..`"9"`, `"space"`, `"escape"`, `"enter"`, `"tab"`,
`"backspace"`, `"shift"`, `"ctrl"`, `"up"`, `"down"`, `"left"`, `"right"`. A name
it does not know answers `false` instead of crashing, and `key_code("w")` gives
you the SDL number (`119`) if you want to hand it to the raw builtins.

### The camera

`w.cam` is a normal `Camera3D` and its `x`, `y`, `z`, `yaw`, `pitch` are yours to
write. There is nothing underneath it — no body, no feet — so wherever you put
the camera is where you are looking from.

```java
w.teleport(0.0, 5.0, -5.0);      // camera position
w.look_at(0.0, 1.0, 0.0);        // point it at a spot; pitch clamped for you
w.place_cam(0.0, 10.0, -16.0, 0.0, 0.45, 0.0);   // x, y, z, yaw, pitch, roll
w.cam.yaw = w.cam.yaw + 0.5;     // spin
w.clamp_pitch();                 // keep pitch inside +-pitch_limit (default 1.5 rad)
w.set_roll(0.1);                 // roll, clamped to +-roll_limit
w.set_fov(70.0);                 // 1..179; 60-75 normal, 100 fisheye
```

**Positive pitch looks down.** `forward.y` is `-sin(pitch)`, so looking up
*subtracts* from pitch — this is the one sign you will get wrong if you drive
`w.cam.pitch` yourself.

### Nothing is wired up until you ask

A fresh `World` moves nothing. The camera sits where it was built, the keys do
nothing, and mouse-look is off — `w.mouse_look` is `false` by default. There is
no WASD walk, no jump, no gravity and no player rig to switch on.

The one thing you can switch on is looking:

```java
w.enable_look();          // mouse-look on, and the pointer captured
w.capture_mouse(true);    // just capture the pointer (or false to release)
w.mouse_is_captured();    // read it back
```

With `mouse_look` on, `tick()` turns the camera from raw mouse travel
(`mouse_sens_x` / `mouse_sens_y` radians per pixel, `pitch_limit` and
`roll_limit` clamping it). While the pointer is captured the cursor is frozen, so
the obvious way to drive a game is `tab`-style toggling:

```java
if (w.pressed("tab")) { w.capture_mouse(!w.mouse_locked); }
```

Movement is yours to write. Read `w.held("w")`, multiply by `w.dt`, add to
`w.cam.x` / `w.cam.z`:

```java
exists float d = 0.0;
if (w.held("w")) { d = d + 6.0; }
if (w.held("s")) { d = d - 6.0; }
w.cam.x = w.cam.x + sin(w.cam.yaw) * d * w.dt;
w.cam.z = w.cam.z + cos(w.cam.yaw) * d * w.dt;
```

### Shadows

Two independent switches, both off:

```java
w.shadows = true;   // geometry blocks the key light: a box darkens the floor
w.ao = true;        // occlusion shadows: ambient darkens where surfaces crowd
```

The knobs are on the renderer:

| field | default | what |
| --- | --- | --- |
| `w.ren.shadow_res` | 512 | shadow map edge in texels |
| `w.ren.shadow_soft` | 1 | 0 = 1 texel (hard), 1 = 2x2 bilinear (4 taps), 2 = 3x3 box (9 taps), 3 = 5x5 box (25 taps). Same meaning on the CPU and GPU paths |
| `w.ren.shadow_bias` | 0.012 | depth slack, world units |
| `w.ren.shadow_offset` | 0.0 | push the caster out along its normal, in texels |
| `w.ren.shadow_strength` | 0.7 | how dark a full shadow gets |
| `w.ren.ao_strength` | 0.55 | how dark occlusion gets |
| `w.ren.ao_radius` | 1.2 | how close geometry must be to occlude |
| `w.ren.ao_bias` | 0.25 | slack so a sloped floor does not shadow itself |
| `w.ren.ao_taps` | 1 | occlusion kernel radius in texels |

The light-space projection of a triangle is linear in world space, so it is
interpolated across the face the same way a texture coordinate is — the
per-pixel shadow lookup is three multiply-adds, not a matrix rebuild. The bias
is per-triangle (`shadow_bias` plus the slope of the face against the light,
floored at one texel of depth) — that slope term is what keeps a lit face from
shadowing itself, so `shadow_offset` is `0` by default. It is still there if a
face keeps self-shadowing: each sample point is then pushed out along its own
normal by `shadow_offset` texels.

`shadow_soft` picks the filter. On the CPU path a soft mode evaluates the map on
a half-resolution grid and interpolates; with `shadow_soft = 0` the grid is
skipped and the map is read per pixel in the same pass as the shading, so a hard
shadow edge is one pixel wide instead of a 2x2 block. On the GPU path the kernel
does the same four modes inline: 0 is a single depth compare, 1 is a 2x2
bilinear, 2 and 3 are 3x3 and 5x5 box averages.

**If a shadow edge looks zigzagged, you are on a box filter.** A 3x3 box over a
hard edge gives a checkerboard lattice, not softness. `shadow_soft = 1` (bilinear)
is a straight, anti-aliased edge for 4 taps; `0` is the cheapest and sharpest, one
texel. `fz3d2`'s `World` defaults to `0`; a bare `Renderer` defaults to `1`.

The map is rebuilt in `show()` from every visible box and prop, centred on the
scene's bounding box, so a mesh added mid-run is shadowed on the next frame with
nothing to call. **Culling never removes a caster**: the GPU path pushes every
visible `shadow_cast` box and prop into its own unculled soup (`gpu_soup_shadow(1)`)
and fits the light matrix and shadow pass to that, so a shadow survives its caster
leaving the screen. `w.cull` only thins the camera pass. Building it by hand is the low-level API: `shadow_begin(cx, cy,
cz, radius)`, `shadow_add(mesh, model)`, `shadow_end()`, then `shadow_at(wx, wy,
wz)` and `ao_at(wx, wy, wz)` return 1.0 = lit, 0.0 = dark for any world point.

### The GPU path

`use_gpu` is **on by default** when a GPU is present (`gpu_available() == 1`).
The frame is then rendered by the OpenCL tile rasteriser instead of the CPU
rasteriser: `flush3d()` pushes every visible box and prop into a triangle soup
(`gpu_soup_box`, `gpu_soup_mesh`), renders it into a `metal`, and reads the
picture back into `ren.fb` — so particles, `post_fx`, `probe_rgb` and your 2D
layer all still work. No GPU, or `w.use_gpu = false`, falls back to the CPU
rasteriser with nothing else to change.

| field | default | what |
|---|---|---|
| `w.use_gpu` | `gpu_available() == 1` | render on the tile rasteriser |
| `w.gpu_fast` | `false` | true = blit the metal straight, skip the readback |
| `w.cpu_shadow` | `!use_gpu` | keep the CPU shadow map. Only needed if you call `shadow_at()` / `ao_at()`; the GPU path builds its own map, so leaving it on costs a second full pass per frame |
| `w.cull` | `true` | skip anything wholly outside the view frustum *before* it is tessellated |
| `w.cull_dist` | `0.0` | `> 0` also drops anything further than this many units |
| `w.cull_skipped` | counted | how many objects were dropped last frame |

**Culling never removes a shadow caster.** The camera pass is culled; the shadow
map is not. `flush3d()` pushes every visible `shadow_cast` box and prop into a
separate unculled soup (`gpu_soup_shadow(1)` selects it), and the light matrix
and shadow pass are fitted to *that* list — so a shadow survives its caster
leaving the screen, and the map stays tight because it is fitted to casters
alone rather than to the whole floor. If you drive the GPU path by hand, do the
same: `gpu_soup_shadow(1)`, push the casters, `gpu_soup_shadow(0)`, push the
rest.

### Lighting

`Renderer.shade_rgb` does hemisphere ambient (cool sky above, warm bounce below),
a key light, a fill light from the opposite side, and Blinn-Phong specular:

| field | default | what |
| --- | --- | --- |
| `w.ren.key` | 0.72 | key light strength |
| `w.ren.fill` | 0.16 | fill light strength |
| `w.ren.spec` | 0.22 | specular strength, 0 = pure matte |
| `w.ren.spec_pow` | 20 | highlight tightness |
| `w.ren.exposure` | 1.0 | multiplies the whole shade |
| `w.ren.amb_sky_*` | 0.30 0.35 0.45 | ambient from above |
| `w.ren.amb_gnd_*` | 0.15 0.14 0.13 | ambient from below |

Or set the whole rig at once with `w.ren.light(lx, ly, lz, key, fill, spec)` and
`w.ren.set_fill(x, y, z)`.

### The one thing to know about this library

You never call `update_view()`, never build a matrix, and never `free()` anything
it hands you. If you find yourself reaching for `mat4_mul`, `render_mesh` or a
SDL keycode, you are writing the layer below on purpose — that is what
`lib/fz3d.fz` is for, and the next section documents it.

Two worked examples of the *no solver* rule (7.5.0): `examples/balls_demo.fz`
puts 20 `Entity3D` boxes in an array and separates them with `push_out_of` —
called twice per pair, once per ball, because it moves only its first argument —
and `examples/collision_demo.fz` is a hand-rolled first-person body with
gravity, a jump and per-axis sliding against both `w.solids` and `w.prop_solids`.

---

## Games and 3D, lower level: `--gfx`, the canvas, and `fz3d`

Everything below is the machinery `fz3d2` is built on: the raw builtins, the
`Canvas` skeleton, the `fz3d` engine, textures, particles and post-processing.

- **the builtins** (`gfx_*`, enabled with `--gfx`, SDL2 underneath): pixels,
  lines, rects, keys, mouse, a clock. This is the machine level.
- **`lib/gfx.fz`** — a `Canvas` skeleton over those builtins, with `rect`,
  `circle`, `text`, `frame`, and bool-returning `quit()` / `key_down()`.
- **`lib/fz3d.fz`** — a whole 3D engine in one file: vectors, matrices, a
  software rasterizer with a z-buffer and near-plane clipping, a camera, an
  entity layer with AABB collision, a 5x7 bitmap HUD, and `.obj`/`.stl` model
  loading.
- **`lib/fzui.fz`** — an immediate-mode 2D interface drawn on top of the 3D:
  panels, headers, buttons, toggles, sliders, swatches, tooltips. Call it
  between `w.flush3d()` and `w.present()`, or the blit paints over it.
  `examples/editor.fz` (`fz gfxview`) is the worked example. Call
  `ui_shutdown()` once at exit to free the tooltip string the library owns
  (7.5.0).

Everything below was compiled against v7.5.0.

### The smallest window that works

```java
use "lib/gfx.fz";

overt main() : void {
    exists Canvas c = new Canvas(480, 360, "demo");
    while (!c.quit()) {                  // quit() returns a real bool
        c.clear(16, 18, 26);
        c.rect(10, 10, 40, 20, 60, 90, 140);
        c.text("hi", 12, 12, 2, 255, 255, 255);
        if (c.key_down(27)) { break; }   // 27 = Esc
        c.present();
        c.delay(16);
    }
    c.end();
}
```

```
fz demo.fz --gfx --run        # --gfx is required: it links SDL2
fz demo.fz --gfx --opt 3 --native --run     # real-time speed
```

`--gfx` is the switch that links SDL2 and exposes the builtins. A program that
calls `gfx_*` without it is refused at compile time with a list of the exact
builtins you used and the flag you forgot.

The canvas has a fixed **logical size** — the one you passed to `gfx_begin` /
`new Canvas`. Fullscreen and resizing scale the frame; they never change the
coordinate space, and the mouse stays in canvas coordinates. So `(0,0)` is
always the top-left corner of your canvas, whatever the monitor is doing.

### The raw builtins

`gfx_begin(w, h, title)`, `gfx_end()`, `gfx_present()`, `gfx_delay(ms)`,
`gfx_now()` (ms since start), `gfx_width()`, `gfx_height()`,
`gfx_fullscreen(0|1)`, `gfx_is_fullscreen()`.

Drawing (all `int` pixels, colour 0..255):

| builtin | args | notes |
|---|---|---|
| `gfx_clear(r, g, b, a)` | 4 | fill the whole frame |
| `gfx_pixel(x, y, r, g, b, a)` | 6 | |
| `gfx_blit(px, w, h)` | 3 | an `int[]` of `0xFFRRGGBB` straight to the screen, one call |
| `gfx_rect(x, y, w, h, r, g, b, a)` | **8** | alpha is NOT optional |
| `gfx_line(x1, y1, x2, y2, r, g, b, a)` | **8** | alpha is NOT optional |

Input:

| builtin | returns | meaning |
|---|---|---|
| `gfx_quit()` | int `0`/`1` | `1` = window closed or Esc was pressed |
| `gfx_key()` | int | the key event *this* frame: `-1` = quit, `0` = none, else an SDL keycode |
| `gfx_key_down(code)` | int `0`/`1` | `1` while the key is held |
| `gfx_mouse_btn()` | int bitmask | `1` left, `2` middle, `4` right |
| `gfx_mouse_dx()` / `gfx_mouse_dy()` | int | mouse motion this frame, canvas pixels (negative = left / up) |
| `gfx_mouse_capture(on)` | — | `1` = relative mode: pointer locked to the window, deltas only; `0` = cursor back |
| `gfx_mouse_x()` / `gfx_mouse_y()` | int | cursor in canvas coordinates |

### `gfx_quit()` is `int`. There is no `gfx_should_quit`.

This is the single most-hit bug in the whole library, so it goes first.

| you write | what happens |
|---|---|
| `while (gfx_quit() == 0) { ... }` | **right.** `0` = keep going, `1` = the user wants out |
| `while (gfx_quit()) { ... }` | compiles, and the body never runs, because it starts at `0` |
| `while (!gfx_quit()) { ... }` | `FZ0003: if needs a bool, got int` |
| `while (gfx_should_quit()) { ... }` | `FZ0002: there is no procedure called 'gfx_should_quit'` |

`fz_gfx_should_quit()` is the C function inside the runtime, and the name
leaks upward in everyone's memory. In fz the builtin is `gfx_quit`, and the
`Canvas` method is `quit()`, which returns a real `bool`:

```java
while (!c.quit()) { ... }         // Canvas — a bool
while (gfx_quit() == 0) { ... }   // raw builtin — an int, compare it
```

### There is no truthiness. A number is not a condition.

flowerzzz does not coerce anything into anything. Not int to bool, not bool to
int, not float to int.

```java
if (gfx_key_down(27))                    // FZ0003: if needs a bool, got int
if (gfx_key_down(27) != 0)               // right
if (c.key_down(27))                      // right — Canvas method, already bool

exists bool b = gfx_key_down(27);        // FZ0004: 'b' exists as bool, you gave it int
exists bool b = gfx_key_down(27) != 0;   // right

exists int n = to_int(some_bool);        // FZ0003: to_int is for float, not bool
exists int n = some_bool ? 1 : 0;        // right — the ternary does the conversion
```

Every `gfx_*` predicate returns an `int` 0 or 1. If the compiler says "got
int, needs bool", the fix is `!= 0` or the `Canvas` method — never a cast.

### Argument counts are exact. No defaults, no optional arguments.

| call | args | signature |
|---|---|---|
| `gfx_rect` | **8** | x, y, w, h, r, g, b, a |
| `gfx_line` | **8** | x1, y1, x2, y2, r, g, b, a |
| `gfx_pixel` | **6** | x, y, r, g, b, a |
| `gfx_blit` | **3** | int[] pixels, w, h |
| `gfx_clear` | **4** | r, g, b, a |
| `Canvas.rect` | **7** | x, y, w, h, r, g, b (fills a=255) |
| `Canvas.text` | **7** | **string first**: text, x, y, scale, r, g, b |
| `Canvas.circle` | **7** | cx, cy, radius, r, g, b |
| `Canvas.frame` | **7** | x, y, w, h, r, g, b (outline) |

`gfx_rect` is the 8-arg one everybody feeds 7 numbers to. There is no
alpha-is-optional: pass `255`, or use `Canvas.rect`. And note `Canvas.text`
puts the string *first* — `c.text("hi", 12, 12, 2, 255, 255, 255)`.

The compiler counts for you, so read its number and not the one in your head:

```
FZ0003: 'gfx_rect' takes 8 argument(s), you gave 7
  = help: `gfx_rect(int, int, int, int, int, int, int, int)`
FZ0003: parameter 's' of 'text' is string, not int
```

### Input: held and pressed are different functions, and there are two code systems

| function | when it fires | use it for |
|---|---|---|
| `gfx_key()` | once, on the press — and it **consumes** it | menus, toggles, one-shots |
| `gfx_key_pressed(code)` | once, on the press — **does not consume** (7.5.0) | several keys in one frame |
| `gfx_key_down(code)` | every frame it is down | walking, looking, anything continuous |
| `c.key_down(code)` | same, as a bool | |
| `gfx_mouse_btn()` | bitmask, while held | dragging |

Using `key_down` for a toggle flips it every frame you hold the key; using
`key()` for movement moves one step per press. That is the whole bug.

**`gfx_key_pressed(code)` (7.5.0) tests without draining.** Every keydown of
the frame is collected into a small queue once per frame, so `gfx_key()` no
longer swallows the rest of the frame's keys: `tick()` checking escape can no
longer kill `pressed()` for everything after it. `gfx_key_pressed(code)` is a
1/0 test against that queue and consumes nothing, so a frame can ask about `w`,
`a`, `s` and `d` and get all four answers. `fz3d2`'s `pressed(name)` is a
wrapper over it, so several `pressed("...")` calls in one frame now all work.

Key codes: letters are their **lowercase ASCII** value — `119` w, `97` a,
`115` s, `100` d, `113` q, `101` e, `32` space, `27` Esc, `13` Enter. Arrows
are `1073741903`..`1073741906` (right, left, down, up). `gfx_key()` also
accepts the X11 scancode of the same physical key, so `4` (a), `26` (w), `22`
(s), `7` (d), `44` (space), `41` (Esc) work too — that is what makes a demo
survive a non-US layout. `fz3d`'s `key_either(scancode, ascii)` takes both.

### `lib/fz3d.fz` — the engine in one file

```java
use "fz3d.fz";

overt main() : void {
    gfx_begin(640, 480, "my game");
    exists Renderer ren = new Renderer(640, 480, 60.0);   // w, h, fov degrees
    exists Camera3D cam = new Camera3D(0.0, 2.0, -6.0);
    exists Model house = load_model("assets/house.obj", 200, 200, 210);  // ~/.src/3d3d/assets/
    house.fit(2.0);
    exists Entity3D e = new Entity3D(0.0, 0.0, 0.0);

    while (!should_quit()) {          // or: gfx_quit() == 0
        e.ry = e.ry + 0.01;
        ren.clear(16, 18, 26);
        house.draw(ren, e, cam);
        gfx_present();
        gfx_delay(1);
        if (key_hit(27)) { break; }
    }

    free(e); free(house); free(cam); free(ren);
    gfx_end();
}
```

Seven sections, in order:

1. **Vectors** — `Vec3`, `vec3_add`, `vec3_sub`, `vec3_dot`, `vec3_cross`, `vec3_norm`.
2. **Matrices** — `Mat4`, `mat4_mul`, `mat4_rot_x/y/z`, `mat4_translate`, `mat4_transform`.
3. **Meshes** — `Mesh` (`add_vert`, `add_tri`, `tri_count`, `bounds`, `recenter`,
   `rescale`, `tint`), the shape makers `make_cube`, `make_pyramid`,
   `make_floor_grid(tiles, tile_size)`, `make_torus_knot(steps, sides, r_major, r_minor)`.
4. **Rendering** — `Renderer(w, h, fov)`, `clear(r, g, b)`, `draw_mesh`, z-buffer,
   near-plane clipping, an optional OpenCL vertex path (`GpuMesh`).
5. **Camera & entities** — `Camera3D(x, y, z)` with `pitch`/`yaw`,
   `camera_forward_vec`, `Entity3D(x, y, z)` with `sx/sy/sz` scale and
   `half_w/half_h/half_d` AABB, `overlaps`, `push_out_of(mover, solid)`,
   `move_and_slide(mover, vx, vy, vz, solids)`, `ray_hits_entity(origin, dir, target, max_dist)`.
6. **Models** — `Model`, `load_model(path, r, g, b)`, `load_obj`, `load_stl`,
   `fit(size)`, `draw(ren, entity, cam)`.
7. **Input helpers** — `should_quit()`, `key_held(code)`, `key_hit(code)`,
   `key_either(scancode, ascii)`, `mouse_held()`, `mouse_left()`,
   `mouse_middle()`, `mouse_right()`, `draw_rect(x, y, w, h, r, g, b)`.
   Bool-returning wrappers over the raw `gfx_*` calls, so the obvious names
   exist and the obvious types are right.

The HUD is a 5x7 bitmap font: `draw_text(x, y, text, scale, r, g, b)` (7 args,
no alpha), `draw_hud_panel(x, y, w, h)`, `draw_crosshair(screen_w, screen_h, r, g, b)`,
`glyph_5x7(ch)`.

`fz3d.fz` is also in `~/.src/3d3d/` next to three runnable demos
(`game_demo.fz`, `model_demo.fz`, `demo3d.fz`) and a README that goes much
deeper — including "THE FIVE THINGS YOU WILL GET WRONG", which is the same
list as above with the full error text for each.

### Textures in `fz3d`: `Texture`, `box_uv`, `render_mesh_tex`

A `Texture` is a flat `int[]` of packed `0xRRGGBB` texels plus a wrap mode
(`0` repeat, `1` clamp). Nothing about building, sampling or saving one touches
`gfx`, so textures can be generated and tested with no window open — only the
textured rasterizer needs `--gfx`.

```java
use "fz3d.fz";

exists Texture brick = tex_bricks(64, 64, 8, 170, 82, 58, 58, 54, 50, 2);
exists Mesh cube = make_cube();
cube.box_uv(0.5);                          // box-projected UVs, 0.5 repeats per unit

exists Renderer ren = new Renderer(640, 480, 60.0);
exists Camera3D cam = new Camera3D(0.0, 3.0, -6.0);
cam.look_at(0.0, 0.0, 0.0);
ren.clear(8, 10, 18);
ren.render_mesh_tex(cube, mat4_mul(cam.view(), mat4_translate(0.0, 1.0, 0.0)), brick);
gfx_present();
```

UVs live on the mesh as `tri_uvs`, six floats per triangle (one `(u, v)` pair
per corner, in the same corner order as the three indices). **Per triangle, not
per vertex** — a cube shares its vertices between faces, so per-vertex UVs would
smear one face across the next. `mesh.has_uvs()` tells you whether a mesh can be
textured; `mesh.clear_uvs()` drops the set; `mesh.add_tri_uv(i0, i1, i2, u0, v0,
u1, v1, u2, v2, r, g, b)` adds one triangle with explicit coordinates (what you
want for an `.obj` that carries `vt` pairs).

`mesh.box_uv(scale)` projects every triangle along its own dominant normal axis
in object space, which is the one-call way to texture a cube, a floor grid or an
imported `.stl`. It replaces any existing UVs.

| call | what it does |
|---|---|
| `new Texture(w, h)` | blank, `wrap = 0` (repeat) |
| `tex.set(x, y, r, g, b)` / `tex.get(x, y)` | write / read one texel; out-of-range writes are dropped |
| `tex.sample(u, v)` | bilinear-free nearest sample, `0..1`, v downward; honours `wrap` |
| `tex.fill(r, g, b)` | paint the whole thing |
| `tex.multiply(r, g, b)` | tint in place (per-channel, `0..255`) |
| `tex.invert()` | in place |
| `tex.save_ppm(path)` | binary PPM, P6 |
| `load_ppm(path)` / `is_ppm(path)` | read P6 or ASCII P3; a bad file is a 1x1 black texture |
| `tex_checker`, `tex_stripes`, `tex_bricks`, `tex_noise`, `tex_gradient`, `tex_grid` | procedural generators, all returning an owned `Texture` |

Packing helpers are `pack_rgb(r, g, b)`, `tex_red(c)`, `tex_green(c)`,
`tex_blue(c)` — so `tex_red(tex.get(x, y))` gets you the red channel back out.

The renderer side:

| call | what it does |
|---|---|
| `ren.render_mesh_tex(mesh, model_view, tex)` | the textured `render_mesh` |
| `ren.render_transformed_tex(mesh, view_verts, tex)` | textured, against pre-transformed view-space vertices |
| `ren.clip_and_draw_tri_tex(...)` | one textured triangle, near-plane clipped |
| `ren.draw_tex_2d(...)` | the screen-space rasterizer, if you already have projected vertices |

Two things worth knowing:

- **It is perspective-correct.** `1/z`, `u/z` and `v/z` are linear in screen
  space, so `u` and `v` are recovered as `(u/z) / (1/z)`. Linear UV
  interpolation across a receding floor bows visibly; this does not.
- **It rasterizes into a software framebuffer.** `draw_tex_2d` writes packed
  `0xFFRRGGBB` values into an `int[]` and the finished image goes to the screen
  in a single `gfx_blit`, so a frame costs one SDL call instead of one per
  texel. A 320x200 textured floor is about as cheap as a flat one. Textures are
  modulated by the triangle's colour and by the light, so a textured surface
  still shades like a flat one.

A mesh with no UVs falls back to the flat path instead of vanishing.
`examples/texdemo.fz` is a spinning textured cube on a textured floor.

### `lib/audiox.fz` — audio: oscillators, envelopes, WAV

A sample is just an `int[]` of signed 16-bit values (-32768..32767), mono, one
per frame. Every function here is a pure operation on those arrays, so the whole
library works headless — no sound card, no window, no threads — and any buffer
can be saved to a `.wav`, mixed, filtered, or handed to something else.

```java
use "audiox.fz";

exists int RATE = 44100;
exists int[] note = ax_osc(RATE, ax_hz(69.0), RATE, 0, 26000);   // 1s of A4, sine
ax_apply_env(note, 0.01, 0.1, 0.6, 0.25, RATE);                  // A D S R
ax_echo(note, 4000, 0.4, 3);                                      // ... returns a new buffer
ax_normalize(note, 30000);
ax_save_wav("a4.wav", note, RATE);
```

`ax_hz(midi)` is MIDI-number-to-Hz (69 → 440.0), so `ax_hz(69.0)` reads better
than a magic number.

| group | calls |
|---|---|
| oscillators | `ax_sine(rate, hz, n)`, `ax_square(...)`, `ax_saw(...)`, `ax_tri(...)`, `ax_noise(n, seed, amp)`, and the general `ax_osc(rate, hz, n, wave, amp)` where `wave` is `0` sine, `1` square, `2` sawtooth, `3` triangle |
| envelopes | `ax_apply_env(s, attack, decay, sustain, release, rate)` — linear ADSR in place, seconds; the release always fits inside the buffer |
| gain | `ax_apply_gain(s, g)`, `ax_normalize(s, peak)`, `ax_fade(s, seconds, rate)` |
| combining | `ax_mix(a, b)` (sample-wise sum, length of the longer), `ax_concat(a, b)`, `ax_overlay(a, b, at)`, `ax_chord(rate, hz[], n, wave, amp)`, `ax_melody(rate, midis[], each, gap, wave, amp)` |
| effects | `ax_lowpass(s, alpha)`, `ax_highpass(s, alpha)` — one-pole, `alpha` 0..1, in place; `ax_echo(s, delay, feedback, repeats)` — returns a new buffer |
| I/O | `ax_save_wav(path, s, rate)`, `ax_load_wav(path)`, `ax_peak(s)`, `ax_seconds(s, rate)`, `ax_clamp16(v)`, `ax_silence(n)`, `ax_wave(phase, wave)` |

WAV support is 16-bit mono PCM both ways. `ax_load_wav` walks the chunks
properly, so a file that puts something between `fmt ` and `data` still loads;
anything that is not a WAV comes back as an empty buffer rather than an error.
`ax_noise` is a seeded LCG, so the same seed always produces the same noise —
handy for tests and for reproducible textures.

### Post-processing: the `gfx_post_*` chain

The canvas is a plain SDL renderer, so post effects work on a readback of the
finished frame: capture the pixels, run effects in order on the buffer, push it
back, then keep drawing HUD on top of it.

```java
ren.clear(16, 18, 26);
house.draw(ren, e, cam);
ps.draw(ren, cam);
if (gfx_post_capture() != 0) {
    gfx_post_bloom(180, 8, 1.2);   // threshold, blur radius, intensity
    gfx_post_chroma(1.5);          // RGB fringe at the edges, in px
    gfx_post_vignette(0.6);        // darken the corners
    gfx_post_grain(14.0);          // film grain
    gfx_post_present();            // push the buffer back to the canvas
}
draw_hud_panel(0, 0, 200, 24);     // HUD is drawn after present, so it stays crisp
draw_text(8, 8, "score 0", 1, 255, 255, 255);
gfx_present();                     // canvas -> window: the frame is not visible without this
```

`gfx_post_present()` only writes the processed buffer back into the SDL canvas;
it does **not** commit anything to the window. `gfx_present()` is what actually
presents (`SDL_RenderPresent`). Both are needed, in that order, every frame —
skip the final `gfx_present()` and the window stays alive, the loop keeps
running, and nothing is ever drawn on screen.

`gfx_post_capture()` returns `int` — 1 on success, 0 if there is no live window —
and there is no truthiness, so test it with `!= 0`.

Every effect reads and writes the same buffer, so **call order is the pipeline**.
Blur-then-sharpen and sharpen-then-blur are different pictures; grain after
bloom keeps the grain sharp.

| call | args | what it does |
|---|---|---|
| `gfx_post_capture()` | — | read the canvas into the post buffer; returns `int` |
| `gfx_post_present()` | — | push the buffer back over the canvas |
| `gfx_post_bloom(threshold, radius, intensity)` | int 0..255, int px, float | bright-pass, blur the brights, add back; ~180, 8, 1.2 |
| `gfx_post_blur(radius)` | int px | three box passes, ≈ gaussian |
| `gfx_post_sharpen(amount)` | float | unsharp mask; 0.3 subtle, 1.0 crunchy, 2.0 bad TV |
| `gfx_post_vignette(strength)` | float 0..1.5 | darken the corners |
| `gfx_post_chroma(amount)` | float px at the edge | R pushed out, B pulled in; 1–3 subtle, 10+ hangover |
| `gfx_post_grain(amount)` | float 0..60 | per-pixel noise, re-seeded every call |
| `gfx_post_scanlines(strength)` | float 0..1 | CRT lines |
| `gfx_post_contrast(amount)` | float | 1.0 unchanged, 1.3 punchy, 0.7 flat |
| `gfx_post_saturate(amount)` | float | 0 greyscale, 1 unchanged, 1.6 lurid |
| `gfx_post_brightness(amount)` | int −255..255 | add to every channel |
| `gfx_post_tint(r, g, b, amount)` | ints, float 0..1 | blend the whole frame towards a colour |
| `gfx_post_invert()` | — | negate the frame (flashbang, hit reaction) |
| `gfx_post_pixelate(size)` | int px | one flat colour per size×size block |
| `gfx_post_feedback(amount)` | float 0..1 | mix in the previously presented frame (trails) |
| `gfx_aa(amount)` | float 0..1 | FXAA anti-aliasing; 0 off (default), 0.5 subtle, 1.0 full |

`gfx_blend(mode)` sets the SDL blend mode for everything drawn afterwards:
**0** alpha (the default), **1** additive, **2** multiply, **3** none. Additive
is what particles and glows want.

Cost: the buffer is the renderer's output size and every effect is a full pass
over it on the CPU, one thread - except `gfx_post_bloom`, which builds its
bright pass at 1/4 size, blurs there and upsamples bilinearly (about 6 ms at
1280×720, where a full-resolution blur was 30 ms). `gfx_now()` is the clock if
you want a number.

### Post on your own framebuffer: `gfx_post_fb`

The `gfx_post_*` chain above works on the *window* backbuffer, so every frame
pays a GPU→CPU readback of the full output size, and the effects run at that
size. If your renderer already draws into an `int[]` of its own (that is what
`Renderer` in `fz3d` does), post there instead and blit once:

```java
gfx_post_fb(ren.fb, ren.width, ren.height, vig, contrast, sat, bloom);
ren.fb_flush();     // one upscaling blit, then gfx_present() as usual
```

One call does the whole recipe in a single pass over the pixels: quarter-res
bright-pass bloom (`bloom` is the add-back amount, threshold is fixed at 232),
vignette (`vig` 0..1.5), contrast (1.0 = unchanged) and saturation (1.0 =
unchanged). `gfx_post_fb` leaves `0` pixels alone — `0` is "untouched" to
`gfx_blit`, so it needs no alpha handling.

`Renderer` wraps it as `ren.post_fx(vig, contrast, sat, bloom)`.

```java
ren.post_fx(0.30, 1.05, 1.02, 0.38);
ren.fb_flush();
```

Cost at 960×540 is about 1 ms a frame — the composite is banded across the
thread pool, same as the rasteriser — and there is no readback.
If you render at 960×540 into a 1920×1080 window, post is 1/4 the work it
would be on the window buffer, and the upscale is the GPU's problem.

### Anti-aliasing: `gfx_aa`

```java
gfx_aa(0.85);      // 0 = off (default), 0.5 subtle, 1.0 full
```

One global strength knob, set once after the world is created. It is FXAA — a
luminance edge detect followed by a directional 5-tap blend along the edge — and
it runs **after** the post chain (grade, bloom, vignette) and **before** the HUD,
so geometry and particle sprites get smoothed while text stays crisp.

Where it runs depends on the path you are on:

* `gfx_post_fb` / `ren.post_fx` on the GPU path: the `fz_aa_pass` kernel, on the
  frame buffer, then a copy back into it (src -> scratch -> src, so no pixel
  reads a neighbour that is still being written).
* the CPU `gfx_post_fb` fallback: the same edge detect and blend, banded across
  the thread pool, with the luma plane computed once per frame instead of nine
  times per pixel.

Cost is not measurable at 1080p on the Arc A750 — 15-second runs of the arena
benchmark give 737 frames with AA off and 737 with it on. The CPU fallback on a
real scene (not noise) is about 1.2 ms a frame at 1080p.

### A real project: Lantern Hollow

[`neonballs/lantern-hollow`](https://github.com/neonballs/lantern-hollow) is a
complete textured 3D village walk written against `fz3d` — the best example to
read after this section. It is ~450 lines of `main.fz` plus two Python
generators that write every texture (`fbm` + voronoi into `tex/*.ppm`) and mesh
(`obj/*.obj`, outward CCW winding) from scratch, so the repo carries no binary
assets.

```
git clone https://github.com/neonballs/lantern-hollow
cd lantern-hollow && fz main.fz --gfx --opt 3 --native --run
```

WASD to walk, mouse or arrows to look, shift to run, Esc to quit.

What it does that the examples here do not:

* `Mesh.box_uv(scale)` for world-aligned UVs on every triangle — no hand-made
  UV maps anywhere.
* One framebuffer flush per frame. Transform meshes into view space by hand and
  rasterize them into the shared buffer, then `fb_flush()` once. Calling
  `render_mesh_tex` per mesh instead blits the whole framebuffer 30+ times a
  frame — that was 12 fps against 40.
* Distance fog by pushing each triangle's tint toward the sky colour
  (`fog_mesh`), keeping the untouched colour lists so it can be recomputed
  every frame.
* A screen-space sky quad whose vertical UV comes from the view ray's
  elevation, so the clouds stay at a fixed height while you look around.
* `ren.set_light()` is view-space, so the world sun direction has to be
  rotated into view space every frame — otherwise the sun follows the camera.

### `lib/fzparticles.fz` — particles

```java
use "fz3d.fz";
use "fzparticles.fz";

exists ParticleSystem ps = new ParticleSystem(600);   // hard cap on live particles
ps.gravity = -9.0;    // world units / s² along y; negative falls
ps.drag = 1.5;        // 1/s — velocity decays by this much per second
ps.additive = 1;      // 1 = additive glow (default), 0 = alpha-blended debris
ps.fade = 1.0;        // 1 = fade out with remaining life, 0 = hold

ps.emit(x, y, z,  vx, vy, vz,  life, size, r, g, b);                 // one particle
ps.burst(x, y, z, 24, 4.0, 0.5, 0.08, 255, 90, 40);                  // n, speed, life, size, r, g, b
ps.cone(x, y, z, 0.0, 1.0, 0.0, 30, 0.35, 3.0, 0.4, 0.06, 255, 200, 80);
                                                    // dir x, y, z, n, spread, speed, life, size, r, g, b
ps.update(dt);        // gravity + drag, swap-pop on death
ps.draw(ren, cam);    // after the meshes, before the HUD
ps.clear();
```

Particles live in parallel `float[]`/`int[]` arrays — no per-particle object and
nothing to free. `size` is in world units, so particles shrink with distance
through the camera projection. They are drawn as screen-space squares and
sorted by nothing: with `additive = 1` order does not matter.

`burst` launches in a sphere (speed and life jittered ±), `cone` launches along a
direction with `spread` — muzzle flashes, thrusters, sparks off a hit.
`update(dt)` is where the physics is, so call it once per frame with the same
`dt` you move the camera with.

### Speed

A software rasterizer is fill-rate bound, so build it optimised:

```
fz game.fz --gfx --opt 3 --native --run
```

`--opt 3 --native` is worth a large multiple on the per-pixel loop; without it
the engine still renders, just slowly. `gfx_delay(0)` yields without sleeping,
which is what you want when you are measuring, and `gfx_now()` is the clock to
measure with.

**Threads.** The rasteriser, the shadow pass and the `gfx_post_fb` composite
are banded across a pthread pool. `w.ren.threads` is how many bands to cut;
`0`, the default, means one per core. The pool is worth waking even for a
handful of triangles — a 1920×1080 floor is two triangles covering two million
pixels — so it kicks in from two queued triangles up, not from a hundred.

**vsync.** The SDL renderer is created with `PRESENTVSYNC`, which is what caps
a frame at the monitor's refresh rate. Export `FZ_VSYNC=0` to drop it and run
uncapped; `w.frame_ms` (default `0`) is an explicit sleep on top if you would
rather pin a fixed frame time.

### `lib/fzgoodui.fz` — frosted-glass 2D UI

An immediate-mode 2D interface over `gfx.fz`: rounded panels with a drop shadow,
headers, buttons, toggles, sliders, swatches, a full text field with caret,
selection and clipboard, plus tabs, radio, steppers, dropdowns, progress,
meters, spinners and toasts. No SDL_ttf, no new builtins — it draws with the
`Canvas` it is handed.

```java
use "gfx.fz";
use "fzgoodui.fz";

exists Canvas c = new Canvas(1024, 640, "UI");
exists bool on = true;
exists float vol = 0.5;
exists string name = "tamsin";
while (!c.quit()) {
    c.clear(10, 12, 18);
    ui_begin(c);                                        // samples mouse + keys
    ui_panel(c, 20, 20, 300, 240);
    exists int y = ui_header(c, 20, 20, 300, "SETTINGS");
    if (ui_button(c, 1, 32, y + 12, 120, 30, "CLICK ME")) { /* ... */ }
    on  = ui_toggle(c, 2, 32, y + 52, "SOUND", on);
    vol = ui_slider(c, 3, 32, y + 84, 200, 20, vol, 0.0, 1.0, "VOLUME");
    name = ui_input(c, 4, 32, y + 116, 200, 28, name, "your name");
    ui_end(c);
    c.present();
}
```

**Frame shape.** `ui_begin(c)` reads the mouse and the key pressed this frame,
`ui_end(c)` draws the tooltip. Every widget takes an `int id` and returns its
new value: `ui_button` a `bool` (clicked), `ui_toggle`/`ui_check` a `bool`,
`ui_slider` a `float`, `ui_input` a `string`. Ids must be unique per frame and
stable across frames — that is what keeps the focus and the drag attached to
the right widget.

**Keyboard.** `ui_begin` puts the key pressed this frame in `ui_key`
(`ui_key_is(code)`, `ui_typed_char()`), with `ui_shift` / `ui_ctrl` alongside.
`ui_input` owns the keyboard while focused: arrows, Home/End, shift-selection,
Backspace/Delete, Ctrl+A/C/X/V. `ui_clip_set` / `ui_clip_get` shell out to
`xclip` or `wl-copy` when one is present and fall back to an internal buffer
otherwise. `ui_focused()` / `ui_blur()` inspect and drop focus.

**Themes.** `ui_set_theme(0..9)` — Obsidian, Midnight, Aurora, Ember, Forest,
Rose, Slate, Light, Violet, Ocean — recolours every `UI_*_R/G/B` global the
widgets read, so a theme switch is one call. `ui_next_theme()`,
`ui_theme_name(id)` and the `ui_theme_picker` button wrap it.

**Styles.** `ui_set_style(0..6)` — Glass, Flat, Brutalist, Retro, Neon,
Minimal, Pill — changes corner radius, shadow depth and border weight rather
than colour. `ui_style_name()` returns the current one.

**Fonts.** `ui_font_mode` 0 is the 5x5 bitfont from `gfx.fz`; 1 bold, 2 outline
and 3 shadow are the same glyphs drawn differently. `ui_load_font(path)` swaps
in an imported 95-mask 5x5 font (one decimal integer per line, ASCII 32..126,
same 25-bit row-major layout as `bitfont()`) and `ui_load_sans(path)` an
antialiased 12x18 font exported as 1710 row masks plus 95 advance widths
(1805 integers). Both are offline rasterisations, not a runtime TTF parser —
`ui_font_spacing(px)` sets tracking for all of them.

**Cleanup.** `ui_shutdown()` once at exit frees the tooltip string the library
owns; `ui_clip_get` returns a string the caller frees.

---

## Rendering performance (8.5.0)

Three measured fixes in the `--gfx` software rasteriser. All of them are
internal — no API changed and no output changed.

**The CPU depth buffer is no longer cleared on the GPU path.** `Renderer.clear()`
used to fill `zbuf` (one float per pixel, 2M floats / 8 MB at 1080p) on every
frame, whether or not anything would read it. On the GPU path nothing does: the
OpenCL tile rasteriser keeps its own depth buffer, and `fz_gfx_triq_flush()`
returns immediately when the triangle queue is empty. `Renderer` now has a
`no_zbuf_clear` flag, which `World.tick()` sets from `use_gpu`; the CPU path,
the GPU readback path and the probe path still clear exactly as before.
Worth ~800 us a frame at 1080p, about a fifth of frame time.

**Texture wrap without `floor()`.** `u -= floor(u)` was the single most
expensive operation in the textured scan-convert (20% of the loop, against 15%
for the per-pixel reciprocal and 4% for the colour scaling). When `wrap == 0`,
the texture is a power of two in both axes and all three of the triangle's UVs
are non-negative, `u -= floor(u); tx = (int)(u*tw)` is exactly
`(int)(u*tw) & (tw-1)` — so the rasteriser now uses the mask and skips the
round-and-subtract. Every other case (negative UVs, non-power-of-two textures,
clamp wrapping) takes the original path unchanged. ~8% on a textured 5000-triangle
wall at 1080p.

**AO kernel hoist.** The CPU ambient-occlusion tap loop clamped its window per
tap and recomputed `y * res` for every sample; it now clamps once per pixel and
walks rows with a hoisted pointer. Same taps, same result, a few percent faster.

Note for anyone benchmarking this: the build **overwrites a local
`fz_runtime.h` with the canonical copy**, so edits to `runtime/fz_runtime.h`
only take effect after `make install` (which updates `~/.src/flowerzzz/runtime`
and `~/.local/share/flowerzzz`). A/B runs that skip that step measure the same
binary twice and report zero.

## Cleanup & Contracts

* **`defer { ... }`:** Executes in LIFO order when leaving the enclosing block (including via `return`, `break`, or `continue`).
* **`require` & `ensure`:** Runtime preconditions and postconditions. Inside `ensure`, `result` refers to the return value and `old(param)` captures a parameter's entry value. Passing `--release` strips all contracts at compile time.

```java
overt deposit(int balance, int amount) : int {
    require amount >= 0;
    ensure result == old(balance) + amount;
    return balance + amount;
}
```

## Try and catch (5.0.0)

`try { ... } catch (e) { ... }` runs a block and hands you the failure if it
fails. It catches everything the language can fail at: your own `fail(...)`
calls, an index out of bounds, division by zero, a broken `require` or `ensure`.

```flowerzzz
overt main() : void {
    try {
        exists int[] a = [1, 2];
        println(a[9]);
    } catch (e) {
        println("that did not work: " + e);   // index 9 out of bounds for length 2
    }
    try {
        fail("the disk is on fire");
    } catch (e) {
        println(e);                            // the disk is on fire
    }
    println("still running");
}
```

* **`fail(msg)`** raises. `msg` must be a `string` — `fail("bad: " + to_string(n))`.
* **`catch { ... }`** with no binding is legal when you do not care why.
* **`e` is not yours to free.** It lives for the catch block and is owned by the
  try statement; `free(e)` is a compile error. To keep the text, copy it:
  `exists string kept = "" + e;`.
* **Nesting works**, and a `fail` inside a catch travels to the next try
  outward — so you can annotate an error and re-raise it.
* **Uncaught is unchanged**: the message goes to stderr with file and line, and
  the program exits 70, exactly as it did before try existed.

**The caveat, stated plainly.** `longjmp` unwinds the C stack, so `defer` blocks
inside the try do **not** run when a `fail` skips past them, and anything
allocated in the try before the failure is not freed — the exit leak report will
name it. Keep try blocks small, or free what you allocate before you fail.

## Modules, Traits & Sum Types

* **Modules (`use "file.fz";`):** Resolved relative to the including file, then the compiler/install `lib/` directories, then `$FZPATH`. Circular imports are detected and rejected. A module is identified by its file name, so the same library reached through two different roots is included **once** — the first resolution wins (the including file's own directory, as above). If two same-named files differ in content, the second is skipped with a warning.
* **Traits (`trait`):** Structural interfaces monomorphised at compile time into static C functions (`fz_fn__Skeleton`) with zero dynamic dispatch.
* **Sum Types (`choice` & `match`):** Tagged unions compiled to C `struct` + `union` values. `match` is checked for exhaustiveness at compile time.
* **Nested traits & choices (3.8.5):** A `trait` or `choice` may be declared *inside* a skeleton body, where it is encapsulated. It must be `hermetic`, and only that skeleton's own methods can name it — the outside world has no syntax to reach it. This is how a skeleton keeps a private sum type or a private interface for its internals:

  ```
  overt skeleton Calc {
          hermetic choice Op { Add(int a, int b); Mul(int a, int b); }
          hermetic trait Step { step() : int; }
          overt Calc() { }
          overt combine(int x, int y, bool plus) : int {
                  exists Op o = Op.Add(x, y);
                  if (!plus) { o = Op.Mul(x, y); }
                  match (o) {
                          Add(a, b) => { return a + b; }
                          Mul(a, b) => { return a * b; }
                  }
                  return 0;
          }
  }
  ```

  A nested type shadows a top-level one of the same simple name inside its skeleton, exactly like the standard-library shadowing rule. An `overt` method or field may not expose a nested hermetic type in its signature — that would hand the caller a value it cannot name, so it is a compile error.
* **Generic methods (3.8.5):** A method may take a `trait` parameter. It is monomorphised per concrete argument skeleton (`Skel_method__Arg`) just like a generic procedure, so `s.step()` inside the body resolves to the real skeleton method. This is what makes a nested trait usable.

## Generics (`4.5.0`)

A procedure may take type parameters between its name and its parameter list.
They are inferred from the arguments at every call; there is no call-site
syntax for them.

```flowerzzz
overt identity<T>(T x) : T {
    return x;
}

overt biggest<T>(T a, T b) : T {
    if (a > b) { return a; }
    return b;
}

overt first_of<T>(T[] xs) : T {
    return xs[0];
}

println(identity(42));        // int
println(identity("hi"));      // string
println(biggest(2.5, 1.5));   // float
```

One concrete copy of the procedure is generated per distinct set of types, and
each copy is checked against its own types — so `biggest(3, 9)` and
`biggest(2.5, 1.5)` are separate functions, both correct, with no boxing and no
runtime dispatch. A type parameter that appears in no parameter type cannot be
inferred, and that is a compile error rather than a guess; one parameter may not
be two types in the same call (`pair(1, "two")`), because `T` means one type per
call — write `<T, U>` when you mean two.

## Debugging the generated C (`4.5.0`)

`--debug` adds `-g` and emits `#line` markers naming your `.fz` file, so `gdb`
and the sanitisers report the line you wrote:

```
$ fz prog.fz --debug -o prog
$ gdb -batch -ex 'break fz_boom' -ex run -ex bt ./prog
Breakpoint 1, fz_boom (v_n=4) at /home/you/prog.fz:3
```

The optimisation level is clamped to `-Og` in this mode, because `-O2` inlines
the procedure away and a breakpoint you cannot set is worse than none. Without
the flag the generated C is unchanged.

## Fast builds: `--opt 3 --native` (6.9.0)

`--native` passes `-march=native` to gcc, so the instruction set is chosen for
the CPU doing the build instead of the generic baseline:

```
$ fz bench.fz --opt 3 --native --run
```

The same thing `gcc -O3 -march=native` does by hand: AVX2/AVX-512 and whatever
else this machine has, picked up by the auto-vectoriser. The default is `-O2`
with no `-march`, which is portable; `--opt 3 --native` is the fast build.

The binary then runs **on this CPU only** — do not copy it to an older machine.
`--tcc` ignores the flag (with a note on stderr): tcc has no code generator to
tune. `fz build` targets forward it like any other flag.

## Reading stdin: `eof()` and `read_all()` (8.5.8)

`read_line()` returns the empty string both at end of file and for a blank
line, and cannot tell you which. So a filter written the obvious way

```fz
while (true) {
	exists string line = read_line();
	if (line == "") { free(line); break; }
	...
}
```

drops everything after the first blank line of its input.

Two builtins fix it:

```fz
bool   eof()       // true once a read has actually hit the end of stdin
string read_all()  // everything left on stdin, owned - free() it
```

The correct loop tests the two together:

```fz
while (true) {
	exists string line = read_line();
	if (line == "" && eof()) { free(line); break; }
	if (line.contains(pat)) { println(line); }
	free(line);
}
```

`eof()` alone is wrong in both directions - it is *false* on a blank line in
the middle of a file, and *true* on a last line with no trailing newline, which
is real data.

A complete filter (`fz fz_util.fz --opt 3 --native`, then
`cat file.txt | ./fz_util -k rat`):

```fz
use "flagx.fz";

overt main() : void {
	exists Flags f = parse_flags(args(), ["k"]);
	if (!f.ok()) { println("fz_util: " + f.error()); free(f); exit(2); }
	exists string pat = f.get("k", "");
	while (true) {
		exists string line = read_line();
		if (line == "" && eof()) { free(line); break; }
		if (line.contains(pat)) { println(line); }
		free(line);
	}
	free(pat);
	free(f);
}
```

`main()` returns `void`, so a bad flag exits with `exit(2)`. `args()` is the
arguments without the program name; `contains` is a method on `string`.

## Parallel builds: `-j N` (8.5.7)

gcc spends ~90% of a build in optimisation and code generation, spread thin
across every pass — there is no one pass to blame and nothing for a second core
to do. The only real speedup is compiling more than one translation unit at
once, so `-j N` slices the generated program into N files and compiles them in
parallel, then links:

```
$ fz main.fz --gfx --opt 3 --native -j 8
```

A 13k-line generated program, `-O3 -march=native`:

| flag     | wall time |
| -------- | --------- |
| `-j 0`   | 3.84s     |
| `-j 4`   | 2.75s     |
| `-j 8`   | 2.01s     |
| `-j 16`  | 1.94s     |
| `-j 20`  | 2.08s     |

Flat from about `-j 8` — the remaining serial work is the front end, the link
step, and re-parsing the runtime header once per part, which is why 20 parts
is no faster than 8.

**What it has to do to be correct.** The generated program is one translation
unit with every procedure `static`, so procedures lose `static` and gain
prototypes to move into separate files. More importantly, the runtime header
holds 223 file-scope `static` objects — the alloc registry, the triangle-soup
buffer, the work queue, the rng. Included in N files, each would get its own
copy, and the program segfaults the moment one file allocates and another
frees. So the runtime is emitted twice: once with `static` dropped (the one TU
that owns the definitions) and once with `extern` (what the part files
include). `-j 0`, the default, is byte-for-byte the old single-unit build.

`--asan` and `--tcc` ignore `-j`: the sanitiser needs the whole unit, and tcc
compiles too fast for the split to pay for itself.

gcc's diagnostics are captured, not printed, on a clean build — same as the
single-unit path. That matters more here: a warning in the runtime header
would otherwise arrive once per part, so a 20-part build would print the same
125 `-Wunused-label` notes 20 times over.

## Servers (`4.5.0`)

`--net` compiles the socket builtins and `lib/net.fz` wraps them in HTTP.
Nothing in either panics: a refused connection, a reset peer or a timeout comes
back as `-1`, `""` or a `Result`, because a server that dies on one malformed
request is not a server.

```flowerzzz
use "net.fz";

exists int lfd = net_listen(8080, 32);
if (lfd < 0) { println(net_last_error()); }
else {
    while (true) {
        exists int c = net_accept(lfd);
        if (c < 0) { break; }        // see the note below
        net_timeout(c, 5000);
        exists Result r = read_request(c, 8192);
        if (is_ok(r)) {
            http_respond(c, 200, "text/plain", "hello\n");
        } else {
            http_respond(c, 400, "text/plain", "bad request\n");
        }
        net_close(c);
    }
}
```

**The accept trap.** A failed `net_accept` returns immediately, so a loop that
treats it as `continue` never makes progress, never prints anything, and pins a
core at 100%. Treat a failed accept as a reason to stop, or count failures and
give up after a few. Check the descriptor from `net_listen` before entering the
loop at all.

## Standard Libraries (`lib/`)

All libraries in `lib/` are written in flowerzzz and imported via `use "lib/<name>.fz";`:

```
logic.fz      formulas, capture-avoiding substitution, derivation checker
zfc.fz        ZFC axioms plus Separation, Replacement, and Leibniz schemas
hilbert.fz    first-order proof calculus: K, S, double negation, quantifiers
strx.fz       case conversion, slug, truncate, wrap, Levenshtein, padding
fmtx.fz       thousands, money, byte sizes, ordinals, fixed decimals, durations
validx.fz     email, IPv4, hex colour, date, UUID, Luhn, phone, URL shape checks
mathx.fz      gcd, primes, binom, mod_pow, base conversion, roman numerals
algox.fz      take/drop/chunk/rotate, set algebra, percentile, stddev, moving average
timex.fz      calendar arithmetic, civil-from-days, ISO weeks, weekdays
pathx.fz      join/dirname/basename/ext/stem, normalisation
b64x.fz       base64 encode/decode and basic-auth headers
randx.fz      seeded 32-bit LCG: shuffle, sample, uuid
csvx.fz       RFC 4180 CSV reader/writer: quotes, embedded commas and newlines (5.3.0)
tablex.fz     box tables from a grid of strings
tui1.fz       terminal UI: colour, cursor, boxes, progress bars, spinners, prompts
jsonx.fz      JSON over a flat arena: parse, inspect, pretty-print, build (5.3.0)
httpx.fz      HTTP client over curl: GET, POST, headers, status
flagx.fz      --flag / -abc / --opt=value / -- parsing into a Flags skeleton (5.3.0)
fsx.fz        exists/is_file/is_dir/file_size/mkdir_p/remove_path/list_dir/temp_file (5.3.0)
testx.fz      assertions and a TestSuite that counts passes and failures (5.3.0)
urlx.fz       URL parsing, query strings, percent encode/decode (5.3.0)
poolx.fz      parallel sum/max/min/count over horseback, no per-worker copy (5.3.0)
cpux.fz       parallel array reductions over the horseback worker pool
result.fz     Result (Ok/Err) for failures a caller must look at
net.fz        HTTP server and client over the net_* builtins (needs --net)
gfx.fz        Canvas skeleton over the built-in SDL2 primitives (needs --gfx)
gpux.fz       element-wise GPU helpers over blacksmith (metal_of / forge / thaw)
nnx.fz        tiny neural network: neurons, layers, backprop
fz3d.fz       3D engine in one file: rasterizer, textures, camera, collision, HUD, .obj/.stl (needs --gfx)
fz3d2.fz      the friendly layer over fz3d: one World = window + camera + clock + boxes + meshes (+ colliders)
audiox.fz     audio: oscillators, ADSR, low/high-pass, echo, mixing, 16-bit WAV read/write
fzparticles.fz particle system for fz3d: emit/burst/cone, gravity+drag, additive glow (needs --gfx)
```

`fz pkg list` prints this list with line counts and each file's one-line
summary, so the README is a convenience and never the source of truth:

```
$ fz pkg list
STANDARD LIBRARIES (32)
  /home/you/.local/share/flowerzzz/lib
  NAME     LINES  SUMMARY
  algox    264  set and sequence operations over int[] and float[].
  b64x     134  base64, for text.
  csvx     185  RFC 4180 CSV reader and writer.
  tui1    1226  terminal UI: colour, cursor, boxes, bars, spinners, prompts.
  ...
```

`fz pkg list --std` shows only the shipped libraries, `--user` only yours.
`fz pkg help NAME` documents either kind, and a user package that shadows a
shipped name is labelled `(shadows the standard library)` rather than silently
replacing it.

### A taste of the 5.3.0 libraries

```java
use "lib/flagx.fz";

exists Flags f = parse_flags(args(), ["out", "o"]);   // options that take a value
if (f.ok()) {
	if (f.has("v")) { println("verbose"); }
	exists string out = f.get("out", "a.txt");
	println(out);
	free(out);
} else {
	println(f.error());                               // "missing value for --out"
}
free(f);
```

```java
use "lib/csvx.fz";

exists string[][] rows = parse(text);          // quoted commas AND newlines
exists int age = column_index(rows[0], "age");
exists string a = row_cell(rows[1], age);
free(a);
exists string again = to_csv(rows);            // re-quotes only what needs it
free(again);
free_rows(rows);
```

```java
use "lib/jsonx.fz";

exists Json j = new Json();
exists int root = j.parse(text);
if (j.ok) {
	println(j.asString(j.get(root, "name")));
	println(j.asInt(j.path(root, "items[0].n")));   // -1 if any step is missing
} else {
	println(j.errWhere());                          // "line 3, column 7: expected ':'"
}

exists int obj = j.newObject();
j.putString(obj, "name", "alpha");
j.putInt(obj, "n", 7);
println(j.pretty(obj));
free(j);
```

```java
use "lib/poolx.fz";

println(to_string(par_sum_int(big)));     // workers share the array, no copy
println(to_string(par_max_int(big)));
```

```java
use "lib/testx.fz";

exists TestSuite s = new TestSuite("math");
try { assert_eq_int(add(2, 2), 4, "add"); s.pass("add"); }
catch (e) { s.record_fail("add", e); }        // catch binds a bare name
println(to_string(s.summary()));              // "math: 1/1 passed"
free(s);
```

`fz pkg help NAME` prints the full API of any of them, and `docs/LIBS.md`
explains the ownership rules they all follow.

## Your own libraries: `fz pkg`

Anything you write can become a library every project can `use`, without
touching the install tree.

```
fz pkg add mymath.fz            # install (validates parse and docs first)
fz pkg add mymath.fz --name m   # install under a different name
fz pkg list                     # standard libraries + your packages
fz pkg list --std               # just the shipped ones
fz pkg list --user              # just yours
fz pkg help mymath              # its docs and public API
fz pkg help                     # every library, one line each
fz pkg remove mymath            # delete it
fz pkg path                     # where they live
```

### Every library documents itself

`fz pkg add` will not install a library that does not explain itself. A library
must open with a `//` header of at least two lines: a summary, then how to use
it. This is the same text `fz pkg help` prints, so the help can never drift from
what the author wrote — there is no second copy to fall out of date.

```fz
// mymath.fz - integer helpers the builtins do not cover.
//
// use "mymath.fz";
// Everything returns a value; nothing here needs freeing.
```

Then:

```
$ fz pkg help mymath
mymath  [user]
========================================

  mymath.fz - integer helpers the builtins do not cover.

  use "mymath.fz";
  Everything returns a value; nothing here needs freeing.

PUBLIC API
  overt gcd(int a, int b) : int
  overt lcm(int a, int b) : int

source: ~/.local/share/fz/packages/mymath.fz
use:    use "mymath.fz";
```

Members of a skeleton, choice or trait are indented under it, so you can see at
a glance which procedures and fields belong to which type:

```
$ fz pkg help logic
logic  [shipped]
...
PUBLIC API
  overt skeleton Form
      overt int[] k
      overt int[] a
      overt int n
      overt Form()
      overt atom(int kind, int x, int y) : int
      overt conj(int f, int g) : int
      ...
  overt valid(int f) : bool
```

Nesting follows the source, not a heuristic: a member is anything declared
directly inside the type's braces, and a type inside a type indents again.

Installing a file with no header, or with a single line, is refused with the
reason and a template to copy. Every shipped library in `lib/` passes this gate,
and a test enforces that it stays true — so a new library cannot arrive
undocumented.

Installed into `~/.local/share/fz/packages/` (or `$FZ_PKG_DIR`), which is **not**
part of the install tree. `make install`, `make uninstall`, a fresh clone and a
tarball extract all leave it alone — `make uninstall` is `rm -rf $(DATADIR)`, so
a package stored beside the shipped libraries would not survive it. That is the
whole reason for the separate directory.

`use` finds them with no flags:

```java
use "mymath.fz";

overt main() {
	println(to_string(twice(21)));
}
```

Search order is: the including file's own directory, then the shipped `lib/`,
then your packages, then `$FZPATH`. So a project that ships its own copy of
`mymath.fz` keeps it — a local file always wins over an installed package.

Two things are hard errors, not warnings:

* a name that **collides with a shipped library** — silently shadowing
  `pathx` would be a bug you find three projects later. The name is refused
  outright, `--name` included; install it as `pathx_mine` instead.
* a file that **does not parse** — validated with the real parser on install,
  so a broken library never gets far enough to produce a confusing `use` error
  in some other project.

### Moving your libraries to another machine

```
fz pkg export                  # fz-packages-YYYYMMDD.zip in the current dir
fz pkg export mine.zip         # or a name you pick
fz pkg import mine.zip         # restore on the other machine
```

The zip holds every `.fz` at the top level plus a `MANIFEST.txt` with a
timestamp, a count and a short SHA-256 per package. `import` skips anything
already installed or colliding with a shipped name, and validates each file
before keeping it — so re-running it is safe.

## What's not in v8.5.1

* No inheritance or vtables (`trait` monomorphisation and composition only).
* No user-defined generic *types* (`Box<T>`) or closures. Generic *procedures*
  exist as of 4.5.0 (`overt identity<T>(T x) : T`); generic skeletons and
  generic choices do not.
* No overloading by *parameter type*: `f(int)` and `f(string)` are a compile
  error. Overloads differ by argument count only (6.8.0).
* Map values cannot be arrays or nested maps.
* No `bytes[]` — a `bytes` is already a byte array; use `b.slice(lo, hi)` for a
  range and a skeleton or `map[int, bytes]` for several buffers.
* No slice syntax (`b[1:3]`): write `b.slice(1, 3)`, and no `for` loop over a
  `bytes` — count with `forall i in range(0, b.len)`.
* No implicit narrowing conversions or truthiness (`if` and `while` require `bool`).
* No true separate compilation (`fz -c` to `.o` and link): `fz build` compiles
  each target from source independently, so a shared library is re-parsed per
  target rather than compiled once. Fine at current project sizes.

## Repository Layout

```
flowerzzz.py          compiler (lexer -> parser -> checker -> C emitter)
fzfmt.py              source formatter (`fz fmt`)
fzrepl.py             interactive session (`fz repl`)
fzsearch.py           indexed documentation search (`fz search`)
fzbuild.py            project builds from `flowerzzz.toml` (`fz build`)
fzpkg.py              user-library manager (`fz pkg`)
fz                    CLI wrapper script

lib/                  the standard libraries, written in flowerzzz
runtime/fz_runtime.h  C runtime: strings, bytes, arrays, maps, thread pool, alloc registry
examples/             example programs (hello, loops, loopkinds, dog, strings, maps, tour, proof,
                      blacksmith, threeways, balls_demo, collision_demo, etc.)
tests/run_tests.sh    test suite (fails on any leaked allocation - the leak report is kept, not discarded)
tests/t_repl.sh       repl checks: state, echo, hoisting, history

man/fz.1              compiler manual page
man/fzlib.7           library reference manual page
docs/INTERNALS.md     compiler internals documentation
docs/LIBS.md          library API reference
README-slim.md        README for the slim single-executable distribution

editor/fzide          the bundled editor (`make ide`)
tools/mkindex.py      generates index.json for `fz search`
tools/mkplayground.py builds the browser playground (playground.html)
tools/release.py      packaging script
index.json            generated; what `fz search` reads
playground.html       generated; the browser playground
slim_main.py          single PyInstaller entry point for the slim build
Makefile              test, ide, install, dist, slimdist
```