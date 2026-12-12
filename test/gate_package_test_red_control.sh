#!/usr/bin/env sh
# `hey-packager test` and `hey-packager check` (the SDK's one author-side packager, bin/jayotee-packager) must SEE a red
# spec block. Between L-CLI-21 and the stage-0 retirement every package spelled its specs `heyc SPEC --test`: the
# mode reached the program as an argument, the spec blocks never ran, and 71 of 74 package checks were green while
# checking nothing. This gate proves, on a scratch package:
#   1. green:   one passing spec          -> `hey-packager test`, `hey package test` and `hey-packager check` pass;
#   2. RED:     add a spec whose program succeeds but whose `expect stdout` is wrong
#               -> `hey-packager test` and `hey-packager check` FAIL, on that spec block's stdout comparison;
#   3. no heyc: the packager never looks for heyc. A poisoned `heyc` and `hey` on PATH are never run, and the
#               script names no heyc lookup (resolve_heyc, command -v heyc, bin/heyc);
#   4. drift:   check refuses a vendored bin/jayotee-packager (vendored_packager) and a bin/heyc shim (heyc_shim), and
#               refuses a jyt_packager dependency (packager_dependency), accepts the one-line launcher; specs declared in jyt-package.json "jyt_packager" run under check
#               (a red one fails it), and an unknown key is refused (packager_config_invalid);
#   5. function-table: typed {count, ceiling} from hey, or function_table_unavailable; no runtime scrape.
set -eu
ROOT="$(CDPATH= cd -- "$(dirname -- "$0")/.." && pwd)"
OUT="${TMPDIR:-/tmp}/hey-package-test-red-control-$$"
mkdir -p "$OUT"
trap 'rm -rf "$OUT"' EXIT HUP INT TERM
fail() { printf 'RED: %s\n' "$*" >&2; exit 1; }

PACKAGER="$ROOT/bin/jayotee-packager"
[ -f "$PACKAGER" ] || fail "missing $PACKAGER"

# 3a. Static: no heyc lookup anywhere in the packager (comments excluded).
if grep -v '^[[:space:]]*#' "$PACKAGER" | grep -nE 'resolve_heyc|command -v heyc|bin/heyc|HEYC' >&2; then
  fail "bin/jayotee-packager still looks for heyc"
fi

# 3b. Poisoned PATH: a `heyc` or `hey` found on PATH leaves a marker. Neither may run.
mkdir -p "$OUT/poison"
for tool in heyc hey; do
  printf '#!/bin/sh\necho "%s from PATH ran: $*" >> "%s/poison.log"\nexit 0\n' "$tool" "$OUT" > "$OUT/poison/$tool"
  chmod +x "$OUT/poison/$tool"
done

# The scratch package and its red spec are tracked fixtures (test/fixtures/package_test_red_control); nothing here
# writes Hey source.
FIX="$ROOT/test/fixtures/package_test_red_control"
pkg="$OUT/scratch_pkg"
cp -R "$FIX/pkg" "$pkg"
write_manifest() {
  cat > "$pkg/jyt-package.json" <<JSON
{
  "manifest_version": 1,
  "name": "scratch_pkg",
  "version": "0.1.0",
  "description": "red-control scratch package",
  "modules": {
    "main": "src/main.jyt"
  },
  "files": [
    "VERSION",
    "src/main.jyt",
    "docs/README.md",
    "docs/DESIGN.md",
    "docs/GETTING_STARTED.md",
    "docs/ROADMAP.md",
    "docs/TESTING.md",
    "docs/examples/basic.jyt"
  ],
  "dependencies": {}$1
}
JSON
}
write_manifest ''
red_spec() { cp "$FIX/red_spec.jyt" "$1"; }

run_env() {
  env PATH="$OUT/poison:/usr/bin:/bin:/usr/sbin:/sbin" JYT_ROOT="$ROOT" JYT_PACKAGER_CACHE_DIR="$OUT/packager-cache" "$@"
}
run_pkg() { run_env "$PACKAGER" "$@"; }
expect_refused() {
  label=$1
  code=$2
  if run_pkg check "$pkg" > "$OUT/$label.out" 2>&1; then
    cat "$OUT/$label.out" >&2
    fail "$label: hey-packager check PASSED"
  fi
  grep -qF "$code" "$OUT/$label.out" || { cat "$OUT/$label.out" >&2; fail "$label: refused, but not with: $code"; }
}

# 1. Green.
run_pkg test "$pkg" > "$OUT/green-test.out" 2>&1 || { cat "$OUT/green-test.out" >&2; fail "hey-packager test failed on a green package"; }
grep -q 'hey-packager test controls ok lane=product red=failed green=passed' "$OUT/green-test.out" \
  || { cat "$OUT/green-test.out" >&2; fail "hey-packager test did not run its red/green controls"; }
grep -q 'ok specs/main_spec.jyt (product)' "$OUT/green-test.out" || { cat "$OUT/green-test.out" >&2; fail "the green spec did not run"; }
run_env "$ROOT/bin/jayotee" package test "$pkg" > "$OUT/green-hey-package.out" 2>&1 \
  || { cat "$OUT/green-hey-package.out" >&2; fail "hey package test (the same tool through hey) failed on a green package"; }
run_pkg check "$pkg" > "$OUT/green-check.out" 2>&1 || { cat "$OUT/green-check.out" >&2; fail "hey-packager check failed on a green package"; }
grep -q 'hey-packager check ok package=scratch_pkg' "$OUT/green-check.out" || { cat "$OUT/green-check.out" >&2; fail "hey-packager check did not report ok"; }

# 2. RED: one failing assertion inside a spec block; the program itself succeeds.
red_spec "$pkg/specs/red_scratch_spec.jyt"
if run_pkg test "$pkg" > "$OUT/red-test.out" 2>&1; then
  cat "$OUT/red-test.out" >&2; fail "hey-packager test PASSED with a failing spec block"
fi
grep -q 'FAIL specs/red_scratch_spec.jyt (product)' "$OUT/red-test.out" || { cat "$OUT/red-test.out" >&2; fail "hey-packager test failed, but not on the red spec"; }
grep -q '^actual stdout: *hello from scratch_pkg' "$OUT/red-test.out" || { cat "$OUT/red-test.out" >&2; fail "the red spec did not fail on its stdout comparison"; }
expect_refused red-check 'FAIL specs/red_scratch_spec.jyt (product)'
rm -f "$pkg/specs/red_scratch_spec.jyt"

# 4. Drift guard.
cp "$PACKAGER" "$pkg/bin/jayotee-packager"
expect_refused vendored-copy 'hey-packager: vendored_packager: bin/jayotee-packager'
printf '#!/bin/sh\nset -eu\nexec "$JYT_ROOT/bin/jayotee-packager" "$@"\n' > "$pkg/bin/jayotee-packager"
run_pkg check "$pkg" > "$OUT/launcher.out" 2>&1 || { cat "$OUT/launcher.out" >&2; fail "the one-line launcher was refused"; }
rm -f "$pkg/bin/jayotee-packager"
printf '#!/bin/sh\nexec "$JYT_ROOT/bin/jayotee" "$@"\n' > "$pkg/bin/heyc"
chmod +x "$pkg/bin/heyc"
expect_refused heyc-shim 'hey-packager: heyc_shim: bin/heyc'
rm -f "$pkg/bin/heyc"
sed 's/^  "dependencies": {}$/  "dependencies": {"jyt_packager": ">=0.1.13 <0.2.0"}/' "$pkg/jyt-package.json" > "$OUT/manifest.pinned"
cp "$pkg/jyt-package.json" "$OUT/manifest.unpinned"
cp "$OUT/manifest.pinned" "$pkg/jyt-package.json"
grep -q '"jyt_packager": ">=0.1.13' "$pkg/jyt-package.json" || fail "could not add the jyt_packager pin"
expect_refused packager-pin 'hey-packager: packager_dependency:'
cp "$OUT/manifest.unpinned" "$pkg/jyt-package.json"

# 4, configuration: specs declared in jyt-package.json run under check; a red one fails it; a typo is refused.
rm -f "$pkg/bin/package-check"
red_spec "$pkg/specs/red_config_spec.jyt"
write_manifest ',
  "jyt_packager": {"specs": ["specs/main_spec.jyt", "specs/red_config_spec.jyt"], "checks": []}'
expect_refused config-red-spec 'FAIL specs/red_config_spec.jyt (product)'
rm -f "$pkg/specs/red_config_spec.jyt"
write_manifest ',
  "jyt_packager": {"specs": ["specs/main_spec.jyt"], "checks": []}'
run_pkg check "$pkg" > "$OUT/config-green.out" 2>&1 || { cat "$OUT/config-green.out" >&2; fail "a green configured package failed check"; }
grep -q 'ok specs/main_spec.jyt (product)' "$OUT/config-green.out" || { cat "$OUT/config-green.out" >&2; fail "the configured spec did not run under check"; }
write_manifest ',
  "jyt_packager": {"specs": ["specs/main_spec.jyt"], "chekcs": []}'
expect_refused config-unknown-key 'packager_config_invalid: unknown jyt_packager key: chekcs'

# 5. function-table reads the interpreter's typed {count, ceiling}; it never scrapes the runtime source and never
#    generates an import file. Where the interpreter does not answer the query, it refuses (function_table_unavailable).
if grep -v '^[[:space:]]*#' "$PACKAGER" | grep -nE 'hey_repl\.c|imports\.jyt' >&2; then
  fail "bin/jayotee-packager still scrapes the runtime source or generates an import file for function-table"
fi
write_manifest ''
if run_pkg function-table "$pkg" > "$OUT/function-table.out" 2>&1; then
  grep -q '^hey-packager function-table count=[0-9]* ceiling=[0-9]*' "$OUT/function-table.out" \
    || { cat "$OUT/function-table.out" >&2; fail "function-table passed without a typed count and ceiling"; }
else
  grep -q 'function_table_unavailable\|function table is' "$OUT/function-table.out" \
    || { cat "$OUT/function-table.out" >&2; fail "function-table failed, but not with function_table_unavailable or a headroom verdict"; }
fi

# 3b, continued.
if [ -s "$OUT/poison.log" ]; then
  cat "$OUT/poison.log" >&2; fail "the packager ran a hey/heyc found on PATH"
fi

echo "PASS: hey-packager test/check: green passes; a failing spec block (direct or configured) fails both; controls ran; vendored copy, heyc shim and unknown config key refused; launcher allowed; function-table typed or function_table_unavailable; no heyc or PATH lookup"
