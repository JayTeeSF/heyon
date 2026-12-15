#!/usr/bin/env sh
set -eu
ROOT="$(CDPATH= cd -- "$(dirname -- "$0")/.." && pwd)"
TMP="$(mktemp -d "${TMPDIR:-/tmp}/hey-packager-reg.XXXXXX")"
trap 'rm -rf "$TMP"' EXIT HUP INT TERM

fail() { printf 'FAIL: %s\n' "$*" >&2; exit 1; }

PACKAGER="$ROOT/bin/heyon-packager"
[ -x "$PACKAGER" ] || fail "missing $PACKAGER"

PKG="$TMP/sample_hey"
"$ROOT/bin/heyon" package init sample_hey --path "$PKG" --description "Heyon hey-package.json test" >/dev/null

# Add hey-version-files and hey_packager config block and hey.lock.json
cat > "$PKG/hey-version-files" <<'VF'
# Declared version copies
src/main.hey return '
docs/README.md # sample_hey
VF

cat > "$PKG/hey-package.json" <<'JSON'
{
  "manifest_version": 1,
  "name": "sample_hey",
  "version": "0.1.0",
  "description": "Heyon hey-package.json test",
  "modules": {
    "main": "src/main.hey"
  },
  "files": [
    "README.md",
    "VERSION",
    "hey-version-files",
    "src/main.hey",
    "docs/README.md",
    "docs/DESIGN.md",
    "docs/GETTING_STARTED.md",
    "docs/ROADMAP.md",
    "docs/TESTING.md",
    "docs/examples/basic.hey"
  ],
  "dependencies": {},
  "hey_packager": {
    "specs": ["specs/main_spec.hey"],
    "checks": []
  }
}
JSON

cat > "$PKG/hey.lock.json" <<'LOCK'
{"lock_version":2,"project":{"name":"sample_hey","version":"0.1.0"},"packages":{}}
LOCK

run_pk() {
  env HEYON_ROOT="$ROOT" HEY_ROOT="$ROOT" HEYON_PACKAGER_CACHE_DIR="$TMP/cache" "$@"
}

# 1. check via heyon-packager
run_pk "$PACKAGER" check "$PKG" > "$TMP/check-hey.out" 2>&1 || { cat "$TMP/check-hey.out" >&2; fail "heyon-packager check failed"; }
grep -q 'version_files=2' "$TMP/check-hey.out" || { cat "$TMP/check-hey.out" >&2; fail "hey-version-files not checked"; }

# 2. test (auto-discovers specs/*_spec.hey)
run_pk "$PACKAGER" test "$PKG" > "$TMP/test.out" 2>&1 || { cat "$TMP/test.out" >&2; fail "heyon-packager test failed"; }
grep -q 'ok specs/main_spec.hey (product)' "$TMP/test.out" || { cat "$TMP/test.out" >&2; fail "specs/main_spec.hey did not run"; }

# 3. function-table
run_pk "$PACKAGER" function-table "$PKG" > "$TMP/ft.out" 2>&1 || { cat "$TMP/ft.out" >&2; fail "heyon-packager function-table failed"; }
grep -qE '^(hey|heyon|hey)-packager function-table count=[0-9]* ceiling=[0-9]*' "$TMP/ft.out" || { cat "$TMP/ft.out" >&2; fail "unexpected function-table output"; }

# 4. zip (release alias)
run_pk "$PACKAGER" zip "$PKG" --out "$TMP/dist" > "$TMP/zip.out" 2>&1 || { cat "$TMP/zip.out" >&2; fail "heyon-packager zip failed"; }
test -f "$TMP/dist/sample_hey-0.1.0.zip" || fail "missing zip archive"

# 5. bump --dry-run and bump patch (rewrites VERSION, hey-package.json, hey-version-files targets, hey.lock.json)
run_pk "$PACKAGER" bump "$PKG" patch --dry-run > "$TMP/bump-dry.out" 2>&1 || { cat "$TMP/bump-dry.out" >&2; fail "bump --dry-run failed"; }
grep -q '0.1.0 -> 0.1.1' "$TMP/bump-dry.out" || fail "unexpected bump dry-run output"
run_pk "$PACKAGER" bump "$PKG" patch > "$TMP/bump.out" 2>&1 || { cat "$TMP/bump.out" >&2; fail "bump patch failed"; }
grep -q '^0\.1\.1$' "$PKG/VERSION" || fail "VERSION not bumped"
grep -q '"version": "0.1.1"' "$PKG/hey-package.json" || fail "hey-package.json not bumped"
grep -q "return '0.1.1'" "$PKG/src/main.hey" || fail "src/main.hey not bumped"
grep -q '# sample_hey 0.1.1' "$PKG/docs/README.md" || fail "docs/README.md not bumped"
grep -q '"version":"0.1.1"' "$PKG/hey.lock.json" || fail "hey.lock.json not bumped"
# Update spec expectation for 0.1.1 and verify check passes after bump
sed 's/0\.1\.0/0.1.1/g' "$PKG/specs/main_spec.hey" > "$TMP/spec.tmp" && mv "$TMP/spec.tmp" "$PKG/specs/main_spec.hey"
run_pk "$PACKAGER" check "$PKG" > "$TMP/check-post-bump.out" 2>&1 || { cat "$TMP/check-post-bump.out" >&2; fail "check failed after bump"; }
grep -q 'version=0.1.1' "$TMP/check-post-bump.out" || fail "post-bump check did not report 0.1.1"

# 6. Negative checks
cp "$PKG/hey-package.json" "$TMP/good-manifest.json"

# 6a. Refuse vendored bin/heyon-packager; accept one-line launcher
cp "$ROOT/bin/heyon-packager" "$PKG/bin/heyon-packager"
if run_pk "$PACKAGER" check "$PKG" > "$TMP/neg-vendor.out" 2>&1; then
  fail "vendored bin/heyon-packager unexpectedly passed"
fi
grep -q 'vendored_packager: bin/heyon-packager' "$TMP/neg-vendor.out" || { cat "$TMP/neg-vendor.out" >&2; fail "missing vendored_packager error"; }
printf '#!/bin/sh\nset -eu\nexec "$HEYON_ROOT/bin/heyon-packager" "$@"\n' > "$PKG/bin/heyon-packager"
run_pk "$PACKAGER" check "$PKG" > "$TMP/launcher.out" 2>&1 || { cat "$TMP/launcher.out" >&2; fail "heyon-packager launcher refused"; }
rm -f "$PKG/bin/heyon-packager"

# 6b. Refuse hey_packager dependency
sed 's/"dependencies": {}/"dependencies": {"hey_packager": ">=0.1.0"}/' "$TMP/good-manifest.json" > "$PKG/hey-package.json"
if run_pk "$PACKAGER" check "$PKG" > "$TMP/neg-dep.out" 2>&1; then
  fail "hey_packager dependency unexpectedly passed"
fi
grep -q 'packager_dependency:' "$TMP/neg-dep.out" || { cat "$TMP/neg-dep.out" >&2; fail "missing packager_dependency error"; }

# 6c. Refuse hey-package.json listed in files[]
sed 's/"README.md",/"hey-package.json", "README.md",/' "$TMP/good-manifest.json" > "$PKG/hey-package.json"
if run_pk "$PACKAGER" check "$PKG" > "$TMP/neg-files.out" 2>&1; then
  fail "hey-package.json in files[] unexpectedly passed"
fi
grep -q "files\[\] lists 'hey-package.json'" "$TMP/neg-files.out" || { cat "$TMP/neg-files.out" >&2; fail "missing implicit manifest error"; }

# 6d. Refuse unknown key in hey_packager block
sed 's/"checks": \[\]/"chekcs": []/' "$TMP/good-manifest.json" > "$PKG/hey-package.json"
if run_pk "$PACKAGER" check "$PKG" > "$TMP/neg-cfg.out" 2>&1; then
  fail "unknown hey_packager key unexpectedly passed"
fi
grep -q 'packager_config_invalid: unknown hey_packager key: chekcs' "$TMP/neg-cfg.out" || { cat "$TMP/neg-cfg.out" >&2; fail "missing unknown hey_packager key error"; }

echo "PASS: regression_hey_packager (hey-package.json, .hey, hey-version-files, hey_packager, bump, zip, drift guards)"
