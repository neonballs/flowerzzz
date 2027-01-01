#!/bin/bash
cd "$(dirname "$0")/.."
pass=0; fail=0
check() {
  local name="$1" expect="$2" got
  got=$(python3 flowerzzz.py --no-warn "tests/$name.fz" --run 2>/dev/null)
  # $( ) drops trailing newlines; a $'...\n' expectation keeps one, so trim it
  expect="${expect%$'\n'}"
  if [ "$got" = "$expect" ]; then
    echo "  PASS  $name"; pass=$((pass+1))
  else
    echo "  FAIL  $name"
    echo "        expected: $(echo "$expect" | tr '\n' '|')"
    echo "        got:      $(echo "$got" | tr '\n' '|')"
    fail=$((fail+1))
  fi
}
# the index: `fz search` must answer, and must not claim anything false
checksum() {
  local name="$1" expect="$2" got
  got=$(python3 fzsearch.py "$name" 2>&1)
  if printf '%s' "$got" | grep -qF -- "$expect"; then
    echo "  PASS  search $name"; pass=$((pass+1))
  else
    echo "  FAIL  search $name"
    echo "        wanted to see: $expect"
    echo "        got: $(printf '%s' "$got" | head -3 | tr '\n' '|')"
    fail=$((fail+1))
  fi
}
checkaudit() {
  local got
  got=$(python3 fzsearch.py --audit 2>&1); local rc=$?
  if [ $rc -eq 0 ] && printf '%s' "$got" | grep -q "clean"; then
    echo "  PASS  search --audit (man pages agree with the compiler)"; pass=$((pass+1))
  else
    echo "  FAIL  search --audit"
    printf '%s\n' "$got" | tail -8
    fail=$((fail+1))
  fi
}
# same as check, but stderr must be empty: no leak report, no warnings
checkclean() {
  local name="$1" expect="$2" got err
  err=$(python3 flowerzzz.py --no-warn "tests/$name.fz" --run 2>&1 >/tmp/fz_clean_out)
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
# horseback jobs finish in whatever order the pool feels like, so compare the
# lines as a set rather than as a sequence
checkset() {
  local name="$1" expect="$2" got
  got=$(python3 flowerzzz.py --no-warn "tests/$name.fz" --run 2>/dev/null | sort)
  if [ "$got" = "$(printf '%s\n' "$expect" | sort)" ]; then
    echo "  PASS  $name"; pass=$((pass+1))
  else
    echo "  FAIL  $name"
    echo "        expected (any order): $(echo "$expect" | tr '\n' '|')"
    echo "        got:                  $(echo "$got" | tr '\n' '|')"
    fail=$((fail+1))
  fi
}
# ...and it must also be leak-free
checksetclean() {
  local name="$1" expect="$2" got err
  err=$(python3 flowerzzz.py --no-warn "tests/$name.fz" --run 2>&1 >/tmp/fz_set_out)
  got=$(sort /tmp/fz_set_out)
  if [ "$got" = "$(printf '%s\n' "$expect" | sort)" ] && [ -z "$err" ]; then
    echo "  PASS  $name (no leaks)"; pass=$((pass+1))
  else
    echo "  FAIL  $name"
    echo "        expected (any order): $(echo "$expect" | tr '\n' '|')"
    echo "        got:                  $(echo "$got" | tr '\n' '|')"
    [ -n "$err" ] && echo "        stderr:   $(echo "$err" | head -3 | tr '\n' '|')"
    fail=$((fail+1))
  fi
}

# runs with stdin piped in
# runs the program and checks the exit status as well as stdout
checkexit() {
  local name="$1" want_rc="$2" expect="$3" got rc
  got=$(python3 flowerzzz.py --no-warn "tests/$name.fz" --run 2>/dev/null)
  rc=$?
  if [ "$got" = "$expect" ] && [ "$rc" = "$want_rc" ]; then
    echo "  PASS  $name (exit $rc)"; pass=$((pass+1))
  else
    echo "  FAIL  $name"
    echo "        expected exit $want_rc, got $rc"
    echo "        expected: $(echo "$expect" | tr '\n' '|')"
    echo "        got:      $(echo "$got" | tr '\n' '|')"
    fail=$((fail+1))
  fi
}
# graphics: run headless against SDL's offscreen driver, so the suite needs
# no display. Real code path, no monitor.
checkgfx() {
  local name="$1" expect="$2" got err
  err=$(SDL_VIDEODRIVER=offscreen python3 flowerzzz.py --no-warn "tests/$name.fz" --gfx --run 2>&1 >/tmp/fz_gfx_out)
  got=$(cat /tmp/fz_gfx_out)
  if [ "$got" = "$expect" ] && [ -z "$err" ]; then
    echo "  PASS  $name (headless, no leaks)"; pass=$((pass+1))
  else
    echo "  FAIL  $name"
    echo "        expected: $(echo "$expect" | tr '\n' '|')"
    echo "        got:      $(echo "$got" | tr '\n' '|')"
    [ -n "$err" ] && echo "        stderr:   $(echo "$err" | head -3 | tr '\n' '|')"
    fail=$((fail+1))
  fi
}
checkin() {
  local name="$1" input="$2" expect="$3" got
  got=$(printf "$input" | python3 flowerzzz.py --no-warn "tests/$name.fz" --run 2>/dev/null)
  if [ "$got" = "$expect" ]; then
    echo "  PASS  $name"; pass=$((pass+1))
  else
    echo "  FAIL  $name"
    echo "        expected: $(echo "$expect" | tr '\n' '|')"
    echo "        got:      $(echo "$got" | tr '\n' '|')"
    fail=$((fail+1))
  fi
}
# like checkin, but SGR colour codes are stripped from the output first
checkin_plain() {
  local name="$1" input="$2" expect="$3" got
  got=$(printf "$input" | python3 flowerzzz.py --no-warn "tests/$name.fz" --run 2>/dev/null | sed 's/\x1b\[[0-9;]*m//g')
  # $( ) drops trailing newlines; a $'...\n' expectation keeps one, so trim it
  expect="${expect%$'\n'}"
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
  err=$(python3 flowerzzz.py --no-warn "examples/$name.fz" --run 2>&1 >/tmp/fz_ex_out)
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

checkaudit() {
  local name="$1" needle="$2" out
  out=$(python3 flowerzzz.py --no-warn "tests/$name.fz" --audit --check 2>&1)
  if echo "$out" | grep -q "$needle"; then
    echo "  PASS  $name (audit notes: $needle)"; pass=$((pass+1))
  else
    echo "  FAIL  $name (no audit note matching '$needle')"; echo "$out" | head -4
    fail=$((fail+1))
  fi
}
checkerr() {
  local name="$1" needle="$2" out rc
  out=$(python3 flowerzzz.py --no-warn "tests/$name.fz" --run 2>&1); rc=$?
  if [ $rc -ne 0 ] && echo "$out" | grep -q "$needle"; then
    echo "  PASS  $name (rejected: $needle)"; pass=$((pass+1))
  else
    echo "  FAIL  $name  (rc=$rc)"; echo "$out" | head -3; fail=$((fail+1))
  fi
}

check t_hello   $'hello\n7\nn=5'
check t_power   $'1024\n512\n-4\n18\n1\n1.4142135623731\n1099511627776\n2\n125'
check t_forstep_inc $'10\n16\n321\n3'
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
check t_round  $'2\n3\n-3\n-2\n2\n-3\n7\n3\n-2\n7\n2\n-2\n50\n-50\n1325\n3.14\n1235\n-1\n0.333\n6.4'
check t_emptyarr $'0\n0\n0\n0\n0\ndone'
check t_arrlib $'22\n5\n1\n9\n0\n0'
check t_bitwise $'8\n14\n6\n-13\n48\n3\n0\n-4\n15\n15\n19\n240\n24\n7\nfalse\ntrue\nfalse\ntrue\n1099511627776\n1\n1\n1\n28\n8\nfalse\n3\n8\n0\n0\n-1\n0\n1\n0\n-1\n0\n-1\n0'
checkclean t_arr_remove $'20\n2\n10\n30\naa 1'
checkclean t_bytesbuf $'3\n104\n65\nHjA\nb"HjA"\n4\n0\n....\n6\n0\n..\nHjA!\n33\n3\n1\n-1\njA\nAj\n0\nAj.\nHjAAj.\nHjAAj.Aj\n6\n-1\n0\ntrue\ntrue\nok\n2'
checkexit t_bytes_abort 70 $''
checkin t_io   'hello\nworld\n41\n' $'hello\nworld\n42'
checkin t_stdin_eof 'a\n\nb\nlast' $'line:a\nline:b\nline:last\nkept 3\nrest 0'
checkclean t_strlib $'3\nbo\nann + bo + cy\none 2 2\n007\nab..\ntrue\n0\ntrue'
checkclean t_forall_early $'3\n6\n13\n9\n15'
checkclean t_mathlib2 $'1\n0\n9\n100\n0'
check t_i64     $'1000000000000000000\n1000000000000000001\n9223372036854775807\n2147483648\n2000000000000000000\n2500000000000000000\n0\n1000000000000000007\n-2147483649\n500000000000000000\nv=1000000000000000000'
check t_i64arr  $'3\n1000000000\n3000000000\n6000000000\n2000000000\n1000000000\n3000000000\ntrue\n1000000000\n6000000000\n3000000000\n3'
check t_hexesc  $'ABC\nA=A tab[\t]done\n3\nutf8 \xc3\xa9 ok\n["] [\\]\nno escape: no'
check t_conv    $'705032704\n42\n3\n-3\n9000000000000000000\n4e+18\n2469135780246\ntrue'

check t_ternary $'4\nyes\nb\n1\n10\n20\n7\n1\n2\n2\n0\n28\n30\n1\n4\n2\nab\n2'
checkerr e_tern_cond 'the condition of `cond ? a : b` must be a bool, got int'
checkerr e_tern_type 'the branches of `cond ? a : b` must have the same type, got int and string'
checkerr e_tern_void 'and the branch after the `?` is void'
check t_bits $'28\n3\n8\n3\n8\n134217728\n-2147483648\n-2147483648\n-2147483648\n3\n65535\n32\n32\n0\n0\n0\n0\n0\n32\n60\n3\n576460752303423488\n16\n32\n64\n15\n0\n1\n127\n1\n100\n128\n1329227995784915872903807060280344576\n3\n3\n4\n4'
# the same intrinsics, built with a CPU named: __BMI2__/__PCLMUL__ are set and
# the runtime probe is compiled out. The answers must not change.
_plain=$(python3 flowerzzz.py --no-warn tests/t_bits.fz --opt 3 --run 2>/dev/null)
_native=$(python3 flowerzzz.py --no-warn tests/t_bits.fz --opt 3 --native --run 2>/dev/null)
if [ -n "$_plain" ] && [ "$_plain" = "$_native" ]; then
  echo "  PASS  t_bits_native"; pass=$((pass+1))
else
  echo "  FAIL  t_bits_native"; echo "        plain and --native disagree"; fail=$((fail+1))
fi
checkerr e_bits_type  "b_clz needs an integer, not float"
checkerr e_bits_bytes "b_popcount_bytes needs a bytes, not string"
check t_method_ensure $'5\n8\n10\n210\nplain 210'
checkerr e_old_local  "old(local): only a parameter can be captured at entry"
checkerr e_hermetic   "hermetic"
checkerr e_hexshort   "expected two hex digits after"
checkerr e_hexbad     "expected two hex digits after"
checkerr e_i64lit     "exists as int64, but you gave it int128"
checkerr e_i128lit    "does not fit in int128"
checkerr e_tryfree    "is the message bound by catch"
checkerr e_failarg    "fail needs a string message"
checkerr e_i64conv    "needs an int, int64, float or string"
# visibility is mandatory and it says what it means
checkerr e_vis_missing_skel  "skeleton 'Dog' needs overt or hermetic"
checkerr e_vis_missing_field "field 'age' of skeleton 'Dog' needs overt or hermetic"
checkerr e_vis_missing_proc  "procedure 'birthday' of skeleton 'Dog' needs overt or hermetic"
checkerr e_vis_missing_fn    "procedure 'add' needs overt or hermetic"
checkerr e_ctor_hermetic     "constructor of skeleton 'Dog' cannot be hermetic"
checkerr e_tostring_hermetic "'Dog.to_string' cannot be hermetic"
checkerr e_hermetic_skel     "skeleton 'Secret' is hermetic - only code in vis_lib.fz"
checkerr e_hermetic_proc     "procedure 'hidden_thing' is hermetic - only code in vis_lib.fz"
checkerr e_hermetic_leak     "exposes hermetic skeleton 'Secret'"
checkaudit t_dead_hermetic "is hermetic and nothing else in 'Box' calls it"
checkclean t_jsonx $'hi\n1.5\ntrue\n{"a":1.5,"b":[-2,3],"c":"hi","d":true,"e":null}\n-350'
checkclean t_hermetic_ok $'2\n5\n8\ncount=2'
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
checkerr e_powneg   "negative exponent"
checkerr e_powtype  "needs two numbers"
checkerr e_emptyarr   "cannot tell what type an empty"
checkerr e_narrow     "exists as int, but you gave it float"
checkclean t_trig $'1\n1\n1\n1.570796\n1.570796\n0.785398\n0.785398\n0\n1\n0\n5\n1\n0\n3\n3\n180\n3.141593\n0\n1'
checkerr e_asindom   "asin needs -1 <= x <= 1"
checkerr e_logdom    "log needs a positive number"

checkclean t_defer $'body\nB\nA\nreturning\ncleanup\nfell through\ncleanup\n0\niter\niter\n2\niter'
checkclean t_defer_brace $'body 4\nsecond\ninner\nclosed 4\n8'
checkclean t_strbuild $'ab0ab1ab2ab3\n12'
checkclean t_generics $'42\nhi\ntrue\n9\n2.5\nvalue 7\nvalue s\n4\np'
checkerr e_generic_ambig "cannot tell what 'T' is"
checkerr e_generic_clash "'T' is asked to be int and string" 
checkclean t_contract $'5\n60'
checkclean t_use $'8\n49\n25'
checkclean t_global $'g2\ng12'
checkclean t_trait $'[7] Rex says woof\n[3] Mog says meow\n[7] Rex says woof'
checkclean t_choice $'circle 2\n12.56636\nrect 3x4\n12\npoint\n0'
checkclean t_v2 $'ok\n12\n30\n30'
checkclean t_tostring $'Rex the dog, age 4\nRex the dog, age 4\nRex the dog, age 4\nVictoria: Rex the dog, age 4'
checkerr e_traitconf "cannot be used as Speaker"
checkerr e_tostring "cannot be printed"
checkerr e_nonexh   "does not handle: B"
checkerr e_usemiss  "use cannot find"
checkclean t_maps $'3\n36\n41\n0\ntrue\n-1\ntrue\n2\n37\n2\nbob\nada\ntwo\nmany\n2\ntrue\ntrue\n36.6\n2\n200\n289\n39601\n200\n0\n0\nHello, World\n12\nHELLO, WORLD\nhello, world\ndlroW ,olleH\nHello, world\ntrue\n9\n12\n3\ntrue\ntrue\nfalse\nHello, there\nbaa\nbody\nbody\nababab\n43\ntrue\ntrue\ntrue\nfalse\nHello\nH\n3\nb\n3\nthree\n3\nbb\n3\na-b-c\n5\n5\n3\n2\ntrue\n2\n3\n3\n1\n6\n5\n10\n4\n2\n1\n9\n4\ntrue\n0\n0\n4\n10\n2\n2\naa\n1.5\n4\n2\ntrue\n6\n3\n1\n3\n4'
checkerr e_moved   "no longer owns its value"
checkerr e_moved2  "no longer owns its value"
checkerr e_mapkey    "a map key must be int or string"
checkerr e_mapval    "a map value cannot be"
checkerr e_sliceskels "skeleton element would come back shared"
# proof checker: accepts a real derivation, rejects four bad ones
checkclean t_logic $'subst: A100001. 101 in 100001\nnaive: A101. 101 in 101\nderive: valid derivation, 8 steps\nconcl:  301 = 301\nmisuse: step 4: modus ponens wants an implication at step 2, found: 400 = 400\nfake ax: step 1: cited as an axiom but is not one: 500 = 501\nforward: step 2: cites step 5, which is not an earlier step\nseparation unregistered: step 1: cited as an axiom but is not one: A900. E901. A600. ((600 in 901 -> (600 in 900 and not 600 in 600)) and ((600 in 900 and not 600 in 600) -> 600 in 901))\nseparation registered:   valid derivation, 1 steps'
# the library, used for something
checkex proof $'1. P -> P\n   valid derivation, 5 steps\n   proved: (100 in 101 -> 100 in 101)\n\n2. symmetry of equality\n   valid derivation, 7 steps\n   axiom:    A0. A1. (0 = 1 -> 1 = 0)\n   instance: (300 = 301 -> 301 = 300)\n   round trip lands on the axiom: true\n\n3. a derivation that does not follow\n   step 4: the antecedent of step 3 is (100 in 101 -> (100 in 101 -> 100 in 101)) but step 2 proves ((100 in 101 -> ((100 in 101 -> 100 in 101) -> 100 in 101)) -> ((100 in 101 -> (100 in 101 -> 100 in 101)) -> (100 in 101 -> 100 in 101)))\n\nchecker behaves: two proofs accepted, one rejected'
# to_int is polymorphic like to_string: float truncates, string parses
check t_try $'start\ncaught: boom\nbounds: index 5 out of bounds for length 2\ndiv: division by zero\ninner: inner\nouter: rethrown\ncaught without a name\nkept\ndone'
check t_128 $'170141183460469231731687303715884105727\n-170141183460469231731687303715884105727\n170141183460469231731\n1000000000000000000000000000000000000\n123456789012345678901234567890\n7\n10\n4\nconcat 170141183460469231731687303715884105727\n170141183460469231731687303715884105727 concat\n2.86797199079244131346e-10\n3.14159265358979323851\n4\n3\n-1\n1.70141183460469e+38'
check t_conv128 $'123456789012345678901234567890\ntrue\n3.25\n3\n3\n3\n5\n5\n5\n42\n1.5\n3\n1\n2.5'
check t_toint $'3\n-3\n43\n-12\n7\ntrue\ntrue'
check t_u64 $'9223372036854775808\n8\n4294967295\n170141183460469231731687303715884105728\n340282366920938463463374607431768211455\n256\n10\n0\n1\n9\n15\n18446744073709551615\n-1\n123456789012345678901234567890\n4294967295\n3\n-4\n0\n31\n8\nv=18446744073709551615\n0\n3.5\n3.5'
checkerr e_mix     "cannot mix int64 and uint64"
checkerr e_suffix  "unknown suffix 'q' on the number 12q"
checkerr e_usuffix "a float literal cannot take the integer suffix 'u64'"
check t_bytes   $'65\n67\n3\n65,66,67\nA'
check t_nocheck $'8\n2\n7\n4\n9\n9\n5\n11\n5\n0\n101\n65\ncaught: index 9 out of bounds for length 4\ntrue'
checkerr e_nocheck "nocheck is only for arrays and bytes"
check t_overload $'hello\nhello, tamsin\nhey\nhey\n5\n6\n9\n5\n7\n8\n20\n9\n10\n42\n6'
checkerr e_overload_arity "already takes 1 argument"
checkerr e_overload_count "takes 1 or 2 argument"
check t_strsort $'apple,fig,pear\n1\n-4'
check t_old     $'105'
# the utility libraries
check t_newlibs $'flag ok=true v=true n=true out=o.txt pos=2\nflag err=true missing value for --out\nfs file=true size=0\nfs gone=true\n  [PASS] add\n  [FAIL] str -> str: expected "b", got "a"\nsuite: 1/2 passed\ntestx clean=false\nurl https example.com 8080 /a/b top y=hi there\nenc=a%20b%26c\npool sum=499500 max=999 min=0 count7=1\ncsv rows=2 who=Doe, Jane round=true\njson ok=true a=1 b1=2 type=object keys=2 built={"name":"alpha","n":7}\npretty lines=4'
check t_libs $'gcd(48,18)=6 lcm(4,6)=12\nprime(97)=true prime(91)=false\nprimes<20=2,3,5,7,11,13,17,19\nbinom(10,3)=120 modpow(2,100,1000)=376\n255 base16=ff\n1994 roman=MCMXCIV\nThe Quick Brown Fox\nhello_world_now\nhelloWorldNow\nhello-world-2026\nlevenshtein(kitten,sitting)=3\nabc...\n1,234,567\n$1,234,567.89\n3.142\n1.5 KB\n22nd\n1h 2m 5s\nemail=truefalse\nipv4=truefalse\nuuid=true\nluhn=truefalse\nurl=truefalse\nsorted=1,3,5,9\ntake2=5,3\nrot1=3,9,1,5\nmean=4.50\nstddev=3.416\nleap2024=true leap1900=false\nroundtrip=2026-12-07\nweekday=Monday\nplus30=2027-01-06\n/a/c/d\n/usr/bin\nc\naGVsbG8gd29ybGQ=\nhello world\nrand=89,30\ncsv rows=2 cell=x,y\na,b\n1,"x,y"\n+---+---+\n| k | v |\n+---+---+\n| a | 1 |\n+---+---+\njson ok=true\nname=alpha\nn=42\ntags=2\nemit={"name":"alpha","n":42,"tags":["a","b"]}\ndone'
check t_tui $'red=<E>[31m\nreset=<E>[0m\nbright=<E>[96m\nbg=<E>[43m\nsgr=<E>[7m\nfg256=<E>[38;5;255m\nrgb=<E>[38;2;1;2;3m\nbold=<E>[1mhi<E>[0m\npaint=<E>[32mok<E>[0m\nwrap=<E>[34mb<E>[0m\nvisible=5\ncut=<E>[31mhello...<E>[0m\npadlen=5\n[  hi  ]\nbadge=<E>[1m<E>[36m[TAG]<E>[0m msg\n--- mid ---\n-----\n+------------+\n| T          |\n+------------+\n| one        |\n| two longer |\n+------------+\n+-------+\n| multi |\n+-------+\n| a     |\n| b     |\n+-------+\nbar=load [<E>[32m##<E>[0m------]  25%\npct=75 100\npb=bar [<E>[32m<E>[0m........]   0%\npb2=next [<E>[32m<E>[0m........]   0%\npac=pac [<E>[1m<E>[33mC<E>[0m o  o  o ]   0%\n| spin\n· spin\nchecklist=<E>[1mlist<E>[0m\n  <E>[32m[X]<E>[0m a\n  <E>[31m[ ]<E>[0m b\n\ndone\n'
checkin_plain t_tui_ask 'tam\n\n\nyes\nmaybe\n\n3\nx\n9\n2\n' $'name [anon]:  name=tam\nnick [anon]:  nick=anon\nsure? [y/N] a=false\nreally? [Y/n] b=true\nsure? [y/N] [WARN] Please answer \'y\' or \'n\'.\nsure? [y/N] c=false\ncount [1..5]:  n=3\npick\n  1) alpha\n  2) beta\n  3) gamma\nSelect [1-3]: [ERR] Invalid selection. Try again.\nSelect [1-3]: [ERR] Invalid selection. Try again.\nSelect [1-3]: pick=1 beta\n'
check t_output  $'load.. done\nx=42\nabc\n3.5\ntrue'
checkexit t_exit 3 $'before'
checkexit t_exit0 0 $'before'
checkclean t_fields  $'2\n2\nstuff'
checkclean t_alias   $'xy\nxy\n2\n3'
# a borrowed field handed back by a getter, and a value handed to a setter
checkclean t_borrow  $'air q1\nrarara q2\n2\nrarara q2'
# an array element or a field is borrowed too: reading one hands out a copy
checkclean t_borrowelem $'one\ntwo\none\nab\nb\na\nk'

echo
# program arguments: anything after -- reaches args() inside main()
_argout=$(python3 flowerzzz.py tests/t_argv.fz --run -- foo "bar baz" 2>/dev/null)
if [ "$_argout" = "$(printf '2\nfoo\nbar baz')" ]; then
  echo "  PASS  t_argv"; pass=$((pass+1))
else
  echo "  FAIL  t_argv"; echo "        got: $(echo "$_argout" | tr '\n' '|')"; fail=$((fail+1))
fi
# --native reaches the C compiler as -march=native (via a cc wrapper that logs)
_cclog=$(mktemp)
cat > "$_cclog.cc" <<'CCEOF'
#!/bin/sh
echo "$*" >> "$FZ_CCLOG"
exec /usr/bin/gcc "$@"
CCEOF
chmod +x "$_cclog.cc"
FZ_CCLOG=$_cclog python3 flowerzzz.py tests/t_argv.fz --opt 3 --native \
    --cc "$_cclog.cc" -o "$_cclog.bin" >/dev/null 2>&1
if grep -q -- '-O3 -march=native' "$_cclog"; then
  echo "  PASS  t_native_flag"; pass=$((pass+1))
else
  echo "  FAIL  t_native_flag"; echo "        cc args: $(cut -c1-80 "$_cclog")"; fail=$((fail+1))
fi
rm -f "$_cclog" "$_cclog.cc" "$_cclog.bin"
# the searchable index
python3 tools/mkindex.py >/dev/null 2>&1
checksum string "UTF-8 text"
checksum array "growable list"
checksum split "cut on a separator"
checksum upper "upper-cased"
checksum push "append"
checksum zfc "use \"zfc.fz\";"
checkaudit

# ---- horseback: fire a call at the pool and keep going
checksetclean t_horseback $'before\nafter\nfrom the worker'
checksetclean t_horseback_args $'copy: hello\nskel: amy\nmain kept: hello'
checksetclean t_horseback_trait $'box 7\nend'
checksetclean t_horseback_many $'0\n1\n2\n3\n4\n5\n6\n7'
checksetclean t_task_burst $'3749975000\n50000\n92\nlast'
checksetclean t_horseback_wait $'49\n81\nhi tam\nnoisy done'
checksetclean t_alloc_threads 515560
checksetclean t_free_reassign 0!,1!,2!
checksetclean t_horseback_nested 112
checksetclean t_horseback_abandon $'not waiting\nnoisy'
# tasks collected in a task[] array and waited later, in order
checkclean t_taskarr $'14\n4'
checkclean t_taskarr_str $'hi\nhi\nhi\ndone'
# a task[][] - pushing a refined task[] into an outer array must bind the
# outer element's result type too, or wait() sees a void task
checkclean t_taskarr2d $'6\n126'
checkerr e_taskarr_mix "task of string"
# a task variable pushed into a task[] is boxed into the uniform handle, so
# wait/pop/wait_any/forall all see the right shape and the right result type
checkclean t_taskarr_var $'9\n25\n36\n29'
# task<T> names a task's result type, so a task array can cross into a
# skeleton field and still yield a value from wait()
checkclean t_tasktyped $'0\n10\n20'
checkerr e_tasktyped_void 'a task of int'
# arrays are shared into horseback jobs and copy-on-write on the first
# mutating owner, so no deep copy is paid and the job keeps its snapshot
checkclean t_sharecow $'owner len: 7\njob sum: 15'
# horseback(t) on a stored task sends it and yields the handle, so you can
# park a job, then send-and-keep it in one expression
checkclean t_horseback_task $'30\n25\n36'
# a task built by a plain call does not start until it is sent off
checkclean t_task_lazy $'built\nfalse\n42\n54\nfalse\ndone'
checkclean t_task_sendfree $'built 2\nfreed'
# wait_any reports whichever task came back first
checkclean t_task_waitany $'scalar 1\nvalues 11 22\narray 1\nvalues 11 22\n-1'
checkerr e_task_send_twice "already sent off"
checksetclean t_nnx $'sigmoid(0) = 0.5\ndsigmoid(0.5) = 0.25\nneuron in range: true\nlayer in range: true\nzeros 7 / random 5: 7 5\nxor converged: true'
checkerr e_horseback_twice "was already waited on"
checkerr e_horseback_nottask "is not a task"
checkerr e_horseback_builtin "horseback can only send a procedure you wrote"
checkerr e_horseback_arity "'f' takes 1 argument(s), you gave 2"

# ---- blacksmith: the GPU. These need a real OpenCL device, so a machine
# without one skips them instead of failing the suite.
cat > /tmp/fz_gpu_probe.fz <<'FZ'
exists int[] pa = [7, 8, 9];
exists metal pm = metal_of(pa);
exists int[] pb = thaw(pm);
println(pb[2]);
free(pb); free(pm); free(pa);
FZ
GPU_OK=0
[ "$(python3 flowerzzz.py --no-warn --run /tmp/fz_gpu_probe.fz 2>/dev/null)" = "9" ] && GPU_OK=1
checkgpu() {
  if [ "$GPU_OK" != 1 ]; then
    echo "  SKIP  $1 (no OpenCL device)"; return
  fi
  check "$@"
}
checkgpuclean() {
  if [ "$GPU_OK" != 1 ]; then
    echo "  SKIP  $1 (no OpenCL device)"; return
  fi
  checkclean "$@"
}
checkgpu t_metal_int $'len 4\n1 4 9 16 '
checkgpuclean t_metal_float '0.5 1 1.75 '
checkgpuclean t_metal_i64 $'7000000\n9000000'
checkgpuclean t_metal_two '110 220 330 '
checkgpuclean t_metal_anvil $'pieces 2\n[0] 4 9 16 \n[1] 8 27 64 '
checkgpuclean t_metal_scalar $'scale 10 20 30 \naddidx 1 3 5 \nmix 10 21 32 \nedge 0 0 1 \ntorus 1 2 0 \nhalf 0.5 1 1.5 '
# the kernel source is checked at compile time, so these fail without a GPU too
checkerr e_metal_str "the GPU has no strings"
checkerr e_metal_args "forge needs 3 argument(s)"
checkerr e_metal_thaw "thaw needs to know"
checkerr e_metal_shape "not string"
checkerr e_metal_i64div "divides 64-bit integers"

# ---- graphics: real SDL2, offscreen driver, no display required
checkgfx t_gfx $'true\n200\n120\nCanvas 200x120\n24\n10\n0\ntrue\nfalse\ntrue\n0\nfalse'
checkgfx t_gfx_rt_dump "no leak"
checkgfx t_fz3d_tex $'10 20 30\n255 0 128\n4x4 16\n10\n255,0 0,255\n255 255\n255 200 40\n180 255 255\ntrue\n100 100 0\n155\ntrue\ntrue\n16x16 255 255\n0 255 255\n1 0 false\nfalse\ntrue 72\ntrue\ntrue 6\nfalse\ntrue\ntrue\ntrue\ntrue'
checkgfx t_fz3d2 $'119\n97\n32\n27\n1073741904\n1073741906\n1073742049\n55\n-1\n0 1 2\n3 3\n1 0.5\n60 5\n4\n-100000\n3 4 4\n1.5\ntrue\ndone'
checkgfx t_fz3d2_mesh $'-1\n-1\n0 1\n12\n2\n0 0 0\n0 1 2\nfalse\n-100000\n1 0.5 0\n2 3 1\ntrue 0.5\n60 3\n-100000\n5 5\n32 48 64\ntrue\ndone'
checkgfx t_fz3d_shadow $'false false\nfalse\ntrue\n0\n1\n1\nao near\nao open clean\nfalse false\ndone'
checkgfx t_fz3d_pixel $'ao_alone_lit true\nshadow_dark true\nopen_kept true\nface_dark true'
checkgfx t_shadow_box "PASS t_shadow_box"
checkgfx t_fz3d2_gpu $'gpu true\nsky 1315605 floor 2960689 box 8140843\nshadow 921103 ao 2697516 cpu 5791090\nPASS t_fz3d2_gpu'
check t_gpu_soup $'tris 24\nsky 78888 floor 35000 box 66241\nshadow floor 14000 box 26791\nao floor 33000 post floor 25000\nPASS t_gpu_soup'
check t_audiox $'440\n523\n80 26000\ntrue\ntrue\n18000 21999\ntrue true\n0 true\ntrue\n6500 29999\n0 0\n150\n250\n200\n400 true\n1760\ntrue true\n400\ntrue\n800\ntrue\n0\n32767 -32768 7\n10'
checkerr e_gfx_nolink "was not built with --gfx"
check t_nested_choice $'7\n12'
check t_nested_trait  $'42'
check t_generic_method $'Rex woof'
check t_forstep $'0 3 6 9 \n5 3 1 \n0 1 2 \n3:1,9'
check t_for $'0 1 2 3 \nt=3\n0,1,\n0 2 4 \nk=2'
check t_horsefn $'held\n81\nfalse\n16\ndone'
check t_cname_reserved $'5\n10\n6\n4'

check t_field_empty $'0\n3\n0\n2'
check t_taskarr_decl $'4\npool 0'
check t_use_dup $'21\n42'

# pool_threads(): env FZ_THREADS beats the baked --threads default, which beats
# one-per-core. Probe all three rungs against a fixed expectation.
_pc() {
  local got
  got=$(python3 flowerzzz.py --no-warn $1 "tests/t_pool_threads.fz" --run 2>/dev/null)
  if [ "$got" = "$2" ]; then echo "  PASS  $3"; pass=$((pass+1));
  else echo "  FAIL  $3 (got "$got", wanted "$2")"; fail=$((fail+1)); fi
}
_pc "--threads 4"                 "4"  "pool_threads baked --threads"
FZ_THREADS=2 _pc "--threads 4"    "2"  "pool_threads env beats --threads"
_pc ""                            "$(nproc)" "pool_threads default nproc"
checkerr e_nested_overt "cannot be overt"
checkerr e_nested_novis "needs hermetic"
checkerr e_nested_scope "there exists no 'C' here"
checkerr e_nested_leak_method "exposes hermetic trait"

# freeing the rows of a nested array and then the container: push stores a copy,
# so the container owns its rows too. This used to abort with "free(): invalid
# pointer"; the free must now be idempotent and leak-free.
checkclean nested_arr_free "$(printf 'string rows freed, then container\nint rows freed, then container\na repeated free is a no-op')"

# ---- formatter: byte-exact against a fixture, idempotent, string-safe
fmtstyle() {
  local tmp rc
  tmp=$(mktemp --suffix=.fz)
  cp tests/fmt_in.fz "$tmp"
  python3 fzfmt.py "$tmp" >/dev/null 2>&1
  if diff -q tests/fmt_want.fz "$tmp" >/dev/null 2>&1; then
    echo "  PASS  fmt_style (tab indent, K&R, operator spacing)"; pass=$((pass+1))
  else
    echo "  FAIL  fmt_style"; diff -u tests/fmt_want.fz "$tmp" | head -20
    fail=$((fail+1))
  fi
  # idempotent: formatting the output again changes nothing
  cp "$tmp" "$tmp.2"
  python3 fzfmt.py "$tmp.2" >/dev/null 2>&1
  if diff -q "$tmp" "$tmp.2" >/dev/null 2>&1; then
    echo "  PASS  fmt_idempotent"; pass=$((pass+1))
  else
    echo "  FAIL  fmt_idempotent"; fail=$((fail+1))
  fi
  rm -f "$tmp" "$tmp.2"
}
fmtstyle
# no line may be indented with spaces - tabs only
fmtnospaces() {
  if grep -qP '^ +\S' tests/fmt_want.fz; then
    echo "  FAIL  fmt_uses_tabs (found space indentation)"; fail=$((fail+1))
  else
    echo "  PASS  fmt_uses_tabs"; pass=$((pass+1))
  fi
}
fmtnospaces

# the compiler must never write its binary over an existing source file
guardcollide() {
  local d rc
  d=$(mktemp -d)
  printf 'main() : void {\n\tprintln(1);\n}\n' > "$d/a.fz"
  cp "$d/a.fz" "$d/a.fz.bak"
  python3 flowerzzz.py "$d/a.fz.bak" >/dev/null 2>&1; rc=$?
  if [ $rc -ne 0 ] && head -1 "$d/a.fz" | grep -q 'main()'; then
    echo "  PASS  guard_no_source_overwrite"; pass=$((pass+1))
  else
    echo "  FAIL  guard_no_source_overwrite (rc=$rc)"; fail=$((fail+1))
  fi
  rm -rf "$d"
}
guardcollide

# indent is configurable: flag wins, then .fzfmt, then tab default
fmtindent() {
  local d out rc
  d=$(mktemp -d)
  printf 'a() : int {\n\treturn 1;\n}\n' > "$d/a.fz"
  python3 fzfmt.py --spaces=4 "$d/a.fz" >/dev/null 2>&1
  if grep -qP '^    return' "$d/a.fz"; then
    echo "  PASS  fmt_spaces_flag"; pass=$((pass+1))
  else
    echo "  FAIL  fmt_spaces_flag"; fail=$((fail+1))
  fi
  # .fzfmt in the directory decides when no flag is given
  printf 'spaces 2\n' > "$d/.fzfmt"
  python3 fzfmt.py "$d/a.fz" >/dev/null 2>&1
  if grep -qP '^  return' "$d/a.fz"; then
    echo "  PASS  fmt_fzfmt_config"; pass=$((pass+1))
  else
    echo "  FAIL  fmt_fzfmt_config"; fail=$((fail+1))
  fi
  # an explicit flag beats the config file
  python3 fzfmt.py --tabs "$d/a.fz" >/dev/null 2>&1
  if grep -qP '^\treturn' "$d/a.fz"; then
    echo "  PASS  fmt_flag_beats_config"; pass=$((pass+1))
  else
    echo "  FAIL  fmt_flag_beats_config"; fail=$((fail+1))
  fi
  rm -rf "$d"
}
fmtindent
# the formatter must never change what a program does
fmtkeeps() {
  local before after tmp
  before=$(python3 flowerzzz.py tests/fmt_in.fz --run 2>/dev/null)
  tmp=$(mktemp --suffix=.fz); cp tests/fmt_in.fz "$tmp"
  python3 fzfmt.py "$tmp" >/dev/null 2>&1
  after=$(python3 flowerzzz.py "$tmp" --run 2>/dev/null)
  if [ "$before" = "$after" ] && [ -n "$after" ]; then
    echo "  PASS  fmt_preserves_meaning"; pass=$((pass+1))
  else
    echo "  FAIL  fmt_preserves_meaning"; fail=$((fail+1))
  fi
  rm -f "$tmp"
}
fmtkeeps

# compiler selection: --tcc, --cc tcc and the gcc default must all build the
# same program, and an explicit --cc must win over --tcc. Skipped when tcc is
# not installed, so the suite still passes on a gcc-only machine.
echo
if command -v tcc >/dev/null 2>&1; then
  _gcc=$(python3 flowerzzz.py --no-warn tests/cc_sel.fz --run 2>/dev/null)
  _tcc=$(python3 flowerzzz.py --no-warn --tcc tests/cc_sel.fz --run 2>/dev/null)
  _ccc=$(python3 flowerzzz.py --no-warn --cc tcc tests/cc_sel.fz --run 2>/dev/null)
  _win=$(python3 flowerzzz.py --no-warn --tcc --cc gcc tests/cc_sel.fz --run 2>/dev/null)
  if [ -n "$_gcc" ] && [ "$_gcc" = "$_tcc" ] && [ "$_gcc" = "$_ccc" ] && [ "$_gcc" = "$_win" ]; then
    echo "  PASS  cc_tcc_matches_gcc"; pass=$((pass+1))
  else
    echo "  FAIL  cc_tcc_matches_gcc"
    echo "        gcc:$_gcc | --tcc:$_tcc | --cc tcc:$_ccc | --cc wins:$_win"
    fail=$((fail+1))
  fi
else
  echo "  SKIP  cc_tcc_matches_gcc (tcc not installed)"
fi

# sleep(ms): parks the calling thread for the requested time, returns after
echo
_s0=$(date +%s%N)
_sout=$(python3 flowerzzz.py --no-warn tests/t_sleep.fz --run 2>/dev/null)
_s1=$(date +%s%N)
_ms=$(( (_s1-_s0)/1000000 ))
if [ "$_sout" = $'before\nafter\nzero' ] && [ "$_ms" -ge 250 ] && [ "$_ms" -lt 3000 ]; then
  echo "  PASS  t_sleep (${_ms}ms for a 250ms sleep)"; pass=$((pass+1))
else
  echo "  FAIL  t_sleep"; echo "        got: $(printf '%s' "$_sout" | tr '\n' '|') in ${_ms}ms"; fail=$((fail+1))
fi

# sleep inside horseback parks only that worker: 3x400ms naps overlap
echo
_h0=$(date +%s%N)
_hout=$(python3 flowerzzz.py --no-warn tests/t_sleep_horse.fz --run 2>/dev/null)
_h1=$(date +%s%N)
_hms=$(( (_h1-_h0)/1000000 ))
_hexp=$(printf 'q0\nq1\nq2\nq3\nn0\nn1\nn2\nn3')
if [ "$_hout" = "$_hexp" ] && [ "$_hms" -lt 1400 ]; then
  echo "  PASS  t_sleep_horse (4 naps in ${_hms}ms, not 2000)"; pass=$((pass+1))
else
  echo "  FAIL  t_sleep_horse"; echo "        got: $(printf '%s' "$_hout" | tr '\n' '|') in ${_hms}ms"; fail=$((fail+1))
fi

# flush(): buffered stdout must be readable mid-run, not only at exit
echo
_fbin=/tmp/fz_flush_bin.$$
_fout=/tmp/fz_flush_out.$$
python3 flowerzzz.py --no-warn tests/t_flush.fz -o "$_fbin" >/dev/null 2>&1
"$_fbin" > "$_fout" 2>/dev/null &
_fpid=$!
sleep 0.3
_fseen=$(cat "$_fout" 2>/dev/null)
wait $_fpid
_ftail=$(cat "$_fout" 2>/dev/null)
if [ "$_fseen" = "READY" ] && [ "$_ftail" = "READY" ]; then
  echo "  PASS  t_flush (READY visible 300ms into a 700ms run)"; pass=$((pass+1))
else
  echo "  FAIL  t_flush"; echo "        mid-run: '$_fseen'  final: '$_ftail'"; fail=$((fail+1))
fi
rm -f "$_fbin" "$_fout" "$_fbin.c"

# fz build: one project, many executables
echo
_bd=$(bash tests/t_build.sh 2>&1)
printf '%s\n' "$_bd" | grep -v ' passed, ' | sed 's/^/ /'
pass=$((pass + $(printf '%s' "$_bd" | tail -1 | sed -n 's/.*  \([0-9]*\) passed.*/\1/p')))
fail=$((fail + $(printf '%s' "$_bd" | tail -1 | sed -n 's/.* \([0-9]*\) failed.*/\1/p')))

# fz pkg: install/list/remove/export/import of user libraries
echo
_pkg=$(bash tests/t_pkg.sh 2>&1)
printf '%s\n' "$_pkg" | grep -v ' passed, ' | sed 's/^/ /'
pass=$((pass + $(printf '%s' "$_pkg" | tail -1 | sed -n 's/.*  \([0-9]*\) passed.*/\1/p')))
fail=$((fail + $(printf '%s' "$_pkg" | tail -1 | sed -n 's/.* \([0-9]*\) failed.*/\1/p')))

# fz repl: state, echo, hoisting, history
echo
_repl=$(bash tests/t_repl.sh 2>&1)
printf '%s\n' "$_repl" | grep -v ' passed, ' | sed 's/^/ /'
pass=$((pass + $(printf '%s' "$_repl" | tail -1 | sed -n 's/.*  \([0-9]*\) passed.*/\1/p')))
fail=$((fail + $(printf '%s' "$_repl" | tail -1 | sed -n 's/.* \([0-9]*\) failed.*/\1/p')))

# fzide: driven through a real pty - bracketed paste, Ctrl-V, OSC 52
echo
_ide=$(timeout 180 python3 tests/t_fzide_paste.py 2>&1); _idrc=$?
if [ $_idrc -eq 0 ] && [ "$(printf '%s' "$_ide" | tail -1)" = "ok" ]; then
  echo "  PASS  t_fzide_paste"; pass=$((pass + 1))
else
  echo "  FAIL  t_fzide_paste"; printf '%s\n' "$_ide" | sed 's/^/        /'; fail=$((fail + 1))
fi
_self=$(python3 editor/fzide --selfcheck 2>&1); _selfrc=$?
if [ $_selfrc -eq 0 ]; then
  echo "  PASS  fzide_selfcheck"; pass=$((pass + 1))
else
  echo "  FAIL  fzide_selfcheck"; printf '%s\n' "$_self" | sed 's/^/        /'; fail=$((fail + 1))
fi

# the diagnostics suite: message text, carets, help lines, warnings
echo
_diag=$(bash tests/run_diag.sh 2>&1)
printf '%s\n' "$_diag" | grep -v ' passed, ' | sed 's/^/ /'
pass=$((pass + $(printf '%s' "$_diag" | tail -1 | sed -n 's/.*  \([0-9]*\) passed.*/\1/p')))
fail=$((fail + $(printf '%s' "$_diag" | tail -1 | sed -n 's/.* \([0-9]*\) failed.*/\1/p')))

# the leak audit: every test above runs with 2>/dev/null, which throws away
# stderr - and fz_leak_report() prints there. So a program could leak and the
# suite would still go green; the only way a leak surfaced was a human running
# a big program by hand. Run each test once more and fail on any leak.
#   t_i64arr, t_libs, t_newlibs are test programs that allocate and do not
#   bother freeing at exit - conventional for a throwaway test, so they are
#   allowed to leak. Everything else must exit clean.
echo
_leak_ok=" t_i64arr t_libs t_newlibs "
# interactive tests read a scripted stdin from checkin_plain above; with no
# input on stdin their prompt loops spin forever, so the audit skips them.
_leak_skip=" t_tui t_tui_ask "
_lk_bad=0
for f in tests/t_*.fz; do
  name=$(basename "$f" .fz)
  case "$_leak_skip" in
    *" $name "*) continue ;;
  esac
  if timeout 60 python3 flowerzzz.py --no-warn "$f" --run < /dev/null 2>&1 >/dev/null | grep -q 'leaked allocation'; then
    case "$_leak_ok" in
      *" $name "*) : ;;
      *) echo "  LEAK  $name"; _lk_bad=$((_lk_bad + 1)); pass=$((pass - 1)); fail=$((fail + 1)) ;;
    esac
  fi
done
[ "$_lk_bad" -eq 0 ] && echo "  PASS  leak_audit" && pass=$((pass + 1))


echo "  $pass passed, $fail failed"
[ $fail -eq 0 ]
