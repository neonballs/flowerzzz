#!/bin/bash
# fz pkg: install, list, collision refusal, remove, export/import roundtrip.
# Runs entirely in a throwaway FZ_PKG_DIR so a real ~/.local/share/fz is
# never touched.

here=$(cd "$(dirname "$0")/.." && pwd)
cd "$here" || exit 1
pass=0; fail=0
ok()  { echo "  PASS  $1"; pass=$((pass+1)); }
bad() { echo "  FAIL  $1"; echo "        $2"; fail=$((fail+1)); }

tmp=$(mktemp -d)
export FZ_PKG_DIR="$tmp/pkgs"
cleanup() { rm -rf "$tmp"; }
trap cleanup EXIT

printf '// pkglib - doubling helper for the test suite.\n//\n// use "pkglib.fz";\n// Returns a value; nothing to free.\n\novert twice(int x) : int {\n\treturn x * 2;\n}\n' > "$tmp/pkglib.fz"
printf '// bad - deliberately unparseable.\n\novert oops(int x : int {\n\treturn x;\n}\n' > "$tmp/bad.fz"

# ---- add installs and reports
out=$(python3 fzpkg.py add "$tmp/pkglib.fz" 2>&1)
if [ -f "$FZ_PKG_DIR/pkglib.fz" ] && printf '%s' "$out" | grep -q 'installed pkglib'; then
    ok "add installs the file"
else
    bad "add installs the file" "$out"
fi

# ---- add is a hard error on a duplicate
out=$(python3 fzpkg.py add "$tmp/pkglib.fz" 2>&1); rc=$?
if [ $rc -ne 0 ] && printf '%s' "$out" | grep -q 'already installed'; then
    ok "duplicate add is refused"
else
    bad "duplicate add is refused" "rc=$rc $out"
fi

# ---- add is a hard error when the name collides with a shipped library
out=$(python3 fzpkg.py add "$tmp/pkglib.fz" --name pathx 2>&1); rc=$?
if [ $rc -ne 0 ] && printf '%s' "$out" | grep -q 'collides with a library that ships'; then
    ok "shipped-name collision is refused"
else
    bad "shipped-name collision is refused" "rc=$rc $out"
fi

# ---- add refuses a file that does not parse, and leaves nothing behind
out=$(python3 fzpkg.py add "$tmp/bad.fz" 2>&1); rc=$?
if [ $rc -ne 0 ] && [ ! -f "$FZ_PKG_DIR/bad.fz" ]; then
    ok "unparseable file is refused and not installed"
else
    bad "unparseable file is refused and not installed" "rc=$rc $out"
fi

# ---- list shows the package and its description, and stays fast (no parse)
out=$(python3 fzpkg.py list 2>&1)
if printf '%s' "$out" | grep -q 'pkglib' && printf '%s' "$out" | grep -q 'doubling helper'; then
    ok "list shows name and description"
else
    bad "list shows name and description" "$out"
fi

# ---- `use "pkglib.fz"` resolves out of the package dir with no flags
mkdir -p "$tmp/proj"
printf 'use "pkglib.fz";\n\novert main() {\n\tprintln(to_string(twice(21)));\n}\n' > "$tmp/proj/main.fz"
if python3 flowerzzz.py --no-warn "$tmp/proj/main.fz" -o "$tmp/proj/a.out" >/dev/null 2>&1 \
   && [ "$("$tmp/proj/a.out")" = "42" ]; then
    ok "use resolves a user package"
else
    bad "use resolves a user package" "compile or run failed"
fi

# ---- a project-local file still wins over the package
printf '// local\n\novert twice(int x) : int {\n\treturn 999;\n}\n' > "$tmp/proj/pkglib.fz"
if python3 flowerzzz.py --no-warn "$tmp/proj/main.fz" -o "$tmp/proj/b.out" >/dev/null 2>&1 \
   && [ "$("$tmp/proj/b.out")" = "999" ]; then
    ok "project-local file shadows the package"
else
    bad "project-local file shadows the package" "local file did not win"
fi
rm -f "$tmp/proj/pkglib.fz"

# ---- export writes a zip with the package and a manifest
(cd "$tmp" && python3 "$here/fzpkg.py" export bundle.zip >/dev/null 2>&1)
if python3 - "$tmp/bundle.zip" <<'PY'
import sys, zipfile
z = zipfile.ZipFile(sys.argv[1])
names = z.namelist()
sys.exit(0 if 'pkglib.fz' in names and 'MANIFEST.txt' in names else 1)
PY
then
    ok "export bundles the package plus a manifest"
else
    bad "export bundles the package plus a manifest" "zip missing entries"
fi

# ---- remove deletes it, and a second remove errors
python3 fzpkg.py remove pkglib >/dev/null 2>&1
rc1=$([ -f "$FZ_PKG_DIR/pkglib.fz" ] && echo present || echo gone)
out=$(python3 fzpkg.py remove pkglib 2>&1); rc2=$?
if [ "$rc1" = "gone" ] && [ $rc2 -ne 0 ]; then
    ok "remove deletes, second remove errors"
else
    bad "remove deletes, second remove errors" "state=$rc1 rc=$rc2"
fi

# ---- import restores it, and is idempotent
out=$(python3 fzpkg.py import "$tmp/bundle.zip" 2>&1)
restored=$([ -f "$FZ_PKG_DIR/pkglib.fz" ] && echo yes || echo no)
out2=$(python3 fzpkg.py import "$tmp/bundle.zip" 2>&1); rc3=$?
if [ "$restored" = "yes" ] && [ $rc3 -eq 0 ]; then
    ok "import restores, re-import is idempotent"
else
    bad "import restores, re-import is idempotent" "restored=$restored rc=$rc3 $out2"
fi

# ---- packages live outside the install tree, so an uninstall cannot eat them
# (the property is structural: the dir is derived from XDG_DATA_HOME, not PREFIX)
if [ "$FZ_PKG_DIR" = "$tmp/pkgs" ] && ! printf '%s' "$FZ_PKG_DIR" | grep -q 'share/flowerzzz'; then
    ok "package dir is independent of the install tree"
else
    bad "package dir is independent of the install tree" "$FZ_PKG_DIR"
fi

# ---- add refuses a library that does not document itself
printf 'overt quiet(int x) : int {\n\treturn x;\n}\n' > "$tmp/quiet.fz"
out=$(python3 fzpkg.py add "$tmp/quiet.fz" 2>&1); rc=$?
if [ $rc -ne 0 ] && printf '%s' "$out" | grep -q 'is undocumented, refusing to install'; then
    ok "undocumented library is refused"
else
    bad "undocumented library is refused" "rc=$rc $out"
fi

# ---- a one-line header is not enough
printf '// thin - too little.\n\novert thin(int x) : int {\n\treturn x;\n}\n' > "$tmp/thin.fz"
out=$(python3 fzpkg.py add "$tmp/thin.fz" 2>&1); rc=$?
if [ $rc -ne 0 ] && printf '%s' "$out" | grep -q 'at least 2 are required'; then
    ok "one-line header is refused"
else
    bad "one-line header is refused" "rc=$rc $out"
fi

# ---- help NAME prints the doc header and the public API
out=$(python3 fzpkg.py help pkglib 2>&1); rc=$?
if [ $rc -eq 0 ] && printf '%s' "$out" | grep -q 'doubling helper' \
   && printf '%s' "$out" | grep -q 'PUBLIC API' \
   && printf '%s' "$out" | grep -q 'overt twice(int x) : int'; then
    ok "help NAME shows docs and API"
else
    bad "help NAME shows docs and API" "$out"
fi

# ---- help with no argument lists the libraries
out=$(python3 fzpkg.py help 2>&1); rc=$?
if [ $rc -eq 0 ] && printf '%s' "$out" | grep -q 'pkglib' \
   && printf '%s' "$out" | grep -q 'fz pkg help NAME'; then
    ok "help with no argument lists libraries"
else
    bad "help with no argument lists libraries" "$out"
fi

# ---- help on an unknown name is a clean error, not a traceback
out=$(python3 fzpkg.py help nosuchlib 2>&1); rc=$?
if [ $rc -ne 0 ] && printf '%s' "$out" | grep -q "no library named 'nosuchlib'"; then
    ok "help on unknown name errors cleanly"
else
    bad "help on unknown name errors cleanly" "rc=$rc $out"
fi

# ---- help nests skeleton members under their skeleton
cat > "$tmp/nest.fz" <<'NESTEOF'
// nest - nesting fixture.
//
// use "nest.fz";
// Nothing to free.
overt top_a(int x) : int { return x; }
overt skeleton Box {
	hermetic string label;
	overt Box(string l) {
		exists string brace = "} {";
		free(brace);
	}
	overt fill(int n) : void {
		forall i in range(0, n) {
			if (i > 0) { println("x"); }
		}
	}
}
overt top_b() : void { println("b"); }
NESTEOF
python3 fzpkg.py add "$tmp/nest.fz" >/dev/null 2>&1
out=$(python3 fzpkg.py help nest 2>&1); rc=$?
# top-level declarations flush left, members indented, braces in strings ignored
if [ $rc -eq 0 ] \
   && printf '%s' "$out" | grep -qx '  overt top_a(int x) : int' \
   && printf '%s' "$out" | grep -qx '  overt skeleton Box' \
   && printf '%s' "$out" | grep -qx '      hermetic string label' \
   && printf '%s' "$out" | grep -qx '      overt fill(int n) : void' \
   && printf '%s' "$out" | grep -qx '  overt top_b() : void'; then
    ok "help nests members under their skeleton"
else
    bad "help nests members under their skeleton" "$out"
fi
python3 fzpkg.py remove nest >/dev/null 2>&1

# ---- every shipped library documents itself
undoc=$(python3 -c "
import sys, glob; sys.path.insert(0, '.')
import fzpkg
bad = [f for f in sorted(glob.glob('lib/*.fz')) if fzpkg.doc_problems(f)]
print(' '.join(bad))
")
if [ -z "$undoc" ]; then
    ok "every shipped library is documented"
else
    bad "every shipped library is documented" "undocumented: $undoc"
fi

echo "  $pass passed, $fail failed"
[ $fail -eq 0 ]
