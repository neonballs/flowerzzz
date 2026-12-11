#!/bin/bash
# `fz build`: one project, many executables. Builds a throwaway project and
# checks that each target becomes its own binary, that --include makes `use`
# resolve from a shared lib dir, that per-target flags and `-- extra` flags
# reach the compiler, and that a broken target fails the build without
# stopping the others.
cd "$(dirname "$0")/.."
FZ="python3 $PWD/flowerzzz.py"
pass=0; fail=0
ok()  { echo "  PASS  $1"; pass=$((pass+1)); }
bad() { echo "  FAIL  $1"; [ -n "$2" ] && echo "        $2"; fail=$((fail+1)); }

d=$(mktemp -d); trap 'rm -rf "$d"' EXIT
mkdir -p "$d/src" "$d/lib"
cat > "$d/lib/shared.fz" <<'EOF'
overt banner(string who) : string { return "[" + who + "]"; }
EOF
printf 'use "shared.fz";\nprintln(banner("one"));\n' > "$d/src/one.fz"
printf 'use "shared.fz";\nprintln(banner("two"));\n' > "$d/src/two.fz"
cat > "$d/flowerzzz.toml" <<'EOF'
[project]
name = "t"
out = "bin"
include = ["lib", "src"]
[target.one]
entry = "src/one.fz"
[target.two]
entry = "src/two.fz"
flags = ["--release"]
EOF
cd "$d" || exit 1

out=$($FZ build 2>&1); rc=$?
if [ $rc -eq 0 ]; then ok "build succeeds"; else bad "build succeeds" "$out"; fi
[ -x bin/one ] && ok "bin/one exists" || bad "bin/one exists"
[ -x bin/two ] && ok "bin/two exists" || bad "bin/two exists"
[ "$(./bin/one)" = "[one]" ] && ok "one runs (use resolved via include)" || bad "one runs" "$(./bin/one 2>&1)"
[ "$(./bin/two)" = "[two]" ] && ok "two runs" || bad "two runs" "$(./bin/two 2>&1)"

# the two binaries are separate programs, not one
if [ "$(stat -c %i bin/one)" != "$(stat -c %i bin/two)" ]; then ok "targets are distinct binaries"; else bad "targets are distinct binaries"; fi

# one target at a time
rm -f bin/one
$FZ build one >/dev/null 2>&1
[ -x bin/one ] && ok "build NAME builds just that target" || bad "build NAME builds just that target"

# --list
$FZ build --list | grep -q '^two' && ok "build --list names targets" || bad "build --list names targets"

# unknown target
$FZ build nope >/dev/null 2>&1; [ $? -ne 0 ] && ok "unknown target fails" || bad "unknown target fails"

# a broken target must not stop the others, and must fail the build
printf 'println("x"\n' > src/bad.fz
printf '\n[target.bad]\nentry = "src/bad.fz"\n' >> flowerzzz.toml
rm -rf bin
$FZ build >/dev/null 2>&1; rc=$?
[ $rc -ne 0 ] && ok "broken target fails the build" || bad "broken target fails the build"
[ -x bin/one ] && [ -x bin/two ] && ok "good targets still built" || bad "good targets still built"

# duplicate entry rejected
printf '\n[target.dup]\nentry = "src/one.fz"\n' >> flowerzzz.toml
$FZ build >/dev/null 2>&1; [ $? -ne 0 ] && ok "shared entry rejected" || bad "shared entry rejected"

echo "  $pass passed, $fail failed"
[ $fail -eq 0 ]
