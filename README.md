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

`int` · `bool` · `string` · `void` · `T[]` · any `skeleton`.

Arrays are always growable and may hold any type, including skeletons
(`Dog[]`). `arr[i]`, `arr.len`, `arr.push(v)`, `arr.pop()`, `arr.insert(i, v)`,
`arr.remove(i)`, `arr.clear()`, `arr.reverse()`, `arr.contains(v)`,
`arr.index_of(v)`, and `arr.sort()` on `int[]`. Bounds are checked at runtime
and the program aborts with a file and line.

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
// mathematics — all integer, all truncating
abs(x)  min(a,b)  max(a,b)  clamp(v,lo,hi)  sign(x)
sqrt(x)  pow(b,e)  random(lo,hi)  seed(n)

// strings — all of these return an owned allocation you must free
split(s, sep) -> string[]      join(arr, sep) -> string
replace(s, from, to)           pad_left(s, n, pad)   pad_right(s, n, pad)
compare(a, b) -> int           // -1, 0, 1

// arrays of int
sum(arr)  avg(arr)  min_of(arr)  max_of(arr)

// input
read_line() -> string          read_int() -> int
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

```
flowerzzz: dog.fz:4: error: field 'age' of skeleton 'Dog' is hermetic - only
Dog's own procedures may touch it (say whory if you want it open)
```

```
flowerzzz: dog.fz:2: error: 'x' exists as int, but you gave it string
```

```
flowerzzz: a.fz:7: error: there exists no 'nope' here
```

Runtime:
```
flowerzzz: index 5 out of bounds for length 1
  at a.fz:3
```

## What's not in v1

No inheritance (composition only). No generics — an array's element type is
fixed at its declaration. No arrays of arrays. No `exists(x, type)` runtime
test: types are static, so asking "is this an int" is a question the compiler
already answered, and a feature that always returns true is not a feature.

No floats, therefore no `sqrt` returning a fraction. No closures, so no `map` or
`filter` — `forall` plus an accumulator does the same job and says what it means.
No imports: the standard library is built into the compiler, and everything you
write lives in one file.

## Layout

```
flowerzzz.py          the compiler (lexer → parser → checker → C emitter)
runtime/fz_runtime.h  the C runtime: strings, arrays, alloc registry, aborts
examples/             hello, loops, dog, strings
tests/run_tests.sh    16 tests, 10 behavioural + 6 that must be rejected
man/fz.1              the manual page (roff), also at ~/.local/share/man/man1
docs/INTERNALS.md     how the compiler works, and where it is ugly
fz                    wrapper script, symlinked into ~/.local/bin
```
