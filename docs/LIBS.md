# The flowerzzz libraries

Seventeen libraries under `lib/`, three of which are the proof checker. None of them is
a builtin: every one is ordinary flowerzzz that compiles to the same auditable
C as your own code. Read them, fork them, copy a function out — that is the
point of the language.

```
use "lib/strx.fz";
use "lib/jsonx.fz";
use "lib/httpx.fz";
```

Run everything here against `tests/t_libs.fz`, which exercises each library and
diffs the output.

## How `use` finds a library

`use` searches for the named file in this order:

1. the directory of the file doing the including — a project that ships its own
   copy of a library always gets that copy, never the installed one
2. the directory holding the compiler itself (the repo layout)
3. `lib/` beside the compiler
4. each directory in `$FZPATH`, colon-separated

So all of these work once `make install` has run:

```
use "lib/strx.fz";    // found in the installed library dir
use "strx.fz";        // same file, short form
use "./local.fz";     // next to your own source
```

To add your own library directory:

```
export FZPATH=$HOME/fzlibs:$FZPATH
```

`make install` puts the compiler in `$PREFIX/bin`, the runtime and all seventeen
libraries in `$PREFIX/share/flowerzzz/`, and the manual pages in
`$PREFIX/share/man/man1`. `$PREFIX` defaults to `~/.local`, so with
`~/.local/bin` on your `PATH` the libraries are available to every program you
write, anywhere, with no `-I` flag and no vendored copy.

Check it took:

```
$ fz --version
$ ls ~/.local/share/flowerzzz/lib/
```

---

## Ownership: read this first

Four rules govern every function in these libraries. They are not optional and
they are not obvious, because all four fail silently.

### 1. Assignment frees the old value

```java
string s = "a".copy();
free(s);            // wrong
s = "b".copy();     // double free: the assignment already freed it
```

`x = y` emits a free of `x` before storing `y`. Never free a variable you are
about to overwrite.

### 2. `push` stores an alias

```java
string[] out = [""];
out.clear();
string cur = "hello";
out.push(cur);      // stores the pointer, does not copy
cur = cur + " world";   // frees the old buffer the array still points at
```

If the variable will be reassigned, push a copy: `out.push(cur.copy())`.

### 3. An indexed character is a view

```java
string c = s[i];    // points into s's buffer
free(c);            // invalid free

string c = s.substr(i, i + 1);   // a real allocation you can free
```

### 4. `+` consumes its operands

Never return an internal buffer for the caller to concatenate:

```java
return my.key[i];          // caller does "x" + that -> buffer destroyed
return my.key[i].copy();
```

Two more facts worth knowing: `int` is 32-bit, so 64-bit constants wrap
silently; and `substr(a, b)` takes `(start, end)`, not `(start, length)`.

### The caller's contract

Every library function that returns a `string` or an array returns something
**you own**. Free it when you are done. Functions that return `int`, `float` or
`bool` return values and nothing to free.

---

## strx — strings

Case conversion, slugging, wrapping, distances, padding. The builtins already
cover `split`, `join`, `replace`, `trim`, `upper`, `lower`, `substr`,
`index_of`, `contains`, `starts_with`, `ends_with`, `repeat`, `count`.

| function | result |
|---|---|
| `repeat_n(s, n)` | `s` repeated `n` times |
| `pad_left(s, w, pad)` / `pad_right(s, w, pad)` | pad to width `w` |
| `center(s, w, pad)` | centred in `w` columns |
| `zfill(s, w)` | left-pad with `0` |
| `indent(s, n)` | every line prefixed with `n` spaces |
| `is_upper(s)` / `is_lower(s)` | true when cased and consistently so |
| `title(s)` | `the quick fox` → `The Quick Fox` |
| `snake(s)` | `helloWorldNow` → `hello_world_now` |
| `camel(s)` | `hello_world_now` → `helloWorldNow` |
| `pascal(s)` | `hello-world` → `HelloWorld` |
| `kebab(s)` | `HelloWorld` → `hello-world` |
| `slug(s)` | `Hello, World! 2026` → `hello-world-2026` |
| `split_words(s)` | words on space, `_`, `-`, and camel boundaries |
| `count_of(hay, needle)` | non-overlapping occurrences |
| `is_blank(s)` | whitespace-only |
| `truncate(s, n, ellipsis)` | cut to `n`, adding the ellipsis |
| `chomp(s)` | strip a trailing newline |
| `levenshtein(a, b)` | edit distance |
| `similarity(a, b)` | `0.0` identical … `1.0` unrelated |
| `wrap(s, width)` | greedy word wrap |

```java
exists string s = snake("helloWorldNow");
println(s);            // hello_world_now
free(s);
```

---

## fmtx — numbers for humans

There is no `printf` here, so this is the subset people actually reach for.

| function | result |
|---|---|
| `thousands(n)` | `1234567` → `1,234,567` |
| `fixed(x, places)` | round half away from zero, fixed decimals |
| `money(cents)` | `123456789` → `$1,234,567.89` |
| `bytes(n)` | `1536` → `1.5 KB` |
| `ordinal(n)` | `22` → `22nd` |
| `percent(x)` | `0.1234` → `12.34%` |
| `signed(n)` | `+5`, `-3`, `+0` |
| `duration(secs)` | `3725` → `1h 2m 5s` |
| `align(s, w, left)` | pad to width, either side |
| `cell(s, w, left)` | truncate then align, so columns never break |

```java
exists string m = money(123456789);
println(m);            // $1,234,567.89
free(m);
```

---

## validx — input shapes

Shape checks, not proofs of existence. A string that passes `is_email` is a
well-formed address; that does not make it deliverable.

| function | accepts |
|---|---|
| `is_digits_only(s)` | one or more digits |
| `is_hex_only(s)` | `0-9a-f` |
| `is_email(s)` | one `@`, dotted domain, 2+ letter TLD |
| `is_ipv4(s)` | dotted quad, 0–255, no leading zeros |
| `is_hex_color(s)` | `#rgb` or `#rrggbb` |
| `is_date_ymd(s)` | `YYYY-MM-DD`, calendar-plausible |
| `is_uuid(s)` | `8-4-4-4-12` hex |
| `luhn(s)` | passes the Luhn checksum |
| `is_phone(s)` | 7–15 digits once punctuation is stripped |
| `is_url(s)` | `http(s)://`, non-empty host |

```java
println(is_email("a.b@ex.com"));   // true
println(is_email("bad@@x"));       // false
```

---

## mathx — integers

| function | result |
|---|---|
| `gcd(a, b)` / `lcm(a, b)` | Euclid |
| `is_prime(n)` | trial division by odds |
| `primes_upto(n)` | `int[]`, sieve |
| `factorial(n)` / `fib(n)` | |
| `mod_pow(b, e, m)` | never holds `b^e` |
| `binom(n, k)` | multiplicative form |
| `digit_sum(n)` / `digit_count(n)` | |
| `reverse_int(n)` / `is_palindrome_num(n)` | |
| `to_base(n, base)` | 2–36, lowercase, handles negatives |
| `from_base(s, base)` | inverse |
| `to_roman(n)` | 1–3999, subtractive |
| `collatz_len(n)` | steps to 1 |
| `divisors(n)` | sorted, including `n` |
| `is_perfect(n)` | sum of proper divisors |
| `join_ints(a, sep)` | the builtin `join` is `string[]` only |

```java
exists string r = to_base(255, 16);
println(r);            // ff
free(r);
```

---

## algox — sequences

| function | result |
|---|---|
| `range_arr(a, b)` | `a … b-1` |
| `repeat_val(v, n)` | `int[]` |
| `take(a, n)` / `drop(a, n)` | prefix / suffix |
| `rotate(a, k)` | left by `k`; negative rotates right |
| `chunk(a, n)` | `int[][]` of runs of at most `n` |
| `intersect(a, b)` / `union_arr(a, b)` / `diff(a, b)` | set algebra on sorted input |
| `max_index(a)` / `min_index(a)` | |
| `longest_run(a)` | longest equal run |
| `kth_smallest(a, k)` | without mutating the input |
| `mean(a)` / `stddev(a)` | sample standard deviation |
| `percentile(a, p)` | nearest rank, `p` in 0–100 |
| `moving_avg(a, k)` | `float[]` |
| `zip_sum(a, b)` | elementwise, to the shorter |
| `flatten(grid)` | `int[][]` → `int[]` |
| `fz_sqrt(x)` | Newton's method, because libm is not linked |

---

## timex — calendar

Dates as `(year, month, day)` triples, converted through Howard Hinnant's
civil-from-days algorithm. No timezones: these are calendar dates, not
instants.

| function | result |
|---|---|
| `is_leap(y)` | |
| `days_in_month(y, m)` | |
| `day_of_year(y, m, d)` | 1-based |
| `days_from_civil(y, m, d)` | days since 1970-01-01 |
| `civil_from_days(z)` | `"YYYY-MM-DD"` |
| `weekday(y, m, d)` | 0 = Sunday |
| `weekday_name(y, m, d)` | `"Monday"` |
| `days_between(...)` | signed |
| `add_days(y, m, d, n)` | `"YYYY-MM-DD"` |
| `iso_week(y, m, d)` | 1–53, Monday-based |

```java
exists string d = add_days(2026, 12, 7, 30);
println(d);            // 2027-01-06
free(d);
```

---

## pathx — paths

String surgery, not filesystem access. Nothing here touches disk.

| function | result |
|---|---|
| `join(dir, name)` | one separator, never doubled |
| `dirname(p)` / `basename(p)` | |
| `ext(p)` / `stem(p)` | extension with its dot / name without |
| `is_absolute(p)` | |
| `normalize(p)` | collapse `//`, resolve `.` and `..`, keep leading `/` |
| `depth(p)` | non-empty components |
| `with_suffix(p, sfx)` | `c.txt` → `c_1.txt` |

```java
exists string p = normalize("/a//b/../c/./d");
println(p);            // /a/c/d
free(p);
```

---

## b64x — base64

flowerzzz cannot read a character's code point and has no bitwise operators, so
this works through a 95-character printable-ASCII table and arithmetic. That is
enough for what base64 is reached for here — basic auth, data URLs of text — and
it is honest about the limit: **bytes outside printable ASCII are not encoded
correctly.** Use it for text, not binary.

| function | result |
|---|---|
| `encode(s)` | standard base64 with padding |
| `decode(s)` | inverse |
| `basic_auth(user, pass)` | `"Basic …"` header value |

```java
exists string h = basic_auth("user", "pass");
println(h);            // Basic dXNlcjpwYXNz
free(h);
```

---

## randx — reproducible randomness

A 32-bit LCG. Three lines, seedable, replayable. **Not cryptographic** — never
use it for anything secret. Being able to seed it and get the same sequence
twice is the entire point.

```java
skeleton Rand {
    Rand(int seed);
    int next();
    int between(int lo, int hi);
    float unit();          // 0.0 … 1.0
    bool chance(float p);
    shuffle(int[] a);      // Fisher-Yates, in place
    int[] sample(int[] a, int n);
    string uuid();         // UUID-shaped, not from entropy
}
```

```java
exists Rand r = new Rand(42);
println(r.between(1, 100));    // same two numbers every run
free(r);
```

---

## csvx — CSV

RFC-4180 style: quoted fields, embedded commas, doubled quotes for a literal
quote.

| function | result |
|---|---|
| `parse(text)` | `string[][]`, one entry per record |
| `split_row(line)` | one record's fields |
| `field(s)` | quote only when needed |
| `to_csv(rows)` | `string` |

```java
exists string[][] rows = parse("a,b\n1,\"x,y\"\n");
println(rows[1][1]);   // x,y
free(rows);
```

---

## tablex — box tables

| function | result |
|---|---|
| `render(rows, header)` | a `+---+` boxed table |
| `column_width(rows, col)` / `columns(rows)` | |
| `hline(widths, l, m, r)` | a separator rule |

```java
exists string[][] g = [["name", "n"], ["alpha", "1"]];
exists string t = render(g, true);
println(t);
free(t); free(g);
```

```
+-------+---+
| name  | n |
+-------+---+
| alpha | 1 |
+-------+---+
```

---

## jsonx — JSON

Values live in a flat arena indexed by integer ids, with children linked
first/next. There is no nested allocation to get wrong, and one `free` releases
the whole document. This is the same trick `lib/logic.fz` uses for formulas.

```java
skeleton Json {
    Json();
    int  parse(string text);          // returns the root id
    bool ok;                          // parse succeeded
    string err;                       // and why, if not

    int  get(int obj, string key);    // -1 when absent
    int  at(int arr, int index);      // -1 when absent
    int  count(int arr);

    string asString(int v);
    float  asNumber(int v);
    int    asInt(int v);
    bool   asBool(int v);

    string emit(int v);               // back to text
}
```

Kinds are `0 null`, `1 bool`, `2 number`, `3 string`, `4 array`, `5 object`.

```java
exists Json j = new Json();
exists int root = j.parse("{\"name\":\"alpha\",\"n\":42,\"tags\":[\"a\",\"b\"]}");
if (j.ok) {
    println(j.asString(j.get(root, "name")));       // alpha
    println(j.asInt(j.get(root, "n")));             // 42
    println(j.count(j.get(root, "tags")));          // 2
    exists string out = j.emit(root);
    println(out);                                    // round-trips
    free(out);
}
free(j);
```

`asString` returns a copy, so it is safe to concatenate.

---

## httpx — HTTP client

flowerzzz has no sockets and no FFI, but it can run a process — so this is a
real HTTP client built on `curl`. That is an honest trade: it depends on curl
being installed, and it inherits curl's TLS and proxy behaviour, which is
usually what you wanted anyway.

```java
skeleton Resp {
    int    status;
    string headers;
    string body;
    string error;      // non-empty when curl itself failed

    bool   ok();                       // 2xx
    string header(string name);        // case-insensitive, or ""
}
```

| function | result |
|---|---|
| `get(url)` | `Resp` |
| `get_with(url, headers)` | with request headers |
| `post_json(url, json)` | `Content-Type: application/json` |
| `post_form(url, params)` | `map[string, string]`, url-encoded |
| `url_encode(s)` | percent-encoding |
| `query(params)` | `a=1&b=2` |

```java
exists Resp r = get("https://example.com");
if (r.ok()) {
    println(r.status);                  // 200
    println(r.header("content-type"));
    println(r.body);
}
free(r);
```

`Resp` is a skeleton: `free(r)` releases `headers`, `body` and `error` with it.
Do not free them separately.

---

## nnx — neurons and backprop

A tiny neural network. No tensor type, no autodiff: every matrix is a flat
`float[]` and every gradient is written out by hand. That is the point.

| function | result |
|---|---|
| `sigmoid(z)` / `dsigmoid(a)` | `1/(1+e^-z)`, and `a*(1-a)` from the output |
| `nn_zeros(n)` / `nn_random(n, scale)` | a fresh owned `float[]` |
| `nn_dot(x, w)` | raw weighted sum, no bias |
| `neuron(x, w, b)` | one unit: `sigmoid(dot(x,w) + b)` |
| `nn_layer(x, W, b, n_out)` | `n_out` neurons over one input; `W` row-major |
| `nn_forward2(x, W1, b1, W2, b2, h)` | `n_in -> h -> 1` forward pass |
| `nn_train_step(...)` | one SGD step, mutates the weights, returns the loss |
| `nn_train_xor(epochs, h, lr)` | trains 2->h->1 on XOR, returns the final loss |
| `nn_xor_table(...)` | the four XOR predictions as a string |

`W` is row-major: neuron `j` owns `W[j*n_in .. j*n_in+n_in-1]`. Everything
returned is owned — `free()` it.

```java
use "../lib/nnx.fz";

seed(7);                                   // reproducible weights
exists float loss = nn_train_xor(20000, 4, 4.0);
println("converged: " + to_string(loss < 0.001));
```

Use `h >= 3`. With `h == 2` some seeds settle into the symmetric local minimum
where both hidden units stay identical and the loss sticks at 0.0625 — a real
property of the problem, not a bug in the library.

`examples/xor.fz` keeps the weights and prints the trained predictions:

```
target   : 0  1  1  0
predicted: 0.0017  0.9969  0.9962  0.0052
```

A single neuron cannot produce that pattern — XOR is not linearly separable.
The hidden layer is doing the work.

---

## gfx — a real window

The only library that needs something the compiler does not link by default.
Build with `--gfx` or the compiler refuses the program by name:

```
fz game.fz --gfx --run
```

That flag does exactly two things: defines `FZ_GFX`, which unmasks the SDL2
block in `fz_runtime.h`, and appends `-lSDL2` to the gcc line. Without it the
link line is unchanged, so a program that never opens a window is still linked
against libm and nothing else.

**Backends are chosen at run time by SDL**, so one binary covers four cases:

| environment | driver |
|---|---|
| Xorg on a desktop | `x11` |
| Wayland, native | `wayland` — no XWayland |
| bare console, no compositor | `KMSDRM` |
| no display at all | `offscreen` (set `SDL_VIDEODRIVER=offscreen`) |

`offscreen` is how the test suite runs `t_gfx` — same renderer, same draw
calls, no monitor.

```fz
use "../lib/gfx.fz";

exists Canvas c = new Canvas(640, 480, "hello");
if (c.ok()) {
    c.clear(12, 14, 24);
    c.rect(100, 100, 64, 64, 255, 96, 48);
    c.line(0, 0, 639, 479, 90, 200, 255);
    c.present();
    c.delay(16);
}
c.end();
free(c);
```

| method | does |
|---|---|
| `ok()` | `bool` — did the window open |
| `width()` / `height()` | `int` — live size, changes on resize |
| `clear(r,g,b)` / `clear_a(r,g,b,a)` | fill the frame |
| `rect(x,y,w,h,r,g,b)` / `rect_a(...)` | fill a rectangle |
| `pixel(x,y,r,g,b)` | one pixel |
| `line(x1,y1,x2,y2,r,g,b)` | one-pixel line |
| `present()` | show the frame — nothing appears before this |
| `delay(ms)` | sleep and yield to the compositor |
| `now()` | `int` ms since the canvas opened, monotonic |
| `key()` | `int` — `0` nothing, `-1` quit, else an SDL keycode |
| `quit()` | `bool` — a quit has been requested |
| `end()` | destroy everything, safe to call twice |

Colours are 0-255 per component and alpha is honoured. The handle is an `int`,
not a pointer, so it cannot be double-freed and costs the checker nothing.

**Two things that will bite you.** Nothing is visible until `present()`. And a
loop with no `delay` pegs a core and gets treated as hung by most compositors —
`now()` exists so you can pace yourself properly:

```fz
exists int next = c.now();
while (!c.quit()) {
    // ... update and draw ...
    c.present();
    next = next + 16;                 // 60 Hz
    exists int wait = next - c.now();
    if (wait > 0) { c.delay(wait); }
    if (c.key() == -1) { break; }
}
```

## The proof trio

Not utilities — this is the checker, and `examples/proof.fz` is how it is used.

| file | contents |
|---|---|
| `lib/logic.fz` | formulas as a flat arena; `impl`, `neg`, `all`, `subst`, `same`, `str` |
| `lib/zfc.fz` | ZFC's nine axioms plus the Separation, Replacement and Leibniz schemas; `Proof` with `ax`, `mp`, `gen`, `inst`, `check` |
| `lib/hilbert.fz` | the inference axioms — K, S, double negation, two quantifier schemas |

Set theory alone is not a logic: you cannot prove `P -> P` from the axioms of
ZFC without `hilbert.fz`, because there is no rule that says so. That file is
what closes the gap.

---

## Writing your own

The pattern every library follows:

```java
// lib/mine.fz - one sentence on what this is for.
//
//   use "mine.fz";

// returns a string you own
shout(string s) : string {
    exists string up = s.upper();
    exists string r = up + "!";
    free(up);
    return r;
}

// returns a value: nothing to free
length_of(string s) : int {
    return s.len;
}
```

Then `use "lib/mine.fz";` and `free()` what you are given.

Check your work with the leak report — it is on by default:

```
$ fz program.fz --run
...
flowerzzz: 4 leaked allocation(s) - you forgot free():
  string.body at 0x...
```

That report is the reason this language exists. Use it.
