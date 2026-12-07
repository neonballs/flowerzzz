#!/usr/bin/env bash
# Autograder for assignment 01 (logrep).
#
#   ./check.sh logrep.fz
#
# Grades what the program prints, not how it is written. Expected numbers come
# from samples/access.log and are fixed here, not recomputed from your output.
set -u
FZ=${FZ:-fz}
run_fz() { $FZ "$@"; }   # unquoted so FZ="python3 /path/flowerzzz.py" works
SRC=${1:-logrep.fz}
LOG=samples/access.log
pass=0; fail=0
TMP=$(mktemp -d); trap 'rm -rf "$TMP"' EXIT

if [ ! -f "$SRC" ]; then echo "no such file: $SRC"; exit 2; fi
if [ ! -f "$LOG" ]; then echo "run this from assignments/01-logrep/"; exit 2; fi

ok()   { printf '  \033[32mPASS\033[0m  %s\n' "$1"; pass=$((pass+1)); }
bad()  { printf '  \033[31mFAIL\033[0m  %s\n' "$1"; fail=$((fail+1)); }

# ---- run against the sample log ------------------------------------------
run_fz "$SRC" --run -- "$LOG" >"$TMP/out" 2>"$TMP/err"
rc=$?
OUT=$(cat "$TMP/out"); ERR=$(cat "$TMP/err")

if [ $rc -ne 0 ]; then
    echo "program exited $rc on the sample log; nothing else can be graded"
    sed -n '1,20p' "$TMP/err"
    exit 1
fi

echo "== part 1: parse and count =="
echo "$OUT" | grep -qiE 'parsed[^0-9]*60'    && ok "60 lines parsed"   || bad "expected 'parsed 60'"
echo "$OUT" | grep -qiE 'malformed[^0-9]*1\b' && ok "1 line malformed" || bad "expected 'malformed 1'"

echo "== part 2: top paths =="
check_path() {
    if echo "$OUT" | grep -qE "/$1([^0-9]|$).*\\b$2\\b|\\b$2\\b.*/$1([^0-9]|$)"; then
        ok "$1 = $2"
    else
        bad "expected /$1 with count $2 on one line"
    fi
}
check_path missing 11
check_path api/users 10
check_path login 9
check_path index.html 6
check_path health 5

echo "== part 3: status histogram =="
check_code() {
    if echo "$OUT" | grep -qE "\\b$1\\b[^0-9]*\\b$2\\b|\\b$2\\b[^0-9]*\\b$1\\b"; then
        ok "status $1 = $2"
    else
        bad "expected status $1 with count $2 on one line"
    fi
}
check_code 200 41
check_code 301 5
check_code 304 2
check_code 404 7
check_code 500 5

echo "== part 4: distinct clients =="
echo "$OUT" | grep -qiE '(distinct|unique|clients?)[^0-9]*10\b' \
    && ok "10 distinct clients" || bad "expected a distinct/unique client count of 10"

echo "== part 5: argument handling =="
run_fz "$SRC" --run >/dev/null 2>&1; [ $? -ne 0 ] \
    && ok "no argument exits non-zero" || bad "no argument should exit non-zero"
run_fz "$SRC" --run -- "$TMP/does-not-exist" >/dev/null 2>"$TMP/e2"; rc=$?
if [ $rc -ne 0 ] && ! grep -qiE 'segmentation|abort|assert|invalid pointer' "$TMP/e2"; then
    ok "missing file fails cleanly"
else
    bad "missing file should exit non-zero without crashing"
fi

echo "== part 6: ownership =="
if [ -z "$ERR" ]; then
    ok "stderr empty (no leaks, no warnings)"
else
    bad "stderr not empty:"; echo "$ERR" | sed 's/^/        /' | head -5
fi

echo
printf '%d passed, %d failed\n' "$pass" "$fail"
[ $fail -eq 0 ] || exit 1
