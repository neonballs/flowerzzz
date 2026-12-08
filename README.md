# flowerzzz

A small statically-typed language that compiles to **plain readable C**.
No templates, no destructors, no hidden control flow. You own what you allocate,
and the compiler tells you when you're wrong.

Current version: **3.4.0**.

```bash
fz examples/dog.fz --run      # compile + run
fz examples/dog.fz --emit-c   # just write the C
fz examples/dog.fz --check    # type-check only, no gcc
fz examples/dog.fz --asan --run   # build with address/UB sanitisers
fz examples/dog.fz --tokens   # dump the token stream
fz examples/dog.fz --ast      # dump the parse tree
fz examples/dog.fz            # compile, print the binary path
fz fmt examples/dog.fz        # format to the house style
fz search split               # look up a builtin without opening the man page
```

**Documentation:** `man fz` for the compiler, `man fzlib` for the libraries,
`docs/LIBS.md` for the API reference, `docs/INTERNALS.md` for how the
compiler works (lexer, parser, fused checker/emitter, escape analysis, runtime),
and the honest list of its ugly parts.

If `man fz` says nothing, the page is not installed:
```bash
cp man/fz.1 ~/.local/share/man/man1/ && mandb -q
```

## Formatting: `fz fmt`

```sh
fz fmt app.fz            # rewrite in place
fz fmt --check src/      # exit 1 if anything would change — what CI runs
fz fmt --diff app.fz     # show the diff, touch nothing
fz fmt --spaces=4 app.fz # indent with 4 spaces instead of a tab
fz fmt --tabs app.fz     # force tabs (the default)
```

The house style is **one tab per level**, K&R braces, spaced binary operators,
tight member access. That default is a choice, not a law, so it can be changed
two ways:

* **per run** — `--tabs` or `--spaces N` (1 to 16). The flag always wins.
* **per project** — a `.fzfmt` file in the directory or any parent of it:

```
# .fzfmt
spaces 4
```

`tab`, `tabs`, `spaces 4`, `spaces=4` and a bare `4` are all understood. It is
found by walking up from the file being formatted, so you state your indent once
at the top of a project. An unrecognised line is ignored rather than fatal — a
typo in a style file should not stop you working.

It is
a *normaliser*: it fixes indentation, spacing and blank lines and leaves every
statement on the line you put it on, because a formatter that re-wrapped your
code and ate your `//` comments would not be worth running. Idempotent, and it
never changes what a program prints — both are tested.

An operator is spaced only when it is binary, so `-x` and `!ok` stay tight while
`a - b` opens up, and `/* 21 */` survives as a comment rather than becoming
`/ * 21 * /`.

## Looking things up: `fz search`

You do not have to remember what is in the language, or grep the man page.

```bash
fz search               # every data type, and how much you can do with it
fz search string        # everything you can do to a string
fz search array         # push, pop, sort, slice, binary_search, ...
fz search split         # one entry, in full: signature, meaning, ownership
fz search strx          # one library's procedures
fz search srt           # fuzzy: srt finds sort, and says where it lives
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

The index is built from two sources, and the split is deliberate:

* **the compiler** is authoritative for *what exists* — the `STDLIB` table and
  the method lists it uses in its own error messages, so `fz search` cannot
  describe a builtin that does not compile;
* **the man pages and `lib/*.fz`** are authoritative for *what it means*.

### `fz search --audit`

The two can drift, and drift is how a man page starts lying. The audit checks
them against each other:

```
  audit  index built from flowerzzz.py, man/fz.1, man/fzlib.7
            checked against fz.1, fzlib.7

  55 builtins, 295 library procedures, 227 names in the man pages

  clean — every builtin is documented, typed right, and every row is real
```

It reports three kinds of rot: a builtin with no man row, a man row for
something that does not exist, and a row that names the right thing with the
wrong signature. Run it after changing the standard library — `make install`
regenerates `index.json`, and `make test` includes the audit.

## Editor

> **Not in this repository.** `fzide` is a local tool of the author's, kept out
> of git on purpose. Everything below applies only if you have `editor/fzide`
> in your checkout. The compiler, the runtime, the libraries, the man pages and
> the formatter are all self-contained and need none of it — `make install` and
> `make test` skip the editor cleanly when it is absent.

`fzide` is a modal editor that knows the language.

```bash
make install                  # puts fz and fzide on PATH (fzide only if present)
fzide examples/tour.fz
./editor/fzide                # if you have it
```

**F5** builds and runs without leaving the editor, and the output pane turns red
if the program leaked. **F6** cycles through compiler errors, jumping the cursor
to the offending line. **K** shows the docs for the word under the cursor. **Ctrl-N** completes from
your buffers, the symbols in the file and the builtin list. Highlighting knows
`skeleton`, `trait`, `choice`, `my.field` and every builtin.
Keys are vim's: `hjkl`, `dd yy p`, `u`/`Ctrl-R`, `/` search, counts, `:w :q :e`.

See `editor/README.md` for the full key map.

---

## The words

| concept | flowerzzz |
|---|---|
| class | `skeleton` |
| private | `hermetic` |
| public | `whory` |
| `this` | `my` |
| declare a variable | `exists` |
| loop over a collection | `forall x in ...` |
| counting loop | `forall i in range(a, b)` → `a … b-1` |
| run code on the way out | `defer { ... }` |
| run a call on a worker thread | `horseback f(x);` |
| collect its result later | `exists task t = horseback f(x);` … `wait(t)` |
| precondition / postcondition | `require e;` / `ensure e;` |
| import a file | `use "path.fz";` |
| interface | `trait Name { sig; }` |
| tagged union | `choice Name { Variant(...); }` |
| inspect a union | `match (x) { Variant(a) => ... }` |

Every declaration says which it is. A field is `hermetic` (sealed, reachable
only from the skeleton's own procedures) or `whory` (open). A procedure is
`whory` (callable from outside) or `hermetic` (callable only from other
procedures of the same skeleton). A skeleton is `whory` (nameable by any file
that uses this one) or `hermetic` (nameable only inside its own file).

**There is no default.** Leaving the word off is a compile error. A silent
default is a thing every reader has to remember; an explicit word is a thing
every reader can see.

## A whole program

```java
whory skeleton Dog {
    hermetic int age;          // sealed
    whory string name;         // open

    whory Dog(string n) {      // constructors take no return type
        my.name = n;
        my.age = 0;
    }

    whory birthday() : void {
        my.age = my.age + 1;
    }

    whory describe() : string {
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
whory add(int a, int b) : int {
    return a + b;
}
```

No keyword — a name, parameters, a colon, a return type, a body. **Omit the
return type and it is `bool`** (you get a compile error if the body doesn't
return one, so it can't silently drift).

## Types

`int` · `float` · `bool` · `string` · `void` · `T[]` · `map[K, V]` · any `skeleton`.

Arrays are always growable and may hold any type, including skeletons
(`Dog[]`). An empty array is `[]`, and it takes its element type from context —
`exists string[] xs = [];`, an argument, or a return — so there is no need to
make one and clear it. Bare `[]` where nothing says what it holds is a compile
error. `arr[i]`, `arr.len`, `arr.push(v)`, `arr.pop()`, `arr.insert(i, v)`,
`arr.remove(i)`, `arr.clear()`, `arr.reverse()`, `arr.contains(v)`,
`arr.index_of(v)`, and `arr.sort()` on `int[]`, `float[]` and `string[]`. Bounds
are checked at runtime and the program aborts with a file and line.

Also `arr.first()`, `arr.last()`, `arr.slice(a, b)`, `arr.count(v)`,
`arr.concat(other)`, `arr.copy()`, `arr.fill(v)`, `arr.unique()`,
`arr.shuffle()`, `arr.binary_search(v)` on a sorted `int[]` or `string[]`, and
`arr.sum()`/`arr.avg()`/`arr.min()`/`arr.max()` on `int[]` and `float[]`.
`first`, `last`, `min` and `max` abort on an empty array. `slice`, `concat` and
`copy` are refused on an array of skeletons — copying the pointers would give
you two owners of one object.

## Printing a skeleton: `to_string`

`print`, `println` and the builtin `to_string(x)` take an int, a bool, a
string or a float. For a skeleton they dispatch to the skeleton's own
`to_string(): string` — the format is the class's business, like `toString`
in Java:

```fz
whory skeleton Dog {
    hermetic string name;
    hermetic int age;
    whory Dog(string n, int a) { my.name = n; my.age = a; }
    whory to_string(): string {
        return my.name + " the dog, age " + to_string(my.age);
    }
}

exists Dog d = new Dog("Rex", 4);
println(d);                     // Rex the dog, age 4
exists string s = to_string(d); // same string, but owned by you
free(s);
free(d);
```

`to_string` must take no arguments, return a string, and be `whory` — every
caller of `print`, `println` or `to_string(x)` sits outside the skeleton, so a
`hermetic to_string` could never be reached and the compiler rejects it. An
object you cannot print from outside is useless,
and the body decides what it exposes. A skeleton without `to_string` is a
compile error that names the skeleton rather than a silent garbage print.
`println` frees the string it printed; `to_string(x)` hands ownership to you.

Skeletons nest: a field of skeleton type is owned by its parent, so
`free(kennel)` frees the `Dog` inside it, and freeing both is a double free.
`free` on a skeleton releases its string, array and map fields too.

## Maps

A map is a container, not a language feature with a life of its own. It has a
`len`, you `free` it, and it becomes C you could have written.

```java
exists map[string, int] tally;   // no initialiser: an empty map
tally.set("the", 1);
tally["cat"] = 3;                // m[k] = v is sugar for set
println(tally["the"]);             // 1
println(tally.get("nope"));        // 0     - zero value, not an error
println(tally.get_or("nope", -1)); // -1
println(tally.has("cat"));         // true
println(tally.len);                // 2

forall k in tally.keys() {       // keys() is a fresh string[] you own
    println(k + " -> " + tally[k]);
}
free(tally);
```

Keys are `int` or `string`. Values are `int`, `bool`, `float` or `string`.
Procedures: `set`, `get`, `get_or`, `has`, `remove`, `clear`, `keys`, `values`,
plus the field `len`.

`get` on a missing key gives the zero value — `0`, `false`, `0.0`, `""` — so
check with `has` when it matters. A string key or value is **copied into the
map**: the map owns its copy, you still own yours, and you still have to free
yours. `keys()` and `values()` hand you fresh arrays that you own and free.

Underneath it is open addressing with linear probing and power-of-two capacity,
growing at a load factor of 0.7. Numeric keys and values live in a `long` inside
the slot, so there is no boxing on the common path.

## Floats

A float literal always has a fractional part: `3.0` is a float, `3` is an int.

```java
exists float r = 2.5;
exists float area = 3.14159 * r * r;

println(7 / 2);          // 3      integer division
println(7 / 2.0);        // 3.5    float division
println(to_int(3.9));    // 3      truncates toward zero
println(to_float(7));    // 7      explicit widening
```

**Int widens to float automatically. Float never narrows to int.** Writing a
float into an int is a compile error, and `to_int(x)` is how you say you meant
it. That asymmetry is the whole rule — anything that loses information has to
be visible in the source.

## Strings

`+` joins a string with a string, an int, or a bool:

```java
println("x is " + 5);        // x is 5
println("ready: " + true);   // ready: true
```

`==` and `!=` compare contents, not pointers.

`s.len`, `s[i]` (one character, as a string), `s.substr(a, b)`,
`s.index_of(sub)`, `s.last_index_of(sub)`, `s.contains(sub)`, `s.starts_with(sub)`,
`s.ends_with(sub)`, `s.upper()`, `s.lower()`, `s.trim()`, `s.repeat(n)`,
`s.to_int()`. The free function `to_string(x)` takes an int, bool, float or
string, and `to_int(x)` is its mirror: a float truncates, a string is parsed
(leading and trailing blanks ignored), so `to_int("42")` is 42. A string that
is not a whole number aborts rather than returning a guess.

More, all as procedures on the string:

| procedure | gives you |
|---|---|
| `s.split(sep)` | `string[]` you own |
| `s.words()` | `string[]`, split on runs of whitespace |
| `s.lines()` | `string[]`, split on newlines (handles `\r\n`) |
| `s.chars()` | `string[]`, one character per element |
| `s.count(sub)` | how many non-overlapping times `sub` appears |
| `s.replace(a, b)` / `s.replace_first(a, b)` | every / the first occurrence |
| `s.strip_prefix(p)` / `s.strip_suffix(p)` | the string without `p` if it is there |
| `s.reverse()` / `s.capitalize()` | a new string |
| `s.is_empty()`, `s.is_digit()`, `s.is_alpha()`, `s.is_space()` | `bool` |
| `s.byte_at(i)` | the raw byte at `i` as an `int` 0-255, no allocation |
| `s.bytes()` | `int[]` of every byte, for base64, hashing and binary formats |

`split`, `join`, `replace`, `pad_left` and `pad_right` are also free functions;
the method form is sugar, and `string[].join(sep)` joins. `is_digit`,
`is_alpha` and `is_space` are true only when the string is non-empty and every
character passes. `char(n)` is the inverse of `byte_at`: it builds a one-byte
string from a value 0-255. Work in bytes (`byte_at`/`bytes`/`char`) when the
format is bytes — base64, hashes, binary headers — and in strings when the data
is text.

## Memory

This is the point of the language. There is no garbage collector and no
destructor that runs behind your back.

* `free(x)` frees a skeleton **and everything it owns** — its string fields, its
  array fields, its map fields, nested skeletons. One call.
* A skeleton's string, array and map fields start out **empty and usable**, so
  `my.counts.set(...)` works in a constructor that never touches the map.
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

**One value, one owner.** Handing an owned value to something else transfers or
copies it, so you never free it twice:

```java
exists string s = "a" + "b";
exists string[] xs = [s];   // the array takes a copy
free(xs);
free(s);                    // fine - s still owns its own string

exists Item it = new Item(1);
exists Item[] bag = [it];   // a skeleton has no cheap copy, so it moves
free(bag);
free(it);                   // error[FZ0003]: 'it' was handed to an array ...
```

Strings and arrays are copied in, because copying them is cheap. A skeleton is
moved instead, and the compiler refuses the second `free` rather than letting it
crash at run time. Same rule for `push`, `insert`, `set`, a field, and a plain
`exists b = a;`.

**A procedure that returns a field hands you a copy.** A parameter is borrowed;
a field is owned. So a getter cannot lend you what it does not own:

```java
whory skeleton Bag {
    hermetic Item slot;
    whory get_slot() : Item { return my.slot; }  // returns a deep copy of slot
    whory set_slot(Item it) : void {             // takes it over - do not free it
        my.slot = it;
    }
}
```

`b.get_slot()` gives you an `Item` you own and must free. `b.set_slot(x)` gives
`x` to the bag: the compiler will not let you free it afterwards. A skeleton is
only deep-copied at a `return` — containers still move, so nothing silently
duplicates a whole object graph when you fill an array.

## Standard library

Built in, always in scope, no declaration needed. If you define a procedure with
the same name, yours shadows the built-in.

Output is two procedures. `print(x)` writes one value and does **not** add a
newline; `println(x)` writes the same value followed by one. Both take an int,
a bool, a string, or a float:

```java
print("loading"); print("."); print(".");
println(" done");        // loading... done
```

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
to_int(float|string) -> int    to_float(int) -> float       fmod(float,float)

// rounding — six ways to land on an int, and one that stays a float
round(x) -> int        // nearest, exact halves away from zero
floor(x) -> int        // down
ceil(x)  -> int        // up
trunc(x) -> int        // toward zero, same as to_int
round_to(x, step) -> int      // nearest multiple of an int step
round_at(x, digits) -> float  // round to n decimal places, still a float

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
println(parts.len);        // 3
free(parts);             // frees the array and all three strings
```

See `examples/textstats.fz`.

## Diagnostics

Every diagnostic has a code, a location, a caret on the token that is wrong, and
then the part that matters: `= help:` lines that say what to write instead, and
`= note:` lines that explain why the rule exists.

```
error[FZ0002]: there exists no 'countt' here
  --> demo.fz:3:1
   |
 3 |   countt = 5;
   |   ^^^^^^ not found in this scope
   = help: did you mean 'count'?
   = help: to create it here, write `exists <type> countt = ...;`
   = note: a name is visible from the line that declares it onward, and only
           inside the block that declares it
```

The caret is labelled, so the underlined token says what is wrong with *it* and
not only with the file. Tabs are expanded before the caret is placed, so the
column is right in a tab-indented file too.

### It guesses what you meant

The common mistakes get named rather than reported. A declaration without
`exists` is the first thing anyone hits:

```
error[FZ0001]: a declaration needs `exists` before the type
  --> demo.fz:2:3
   |
 2 |   int x = 5;
   |   ^^^ missing `exists`
   = help: write `exists int x = ...;`
   = note: `exists` is what creates a variable - without it the compiler finds
           a type where a statement should begin
```

Misspelled names are matched against what is actually in scope - locals, then
procedures, skeletons, choices, traits and the builtins:

```
error[FZ0002]: skeleton 'Dog' has no field 'nmae'
  --> demo.fz:9:13
   |
 9 |   println(d.nmae);
   |             ^^^^ no such field
   = help: did you mean 'name'?
   = note: `Dog` has the fields name
```

The same happens for procedures (`did you mean 'speak'?`), skeletons
(`did you mean 'Dog'?`), free procedures, and array, string and map methods. Two
candidates read as `'a' or 'b'`, three as `'a', 'b' or 'c'`.

A call with the wrong number of arguments shows the signature it did not match:

```
error[FZ0003]: 'add' takes 2 argument(s), you gave 1
  --> demo.fz:4:11
   |
 4 |   println(add(1));
   |           ^^^ 1 given
   = help: the signature is `add(int a, int b): int`
```

A skeleton that does not satisfy a trait lists every reason, not just the first:

```
error[FZ0004]: 't' exists as Talker, but you gave it Dog
   = help: `Dog` cannot be used as `Talker` yet:
   = help:   - `Dog` has no procedure `speak`
   = note: a skeleton becomes usable as a trait once it has every procedure the
           trait lists, whory, with the same parameters and return type
```

### Warnings

Warnings never block a build and never change what is emitted. They run on every
compile, not only under `--audit`:

```
warning[FZ0008]: parameter 'b' is never used
  --> demo.fz:1:20
   |
 1 | whory f(int a, int b): int { return a; }
   |                    ^ never read
   = help: drop 'b' from the signature, or read it - every caller has to pass
           it either way
   = note: it is part of the signature of `f`
```

What is reported:

- a variable or parameter that is never read
- a statement after `return`, `break` or `continue` that can never run
- a name that shadows one declared further out
- an owned result (`split`, `join`, `read_line`, `to_string`, ...) thrown away
  instead of freed
- a hermetic procedure nothing in its own skeleton calls, which can never run

`-W` (or `--no-warn`) silences all of them; `--audit` prints them plus a count.
The pass is deliberately conservative: it walks expression and statement kinds it
does not model rather than pretending their names are unused, because a warning
that lies is worse than a warning that is missing.

### `fz --explain`

```
$ fz --explain FZ0003
FZ0003: types

A value has the wrong type for where it is being put. There is no implicit
conversion anywhere: an `int` is not a `float`, a number is not a `bool`, and a
variable keeps the type it was declared with.

  - `to_string(n)` turns a number into a string
  - `to_int(s)` turns a string into a number
  - `to_float(n)` turns an int into a float
  - a condition must be a `bool` - there is no truthiness
```

Every error ends with the code, so `fz --explain` is always one line away.

### Codes

| code | means |
| --- | --- |
| `FZ0001` | syntax - something is missing, doubled or out of order |
| `FZ0002` | names - unknown, duplicated, or not a member of what you used it on |
| `FZ0003` | types - wrong type for where the value is going |
| `FZ0004` | conformance - a value cannot be used as the type it is declared as |
| `FZ0005` | matching - a `match` does not cover every variant |
| `FZ0006` | ownership - something was leaked or freed twice |
| `FZ0007` | contracts - a `require` or `ensure` failed at run time |
| `FZ0008` | warnings - legal code that probably is not what was meant |

Runtime:
```
flowerzzz: index 5 out of bounds for length 1
  at a.fz:3
```

## Threads: horseback

`horseback` is the one word in the language that asks for a second thread, and
you have to say it. Everything you do not mark with it runs exactly as it did
before: on one thread, in order.

```
whory work(int n) : void { println("finished " + n); }

println("before");
horseback work(1);
horseback work(2);
println("after");
```

`after` prints without waiting. The call is copied into a job and handed to a
pool of `nproc` workers; whichever worker is free first takes it. `FZ_THREADS=4`
(or `fz --threads 4`) caps the pool. A program that never says `horseback`
never starts a thread and never pays for one — the pool is created on the first
job.

**Arguments are copied, never shared.** A `string`, an array, a map or a
skeleton is deep-copied into the job, so the caller keeps its own value and the
job owns its own. That is why there is no lock in user code and no race to
write: two jobs cannot see the same object. The cost is one copy per call.

**Results, if you want them.** As a bare statement `horseback` throws the handle
away, and an owned return value is freed by the job. Keep the handle and you can
collect the result:

```
whory square(int n) : int { return n * n; }

exists task t = horseback square(7);
println(to_string(wait(t)));     // 49
```

`wait` blocks only the thread that calls it, yields the procedure's return type,
and may be used once per task — a second `wait` on the same handle is a compile
error. A task of a `void` procedure is waited on as a statement, `wait(t);`. A
handle you never wait on is not a leak: the runtime frees the task and its result
after the queue drains.

**Nothing is dropped.** At the end of `main` the runtime waits for every job
still queued, joins the workers, and only then prints the leak report — so a
`horseback` call is never silently lost and the leak count stays honest.

`horseback` takes a procedure you wrote, not a builtin. `horseback print("x")`
is rejected; wrap it in a one-line procedure.

## Cleanup: defer

```
whory open_report(string name) : string {
    exists string path = name + ".txt";
    defer { println("closing " + path); }
    if (path == "") { return ""; }
    return path;
}
```

`defer` runs when the block is left, in reverse order, and it runs on `return`,
`break` and `continue` too. There is no cleanup runtime: the compiler emits the
deferred block at each exit path, so `--emit-c` shows you exactly where it runs.

## Contracts

```
whory safe_div(int a, int b) : int {
    require b != 0;
    ensure result >= 0;
    return a / b;
}
```

`require` checks on entry. `ensure` checks at every exit, and `result` names the
value being returned. `old(x)` in an `ensure` is the value a parameter had on
entry, so you can state the change a procedure made:

```
flowerzzz: require failed: b != 0
  at t_contract.fz:3
```

```java
whory deposit(int balance, int amount) : int {
    require amount >= 0;
    ensure result == old(balance) + amount;   // balance went up by exactly amount
    return balance + amount;
}
```

`old(x)` captures a parameter's entry value. It is restricted to parameters;
`old` on a local is a compile error, because a local has no entry value.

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

whory announce(Speaker s) : string {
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

whory area(Shape s) : float {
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

## Libraries

Full API reference: `docs/LIBS.md`, or `man fzlib`. Tests: `tests/t_libs.fz`.

`make install` copies them to `$PREFIX/share/flowerzzz/lib`, and `use`
finds them from anywhere — the including file's own directory wins, then
the compiler's `lib/`, then `$FZPATH`.

Everything under `lib/` is ordinary flowerzzz that compiles to the same auditable
C as the rest of your program. Nothing is a builtin, nothing is magic.

```
use "lib/strx.fz";
use "lib/jsonx.fz";
use "lib/httpx.fz";
```

A few are worth calling out.

**`jsonx`** keeps its values in a flat arena indexed by integer ids, with
children linked first/next, so there is no nested allocation to leak and one
`free` releases the whole document:

```java
exists Json j = new Json();
exists int root = j.parse("{\"name\":\"alpha\",\"n\":42}");
if (j.ok) {
    println(j.asString(j.get(root, "name")));   // alpha
    println(j.asInt(j.get(root, "n")));         // 42
}
println(j.emit(root));                          // round-trips
free(j);
```

**`httpx`** is a real HTTP client with no sockets and no FFI — it shells out to
`curl`. That is an honest trade: it needs curl installed, and it inherits
curl's TLS and proxy handling, which is usually what you wanted anyway.

```java
exists Resp r = get("https://example.com");
println(r.status, r.body);
println(r.header("content-type"));
free(r);
```

**`timex`** does calendar arithmetic through Howard Hinnant's civil-from-days,
so dates round-trip exactly and leap years, ISO week numbers and weekdays all
come out right without a lookup table.

**`b64x`** is limited to printable ASCII on purpose: flowerzzz cannot read a
character's code point and has no bitwise operators, so base64 is done through
a character table and arithmetic. Good for basic auth and text payloads, wrong
for binary.

### Ownership guarantees these libraries rely on

Four things about ownership are worth knowing before you write your own
library. Each of these used to be a trap; since 2.9 they are handled by the
compiler, so the safe thing and the obvious thing are now the same thing:

```java
// 1. assignment copies and releases the old value for you, and free() nulls
//    the variable it releases -- so freeing then reassigning is safe
free(s);
s = other;          // fine: free() set s to null, then s takes a copy of other

// 2. push and array stores take a copy; the variable keeps its own value
out.push(cur);      // cur is copied into the array; later changes do not touch it
cur = "new";        // out[last] is unchanged

// 3. an indexed character is an owned one-byte string -- free it like any
//    other string; use byte_at for a byte you do not want to allocate
string c = s[i];    // owned; free(c) when done
int b = s.byte_at(i);   // the raw byte as an int, no allocation

// 4. + copies both operands and returns a fresh owned string; it never
//    consumes them, so handing it an internal buffer is safe
return my.key[i];   // the caller gets a copy; my.key is untouched
```

## Proof checking

`lib/logic.fz` and `lib/zfc.fz` are a proof checker, not a prover. A formula is
an integer node id into a flat arena; a derivation is a list of steps the
checker validates. Nothing is evaluated, so nothing here can be "wrong about
the answer" — a step is either a well-formed inference or it is not.

```
use "lib/logic.fz";
use "lib/zfc.fz";

exists Form fm = new Form();
exists Proof p = new Proof();
p.installCore(fm);                    // the nine ZFC axioms and equality

exists int s1 = p.ax(axRefl(fm));     // A0. 0 = 0
exists int s2 = p.inst(fm, s1, 0, 300);
println(p.check(fm), p.report());
```

Five step kinds: `hyp`, `ax`, `mp`, `gen`, `inst`. A step may only cite earlier
steps, which is checked, not assumed.

`lib/hilbert.fz` supplies the inference axioms — `K`, `S`, double negation, and
the two quantifier schemas. Without them you cannot prove `P -> P`, because set
theory alone is not a logic. `examples/proof.fz` runs the textbook five-line
derivation of `P -> P`, walks an equality axiom down to an instance and back up
with generalisation, then tries a derivation whose last step does not follow:

```
1. P -> P
   valid derivation, 5 steps
   proved: (100 in 101 -> 100 in 101)
...
3. a derivation that does not follow
   step 4: the antecedent of step 3 is (...) but step 2 proves (...)
```

**The part that matters is substitution.** Replacing a free variable underneath
a quantifier that binds the replacement silently changes the formula's meaning,
and a checker that gets it wrong will happily accept a false proof. `subst`
renames the bound variable away first:

```
A101. 100 in 101        substituting 100 -> 101
A100001. 101 in 100001  what the checker produces
A101. 101 in 101        what a naive checker produces
```

Separation and Replacement take an arbitrary `phi`, so they are built on demand
and must be registered before they can be cited. Their binders come from a
fixed band (900–903) so rebuilding an instance yields a structurally identical
formula. Leibniz's substitution axiom works the same way.

**What this cannot do.** It proves that a derivation follows from the axioms.
It cannot prove the axioms are true, and by Gödel's second incompleteness
theorem it cannot prove ZFC is consistent — no checker can. Anyone claiming
otherwise is selling something.

## What's not in v3

No inheritance (composition only). No generics — an array's element type and a
map's key and value types are fixed at the declaration. Multidimensional arrays
(`int[][]`, `int[][][]`) are built from a generic nested container. No
`exists(x, type)` runtime test: types are static, so asking "is this an int" is
a question the compiler already answered, and a feature that always returns
true is not a feature.

No closures, so no `map` or `filter` on a collection — `forall` plus an
accumulator does the same job and says what it means. (`map` the type is a
container; `map` the verb is not a feature.) A map value cannot be an array or
another map: nesting containers means a nested free order, and the type tree
that `free` walks is deliberately flat. If you need that, put the array in a
skeleton and store the skeleton.
No inheritance: `trait` gives you the shared vocabulary without the vtable, the
slicing, or the destructor question. No generic *types* — a trait parameter is
monomorphised per concrete skeleton, but you cannot write `Box<T>`. No dynamic
dispatch anywhere: every call in the generated C is a direct call.

## Layout

```
flowerzzz.py          the compiler (lexer → parser → checker → C emitter)
fzfmt.py              the formatter behind `fz fmt`
fz                    wrapper script, symlinked into ~/.local/bin
runtime/fz_runtime.h  the C runtime: strings, arrays, maps, alloc registry, aborts
examples/             hello, loops, dog, strings, maps, tour, and more
tests/run_tests.sh    90 tests: behavioural runs (most with leak checks),
                      compile-time rejections, and the formatter's own suite
man/fz.1              the manual page (roff), also at ~/.local/share/man/man1
man/fzlib.7           every library procedure, in one page
docs/INTERNALS.md     how the compiler works, and where it is ugly
docs/LIBS.md          how the standard libraries are organised
tools/mkindex.py      builds index.json, which `fz search` reads
tools/release.py      packaging
```

The libraries in `lib/`, all found by `use` without a path:

```
logic.fz      formulas, capture-avoiding substitution, a derivation checker
zfc.fz        ZFC's nine axioms plus the Separation/Replacement/Leibniz schemas
hilbert.fz    a first-order proof calculus: K, S, double negation, quantifiers
strx.fz       case conversion, slug, truncate, wrap, Levenshtein, padding
fmtx.fz       thousands, money, byte sizes, ordinals, fixed decimals, durations
validx.fz     email, IPv4, hex colour, date, UUID, Luhn, phone, URL shape checks
mathx.fz      gcd, primes, binom, mod_pow, base conversion, roman numerals
algox.fz      take/drop/chunk/rotate, set algebra, percentile, stddev, moving average
timex.fz      calendar arithmetic, civil-from-days, ISO weeks, weekdays
pathx.fz      join/dirname/basename/ext/stem, normalisation
b64x.fz       base64 encode/decode and basic-auth headers
randx.fz      a seeded 32-bit LCG: shuffle, sample, uuid
csvx.fz       CSV with quotes and embedded commas
tablex.fz     box tables from a grid of strings
jsonx.fz      JSON parser and serialiser over a flat arena
httpx.fz      HTTP client over curl: GET, POST, headers, status
gfx.fz        a Canvas skeleton over the built-in SDL2 primitives (needs --gfx)
nnx.fz        a tiny neural network: neurons, layers, backprop
```

`examples/proof.fz` shows the proof libraries in use: `|- P -> P`, then a
rejected derivation.

Not in the repository, by choice: `assignments/` (teaching material),
`playground/` (browser toys), and `editor/fzide`. They live on the author's
disk and are ignored by git. The compiler does not need any of them.
