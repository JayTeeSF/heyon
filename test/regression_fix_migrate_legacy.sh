#!/usr/bin/env sh
# Regression test for `heyon fix migrate` (and aliases `migrate-hey`, `migrate-jyt`).
# Proves dry-run --check, mechanical renames & rewrites from legacy .jyt/.ejyt/.ehy/.jytx/.jytmod
# to canonical Heyon .hey/.ehey/.heyx/.heymod, .hey/.jyt dir skipping, 2nd-pass strict idempotency
# (never reversing .ehey back to .ejyt or .ehy), and that migrated .hey sources pass `bin/heyon check`
# and execute cleanly.
set -eu

ROOT="$(CDPATH= cd -- "$(dirname -- "$0")/.." && pwd)"
HEY="$ROOT/bin/heyon"

if [ ! -x "$HEY" ]; then
  echo "FAIL: missing $HEY" >&2
  exit 1
fi

TMP_BASE="${TMPDIR:-/tmp}"
WORK="$(mktemp -d "$TMP_BASE/hey-fix-migrate-legacy.XXXXXX")"
trap 'rm -rf "$WORK"' EXIT

mkdir -p "$WORK/src" "$WORK/specs" "$WORK/views" "$WORK/.hey" "$WORK/.jyt"

cat >"$WORK/jyt-package.json" <<'EOF'
{
  "name": "jyt_demo_app",
  "version": "0.1.0",
  "main": "src/app.jyt",
  "dependencies": {
    "jyt_json": "^1.0.0",
    "jyt_sqlite3": "^2.0.0"
  }
}
EOF

cat >"$WORK/jyt.lock.json" <<'EOF'
{
  "packages": {
    "jyt_json": {
      "name": "jyt_json",
      "version": "1.0.0",
      "modules": {
        "main": "src/main.jyt"
      }
    }
  }
}
EOF

cat >"$WORK/jyt.native.json" <<'EOF'
{
  "name": "jyt_sqlite3",
  "library": "libjyt_sqlite3"
}
EOF

cat >"$WORK/jyt-version-files" <<'EOF'
src/app.jyt
EOF

cat >"$WORK/jyt-pipeline.json" <<'EOF'
{
  "entry": "src/app.jyt"
}
EOF

cat >"$WORK/src/helper.jyt" <<'EOF'
module Helper
  exposes greet forms: [:qualified, :dotted]

  fn greet(who)
    return 'hello ' + who
  end
end
EOF

cat >"$WORK/src/app.jyt" <<'EOF'
import './helper.jyt'
import 'stdlib:Env'

program
  let pkg_ref = 'pkg:jyt_json/main'
  let pkg_dir = '.jyt/packages'
  let nat_dir = '.jyt/native'
  let env_root = Env.default('JAYOTEE_ROOT', '')
  let env_std = Env.default('JAYOTEE_STDLIB_PATH', '')
  let env_lib = Env.default('JYT_SQLITE3_LIBRARY', 'libjyt_sqlite3')
  let tpl_ejyt = 'views/page.ejyt'
  let tpl_ehy = 'views/legacy_ehy.ehy'
  let tpl_canon = 'views/canonical.ehey'
  let ui_jytx = 'views/widget.jytx'
  let ui_heyx = 'views/existing.heyx'
  let manifest = 'jyt-package.json'
  let lockf = 'jyt.lock.json'
  let msg = Helper.greet('heyon')
  if len(pkg_ref) == 0 or len(pkg_dir) == 0 or len(nat_dir) == 0 or len(tpl_ejyt) == 0 or len(tpl_ehy) == 0 or len(tpl_canon) == 0 or len(ui_jytx) == 0 or len(ui_heyx) == 0 or len(manifest) == 0 or len(lockf) == 0
    fail 'unexpected empty string'
  end
  says msg + ':' + env_lib + ':' + tpl_ejyt + ':' + tpl_ehy + ':' + tpl_canon + ':' + ui_jytx + ':' + to_s(len(env_root) + len(env_std) >= 0)
end
EOF

cat >"$WORK/specs/app_spec.jyt" <<'EOF'
import '../src/helper.jyt'

spec 'helper greets'
  if Helper.greet('world') != 'hello world'
    fail 'unexpected greeting'
  end
end
EOF

printf '<p>ejyt</p>\n' >"$WORK/views/page.ejyt"
printf '<p>ehy</p>\n' >"$WORK/views/legacy_ehy.ehy"
printf '<p>canonical</p>\n' >"$WORK/views/canonical.ehey"
printf '<div>jytx</div>\n' >"$WORK/views/widget.jytx"
printf '<div>heyx</div>\n' >"$WORK/views/existing.heyx"
printf '# skip .hey\n' >"$WORK/.hey/ignored.jyt"
printf '# skip .jyt\n' >"$WORK/.jyt/ignored.jyt"

# 1. --check must exit non-zero and leave all files untouched.
if "$HEY" fix migrate --check "$WORK" >"$WORK/check1.out" 2>&1; then
  echo "FAIL: migrate --check unexpectedly exited 0 on legacy project" >&2
  cat "$WORK/check1.out" >&2
  exit 1
fi
[ -f "$WORK/jyt-package.json" ] || { echo "FAIL: --check modified jyt-package.json" >&2; exit 1; }
[ -f "$WORK/src/app.jyt" ] || { echo "FAIL: --check modified src/app.jyt" >&2; exit 1; }
[ -f "$WORK/views/page.ejyt" ] || { echo "FAIL: --check modified views/page.ejyt" >&2; exit 1; }
[ -f "$WORK/views/legacy_ehy.ehy" ] || { echo "FAIL: --check modified views/legacy_ehy.ehy" >&2; exit 1; }
[ ! -f "$WORK/hey-package.json" ] || { echo "FAIL: --check created hey-package.json" >&2; exit 1; }
[ ! -f "$WORK/src/app.hey" ] || { echo "FAIL: --check created src/app.hey" >&2; exit 1; }
grep -q 'JYT_SQLITE3_LIBRARY' "$WORK/src/app.jyt" || { echo "FAIL: --check rewrote src/app.jyt" >&2; exit 1; }

# 2. Apply migration.
"$HEY" fix migrate "$WORK" >"$WORK/migrate.out" 2>&1

# Verify canonical files exist.
for expected in \
  hey-package.json \
  hey.lock.json \
  hey.native.json \
  hey-version-files \
  hey-pipeline.json \
  src/app.hey \
  src/helper.hey \
  specs/app_spec.hey \
  views/page.ehey \
  views/legacy_ehy.ehey \
  views/canonical.ehey \
  views/widget.heyx \
  views/existing.heyx \
  .hey/ignored.jyt \
  .jyt/ignored.jyt
do
  [ -f "$WORK/$expected" ] || { echo "FAIL: expected migrated file missing: $expected" >&2; exit 1; }
done

# Verify legacy files were renamed away.
for retired in \
  jyt-package.json \
  jyt.lock.json \
  jyt.native.json \
  jyt-version-files \
  jyt-pipeline.json \
  src/app.jyt \
  src/helper.jyt \
  specs/app_spec.jyt \
  views/page.ejyt \
  views/legacy_ehy.ehy \
  views/widget.jytx
do
  [ ! -e "$WORK/$retired" ] || { echo "FAIL: legacy file still present: $retired" >&2; exit 1; }
done

# Verify content rewrites.
grep -q '"name": "hey_demo_app"' "$WORK/hey-package.json" || { echo "FAIL: package name not migrated" >&2; exit 1; }
grep -q '"main": "src/app.hey"' "$WORK/hey-package.json" || { echo "FAIL: package main not migrated" >&2; exit 1; }
grep -q '"hey_json":' "$WORK/hey-package.json" || { echo "FAIL: dependency key jyt_json not migrated" >&2; exit 1; }
grep -q '"hey_sqlite3":' "$WORK/hey-package.json" || { echo "FAIL: dependency key jyt_sqlite3 not migrated" >&2; exit 1; }
grep -q '"hey_json":' "$WORK/hey.lock.json" || { echo "FAIL: lockfile package key not migrated" >&2; exit 1; }
grep -q '"name": "hey_json"' "$WORK/hey.lock.json" || { echo "FAIL: lockfile package name not migrated" >&2; exit 1; }
grep -q '"main": "src/main.hey"' "$WORK/hey.lock.json" || { echo "FAIL: lockfile module ext not migrated" >&2; exit 1; }
grep -q 'libhey_sqlite3' "$WORK/hey.native.json" || { echo "FAIL: native manifest library not migrated" >&2; exit 1; }
grep -q 'src/app.hey' "$WORK/hey-version-files" || { echo "FAIL: version-files path not migrated" >&2; exit 1; }
grep -q "import './helper.hey'" "$WORK/src/app.hey" || { echo "FAIL: relative .jyt import not migrated" >&2; exit 1; }
grep -q 'pkg:hey_json/main' "$WORK/src/app.hey" || { echo "FAIL: pkg:jyt_ ref not migrated" >&2; exit 1; }
grep -q '\.hey/packages' "$WORK/src/app.hey" || { echo "FAIL: .jyt/packages not migrated" >&2; exit 1; }
grep -q '\.hey/native' "$WORK/src/app.hey" || { echo "FAIL: .jyt/native not migrated" >&2; exit 1; }
grep -q 'HEYON_ROOT' "$WORK/src/app.hey" || { echo "FAIL: JAYOTEE_ROOT not migrated" >&2; exit 1; }
grep -q 'HEYON_STDLIB_PATH' "$WORK/src/app.hey" || { echo "FAIL: JAYOTEE_STDLIB_PATH not migrated" >&2; exit 1; }
grep -q 'HEY_SQLITE3_LIBRARY' "$WORK/src/app.hey" || { echo "FAIL: JYT_SQLITE3_LIBRARY not migrated" >&2; exit 1; }
grep -q 'libhey_sqlite3' "$WORK/src/app.hey" || { echo "FAIL: libjyt_sqlite3 not migrated" >&2; exit 1; }
grep -q 'hey-package.json' "$WORK/src/app.hey" || { echo "FAIL: jyt-package.json ref not migrated" >&2; exit 1; }
grep -q 'hey.lock.json' "$WORK/src/app.hey" || { echo "FAIL: jyt.lock.json ref not migrated" >&2; exit 1; }
grep -q 'views/page.ehey' "$WORK/src/app.hey" || { echo "FAIL: .ejyt ref not migrated to .ehey" >&2; exit 1; }
grep -q 'views/legacy_ehy.ehey' "$WORK/src/app.hey" || { echo "FAIL: .ehy ref not migrated to .ehey" >&2; exit 1; }
grep -q 'views/canonical.ehey' "$WORK/src/app.hey" || { echo "FAIL: canonical .ehey ref altered" >&2; exit 1; }
grep -q 'views/widget.heyx' "$WORK/src/app.hey" || { echo "FAIL: .jytx ref not migrated to .heyx" >&2; exit 1; }
grep -q 'views/existing.heyx' "$WORK/src/app.hey" || { echo "FAIL: canonical .heyx ref altered" >&2; exit 1; }
grep -q "import '../src/helper.hey'" "$WORK/specs/app_spec.hey" || { echo "FAIL: spec import not migrated" >&2; exit 1; }

# 3. Second pass via --check and --write across migrate / migrate-hey / migrate-jyt must be strictly idempotent (0 renames, 0 rewrites; never reversing .ehey).
"$HEY" fix migrate --check "$WORK" >"$WORK/check2.out" 2>&1
"$HEY" fix migrate-hey --check "$WORK" >"$WORK/check3.out" 2>&1
"$HEY" fix migrate-jyt --check "$WORK" >"$WORK/check4.out" 2>&1
"$HEY" fix migrate "$WORK" >"$WORK/migrate2.out" 2>&1
grep -q '0 renames, 0 rewrites' "$WORK/migrate2.out" || { cat "$WORK/migrate2.out" >&2; echo "FAIL: 2nd pass was not a 0/0 no-op" >&2; exit 1; }
[ -f "$WORK/views/page.ehey" ] && [ -f "$WORK/views/legacy_ehy.ehey" ] && [ -f "$WORK/views/canonical.ehey" ] || { echo "FAIL: 2nd pass corrupted .ehey files" >&2; exit 1; }

# 4. Migrated .hey program must pass `heyon check` and run cleanly.
"$HEY" check "$WORK/src/app.hey"
OUT="$("$HEY" "$WORK/src/app.hey")"
case "$OUT" in
  "hello heyon:libhey_sqlite3:views/page.ehey:views/legacy_ehy.ehey:views/canonical.ehey:views/widget.heyx:true") ;;
  *)
    echo "FAIL: unexpected runtime output: $OUT" >&2
    exit 1
    ;;
esac

echo "PASS: regression_fix_migrate_legacy (.ehy/.ejyt -> .ehey, .jyt -> .hey, .jytx -> .heyx, 2nd-pass idempotent)"
