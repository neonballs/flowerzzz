# The flowerzzz libraries

Twenty-six libraries under `lib/`, three of which are the proof checker. None of
them is a builtin: every one is ordinary flowerzzz that compiles to the same auditable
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

### 1. Assignment releases the old value, and `free` nulls

```java
string s = "a".copy();
free(s);            // s is now null
s = "b".copy();     // fine: nothing left to release
free(s);
```

`x = y` releases whatever `x` held before it stores `y`, and `free(x)` also sets
`x` to null. So overwriting without freeing is correct, and freeing then
assigning is safe too. The one thing that leaks is forgetting to free the last
value.

### 2. `push` copies a variable, consumes a temporary

```java
string[] out = [];
string cur = "hello".copy();
out.push(cur);          // copies: the array owns its own "hello"
cur = cur + " world";   // fine, out[0] is still "hello"
free(cur);              // and `cur` is still yours to free
free(out);

out.push("x" + "y");    // a temporary is moved, not copied: do not free it
```

So: push an lvalue and you keep ownership of the original; push a call result or
a concatenation and the array takes it. Never push a borrowed parameter and then
free it — the array copied it, but the variable was never yours to free.

### 3. An indexed character is a one-character string

```java
string c = s[i];                // a real allocation, you own it
free(c);                        // correct, and `s` is untouched
```

`s[i]` copies one byte out. It is a tiny allocation, so it is cheap but not
free: freeing it is required, not optional, and it does not affect `s`.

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

RFC 4180 as a character-level state machine: quoted fields, doubled quotes for a
literal quote, embedded commas and embedded newlines, LF or CRLF line endings.
Blank lines are skipped.

| function | result |
|---|---|
| `parse(text)` | `string[][]`, one entry per record |
| `split_row(line)` | one record's fields |
| `field(s)` | quote only when needed |
| `to_csv(rows)` | `string`, `\n` between records |
| `to_csv_crlf(rows)` | `string`, `\r\n` between records |
| `column_index(header, name)` | column position, `-1` if absent |
| `row_cell(row, col)` | one cell, `""` if the row is short |
| `row_map(header, row)` | `map[string, string]` of name to value |
| `free_rows(rows)` | release a parsed document |

`row_cell` is not called `cell` because `fmtx` already owns that name, and two
`overt` procedures of the same name in one program is a compile error.

```java
exists string[][] rows = parse("name,age\n\"Doe, Jane\",42\n");
println(rows[1][0]);                       // Doe, Jane
exists int age = column_index(rows[0], "age");
exists string a = row_cell(rows[1], age);
println(a);                                // 42
free(a);

exists string out = to_csv(rows);          // re-quotes only what needs it
free(out);
free_rows(rows);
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

## tui1 — terminal UI

Colour, cursor movement, boxes, progress bars, spinners and prompts. Two ways to
colour text: the code itself (`ansi_red()`, an owned string) or the text already
wrapped (`red("hi")`). Everything that returns a string is owned — `free()` it.
Everything that prints allocates nothing for you. Skeletons own their fields:
`free(bar)` when done.

| function | result |
|---|---|
| `ansi_red()` … `ansi_bright_white()`, `ansi_bg_*()` | the SGR escape as an owned string |
| `sgr(n)`, `fg256(n)`, `bg256(n)`, `rgb(r, g, b)`, `bg_rgb(r, g, b)` | any code, 256-colour or 24-bit |
| `paint(code, text)`, `bold/dim/italic/underline/reverse/red/…` | text wrapped in the code + reset |
| `strip_ansi(s)`, `visible_len(s)` | ANSI-aware measuring |
| `truncate_visible(s, w, ell)`, `pad_visible_right/left(s, w)`, `center_text(s, w)` | ANSI-aware cutting and padding |
| `cursor_up/down/left/right(n)`, `move_to(r, c)`, `clear_line()`, `clear_screen()`, `alt_screen_on/off()` | cursor and screen |
| `badge_line(tag, code, msg)`, `badge(...)`, `ok/warn/err/info/note/debug(msg)` | tagged status lines |
| `hrule(w)`, `divider(label, w)`, `kv(key, val, key_width)` | rules and aligned key/value lines |
| `box_text(title, lines)`, `box_lines(title, lines)`, `box(title, body)`, `banner(title, sub)` | boxes and banners |
| `progress_line(label, cur, total, w)`, `percent(cur, total)` | a bar as a plain string |
| `ProgressBar(label, total, w)` | skeleton: `render`, `render_at`, `tick`, `inc`, `finish`, `set_chars`, `set_accent`, `set_row` |
| `PacmanBar(label, total, w)` | skeleton: the Arch ILoveCandy bar (`C`/`c` chomping through `o` pellets) |
| `Spinner(label)` | skeleton: `step`, `spin(n)`, `done(msg)`, `fail(msg)`, `set_preset("dots"|"arc"|"clock")` |
| `ask(msg)`, `ask_default(msg, def)`, `prompt_int(msg, lo, hi)` | prompts; the answer is owned |
| `confirm(msg)` `[y/N]`, `confirm_yes(msg)` `[Y/n]` | yes/no |
| `select_menu(title, options)` | numbered menu, returns the 0-based index |
| `checklist_text(title, items, states)`, `checklist(...)` | `[X]` / `[ ]` lines |
| `tui_demo()` | a tour of the whole file |

Bars and spinners draw at an absolute row with one `\x1b[row;1H\x1b[2K` write, so
several can run at once without tearing each other's lines — give each its own
`set_row(n)`.

```java
use "lib/tui1.fz";

exists ProgressBar bar = new ProgressBar("render", 4, 20);
bar.set_row(2);
bar.render(2);                    // 50%
free(bar);

exists Spinner sp = new Spinner("thinking");
sp.set_preset("arc");
sp.spin(2);
sp.done("done");                  // clears the line, prints [OK]
free(sp);

println(progress_line("load", 3, 4, 20));   // a plain owned string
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
    int  path(int root, string p);    // "a.b[0]" -> id, -1 if missing

    string[] keys(int obj);           // object keys, caller frees
    bool     has(int obj, string k);
    string   typeName(int v);         // "null" "bool" "number" "string" "array" "object"
    bool     isNull(int v);

    string asString(int v);
    float  asNumber(int v);
    int    asInt(int v);
    int64  asInt64(int v);
    bool   asBool(int v);

    string emit(int v);               // compact text
    string pretty(int v);             // two-space indent, multi-line

    string errWhere();                // "line 3, column 7: expected ':'"
    int    errLine();
    int    errCol();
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
    println(j.asString(j.path(root, "tags[1]")));   // b
    exists string out = j.pretty(root);
    println(out);
    free(out);
} else {
    println(j.errWhere());
}
free(j);
```

`asString` returns a copy, so it is safe to concatenate.

### Building a document

```java
exists Json j = new Json();
exists int obj = j.newObject();
exists int tags = j.newArray();
j.append(tags, j.mkString("a"));
j.append(tags, j.mkInt(2));
j.append(tags, j.mkBool(true));
j.append(tags, j.mkNull());
j.put(obj, "name", j.mkString("alpha"));
j.put(obj, "tags", tags);
j.putInt(obj, "n", 42);

exists string text = j.emit(obj);    // {"name":"alpha","tags":["a",2,true,null],"n":42}
free(text);
free(j);
```

`mkString` copies its argument; the ids all belong to the same arena, so one
`free(j)` releases the tree. `putString`, `putInt` and `putBool` are the
shorthands.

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

## audiox — audio without a sound card

A sample is a plain `int[]` of signed 16-bit mono values, one per frame. Every
call is a pure operation on those arrays, so the whole library runs headless —
no device, no threads, no window — and any buffer can be written to a `.wav`
or handed to something else.

```fz
use "../lib/audiox.fz";

exists int RATE = 44100;
exists int[] note = ax_osc(RATE, ax_hz(69.0), RATE, 0, 26000);   // 1s of A4
ax_apply_env(note, 0.01, 0.1, 0.6, 0.25, RATE);
ax_normalize(note, 30000);
ax_save_wav("/tmp/a4.wav", note, RATE);
```

| group | calls |
|---|---|
| oscillators | `ax_sine(rate, hz, n)`, `ax_square`, `ax_saw`, `ax_tri`, `ax_noise(n, seed, amp)`, `ax_osc(rate, hz, n, wave, amp)` |
| envelopes | `ax_apply_env(s, attack, decay, sustain, release, rate)` — linear ADSR in place, seconds |
| gain | `ax_apply_gain(s, g)`, `ax_normalize(s, peak)`, `ax_fade(s, seconds, rate)` |
| combining | `ax_mix(a, b)`, `ax_concat(a, b)`, `ax_overlay(a, b, at)`, `ax_chord(rate, hz[], n, wave, amp)`, `ax_melody(rate, midis[], each, gap, wave, amp)` |
| effects | `ax_lowpass(s, alpha)`, `ax_highpass(s, alpha)`, `ax_echo(s, delay, feedback, repeats)` |
| I/O | `ax_save_wav(path, s, rate)`, `ax_load_wav(path)`, `ax_peak(s)`, `ax_seconds(s, rate)` |
| helpers | `ax_hz(midi)`, `ax_silence(n)`, `ax_clamp16(v)`, `ax_wave(phase, wave)` |

`wave` is `0` sine, `1` square, `2` sawtooth, `3` triangle. `ax_hz(69.0)` is
440.0. `ax_noise` is a seeded LCG, so a seed always paints the same noise.
`ax_apply_env` never lets the release run past the end of the buffer.

WAV support is 16-bit mono PCM both ways. `ax_load_wav` walks the chunks
properly, so a file with something between `fmt ` and `data` still loads; a
non-WAV comes back as an empty buffer rather than an error.

## fz3d — textures

`fz3d.fz` has a `Texture` (a `pixels` array of packed 0xRRGGBB ints plus a
`wrap` mode) and a perspective-correct textured rasterizer. Textures need no
window — only the rasterizer does.

```fz
use "../lib/fz3d.fz";

exists Texture brick = tex_bricks(64, 64, 8, 170, 82, 58, 58, 54, 50, 2);
exists Mesh cube = make_cube();
cube.box_uv(0.5);                                  // one-call UVs, box-projected
ren.render_mesh_tex(cube, mat4_mul(cam.view(), model), brick);
```

UVs are per triangle corner (`mesh.tri_uvs`, six floats per triangle) rather
than per vertex, because a cube shares vertices between faces. `mesh.box_uv(scale)`
projects each triangle along its dominant axis; `mesh.add_tri_uv(...)` adds one
triangle with explicit coordinates for an `.obj` that carries `vt` pairs.
Generators: `tex_checker`, `tex_stripes`, `tex_bricks`, `tex_noise`,
`tex_gradient`, `tex_grid`. I/O: `save_ppm` / `load_ppm` / `is_ppm`.

## fz3d2 — 3D in one object

`fz3d2.fz` is the layer over `fz3d`. One `World` owns the window, the renderer,
the camera, the colliders and the clock. It `use`s `gfx.fz` and
`fz3d.fz` itself, so it is the only line you need.

```fz
use "../lib/fz3d2.fz";

exists World w = new World(960, 600, "world");
w.add_floor(40.0, 70, 74, 86);                         // solid, top at y = 0
w.add_box(0.0, 0.5, 2.0, 1.0, 1.0, 1.0, 200, 90, 90);  // crate: seen and solid
while (w.tick()) { w.show(); }                         // the whole loop
w.close();
free(w);
```

There is no player. No body, no velocity, no gravity, no jump, no WASD, no key
bindings — a `World` is a window, a camera and a clock, and you move the camera
yourself by writing `w.cam.x/y/z` or calling `place_cam(...)`. Escape quits.
The one thing that moves on its own is the view, and only after
`w.enable_look()`: then a held mouse button (or `capture_mouse(true)` for
pointer capture) turns the camera. `tick()` returns a `bool`; it measures `dt`,
syncs the colliders, applies mouse look and clears. `show()` draws every box
you added, presents, and sleeps `frame_ms`.

| field | default | meaning |
|---|---|---|
| `mouse_look` | false | true = the mouse turns the camera; set by `enable_look()` |
| `mouse_locked` | false | true = pointer captured, look with plain movement |
| `mouse_sens_x` / `mouse_sens_y` | 0.0025 | radians per pixel, signed (negate to invert) |
| `frame_ms` | 0 | sleep per frame; 0 = vsync-paced |

World building: `add_box(x, y, z, w, h, d, r, g, b)` (centred, FULL size),
`add_floor(size, r, g, b)`, `add_wall(x, z, w, h, r, g, b)`. Each returns an
index into `w.boxes`; boxes are plain numbers, so `w.boxes[id].y = 3.0` moves it
and the collider follows on the next tick, `visible = false` hides it,
`solid = false` parks its collider out of reach. Colliders are plain
`Entity3D`s in `w.solids` / `w.prop_solids`; nothing in fz3d2 reads them, they
are there for your own collision (`push_out_of` from `fz3d.fz`).

Drawing: `draw_box` / `draw_box_yaw` (one box for this frame, not in the world,
no allocation), `text`, `rect`, `set_sky`, `set_light`, `set_fov`. Input:
`held(name)` / `pressed(name)` / `mouse_down()` / `mouse_left()` / `mouse_right()`,
with names `"a"`..`"z"`, `"0"`..`"9"`, `"space"`, `"escape"`, `"enter"`, `"tab"`,
`"backspace"`, `"shift"`, `"ctrl"`, `"up"`, `"down"`, `"left"`, `"right"`;
`key_code(name)` gives the SDL number. Camera: `w.cam.x/y/z/yaw/pitch` are
yours, plus `teleport`, `look_at`, `clamp_pitch`. Positive pitch looks DOWN.

Nothing here returns a `Mesh`, a `Mat4` or a `Vec3`, so there is nothing to
free but the `World` itself.

## flagx — command-line flags

```java
skeleton Flags {
    bool     has(string name);                       // --verbose, -v
    string   get(string name, string fallback);      // --out=x, -o x
    string[] positional();                           // everything else
    bool     ok();
    string   error();                                // "" when ok
}
Flags parse_flags(string[] argv, string[] value_options);
```

`value_options` names the options that take a value, without dashes. `--` stops
option parsing; `-abc` is three flags. A missing value is recorded in `error()`
rather than aborting.

```java
exists Flags f = parse_flags(args(), ["out", "o"]);
if (!f.ok()) { println(f.error()); return; }
if (f.has("v")) { println("verbose"); }
exists string out = f.get("out", "a.txt");
free(out);
free(f);
```

`get` returns a copy you free; `positional()` returns an array you free.

---

## fsx — filesystem

| function | result |
|---|---|
| `exists_path(path)` | `bool` |
| `is_file(path)` / `is_dir(path)` | `bool` |
| `file_size(path)` | `int64`, `-1` if not a file |
| `mkdir_p(path)` | `bool` |
| `remove_path(path)` | `bool`, `rm -rf` |
| `list_dir(dir)` | `string[]`, caller frees |
| `temp_file(prefix)` | `string`, caller frees and deletes |

Every path is single-quote escaped before it reaches the shell, so spaces,
quotes and `$` are safe.

```java
exists string t = temp_file("work");
println(to_string(file_size(t)));
remove_path(t);
free(t);
```

---

## testx — assertions and a test suite

```java
assert_true(cond, msg);        assert_false(cond, msg);
assert_eq_int(a, b, label);    assert_eq_i64(a, b, label);
assert_eq_str(a, b, label);    assert_near(a, b, eps, label);

skeleton TestSuite {
    TestSuite(string name);
    void pass(string case_name);
    void record_fail(string case_name, string reason);
    bool summary();            // prints "name: p/t passed", true when clean
}
```

Assertions raise through `fail()`, so a case wraps in `try`/`catch`. `catch`
binds a name and nothing else — `catch (e)`, not `catch (string e)`.

```java
exists TestSuite s = new TestSuite("math");
try { assert_eq_int(add(2, 2), 4, "add"); s.pass("add"); }
catch (e) { s.record_fail("add", e); }
exists bool clean = s.summary();
free(s);
```

---

## urlx — URLs and percent encoding

```java
skeleton Url {
    string scheme, host, path, query, fragment;
    int    port;                                    // 0 when absent
    map[string, string] query_params();             // caller frees
}
Url    parse_url(string raw);
string url_encode(string s);       // unreserved characters pass through
string url_decode(string s);       // "+" is a space, %XX decoded
```

`parse_url` handles `https://host:8080/p?q#f`, scheme-less paths, and `mailto:`
style schemes. A port is only taken when it is all digits, so `mailto:x@y.z`
does not become host `mailto` port `x@y.z`.

```java
exists Url u = parse_url("https://example.com:8080/a/b?x=1&y=hi%20there#top");
println(u.host);                                  // example.com
exists map[string, string] q = u.query_params();
exists string y = q.get_or("y", "");
println(y);                                       // hi there
free(y); free(q); free(u);
```

`httpx` uses `url_encode` from here rather than keeping a second copy.

---

## poolx — parallel fan-out over horseback

| function | result |
|---|---|
| `par_sum_int(xs)` | `int64` |
| `par_sum_float(xs)` | `float` |
| `par_max_int(xs)` / `par_min_int(xs)` | `int` |
| `par_count_int(xs, needle)` | `int` |
| `optimal_workers(n)` | worker count, capped at `pool_threads()` |
| `chunk_bounds(n, workers)` | `int[]` of slice boundaries |

Each worker reads a disjoint slice and the array is handed over by reference —
the 5.2.0 shared-array path — so nothing is copied per worker. Fan-out only pays
off on large arrays or expensive per-element work; a few hundred ints are faster
in a plain loop.

```java
exists int[] xs = [];
forall i in range(0, 1000000) { xs.push(i); }
println(to_string(par_sum_int(xs)));    // 499999500000
free(xs);
```

A `task[]` passed in as a parameter cannot be waited on — `wait` needs a variable
it can mark consumed — so build and drain the jobs in the same procedure. The
header of `lib/poolx.fz` has a worked example for a custom worker.

---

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
