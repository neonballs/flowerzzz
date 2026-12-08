#!/bin/bash
# diagnostics suite: every case asserts that the message, the caret label or
# the help line says the useful thing. Text, not exit codes - a good error that
# does not explain itself is a bad error.
cd "$(dirname "$0")/.." || exit 1
FZ="python3 flowerzzz.py --no-warn"
T=$(mktemp -d)
trap 'rm -rf "$T"' EXIT
pass=0; fail=0

# diag NAME FRAGMENT -- source on stdin.  the fragment must appear in the output
diag() {
  local name="$1" want="$2" got
  cat > "$T/$name.fz"
  got=$($FZ "$T/$name.fz" --check 2>&1)
  if printf '%s' "$got" | grep -qF -- "$want"; then
    echo "  PASS  diag_$name"; pass=$((pass+1))
  else
    echo "  FAIL  diag_$name"
    echo "        wanted to find: $want"
    echo "        got:"; printf '%s\n' "$got" | sed 's/^/        | /'
    fail=$((fail+1))
  fi
}

# the same, but the fragment must NOT appear
diag_absent() {
  local name="$1" unwanted="$2" got
  cat > "$T/$name.fz"
  got=$($FZ "$T/$name.fz" --check 2>&1)
  if printf '%s' "$got" | grep -qF -- "$unwanted"; then
    echo "  FAIL  diag_$name (should not say: $unwanted)"
    printf '%s\n' "$got" | sed 's/^/        | /'
    fail=$((fail+1))
  else
    echo "  PASS  diag_$name"; pass=$((pass+1))
  fi
}

# warnings are on unless -W is given
warn() {
  local name="$1" want="$2" got
  cat > "$T/$name.fz"
  got=$(python3 flowerzzz.py "$T/$name.fz" --check 2>&1)
  if printf '%s' "$got" | grep -qF -- "$want"; then
    echo "  PASS  diag_$name"; pass=$((pass+1))
  else
    echo "  FAIL  diag_$name"
    echo "        wanted to find: $want"
    printf '%s\n' "$got" | sed 's/^/        | /'
    fail=$((fail+1))
  fi
}

# ---- the headline one: a declaration that forgot `exists`
diag missing_exists 'a declaration needs `exists`' <<'EOF'
whory main(): void {
  int x = 5;
}
EOF
diag missing_exists_help 'write `exists int x = ...;`' <<'EOF'
whory main(): void {
  int x = 5;
}
EOF
diag missing_exists_label 'missing `exists`' <<'EOF'
whory main(): void {
  int x = 5;
}
EOF

# ---- a name that is not there: offer the one that is
diag dym_variable "did you mean 'count'?" <<'EOF'
whory main(): void {
  exists int count = 0;
  countt = 5;
}
EOF
diag dym_declare_help 'to create it here, write `exists <type> countt = ...;`' <<'EOF'
whory main(): void {
  exists int count = 0;
  countt = 5;
}
EOF
diag dym_field "did you mean 'name'?" <<'EOF'
whory skeleton Dog {
  whory string name;
  whory Dog(string n) { my.name = n; }
}
whory main(): void {
  exists Dog d = new Dog("Rex");
  println(d.nmae);
}
EOF
diag dym_field_list '`Dog` has the fields name' <<'EOF'
whory skeleton Dog {
  whory string name;
  whory Dog(string n) { my.name = n; }
}
whory main(): void {
  exists Dog d = new Dog("Rex");
  println(d.nmae);
}
EOF
diag dym_procedure "did you mean 'speak'?" <<'EOF'
whory skeleton Dog {
  whory string name;
  whory Dog(string n) { my.name = n; }
  whory speak(): void { println(my.name); }
}
whory main(): void {
  exists Dog d = new Dog("Rex");
  d.spaek();
}
EOF
diag dym_skeleton "did you mean 'Dog'?" <<'EOF'
whory skeleton Dog {
  whory string name;
  whory Dog(string n) { my.name = n; }
}
whory main(): void {
  exists Dog d = new Doog("Rex");
}
EOF
diag dym_free_proc "did you mean 'greet'" <<'EOF'
whory greet(): void { println("hi"); }
whory main(): void {
  gret();
}
EOF

# ---- arity: show the signature that did not match
diag arity_signature 'the signature is `add(int a, int b): int`' <<'EOF'
whory add(int a, int b): int { return a + b; }
whory main(): void {
  println(add(1));
}
EOF
diag ctor_signature 'the constructor is `new Dog(string n, int a)`' <<'EOF'
whory skeleton Dog {
  whory string name;
  whory int age;
  whory Dog(string n, int a) { my.name = n; my.age = a; }
}
whory main(): void {
  exists Dog d = new Dog("Rex");
}
EOF

# ---- a missing semicolon explains what a statement is
diag semicolon_help 'every statement ends with `;`' <<'EOF'
whory main(): void {
  exists int x = 5
  println(x);
}
EOF

# ---- no truthiness, and say so
diag no_truthiness 'there is no truthiness here' <<'EOF'
whory main(): void {
  exists int n = 5;
  if (n) { println("x"); }
}
EOF
diag if_parens 'condition is written in parentheses' <<'EOF'
whory main(): void {
  exists int n = 5;
  if n { println("x"); }
}
EOF

# ---- trait promises name the missing procedure and how to write it
diag trait_missing '`Dog` has no procedure `speak`' <<'EOF'
trait Talker {
  speak(): void;
}
whory skeleton Dog {
  whory string name;
  whory Dog(string n) { my.name = n; }
}
whory main(): void {
  exists Talker t = new Dog("Rex");
}
EOF

# ---- warnings, on by default
warn unused_local "'s' is declared but never used" <<'EOF'
whory main(): void {
  exists string s = "hi";
  println("done");
}
EOF
warn unused_param "parameter 'b' is never used" <<'EOF'
whory f(int a, int b): int { return a; }
whory main(): void { println(f(1, 2)); }
EOF
warn unreachable 'this statement can never run' <<'EOF'
whory main(): void {
  return;
  println("never");
}
EOF
warn shadowed "shadows the 'x' declared on line 2" <<'EOF'
whory main(): void {
  exists int x = 1;
  if (x > 0) {
    exists int x = 2;
    println(x);
  }
}
EOF
# two `exists` of one name used to emit C that would not compile - now it is
# an error that names the first declaration
diag redeclared "is declared twice in this block" <<'EOF'
whory main(): void {
  exists int x = 1;
  exists int x = 2;
  println(x);
}
EOF
diag redeclared_line 'the first one is on line 2' <<'EOF'
whory main(): void {
  exists int x = 1;
  exists int x = 2;
  println(x);
}
EOF
warn leaked "the result of 'split' is thrown away" <<'EOF'
whory main(): void {
  exists string s = "a b";
  split(s, " ");
  println(s);
}
EOF
warn dead_hermetic 'can never run' <<'EOF'
whory skeleton Dog {
  whory string name;
  whory Dog(string n) { my.name = n; }
  hermetic secret(): void { println(my.name); }
}
whory main(): void {
  exists Dog d = new Dog("Rex");
  println(d.name);
}
EOF
warn warn_help '= help: delete the declaration, or use the value' <<'EOF'
whory main(): void {
  exists string s = "hi";
  println("done");
}
EOF
warn warn_label 'never read' <<'EOF'
whory main(): void {
  exists string s = "hi";
  println("done");
}
EOF

# ---- -W silences every warning
diag_absent no_warn_unused "'s' is declared but never used" <<'EOF'
whory main(): void {
  exists string s = "hi";
  println("done");
}
EOF
# (the case above runs with --no-warn through $FZ, which is the point)

# ---- errors still win over warnings, and exit non-zero
cat > "$T/mixed.fz" <<'EOF'
whory main(): void {
  exists int unused = 1;
  int y = 2;
}
EOF
got=$($FZ "$T/mixed.fz" --check 2>&1); rc=$?
if [ $rc -ne 0 ] && printf '%s' "$got" | grep -qF 'a declaration needs `exists`'; then
  echo "  PASS  diag_error_beats_warning"; pass=$((pass+1))
else
  echo "  FAIL  diag_error_beats_warning (rc=$rc)"; fail=$((fail+1))
fi

# ---- --explain, the long form of a code
ex=$(python3 flowerzzz.py --explain FZ0002 2>&1)
if printf '%s' "$ex" | grep -qF 'FZ0002: names'; then
  echo "  PASS  diag_explain"; pass=$((pass+1))
else
  echo "  FAIL  diag_explain"; printf '%s\n' "$ex" | sed 's/^/        | /'; fail=$((fail+1))
fi
ex=$(python3 flowerzzz.py --explain 3 2>&1)
if printf '%s' "$ex" | grep -qF 'FZ0003: types'; then
  echo "  PASS  diag_explain_bare_number"; pass=$((pass+1))
else
  echo "  FAIL  diag_explain_bare_number"; fail=$((fail+1))
fi
# ---- every error points at the explanation
got=$(python3 flowerzzz.py --no-warn "$T/mixed.fz" --check 2>&1)
if printf '%s' "$got" | grep -qF 'try `fz --explain FZ0001`'; then
  echo "  PASS  diag_explain_footer"; pass=$((pass+1))
else
  echo "  FAIL  diag_explain_footer"; printf '%s\n' "$got" | sed 's/^/        | /'; fail=$((fail+1))
fi

echo "  $pass passed, $fail failed"
[ $fail -eq 0 ]
