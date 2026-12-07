# Assignment 01 — `logrep`

**Goal.** Write a command-line tool in flowerzzz that reads an HTTP access log
and prints a report. It is the sort of thing you would write in ten minutes in
Python and spend an hour getting right in C — which is exactly the point.

**Run it like this:**

```
fz logrep.fz --run -- samples/access.log
```

Everything after `--` is passed to your program. `args()` hands you those words
as a `string[]` you own and must `free()`.

---

## The input

`samples/access.log` holds 62 lines, one request each:

```
10.0.0.3 /api/users 200
192.168.1.21 /static/app.js 304
```

Three whitespace-separated fields: **client ip**, **path**, **status code**.
One line in the file is deliberately malformed. One is blank. Your program has
to tell the difference between "not a log line" and "a log line I can use"
without falling over.

---

## What the report must contain

Exact wording is yours, but the **numbers** must be right and the grader greps
for them. Two words are fixed because the grader needs them: the totals line
must contain **`parsed`** and **`malformed`**, each followed on the same line by
its count. Everything else is free-form. Required content, in any order:

| section | requirement |
|---|---|
| totals | number of lines read, number parsed, number malformed |
| top paths | the 5 most-requested paths with their request counts, most first |
| status | a count for each distinct status code, codes ascending |
| clients | the number of distinct client IPs |

---

## Marking scheme

Six parts, 100 marks. **Parts 1–4 are the bulk of the mark; do not skip the
ownership rules** — the runtime counts leaks and prints them to stderr, and
the grader fails you for them.

### Part 1 — parse and count · 25 marks
Split the file into lines, split each line into fields, and count good vs bad.
A line with fewer than three fields is malformed. A blank line is neither
counted nor treated as an error — skip it.

### Part 2 — tally the paths · 25 marks
Use a `map[string, int]`. Count how often each path appears. Print the top
five by count, descending. Ties may break in any order, but the *counts* must
be correct and the list must be sorted.

> The map hands you its keys as a fresh `string[]`. You own that array. Free it.

### Part 3 — status histogram · 15 marks
Count each status code. Print them ascending: `200`, `301`, `304`, `404`,
`500`. A `map[int, int]` works, but note you cannot sort by value here — sort
the keys, or keep the codes in an `int[]` and sort it.

### Part 4 — distinct clients · 15 marks
Count distinct IPs. A map you only ever ask `contains()` about is the easy way.
Print the total.

### Part 5 — argument handling · 10 marks
- No argument: print a usage line to stdout, exit with a **non-zero** status.
- A file that does not exist: print a clear error and exit **non-zero**. Do
  **not** let the runtime panic — check first, or catch it.
- Too many arguments: ignore the extras, use the first.

### Part 6 — ownership · 10 marks
At exit, `fz_live` must be zero. The runtime prints

```
flowerzzz: N leaked allocation(s) - you forgot free():
```

to stderr if it is not. Every array from `split`, every map key array, every
`string[]` from `args`, and every skeleton instance needs its `free()`. Your
program's stderr must be empty on a successful run.

---

## Rules of the road

- One file: `logrep.fz`. No editing `fz_runtime.h`, no shelling out to
  `awk`/`sort` through `exec()` — the whole point is doing the work yourself.
- `main()` is required. The compiler enforces it now.
- You may add `skeleton`s and `choice`s freely. Put the `choice` you use for
  parsing *anywhere* in the file — declaration order no longer matters.
- Sort with whatever the standard library gives you. If there is no sort for
  the type you need, write one. Do not hand-sort by repeated scanning unless
  you want to; a bubble sort over a few dozen entries is fine here.

---

## Suggested order

1. Read the file, split into lines, print the raw line count. **Make it run
   before it is correct.**
2. Add `parse_line` returning a `choice`, and the good/bad counters.
3. Path tally. Get the sort working on the full map first, then slice to five.
4. Status histogram.
5. Distinct clients.
6. Now go back and free everything until stderr is silent. This is the part
   people underestimate.

---

## Checking your own work

```
./check.sh logrep.fz
```

The grader runs your program against the sample log and against a missing
file, and reports which parts pass. It does not read your source — it only
looks at what the program prints and at stderr. You can pass it while writing
ugly code, and that is fine; clean up afterwards if you want the habit.

## Stretch goals

Not marked, but worth doing:

- Accept `-n N` to print the top N paths instead of 5.
- If a line has three fields but the third is not all digits, treat it as
  malformed rather than trusting it. (`to_int` **panics** on bad input — you
  have to check with `is_digit` first, or write your own.)
- Print a percentage alongside each path.
- Make the same program work on a log where the client IP is at a different
  field index, chosen by a flag.
