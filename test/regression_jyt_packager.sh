#!/usr/bin/env sh
set -eu
ROOT="$(CDPATH= cd -- "$(dirname -- "$0")/.." && pwd)"
TMP="$(mktemp -d "${TMPDIR:-/tmp}/jyt-packager-reg.XXXXXX")"
trap 'rm -rf "$TMP"' EXIT HUP INT TERM

fail() { printf 'FAIL: %s\n' "$*" >&2; exit 1; }

PACKAGER="$ROOT/bin/jayotee-packager"
[ -x "$PACKAGER" ] || fail "missing $PACKAGER"
[ -x "$ROOT/bin/hey-packager" ] || fail "missing $ROOT/bin/hey-packager"

PKG="$TMP/sample_jyt"
"$ROOT/bin/jayotee" package init sample_jyt --path "$PKG" --description "Jayotee jyt-package.json test" >/dev/null

# Add jyt-version-files and jyt_packager config block and jyt.lock.json
cat > "$PKG/jyt-version-files" <<'VF'
# Declared version copies
src/main.jyt return '
docs/README.md # sample_jyt
VF

cat > "$PKG/jyt-package.json" <<'JSON'
{
  "manifest_version": 1,
  "name": "sample_jyt",
  "version": "0.1.0",
  "description": "Jayotee jyt-package.json test",
  "modules": {
    "main": "src/main.jyt"
  },
  "files": [
    "README.md",
    "VERSION",
    "jyt-version-files",
    "src/main.jyt",
    "docs/README.md",
    "docs/DESIGN.md",
    "docs/GETTING_STARTED.md",
    "docs/ROADMAP.md",
    "docs/TESTING.md",
    "docs/examples/basic.jyt"
  ],
  "dependencies": {},
  "jyt_packager": {
    "specs": ["specs/main_spec.jyt"],
    "checks": []
  }
}
JSON

cat > "$PKG/jyt.lock.json" <<'LOCK'
{"lock_version":2,"project":{"name":"sample_jyt","version":"0.1.0"},"packages":{}}
LOCK

run_pk() {
  env JAYOTEE_ROOT="$ROOT" HEY_ROOT="$ROOT" JAYOTEE_PACKAGER_CACHE_DIR="$TMP/cache" "$@"
}

# 1. check via both jayotee-packager and hey-packager
run_pk "$PACKAGER" check "$PKG" > "$TMP/check-jyt.out" 2>&1 || { cat "$TMP/check-jyt.out" >&2; fail "jayotee-packager check failed"; }
grep -q 'version_files=2' "$TMP/check-jyt.out" || { cat "$TMP/check-jyt.out" >&2; fail "jyt-version-files not checked"; }
run_pk "$ROOT/bin/hey-packager" check "$PKG" > "$TMP/check-hey.out" 2>&1 || { cat "$TMP/check-hey.out" >&2; fail "hey-packager check failed on jyt-package.json"; }

# 2. test (auto-discovers specs/*_spec.jyt)
run_pk "$PACKAGER" test "$PKG" > "$TMP/test.out" 2>&1 || { cat "$TMP/test.out" >&2; fail "jayotee-packager test failed"; }
grep -q 'ok specs/main_spec.jyt (product)' "$TMP/test.out" || { cat "$TMP/test.out" >&2; fail "specs/main_spec.jyt did not run"; }

# 3. function-table
run_pk "$PACKAGER" function-table "$PKG" > "$TMP/ft.out" 2>&1 || { cat "$TMP/ft.out" >&2; fail "jayotee-packager function-table failed"; }
grep -q '^hey-packager function-table count=[0-9]* ceiling=[0-9]*' "$TMP/ft.out" || { cat "$TMP/ft.out" >&2; fail "unexpected function-table output"; }

# 4. zip (release alias)
run_pk "$PACKAGER" zip "$PKG" --out "$TMP/dist" > "$TMP/zip.out" 2>&1 || { cat "$TMP/zip.out" >&2; fail "jayotee-packager zip failed"; }
test -f "$TMP/dist/sample_jyt-0.1.0.zip" || fail "missing zip archive"

# 5. bump --dry-run and bump patch (rewrites VERSION, jyt-package.json, jyt-version-files targets, jyt.lock.json)
run_pk "$PACKAGER" bump "$PKG" patch --dry-run > "$TMP/bump-dry.out" 2>&1 || { cat "$TMP/bump-dry.out" >&2; fail "bump --dry-run failed"; }
grep -q '0.1.0 -> 0.1.1' "$TMP/bump-dry.out" || fail "unexpected bump dry-run output"
run_pk "$PACKAGER" bump "$PKG" patch > "$TMP/bump.out" 2>&1 || { cat "$TMP/bump.out" >&2; fail "bump patch failed"; }
grep -q '^0\.1\.1$' "$PKG/VERSION" || fail "VERSION not bumped"
grep -q '"version": "0.1.1"' "$PKG/jyt-package.json" || fail "jyt-package.json not bumped"
grep -q "return '0.1.1'" "$PKG/src/main.jyt" || fail "src/main.jyt not bumped"
grep -q '# sample_jyt 0.1.1' "$PKG/docs/README.md" || fail "docs/README.md not bumped"
grep -q '"version":"0.1.1"' "$PKG/jyt.lock.json" || fail "jyt.lock.json not bumped"
# Update spec expectation for 0.1.1 and verify check passes after bump
sed 's/0\.1\.0/0.1.1/g' "$PKG/specs/main_spec.jyt" > "$TMP/spec.tmp" && mv "$TMP/spec.tmp" "$PKG/specs/main_spec.jyt"
run_pk "$PACKAGER" check "$PKG" > "$TMP/check-post-bump.out" 2>&1 || { cat "$TMP/check-post-bump.out" >&2; fail "check failed after bump"; }
grep -q 'version=0.1.1' "$TMP/check-post-bump.out" || fail "post-bump check did not report 0.1.1"

# 6. Negative checks
cp "$PKG/jyt-package.json" "$TMP/good-manifest.json"

# 6a. Refuse vendored bin/jayotee-packager; accept one-line launcher
cp "$ROOT/bin/hey-packager" "$PKG/bin/jayotee-packager"
if run_pk "$PACKAGER" check "$PKG" > "$TMP/neg-vendor.out" 2>&1; then
  fail "vendored bin/jayotee-packager unexpectedly passed"
fi
grep -q 'vendored_packager: bin/jayotee-packager' "$TMP/neg-vendor.out" || { cat "$TMP/neg-vendor.out" >&2; fail "missing vendored_packager error"; }
printf '#!/bin/sh\nset -eu\nexec "$JAYOTEE_ROOT/bin/jayotee-packager" "$@"\n' > "$PKG/bin/jayotee-packager"
run_pk "$PACKAGER" check "$PKG" > "$TMP/launcher.out" 2>&1 || { cat "$TMP/launcher.out" >&2; fail "jayotee-packager launcher refused"; }
rm -f "$PKG/bin/jayotee-packager"

# 6b. Refuse jyt_packager dependency
sed 's/"dependencies": {}/"dependencies": {"jyt_packager": ">=0.1.0"}/' "$TMP/good-manifest.json" > "$PKG/jyt-package.json"
if run_pk "$PACKAGER" check "$PKG" > "$TMP/neg-dep.out" 2>&1; then
  fail "jyt_packager dependency unexpectedly passed"
fi
grep -q 'packager_dependency:' "$TMP/neg-dep.out" || { cat "$TMP/neg-dep.out" >&2; fail "missing packager_dependency error"; }

# 6c. Refuse jyt-package.json listed in files[]
sed 's/"README.md",/"jyt-package.json", "README.md",/' "$TMP/good-manifest.json" > "$PKG/jyt-package.json"
if run_pk "$PACKAGER" check "$PKG" > "$TMP/neg-files.out" 2>&1; then
  fail "jyt-package.json in files[] unexpectedly passed"
fi
grep -q "files\[\] lists 'jyt-package.json'" "$TMP/neg-files.out" || { cat "$TMP/neg-files.out" >&2; fail "missing implicit manifest error"; }

# 6d. Refuse unknown key in jyt_packager block
sed 's/"checks": \[\]/"chekcs": []/' "$TMP/good-manifest.json" > "$PKG/jyt-package.json"
if run_pk "$PACKAGER" check "$PKG" > "$TMP/neg-cfg.out" 2>&1; then
  fail "unknown jyt_packager key unexpectedly passed"
fi
grep -q 'packager_config_invalid: unknown jyt_packager key: chekcs' "$TMP/neg-cfg.out" || { cat "$TMP/neg-cfg.out" >&2; fail "missing unknown jyt_packager key error"; }

echo "PASS: regression_jyt_packager (jyt-package.json, .jyt, jyt-version-files, jyt_packager, bump, zip, drift guards)"
