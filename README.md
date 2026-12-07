# flowerzzz

A small statically-typed language that compiles to **plain readable C**.
No templates, no destructors, no hidden control flow. You own what you allocate,
and the compiler tells you when you're wrong.

```bash
fz examples/dog.fz --run      # compile + run
fz examples/dog.fz --emit-c   # just write the C
fz examples/dog.fz --check    # type-check only, no gcc
fz examples/dog.fz --tokens   # dump the token stream
fz examples/dog.fz --ast      # dump the parse tree
fz examples/dog.fz            # compile, print the binary path
```

**Documentation:** `man fz` for the full manual, `docs/INTERNALS.md` for how the
compiler works (lexer, parser, fused checker/emitter, escape analysis, runtime),
and the honest list of its ugly parts.

If `man fz` says nothing, the page is not installed:
```bash
cp man/fz.1 ~/.local/share/man/man1/ && mandb -q
```

---

## The words

| concept | flowerzzz |
|---|---|
| class | `skeleton` |
| private | `hermetic` *(default on fields)* |
| public | `whory` |
| `this` | `my` |
| declare a variable | `exists` |
| loop over a collection | `forall x in ...` |
| counting loop | `forall i in range(a, b)` → `a … b-1` |
| run code on the way out | `defer { ... }` |
| precondition / postcondition | `require e;` / `ensure e;` |
| import a file | `use "path.fz";` |
| interface | `trait Name { sig; }` |
| tagged union | `choice Name { Variant(...); }` |
| inspect a union | `match (x) { Variant(a) => ... }` |

A field with neither word is **hermetic** — Java's default, sealed unless you
open it. Procedures default to **whory**, because otherwise nothing could call
them. Say `hermetic` on a procedure to keep it inside its skeleton.

## A whole program

```java
skeleton Dog {
    hermetic int age;          // sealed
    whory string name;         // open

    Dog(string n) {            // constructors take no return type
        my.name = n;
        my.age = 0;
    }

    birthday() : void {
        my.age = my.age + 1;
    }

    describe() : string {
        return my.name + " is " + my.age;
    }
}

exists Dog d = new Dog("Rex");
d.birthday();
exists string line = d.describe();
print(line);                   // Rex is 1
free(line);
free(d);
```

## Procedures

```java
add(int a, int b) : int {
    return a + b;
}
```

No keyword — a name, parameters, a colon, a return type, a body. **Omit the
return type and it is `bool`** (you get a compile error if the body doesn't
return one, so it can't silently drift).

## Types

`int` · `float` · `bool` · `string` · `void` · `T[]` · any `skeleton`.

Arrays are always growable and may hold any type, including skeletons
(`Dog[]`). `arr[i]`, `arr.len`, `arr.push(v)`, `arr.pop()`, `arr.insert(i, v)`,
`arr.remove(i)`, `arr.clear()`, `arr.reverse()`, `arr.contains(v)`,
`arr.index_of(v)`, and `arr.sort()` on `int[]` and `float[]`. Bounds are
checked at runtime and the program aborts with a file and line.

## Floats

A float literal always has a fractional part: `3.0` is a float, `3` is an int.

```java
exists float r = 2.5;
exists float area = 3.14159 * r * r;

print(7 / 2);          // 3      integer division
print(7 / 2.0);        // 3.5    float division
print(to_int(3.9));    // 3      truncates toward zero
print(to_float(7));    // 7      explicit widening
```

**Int widens to float automatically. Float never narrows to int.** Writing a
float into an int is a compile error, and `to_int(x)` is how you say you meant
it. That asymmetry is the whole rule — anything that loses information has to
be visible in the source.

## Strings

`+` joins a string with a string, an int, or a bool:

```java
print("x is " + 5);        // x is 5
print("ready: " + true);   // ready: true
```

`==` and `!=` compare contents, not pointers.

`s.len`, `s[i]` (one character, as a string), `s.substr(a, b)`,
`s.index_of(sub)`, `s.contains(sub)`, `s.starts_with(sub)`, `s.ends_with(sub)`,
`s.upper()`, `s.lower()`, `s.trim()`, `s.repeat(n)`, `s.to_int()`, and the free
function `to_string(x)` for int, bool and string.

## Memory

This is the point of the language. There is no garbage collector and no
destructor that runs behind your back.

* `free(x)` frees a skeleton **and everything it owns** — its string fields, its
  array fields, nested skeletons. One call.
* A string you get from `+`, a fresh array, and a fresh `new` are **owned by
  you**. So is anything a procedure hands back.
* Every allocation is registered. At exit the runtime prints anything still
  alive:

```
flowerzzz: 4 leaked allocation(s) - you forgot free():
  string.body at 0x5600b2afd0d0
  string at 0x5600b2afd090
  int[].body at 0x5600b2afd050
  int[] at 0x5600b2afd010
```

No leak report means you're clean. That's the whole memory model: you can
always see the truth.

## Standard library

Built in, always in scope, no declaration needed. If you define a procedure with
the same name, yours shadows the built-in.

```java
// mathematics — integer versions
abs(x)  min(a,b)  max(a,b)  clamp(v,lo,hi)  sign(x)
sqrt(x)  pow(b,e)  random(lo,hi)  seed(n)

// the numeric ones above have float overloads, picked automatically when any
// argument is a float. % is refused on floats; use fmod(x, y) instead.

// strings — all of these return an owned allocation you must free
split(s, sep) -> string[]      join(arr, sep) -> string
replace(s, from, to)           pad_left(s, n, pad)   pad_right(s, n, pad)
compare(a, b) -> int           // -1, 0, 1

// arrays of int (sum and avg also take float[])
sum(arr)  avg(arr)  min_of(arr)  max_of(arr)

// input
read_line() -> string          read_int() -> int

// conversions
to_int(float) -> int           to_float(int) -> float       fmod(float,float)

// process and files — exec is the one you will use every day
exec(cmd) -> string            // runs through /bin/sh, stdout+stderr merged
status() -> int                // exit code of the last exec
env(name) -> string            // "" if unset
read_file(path) -> string      // aborts if unreadable
write_file(path, text) -> int  // bytes written, or -1
```

`sqrt` and `pow` are integer routines — `sqrt(50)` is `7`. There are no floats in
flowerzzz, on purpose.

An array from `split` owns every string inside it, so one `free` releases the lot:

```java
exists string[] parts = split("a,b,c", ",");
print(parts.len);        // 3
free(parts);             // frees the array and all three strings
```

See `examples/textstats.fz`.

## Errors

Every diagnostic carries a code, a location and a caret:

```
error[FZ0004]: skeleton 'Rock' cannot be used as Speaker - it has no procedure 'speak'
  --> demo.fz:5:7
   |
 5 | print(use_me(r));
   |       ^
```

Codes: `FZ0001` syntax, `FZ0002` unknown or duplicate name, `FZ0003` type,
`FZ0004` trait conformance, `FZ0005` match exhaustiveness, `FZ0006` memory,
`FZ0007` contract.

`--audit` adds warnings that never block a build:

```
warning: 'unused' is declared but never used
  --> demo.fz:2:5
   |
 2 |     exists int unused = 5;
   |     ^
warning: the result of 'split' is thrown away - it is owned, so free it
```

Runtime:
```
flowerzzz: index 5 out of bounds for length 1
  at a.fz:3
```

## Cleanup: defer

```
open_report(string name) : string {
    exists string path = name + ".txt";
    defer { print("closing " + path); }
    if (path == "") { return ""; }
    return path;
}
```

`defer` runs when the block is left, in reverse order, and it runs on `return`,
`break` and `continue` too. There is no cleanup runtime: the compiler emits the
deferred block at each exit path, so `--emit-c` shows you exactly where it runs.

## Contracts

```
safe_div(int a, int b) : int {
    require b != 0;
    ensure result >= 0;
    return a / b;
}
```

`require` checks on entry. `ensure` checks at every exit, and `result` names the
value being returned. Failures print the condition itself:

```
flowerzzz: require failed: b != 0
  at t_contract.fz:3
```

`--release` compiles both away, so shipping builds pay nothing.

## Modules

```
use "lib/math.fz";
use "lib/text.fz";
```

Paths resolve relative to the file that says `use`. Each file is spliced in once
(by real path) and cycles are reported with the chain that made them:

```
error[FZ0002]: use cycle: a.fz -> b.fz -> a.fz
```

A program is still a single translation unit and a single C file.

## Traits

No inheritance, no vtables — a trait is a promise checked at the call site:

```
trait Speaker {
    speak() : string;
    volume() : int;
}

announce(Speaker s) : string {
    return "[" + to_string(s.volume()) + "] " + s.speak();
}
```

Pass a `Dog`, get `fz_announce__Dog`. Pass a `Cat`, get `fz_announce__Cat`.
Both are emitted as ordinary static C functions, so dispatch is a direct call.
A skeleton fits a trait if it has every procedure, with the same parameter types
and return type, and the procedure is not `hermetic`.

## Sum types

```
choice Shape {
    Circle(float r);
    Rect(float w, float h);
    Point;
}

area(Shape s) : float {
    match (s) {
        Circle(r) => { return 3.14159 * r * r; }
        Rect(w, h) => { return w * h; }
        Point => { return 0.0; }
    }
    return 0.0;
}
```

A `choice` is a struct with an `int tag` and a union, so it copies by value and
never needs `free`. `match` switches on the tag, binds the fields to locals, and
refuses to compile if a variant is missing:

```
error[FZ0005]: match on 'C' does not handle: B
```

## What's not in v1

No inheritance (composition only). No generics — an array's element type is
fixed at its declaration. Multidimensional arrays (`int[][]`, `int[][][]`) are
built from a generic nested container. No `exists(x, type)` runtime
test: types are static, so asking "is this an int" is a question the compiler
already answered, and a feature that always returns true is not a feature.

No floats, therefore no `sqrt` returning a fraction. No closures, so no `map` or
`filter` — `forall` plus an accumulator does the same job and says what it means.
No inheritance: `trait` gives you the shared vocabulary without the vtable, the
slicing, or the destructor question. No generic *types* — a trait parameter is
monomorphised per concrete skeleton, but you cannot write `Box<T>`. No dynamic
dispatch anywhere: every call in the generated C is a direct call.

## Layout

```
flowerzzz.py          the compiler (lexer → parser → checker → C emitter)
runtime/fz_runtime.h  the C runtime: strings, arrays, alloc registry, aborts
examples/             hello, loops, dog, strings
tests/run_tests.sh    37 tests: 31 behavioural, 6 that must be rejected
man/fz.1              the manual page (roff), also at ~/.local/share/man/man1
docs/INTERNALS.md     how the compiler works, and where it is ugly
fz                    wrapper script, symlinked into ~/.local/bin
```
