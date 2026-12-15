#!/bin/bash
# fz repl: state survives between entries, an expression is echoed for you, a
# declaration is hoisted out of main, a failed entry is not kept, multi-line
# input is read until the brace closes, and the history file persists and
# answers !N.
cd "$(dirname "$0")/.."
pass=0; fail=0

replin() {   # stdin -> the repl's answers, prompts and banner stripped
  python3 flowerzzz.py repl "$@" 2>&1 |
    sed -e 's/^flowerzzz .*repl - .*$//' -e 's/^built with .*$//' \
        -e 's/fz> //g' -e 's/\.\.> //g' |
    grep -v '^[[:space:]]*$'
}

check() {
  local name="$1" expect="$2" got="$3"
  if [ "$got" = "$expect" ]; then
    echo "  PASS  repl $name"; pass=$((pass+1))
  else
    echo "  FAIL  repl $name"
    echo "        expected: $(printf '%s' "$expect" | tr '\n' '|')"
    echo "        got:      $(printf '%s' "$got" | tr '\n' '|')"
    fail=$((fail+1))
  fi
}

check "state survives" "6" "$(printf 'exists int x = 5;\nx = x + 1;\nx\n:quit\n' | replin --no-history)"
check "expression echoes" "3" "$(printf '1 + 2\n:quit\n' | replin --no-history)"
check "declaration hoisted" "42" \
  "$(printf 'overt add(int a) : int { return a + 1; }\nadd(41)\n:quit\n' | replin --no-history)"
check "failed entry not kept" "7" \
  "$(printf 'exists int y = ;\nexists int y = 7;\ny\n:quit\n' | replin --no-history | tail -1)"
check "multi-line block" "$(printf '0\n1\n2')" \
  "$(printf 'for (exists int i = 0; i < 3; i++) {\nprintln(i);\n}\n:quit\n' | replin --no-history)"
check "use hoisted" "hello_world" \
  "$(printf 'use "strx.fz";\nsnake("helloWorld")\n:quit\n' | replin --no-history)"
got=$(printf 'exists int x = 5;\n:clear\nx\n:quit\n' | replin --no-history | grep '^error' | head -1)
case "$got" in
  error*) echo "  PASS  repl :clear forgets the session"; pass=$((pass+1)) ;;
  *) echo "  FAIL  repl :clear forgets the session"; echo "        got: $got"; fail=$((fail+1)) ;;
esac

check "increment is a statement" "1" \
  "$(printf 'exists int ra = 0;\nra++\nra\n:quit\n' | replin --no-history | tail -1)"
check "comment is a no-op" "3" \
  "$(printf '//rat\n1 + 2\n:quit\n' | replin --no-history | tail -1)"
check "no runtime-header chatter" "0" \
  "$(printf 'exists int ra = 0;\n:quit\n' | replin --no-history |
     grep -c 'fz_runtime.h' || true)"

# a failed entry leaves the session usable and reports the line as typed
err=$(printf 'exists int y = ;\n:quit\n' | replin --no-history)
case "$err" in
  *"<repl>:1"*) echo "  PASS  repl error points at the entry"; pass=$((pass+1)) ;;
  *) echo "  FAIL  repl error points at the entry"; echo "        got: $(printf '%s' "$err" | head -3 | tr '\n' '|')"; fail=$((fail+1)) ;;
esac

# :save writes a program that still runs
tmp=$(mktemp -u /tmp/fzrepl_save_XXXX.fz)
printf 'exists int x = 5;\nx + 1\n:save %s\n:quit\n' "$tmp" | replin --no-history >/dev/null
got=$(python3 flowerzzz.py --no-warn "$tmp" --run 2>/dev/null)
check ":save is runnable" "6" "$got"
rm -f "$tmp"

# history: written on every entry, read at start-up, !N recalls
export FZ_REPL_HISTORY=$(mktemp -u /tmp/fzrepl_hist_XXXX.txt)
printf 'exists int x = 2;\nx * 21\n:quit\n' | replin >/dev/null
got=$(printf '!1\n!2\n:quit\n' | replin | tail -1)
check "!N recalls across sessions" "42" "$got"
got=$(printf ':history\n:quit\n' | replin | head -2 | tr '\n' '|')
case "$got" in
  *"exists int x = 2;"*"x * 21"*) echo "  PASS  repl :history lists entries"; pass=$((pass+1)) ;;
  *) echo "  FAIL  repl :history lists entries"; echo "        got: $got"; fail=$((fail+1)) ;;
esac
rm -f "$FZ_REPL_HISTORY"

echo "  $pass passed, $fail failed"
[ $fail -eq 0 ]
