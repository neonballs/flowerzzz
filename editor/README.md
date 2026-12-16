# fzide — the editor that ships with flowerzzz

A modal editor for **flowerzzz**. One Python file, no dependencies beyond
`curses`. Keys are vim's; the rest of it knows about fz.

```bash
./editor/fzide                 # empty buffer
./editor/fzide examples/tour.fz
make install                   # puts `fzide` on PATH next to `fz`
```

It looks for the compiler next door (`../fz`), so a fresh checkout works without
installing anything.

## Why not just vim

Four things vim cannot do:

**F5 builds and runs.** Saves first, compiles into a temp dir (no `.c` files or
binaries littering your project), runs it, and shows stdout in a pane. The pane
header turns green on `exit 0`, red on failure, and red with `LEAKED MEMORY` if
the runtime reported an allocation you never freed.

**Errors land on the line.** fz's diagnostics are parsed, so a failed build
jumps the cursor to the offending line and the message sits in the status bar.
`F6` cycles through them.

**K shows the docs.** With the cursor on any name — `split`, `skeleton`,
`ensure` — press `K` and get the matching passage from `docs/LIBS.md`,
`README.md` or `man/fz.1` in a popup.

**Completion that knows the language.** The menu appears as you type (and on
`Ctrl-Space`); it completes from your own
buffers, the symbols declared in the file, and the compiler's own vocabulary —
so `spl` finds `split` without you remembering it exists. The builtin list is
not hard-coded: on startup fzide runs `fz --vocab` and loads every keyword,
type, builtin and library procedure straight from the compiler, so it can never
drift out of date. `use "jsonx.fz";` then typing `Jso` offers `Json`; `str` finds
`strip_prefix` and `strx`'s `center`.

Highlighting is fz-aware too: `skeleton`/`trait`/`choice` names, procedure
definitions, `my.field` access, and the full builtin list are each their own
colour.

## Keys

| moving | | editing | | fz |
|---|---|---|---|---|
| `h j k l` | char / line | `i` `a` `A` `I` | insert | `F5` build & run |
| `w b e` | word | `o` `O` | new line | `F6` next error |
| `0 ^ $` | line ends | `x` | delete char | `K` docs for word |
| `gg` `G` | file ends | `dd` `yy` `p` | cut / copy / paste | `F1` help |
| `Ctrl-D` `Ctrl-U` | page | `u` `Ctrl-R` | undo / redo | `F2` save |
| `/` `n` `N` | search | `V` | visual line | `F4` output pane |
| `Ctrl-W` | focus file list | | | `Ctrl-B` file list |

### Clipboard and paste

| key | |
|---|---|
| `y` `d` `c` `x` `p` | as usual — and the yank register also goes to the system clipboard |
| `Ctrl-V` | paste the **system** clipboard, in insert, normal or visual mode |

Copying out of fzide uses **OSC 52**, a sequence the terminal itself understands,
so it works over ssh and needs no `xclip`/`wl-copy` installed. Reading the
clipboard back (`Ctrl-V`) does need a reader on the machine: `wl-paste`,
`xclip -o -selection clipboard` or `xsel -ob`, whichever is found first.

Pasting in is literal. fzide turns on bracketed paste (`DECSET 2004`), so a
paste arrives as one payload and is spliced into the buffer in a single step:

* no per-character redraw — a 500-line paste is one screen update
* no auto-indent and no tab expansion — what you copied is what lands
* a pasted `Esc`, `q` or `:wq` is text, not a keypress
* in INSERT it goes in at the cursor, in NORMAL it goes in as lines after the
  cursor line, in VISUAL it replaces the selection
* one `u` undoes the whole paste

If a terminal (or a terminal multiplexer) does not bracket the paste, the
characters still arrive safely; the editor drains typed-ahead input without
redrawing between keys, so it is slower but not janky.

### Completion

| key | |
|---|---|
| `Ctrl-Space` | open the menu on demand (insert **or** normal mode) |
| `Ctrl-N` | next candidate (opens the menu if it is closed) |
| `Ctrl-P` | previous candidate |
| `Tab` | complete; press again to cycle |
| `Enter` | accept the highlighted candidate |
| `Esc` | close the menu, keeping the letters you typed |

The menu **pops up on its own as you type** — start an identifier (two letters
is enough) and the candidate list appears below the cursor, with your text left
untouched. Keep typing to narrow it, `Tab` or `Enter` to accept, `Esc` to
dismiss. `Ctrl-Space` forces it open any time. (Set `auto_complete = False` in
the editor if you prefer the explicit-only behaviour.)

It works mid-word, so `println(gre|eting)` completes the rest of the identifier
without disturbing the text after the cursor. Sources, best first: names used in
this file (by frequency), symbols declared in it, names from other open buffers,
builtins and library procedures, then keywords and types. All of it is refreshed
from `fz --vocab` when the editor starts. Prefix matches always outrank fuzzy ones, so
`spl` puts `split` first, while `ex` still finds `index_of` and `strip_prefix`
by subsequence.

`:` commands: `:w` `:q` `:q!` `:wq` `:e FILE` `:new NAME` `:run` `:cnext`
`:tree` `:out` `:!shell command`

Numbers work as counts (`5j`, `3x`). Undo is per insert session, the way vim
does it, so one `u` removes a whole paragraph you just typed.

## Notes

* **Auto-indent.** Enter after `{` adds four spaces; otherwise it keeps the
  current indentation.
* **No stray files.** Builds happen in `tempfile.mkdtemp()`, removed afterwards.
* **Unsaved buffers are protected.** `:q` refuses if the buffer is dirty.
* **`$FZ`** overrides the compiler path. Otherwise it looks for `fz` next to
  itself, then on `PATH`.
* **`fzide --selfcheck`** runs the tokenizer, diagnostic parser, completion
  ranking and paste normalisation without a terminal (38 cases). It is wired
  into `make test`, as is `tests/t_fzide_paste.py`, which drives the editor
  through a real pty and checks a bracketed paste, a linewise paste, an OSC 52
  yank and a `Ctrl-V`.
* **A crash never loses your work.** Exceptions in a key handler are caught and
  shown in the message line; the loop keeps going.

## Limits

It is a focused editor, not vim. No registers beyond one yank buffer, no
macros, no marks, no splits, no plugins. `Ctrl-V` reads the clipboard, but
there is no `"+` / `"*` register syntax. Visual mode is linewise only. If you
need more than that, use vim with `:!fz % --run`.
