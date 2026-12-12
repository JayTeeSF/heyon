#!/usr/bin/env sh
# Regression test for `jayotee fix migrate-hey` (and alias `jayotee fix migrate`).
# Proves dry-run --check, mechanical renames & rewrites, idempotency, .hey/.jyt dir skipping,
# and that migrated .jyt sources pass `bin/jayotee check` and execute cleanly.
set -eu

ROOT="$(CDPATH= cd -- "$(dirname -- "$0")/.." && pwd)"
JYT="$ROOT/bin/jayotee"

if [ ! -x "$JYT" ]; then
  echo "FAIL: missing $JYT" >&2
  exit 1
fi

TMP_BASE="${TMPDIR:-/tmp}"
WORK="$(mktemp -d "$TMP_BASE/jyt-fix-migrate-hey.XXXXXX")"
trap 'rm -rf "$WORK"' EXIT

mkdir -p "$WORK/src" "$WORK/specs" "$WORK/views" "$WORK/.hey" "$WORK/.jyt"

cat >"$WORK/hey-package.json" <<'EOF'
{
  "name": "hey_demo_app",
  "version": "0.1.0",
  "main": "src/app.hey",
  "dependencies": {
    "hey_json": "^1.0.0",
    "hey_sqlite3": "^2.0.0"
  }
}
EOF

cat >"$WORK/hey.lock.json" <<'EOF'
{
  "packages": {
    "hey_json": {
      "name": "hey_json",
      "version": "1.0.0",
      "modules": {
        "main": "src/main.hey"
      }
    }
  }
}
EOF

cat >"$WORK/hey.native.json" <<'EOF'
{
  "name": "hey_sqlite3",
  "library": "libhey_sqlite3"
}
EOF

cat >"$WORK/hey-version-files" <<'EOF'
src/app.hey
EOF

cat >"$WORK/hey-pipeline.json" <<'EOF'
{
  "entry": "src/app.hey"
}
EOF

cat >"$WORK/src/helper.hey" <<'EOF'
module Helper
  exposes greet forms: [:qualified, :dotted]

  fn greet(who)
    return 'hello ' + who
  end
end
EOF

cat >"$WORK/src/app.hey" <<'EOF'
import './helper.hey'
import 'stdlib:Env'

program
  let pkg_ref = 'pkg:hey_json/main'
  let pkg_dir = '.hey/packages'
  let nat_dir = '.hey/native'
  let env_root = Env.default('HEY_ROOT', '')
  let env_std = Env.default('HEY_STDLIB_PATH', '')
  let env_lib = Env.default('HEY_SQLITE3_LIBRARY', 'libhey_sqlite3')
  let tpl = 'views/page.ehy'
  let ui = 'views/widget.heyx'
  let manifest = 'hey-package.json'
  let lockf = 'hey.lock.json'
  let msg = Helper.greet('jayotee')
  if len(pkg_ref) == 0 or len(pkg_dir) == 0 or len(nat_dir) == 0 or len(tpl) == 0 or len(ui) == 0 or len(manifest) == 0 or len(lockf) == 0
    fail 'unexpected empty string'
  end
  says msg + ':' + env_lib + ':' + to_s(len(env_root) + len(env_std) >= 0)
end
EOF

cat >"$WORK/specs/app_spec.hey" <<'EOF'
import '../src/helper.hey'

spec 'helper greets'
  if Helper.greet('world') != 'hello world'
    fail 'unexpected greeting'
  end
end
EOF

printf '<p>hi</p>\n' >"$WORK/views/page.ehy"
printf '<div>ok</div>\n' >"$WORK/views/widget.heyx"
printf '# skip .hey\n' >"$WORK/.hey/ignored.hey"
printf '# skip .jyt\n' >"$WORK/.jyt/ignored.hey"

# 1. --check must exit non-zero and leave all files untouched.
if "$JYT" fix migrate-hey --check "$WORK" >"$WORK/check1.out" 2>&1; then
  echo "FAIL: migrate-hey --check unexpectedly exited 0 on legacy project" >&2
  cat "$WORK/check1.out" >&2
  exit 1
fi
[ -f "$WORK/hey-package.json" ] || { echo "FAIL: --check modified hey-package.json" >&2; exit 1; }
[ -f "$WORK/src/app.hey" ] || { echo "FAIL: --check modified src/app.hey" >&2; exit 1; }
[ ! -f "$WORK/jyt-package.json" ] || { echo "FAIL: --check created jyt-package.json" >&2; exit 1; }
[ ! -f "$WORK/src/app.jyt" ] || { echo "FAIL: --check created src/app.jyt" >&2; exit 1; }
grep -q 'HEY_SQLITE3_LIBRARY' "$WORK/src/app.hey" || { echo "FAIL: --check rewrote src/app.hey" >&2; exit 1; }

# 2. Apply migration.
"$JYT" fix migrate-hey "$WORK" >"$WORK/migrate.out" 2>&1

# Verify renames.
for expected in \
  jyt-package.json \
  jyt.lock.json \
  jyt.native.json \
  jyt-version-files \
  jyt-pipeline.json \
  src/app.jyt \
  src/helper.jyt \
  specs/app_spec.jyt \
  views/page.ejyt \
  views/widget.jytx \
  .hey/ignored.hey \
  .jyt/ignored.hey
do
  [ -f "$WORK/$expected" ] || { echo "FAIL: expected migrated file missing: $expected" >&2; exit 1; }
done

for retired in \
  hey-package.json \
  hey.lock.json \
  hey.native.json \
  hey-version-files \
  hey-pipeline.json \
  src/app.hey \
  src/helper.hey \
  specs/app_spec.hey \
  views/page.ehy \
  views/widget.heyx
do
  [ ! -e "$WORK/$retired" ] || { echo "FAIL: legacy file still present: $retired" >&2; exit 1; }
done

# Verify content rewrites.
grep -q '"name": "jyt_demo_app"' "$WORK/jyt-package.json" || { echo "FAIL: package name not migrated" >&2; exit 1; }
grep -q '"main": "src/app.jyt"' "$WORK/jyt-package.json" || { echo "FAIL: package main not migrated" >&2; exit 1; }
grep -q '"jyt_json":' "$WORK/jyt-package.json" || { echo "FAIL: dependency key hey_json not migrated" >&2; exit 1; }
grep -q '"jyt_sqlite3":' "$WORK/jyt-package.json" || { echo "FAIL: dependency key hey_sqlite3 not migrated" >&2; exit 1; }
grep -q '"jyt_json":' "$WORK/jyt.lock.json" || { echo "FAIL: lockfile package key not migrated" >&2; exit 1; }
grep -q '"name": "jyt_json"' "$WORK/jyt.lock.json" || { echo "FAIL: lockfile package name not migrated" >&2; exit 1; }
grep -q '"main": "src/main.jyt"' "$WORK/jyt.lock.json" || { echo "FAIL: lockfile module ext not migrated" >&2; exit 1; }
grep -q 'libjyt_sqlite3' "$WORK/jyt.native.json" || { echo "FAIL: native manifest library not migrated" >&2; exit 1; }
grep -q "import './helper.jyt'" "$WORK/src/app.jyt" || { echo "FAIL: relative .hey import not migrated" >&2; exit 1; }
grep -q 'pkg:jyt_json/main' "$WORK/src/app.jyt" || { echo "FAIL: pkg:hey_ ref not migrated" >&2; exit 1; }
grep -q '\.jyt/packages' "$WORK/src/app.jyt" || { echo "FAIL: .hey/packages not migrated" >&2; exit 1; }
grep -q '\.jyt/native' "$WORK/src/app.jyt" || { echo "FAIL: .hey/native not migrated" >&2; exit 1; }
grep -q 'JAYOTEE_ROOT' "$WORK/src/app.jyt" || { echo "FAIL: HEY_ROOT not migrated" >&2; exit 1; }
grep -q 'JAYOTEE_STDLIB_PATH' "$WORK/src/app.jyt" || { echo "FAIL: HEY_STDLIB_PATH not migrated" >&2; exit 1; }
grep -q 'JYT_SQLITE3_LIBRARY' "$WORK/src/app.jyt" || { echo "FAIL: HEY_SQLITE3_LIBRARY not migrated" >&2; exit 1; }
grep -q 'libjyt_sqlite3' "$WORK/src/app.jyt" || { echo "FAIL: libhey_sqlite3 not migrated" >&2; exit 1; }
grep -q 'jyt-package.json' "$WORK/src/app.jyt" || { echo "FAIL: hey-package.json ref not migrated" >&2; exit 1; }
grep -q 'jyt.lock.json' "$WORK/src/app.jyt" || { echo "FAIL: hey.lock.json ref not migrated" >&2; exit 1; }
grep -q 'views/page.ejyt' "$WORK/src/app.jyt" || { echo "FAIL: .ehy ref not migrated" >&2; exit 1; }
grep -q 'views/widget.jytx' "$WORK/src/app.jyt" || { echo "FAIL: .heyx ref not migrated" >&2; exit 1; }
grep -q "import '../src/helper.jyt'" "$WORK/specs/app_spec.jyt" || { echo "FAIL: spec import not migrated" >&2; exit 1; }

# 3. Second --check via both `migrate-hey` and `migrate` alias must exit 0 (idempotent).
"$JYT" fix migrate-hey --check "$WORK" >"$WORK/check2.out" 2>&1
"$JYT" fix migrate --check "$WORK" >"$WORK/check3.out" 2>&1

# 4. Migrated .jyt program must pass `jayotee check` and run cleanly.
"$JYT" check "$WORK/src/app.jyt"
OUT="$("$JYT" "$WORK/src/app.jyt")"
case "$OUT" in
  "hello jayotee:libjyt_sqlite3:true") ;;
  *)
    echo "FAIL: unexpected runtime output: $OUT" >&2
    exit 1
    ;;
esac

echo "PASS: regression_fix_migrate_hey"
