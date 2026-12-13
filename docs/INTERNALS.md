# How flowerzzz actually works

You asked for the fancy stuff. This is the honest tour: four passes, one file,
no magic. Everything here is verifiable by reading `flowerzzz.py` — about 1,300
lines, of which roughly 200 are the lexer, 450 the parser, and 600 the checker
and emitter fused together.

The single most important design decision in the whole compiler is that
**there is no intermediate representation**. The checker walks the parse tree and
writes C as it goes. A separate IR would buy optimisations we do not want and
cost clarity we do want.

---

## Pass 1 — the lexer

`lex(src, fname)` returns a flat list of `(kind, value, line)` triples. Six
kinds: `KW`, `ID`, `INT`, `STR`, `P`, `EOF`.

There is no separate "identifier table". A keyword is recognised by membership in
a set at scan time, so `skeleton` is a `KW` and `skel` is an `ID`, and nothing
downstream has to re-decide.

Three details that matter:

**Strings are decoded at lex time, not at emit time.** `"a\nb"` becomes the
two-character-plus-newline string `a\nb` in the token. Escapes are validated
here, so `"\q"` fails with `unknown escape \q` pointing at the right line rather
than producing a weird C string literal three passes later.

**Comments are stripped by the scanner, not by a preprocessor pass.** A `//`
comment skips to the newline; a `/* */` comment counts newlines as it skips so
line numbers stay true. The `line` counter is incremented inside the skip, which
is the bug you write once and then never again.

**Compound assignment does not exist as an operator.** `+=`, `-=`, `*=`, `/=`
and `%=` are lexed as two-character tokens, then *desugared in the parser*:
`x += e` becomes `Assign(target=x, value=Bin('+', Var(x), e))`. Codegen never
learns about them. That is deliberate — the ordinary `+` path already knows how
to concatenate strings, so `s += "more"` allocates correctly with no extra
code, and `d.age += 1` works because `Field` is assignable like anything else.
The cost is that the target expression is emitted twice; in `arr[f()] += 1`
that would call `f()` twice. flowerzzz has no side-effecting expressions in
that position in practice, so this is a known, documented limitation rather
than a bug. `++` and `--` desugar the same way, to `Bin('+', x, 1)`.

**Two-character operators are tried before one-character ones.** `==` before
`=`, `<=` before `<`, `+=` before `+`. The loop over `TWO` runs before the membership test against
`ONE`. Getting this order backwards is the classic way to make `a <= b` parse as
`a < (= b)` and produce a baffling error.

Try it:

```
$ fz examples/dog.fz --tokens | head -12
KIND   VALUE                          LINE
----------------------------------------------------
KW     skeleton                       1
ID     Dog                            1
P      {                              1
KW     hermetic                       2
...
```

---

## Pass 2 — the parser

Recursive descent, no parser generator, no precedence tables in data. Precedence
is encoded in the **call chain itself**, which is the oldest and clearest
technique:

```
parse_assign   →  parse_or
parse_or       →  parse_and      ( || )
parse_and      →  parse_eq       ( && )
parse_eq       →  parse_cmp      ( == != )
parse_cmp      →  parse_add      ( < > <= >= )
parse_add      →  parse_mul      ( + - )
parse_mul      →  parse_unary    ( * / % )
parse_unary    →  parse_postfix  ( ! - )
parse_postfix  →  parse_primary  ( . [] () )
```

Each level calls the next-tighter level for its operands. `a + b * c` works
because `parse_add` asks `parse_mul` for its right operand, and `parse_mul` eats
`b * c` before returning. You do not read a precedence table; you read the
function names.

**The one ambiguity.** At the top level, a file is a list of items, and an item
can be a skeleton, a procedure, or a bare statement. `Dog(...)` at file scope
looks exactly like a procedure declaration until you see what follows the
closing paren. So the parser does bounded lookahead — `looks_like_func()` scans
forward from `(` to its matching `)` and checks whether the next token is `:` or
`{`. Two tokens of lookahead, resolved by bracket matching rather than by a
backtracking parse.

That is why this works:

```java
exists Dog d = new Dog("Rex");   // statement, because ( is followed by )
add(int a, int b) : int { ... }  // procedure, because ( is followed by :
```

**Constructor vs method.** Inside a `skeleton`, a member whose name equals the
skeleton's name and which has no return type is the constructor. Anything else
with a paren is a method. Two constructors is a parse error, not a "last one
wins".

Try it:

```
$ fz examples/dog.fz --ast
|- Skeleton Dog
|  |- Constructor(string n)
|  |  `- Block
|  |     |- Assign
|  |     |  |- Field .name
|  |     |  |  `- Var my
|  |     |  `- Var n
```

Read the tree top-down and you can see the precedence decision for `"a" + "b" + c`
as left-associative nesting. That is the whole point of `--ast`: it shows you
what the parser thought, so you stop arguing with it.

---

## Pass 3 + 4 — checker and emitter, fused

This is the interesting part. `Compiler.expr()` does not return a type. It
returns a triple:

```python
(code_string, type_tuple, owned_temp_name)
```

Three things at once, because they are inseparable:

- **the C expression** to paste into the output
- **the flowerzzz type**, so the caller can check its own rule
- **the name of a temporary that now owns an allocation**, or `None`

That third element is the trick. Consider `"a" + b + c`:

```python
# "a" + b  produces a fresh string. It must be freed eventually.
tmp1 = newtmp('s')                       # __s1
emit('FzString *__s1 = fz_concat_ss(...);')
add_temp('__s1', ('string',))
return ('__s1', ('string',), '__s1')     # caller now owns __s1
```

The caller (`+` again, with `c`) builds `__s2` from `__s1`, then calls
`self.escape('__s1')` — marking it "consumed, do not free at statement end" —
because `fz_concat_ss` has already copied its bytes. When the statement ends,
`flush()` walks the remaining temp list **in reverse** and emits a free for each.

Reverse order matters: `__s2` was built from `__s1`, so `__s1` may be referenced
by nothing, but nested construction means the innermost temp was allocated
first. Freeing newest-first keeps the generated C reading like a stack unwind.

### Escape analysis, without the theory

Real compilers write a lattice and do a fixed point. flowerzzz does the
elementary version, because the language is small enough that it works:

- **A literal is never owned.** `fz_L0` is a `static FzString` with `owned = 0`.
  `fz_str_free` checks that flag and returns immediately. Literals are free to
  pass around, and freeing one is a no-op instead of a crash.
- **A variable reference is never owned.** `Var` returns `(name, type, None)`.
  The variable owns it; the expression does not.
- **A concatenation, a `range`, an array literal, a `new`, and a non-void call
  are owned.** Each allocates and returns a temp.
- **`escape()` transfers ownership to the caller.** Used at every point where
  the value is stored somewhere: assignment, `return`, `push`, an argument to a
  call, a struct field.

That is it. No graph, no phis. The rule is local: if this expression allocated,
it is a temp; if you consumed the temp, escape it.

### Why `return` frees *before* returning

The first version emitted `return __s1;` and then `fz_str_free(__s2);` — dead
code, never executed, so a function that built two strings leaked one every
call. The test suite caught it. The fix is one line: `flush()` before the
`return`, and skip the flush for the returned expression itself.

This is the class of bug that manual memory is famous for, and it is exactly why
the alloc registry exists — you cannot forget you have one, because the program
tells you at exit.

### Type checking is structural, and it is exact

Types are tuples, not strings:

```python
('int',)                 ('string',)           ('void',)
('array', ('int',))      ('class', 'Dog')
```

Tuple equality *is* type equality. No subtyping, no coercion, no assignability
relation — so `if lt != rt: error`. That single line replaces a page of
inference rules, and it is why the compiler fits in one file.

The consequence you will feel: `"x is " + 5` is allowed because `+` has a
special case for strings, but `int x = "5"` is not, and there is no implicit
conversion anywhere. If you want the string form of an int, you say `+`.

### `hermetic` is enforced at use sites, not at declaration

`check_vis()` runs every time a field or method is touched. It asks: what
skeleton's body am I currently emitting? That is `env.clsname()`, which walks the
`Env` chain looking for a class context.

- Inside `Dog.describe()`, `env.clsname()` is `'Dog'`, so `my.age` is legal.
- Inside a file-scope statement, it is `None`, so `d.age` is a compile error.

The error message names the escape hatch (`say overt if you want it open`)
because a private-access error is the one error where the user genuinely needs
to know the fix is a keyword, not a rewrite.

### Codegen is one statement per line

The emitter's only formatting rule: **every statement gets its own line, and
every allocation is a named local.** No expression nesting beyond arithmetic, no
ternary chains, no statement expressions. The consequence is C that `gcc -O2`
compiles well and that you can read top to bottom without a stack in your head.

```c
static FzString * Dog_describe(Dog *my) {
    FzString *__s1 = fz_concat_ss(my->f_name, (&fz_L0));
    FzString *__s2 = fz_concat_si(__s1, my->f_age);
    fz_str_free(__s1);
    return __s2;
}
```

`__s1` freed, `__s2` handed to the caller who must free it. That is the
ownership contract, visible in six lines.

---

## The runtime: 200 lines and no tricks

`runtime/fz_runtime.h` is `#include`d verbatim into every generated file. There
is no `.c` to link and no `-l` flag.

**The allocation registry** is an intrusive singly-linked list of `FzAlloc`
nodes, prepended on `fz_alloc` and removed on `fz_untrack`. `fz_live` is a
counter. `fz_realloc` repairs the node's pointer when the block moves, which is
the detail that makes `push` safe on a growing array.

Cost: one `malloc` per allocation for the bookkeeping node, plus one pointer per
allocation. That is real overhead, and it is deliberate — this is a teaching
language whose memory model is "you can always see the truth", not a
throughput language.

**Aborts flush stdout first.** The first version printed the leak report before
the program's own output because stdout was block-buffered and stderr was not.
Now `fz_panic` and `fz_leak_report` both `fflush(stdout)` before writing to
stderr. Ordering is a feature.

**Exit code 70** for runtime aborts, matching `EX_SOFTWARE` from `sysexits.h`.
A shell script can tell "my program returned 1" from "my program crashed on an
out-of-bounds index" without parsing stderr.

**Bounds checks carry the source line.** The emitter bakes the file and line into
the call:

```c
a->d[fz_check_index(i, a->len, "a.fz", 3)]
```

So the abort message points at the indexing expression, not at the allocation and
not at `main`. This is the difference between a stack trace you can use and one
you cannot.

**The map is the one piece with a real algorithm in it.** Open addressing,
linear probing, power-of-two capacity, grow at load factor 0.7. `hash == 0`
means "this slot has never been used", so every hash is forced odd with `| 1`
before it is stored — that single bit is the whole empty/occupied distinction,
and it costs nothing.

The slot is a fixed 40 bytes with two payload words:

```c
typedef struct FzMapSlot {
    unsigned long hash;   /* 0 = never used */
    long ikey;            /* int keys live here */
    FzString *skey;       /* string keys live here */
    long ival;            /* int / bool / float values live here */
    void *pval;           /* string values live here */
} FzMapSlot;
```

There are no templates, so `kkind` and `vkind` are tagged integers on the map and
the compiler picks `fz_map_set_s_i` or `fz_map_set_i_f` at emit time. Twelve
one-line wrappers funnel into one `fz_map_put`. That is the price of no generics,
and it is a small price: the C stays greppable, and the whole map is 220 lines.

Floats ride in the `long` by `memcpy`, guarded by a `_Static_assert` that the two
are the same width. No union, no aliasing violation, no strict-aliasing flag.

`remove` is the part people get wrong. You cannot just zero the slot — that
breaks the probe chain for everything after it in the cluster. So the slot is
cleared and every following occupied slot in the run is re-inserted:

```c
fz_map_slot_drop(m, &m->slots[i]);
m->len--;
int j = (i + 1) & mask;
while (m->slots[j].hash != 0) {
    FzMapSlot tmp = m->slots[j];
    m->slots[j].hash = 0;
    int home = fz_map_probe(m, tmp.hash, tmp.ikey, tmp.skey);
    m->slots[home] = tmp;
    j = (j + 1) & mask;
}
```

**A map copies strings.** This was a bug before it was a design decision. The
first cut took the pointer, like `arr.push` does, and a `tally[word] = ...` loop
then double-freed every word that the `string[]` still owned. The rule now: an
array *takes* the pointer (pushing a temp transfers it, which is why `push` is
the one array procedure the emitter marks `own=True`), and a **map copies**.
Different containers, different contract, both stated in the README.

**Arrays are reference counted, and shared into jobs (5.2.0).** Every `Fz*Arr`
struct begins with an `int rc`. `fz_*arr_new` sets it to 1, `fz_*arr_free` is a
counted release (`__atomic_sub_fetch(&a->rc, 1, ...)` and return early unless the
count hit zero), and `fz_*arr_share` bumps it atomically. Passing an array to a
`horseback` job emits `share` instead of `copy` — the job gets the same buffer
and the caller keeps owning its reference.

The clone is deferred to the first *write*: each mutating method (`push`,
`insert`, `pop`, `remove`, `clear`, `reverse`, `sort`, `fill`, and `a[i] = x`)
runs `prep_mut`, which emits `fz_*arr_cow(recv)` when the receiver is storage the
mutator owns outright — a local `exists` array (tracked in `self.owned_arrays` by
its C name) or a struct field. `cow` is a no-op at `rc == 1` and clones only when
another owner still holds the buffer, then releases the old reference. Borrowed
parameters and `forall`/match bindings are deliberately excluded: they alias
without a counted ref, so they must not decrement it, and they keep the old
reference semantics (mutate in place, visible to the caller). That is the one
place the array contract differs from a string, and it is why `prep_mut` asks
"do I own this" rather than "is this a variable".

**Only procedures that keep the pointer get to swallow a temporary.** The
emitter's `want(..., own=False)` argument decides whether a temporary argument is
`escape`d from the temp list. `push` and `insert` set it; `contains`, `count`,
`fill` and the string procedures do not, so the temp is freed at the end of the
statement as usual. Getting this wrong is invisible until a leak report shows it,
which is exactly why the leak report exists.

---

## Things worth stealing for your own compiler

1. **Fuse checking into emission.** Two passes over the same tree, writing C as
   you type-check, removes an entire IR and its invariant maintenance. It only
   works for small languages, and it works very well for small languages.
2. **Return a triple, not a type.** `(code, type, owned_temp)` is the whole
   ownership analysis. Any expression that allocates names its temp; any consumer
   that takes it calls `escape`.
3. **Reverse-order temp flush.** Emitting frees newest-first makes the generated
   code read like a stack unwind and keeps nesting honest.
4. **Tuples for types.** Structural equality for free. If your language has no
   subtyping, `!=` is a complete type checker.
5. **Bake file and line into runtime checks at emit time.** It costs a string
   literal per site and buys diagnostics that are actually actionable.
6. **A leak registry in the runtime, not a separate tool.** Two hundred lines of
   C replaced `valgrind` for the everyday case. Keep `valgrind` for the
   afternoons.
7. **Test the rejections.** Four of the ten tests are programs that must *fail*.
   A compiler that accepts everything passes every "it compiled" test.
8. **Keep the parser's precedence in the call chain.** A data table of precedence
   levels is one more thing to desynchronise from the code that uses it.

---


## v2: what each feature actually cost

**`defer` is not a runtime feature.** `Compiler.scopes` is a stack of lists; a
`Defer` statement appends `(node, env)` to the top one and emits nothing. When a
block ends, `emit_defers` walks that list backwards and compiles each body
inline. `return`/`break`/`continue` call `unwind_defers` first, which compiles
copies of the same bodies at the jump site. Two call sites, one per path — which
is why a `continue` inside a loop shows the defer twice in the C and runs it
once. Nothing to link, nothing to unwind.

**`ensure` rides the same machinery.** `self.ensures` holds the postconditions
of the procedure being compiled. Every `return` materialises its value into
`__res`, sets `self.result_slot`, compiles the ensures, and returns `__res`.
The `Var` lookup checks `result_slot` before the environment, which is the whole
implementation of `result`.

**`use` is a pre-pass, not a linker.** `expand_uses` walks the item list, and
for every `Use` it lexes and parses the target, then splices that file's items
in place. `seen` is a set of real paths (so a diamond imports once), and `stack`
is the chain being expanded (so a cycle reports `a.fz -> b.fz -> a.fz`).
Because items carry `file`, diagnostics still point at the right file.

**Traits monomorphise.** `is_generic(f)` is true when any parameter type is a
trait. Such a function is never emitted directly; it sits in `self.queue` until
a call site supplies concrete skeletons, then `instance_of` copies the
declaration with the trait parameters replaced by `('class', Concrete)`, mangles
the name to `fz_announce__Dog`, and appends it to the queue. `generate()` drains
the queue until empty, so instances that call other generic procedures work.
`check_conforms` is the type system: name, arity, parameter types, return type,
and not-hermetic, all before a single line of C is written.

**Choices are values.** `choice_struct` emits `typedef struct FzShape { int tag;
union { ... } u; } FzShape;`. Construction is a compound literal, so a choice is
a plain struct — no allocation, no registry entry, no `free`. `match` emits a
`switch` on `.tag`, binds each field into a local with a real C declaration, and
then checks the covered set against the variant list; a missing variant is a
compile error rather than a `default:` that silently does nothing.

**Columns.** The lexer already tracked `line`; `bol` (beginning of line) is
enough to compute a column, and tokens are index-addressed (`t[0]`, `t[1]`,
`t[2]`) everywhere, so a fourth element costs nothing. `format_error` re-reads
the source file to print the line and a caret. Errors raised deep in codegen
carry only a line unless the AST node has a `col`, which is why `parse_stmt`
wraps `parse_stmt_inner` and stamps one on every statement.

**`--audit` is deliberately separate.** `Auditor` walks the AST with its own
scope stack and never touches `Compiler`. It can only report; it cannot change
what is emitted. That is the point — a linter that cannot alter semantics is one
you can leave on.

## Where the bodies are buried

Honest list of the ugly parts, so you do not have to find them yourself.

- **`&&` and `||` do short-circuit, correctly.** They emit inline C operators,
  so the right operand is not called when the left decides the answer. Verified:
  `false && side()` never runs `side()`, and the generated line is literally
  `int v_a = (0 && fz_side());`.
- **A heap-allocating call is now held, not inlined.** Every call whose return
  type is owned is materialised into a named temp and registered for end of
  statement, so `println(mk())` and `true && (mk() == "ab")` both release their
  string at the semicolon. This is *not* general escape analysis - it is the
  narrow case "the value of this call is used by nobody else". If the value
  escapes (returned, assigned, stored in a field) the owning temp is
  un-registered and the new owner is responsible, exactly as before.
- **Argument temporaries are transferred, not freed.** `f("a" + "b")` hands the
  concatenation to `f` and does not free it afterwards. That is deliberate:
  `new Dog("a" + "b")` stores the pointer in a field, so freeing after the call
  would leave a dangling field. The rule is "a temporary you pass into a call
  becomes the callee's problem"; a function that ignores it leaks, and the leak
  report names the site.
- **Freeing a skeleton array frees its skeletons.** `Dog[]` owns every `Dog` in
  it. Two arrays holding the same `Dog` will double-free; that is the cost of
  having no reference counting, and it is the same rule `string[]` already had.
- **No escape analysis for globals.** File-scope `exists` allocations have no
  `free` path, because there is nowhere to put one. The leak report will tell you.
- **`forall` will not let you free the array it is walking.** The check is
  syntactic: `free(xs)` inside `forall x in xs` is a compile error naming the
  loop. It catches the obvious case and nothing cleverer - `free(alias)` where
  `alias` is another name for the same array still slips through, because the
  compiler does not track aliases.
- **`for` emits an infinite loop and a `goto`.** The condition of a `for` may
  need statements of its own (a call, a `.len` read), and C's own `for` head can
  only hold an expression, so the loop is written as `for (;;) { <cond code>; if
  (!c) break; <body>; <label>:; <step> }`. The label exists so `continue` can
  jump *to the step* rather than past it - a plain `continue;` would skip the
  increment and spin forever. `break` and `defer` are unchanged. The whole loop
  is wrapped in a C block of its own so two sibling loops may each declare `i`;
  within one procedure a variable compiles to one C name, so a counter may not
  shadow an outer variable, and the checker says so instead of letting gcc fail.
- **`==` on skeletons compares pointers.** Two `Dog`s with identical fields are
  not equal. There is no structural equality and no `equals` hook.
- **Array element assignment re-checks bounds and re-evaluates `->d`.** Correct,
  slightly wasteful, and the compiler is not clever enough to hoist it.
- **No constant folding.** `2 + 3 * 4` reaches C as `(2 + (3 * 4))` and gcc folds
  it. Deliberate: the generated C should mirror the source.
