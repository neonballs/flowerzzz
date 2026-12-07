#!/bin/bash
cd "$(dirname "$0")/.."
pass=0; fail=0
check() {
  local name="$1" expect="$2" got
  got=$(python3 flowerzzz.py "tests/$name.fz" --run 2>/dev/null)
  if [ "$got" = "$expect" ]; then
    echo "  PASS  $name"; pass=$((pass+1))
  else
    echo "  FAIL  $name"
    echo "        expected: $(echo "$expect" | tr '\n' '|')"
    echo "        got:      $(echo "$got" | tr '\n' '|')"
    fail=$((fail+1))
  fi
}
# same as check, but stderr must be empty: no leak report, no warnings
checkclean() {
  local name="$1" expect="$2" got err
  err=$(python3 flowerzzz.py "tests/$name.fz" --run 2>&1 >/tmp/fz_clean_out)
  got=$(cat /tmp/fz_clean_out)
  if [ "$got" = "$expect" ] && [ -z "$err" ]; then
    echo "  PASS  $name (no leaks)"; pass=$((pass+1))
  else
    echo "  FAIL  $name"
    echo "        expected: $(echo "$expect" | tr '\n' '|')"
    echo "        got:      $(echo "$got" | tr '\n' '|')"
    [ -n "$err" ] && echo "        stderr:   $(echo "$err" | head -3 | tr '\n' '|')"
    fail=$((fail+1))
  fi
}
# runs with stdin piped in
checkin() {
  local name="$1" input="$2" expect="$3" got
  got=$(printf "$input" | python3 flowerzzz.py "tests/$name.fz" --run 2>/dev/null)
  if [ "$got" = "$expect" ]; then
    echo "  PASS  $name"; pass=$((pass+1))
  else
    echo "  FAIL  $name"
    echo "        expected: $(echo "$expect" | tr '\n' '|')"
    echo "        got:      $(echo "$got" | tr '\n' '|')"
    fail=$((fail+1))
  fi
}
checkex() {
  local name="$1" expect="$2" got err
  err=$(python3 flowerzzz.py "examples/$name.fz" --run 2>&1 >/tmp/fz_ex_out)
  got=$(cat /tmp/fz_ex_out)
  if [ "$got" = "$expect" ] && [ -z "$err" ]; then
    echo "  PASS  examples/$name (no leaks)"; pass=$((pass+1))
  else
    echo "  FAIL  examples/$name"
    echo "        expected: $(echo "$expect" | tr '\n' '|')"
    echo "        got:      $(echo "$got" | tr '\n' '|')"
    [ -n "$err" ] && echo "        stderr:   $(echo "$err" | head -3 | tr '\n' '|')"
    fail=$((fail+1))
  fi
}

checkerr() {
  local name="$1" needle="$2" out rc
  out=$(python3 flowerzzz.py "tests/$name.fz" --run 2>&1); rc=$?
  if [ $rc -ne 0 ] && echo "$out" | grep -q "$needle"; then
    echo "  PASS  $name (rejected: $needle)"; pass=$((pass+1))
  else
    echo "  FAIL  $name  (rc=$rc)"; echo "$out" | head -3; fail=$((fail+1))
  fi
}

check t_hello   $'hello\n7\nn=5'
check t_loops   $'0\n1\n2\n3\n4\n3'
check t_arrays  $'3\n10\n30\n30\n2'
check t_dog     $'Mog has 8\nMog'
check t_strings $'abcd\nabcd1\n1abcd\ntrue\nfalse'

check t_stress  $'120\nGT -> 300\n150\ni=1\ni=3\nann?\nbo?\ncy?'

check t_string2   $'15\nH\nHello\nHELLO WORLD\n8\nfalse\ntrue\ntrue\nababab\n43\n7!\ntrue\ncopy'
check t_arrays2   $'4\n3\n7\ntrue\n2\n9\n9\n3\n0'
check t_classarr  $'3\nhi ann\nhi bo\nhi cy\ncy\n1'
check t_compound  $'tick\n10\n21\n7\nab3'

checkclean t_clean $'xy\nab\ntag:k\nnew'

# ---- stdlib ----
check t_math   $'7\n3\n9\n10\n-1\n7\n1024\ntrue\ntrue'
check t_arrlib $'22\n5\n1\n9\n0\n0'
checkin t_io   'hello\nworld\n41\n' $'hello\nworld\n42'
checkclean t_strlib $'3\nbo\nann + bo + cy\none 2 2\n007\nab..\ntrue\n0\ntrue'
checkclean t_mathlib2 $'1\n0\n9\n100\n0'

checkerr e_hermetic   "hermetic"
checkerr e_type       "exists as int"
checkerr e_undef      "there exists no 'nope'"
checkerr e_index      "out of bounds"
checkerr e_forallfree "while forall is walking it"
checkerr e_stdargs    "takes 1 argument"
checkclean t_float    $'4.75\n2.25\n4.375\n2.8\n-3.5\ntrue\ntrue\n4.5\n4.5\n6\n3\n3.5\n1.4142135623731\n2.5\n1\n1\n1.4142135623731\n1.5\n3.5!\n0\n0\n5'
checkclean t_floatarr $'3\n1.5\n4\n11.5\n2.875\n1.5\n4.5\n4.5\n3'
checkclean t_exec     $'hello\nworld\n\n0\n---\n3\n2\na\ntrue\nwritten by flowerzzz\n0'
checkclean t_multidim $'21\n6\n2\n3\nbob\ncy\n8\n9\n3\n4\n3\n8\n7'
checkerr e_floatmod   "use fmod"
checkerr e_narrow     "exists as int, but you gave it float"

checkclean t_defer $'body\nB\nA\nreturning\ncleanup\nfell through\ncleanup\n0\niter\niter\n2\niter'
checkclean t_contract $'5\n60'
checkclean t_use $'8\n49\n25'
checkclean t_trait $'[7] Rex says woof\n[3] Mog says meow\n[7] Rex says woof'
checkclean t_choice $'circle 2\n12.56636\nrect 3x4\n12\npoint\n0'
checkclean t_v2 $'ok\n12\n30\n30'
checkerr e_traitconf "cannot be used as Speaker"
checkerr e_nonexh   "does not handle: B"
checkerr e_usemiss  "use cannot find"
checkclean t_maps $'3\n36\n41\n0\ntrue\n-1\ntrue\n2\n37\n2\nbob\nada\ntwo\nmany\n2\ntrue\ntrue\n36.6\n2\n200\n289\n39601\n200\n0\n0\nHello, World\n12\nHELLO, WORLD\nhello, world\ndlroW ,olleH\nHello, world\ntrue\n9\n12\n3\ntrue\ntrue\nfalse\nHello, there\nbaa\nbody\nbody\nababab\n43\ntrue\ntrue\ntrue\nfalse\nHello\nH\n3\nb\n3\nthree\n3\nbb\n3\na-b-c\n5\n5\n3\n2\ntrue\n2\n3\n3\n1\n6\n5\n10\n4\n2\n1\n9\n4\ntrue\n0\n0\n4\n10\n2\n2\naa\n1.5\n4\n2\ntrue\n6\n3\n1\n3\n4'
checkerr e_mapkey    "a map key must be int or string"
checkerr e_mapval    "a map value cannot be"
checkerr e_sliceskels "skeleton element would come back shared"
# proof checker: accepts a real derivation, rejects four bad ones
checkclean t_logic $'subst: A100001. 101 in 100001\nnaive: A101. 101 in 101\nderive: valid derivation, 8 steps\nconcl:  301 = 301\nmisuse: step 4: modus ponens wants an implication at step 2, found: 400 = 400\nfake ax: step 1: cited as an axiom but is not one: 500 = 501\nforward: step 2: cites step 5, which is not an earlier step\nseparation unregistered: step 1: cited as an axiom but is not one: A900. E901. A600. ((600 in 901 -> (600 in 900 and not 600 in 600)) and ((600 in 900 and not 600 in 600) -> 600 in 901))\nseparation registered:   valid derivation, 1 steps'
# the library, used for something
checkex proof $'1. P -> P\n   valid derivation, 5 steps\n   proved: (100 in 101 -> 100 in 101)\n\n2. symmetry of equality\n   valid derivation, 7 steps\n   axiom:    A0. A1. (0 = 1 -> 1 = 0)\n   instance: (300 = 301 -> 301 = 300)\n   round trip lands on the axiom: true\n\n3. a derivation that does not follow\n   step 4: the antecedent of step 3 is (100 in 101 -> (100 in 101 -> 100 in 101)) but step 2 proves ((100 in 101 -> ((100 in 101 -> 100 in 101) -> 100 in 101)) -> ((100 in 101 -> (100 in 101 -> 100 in 101)) -> (100 in 101 -> 100 in 101)))\n\nchecker behaves: two proofs accepted, one rejected'

echo
echo "  $pass passed, $fail failed"
[ $fail -eq 0 ]
