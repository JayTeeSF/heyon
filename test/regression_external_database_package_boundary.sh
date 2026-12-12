#!/bin/sh
set -eu
ROOT=$(CDPATH= cd -- "$(dirname -- "$0")/.." && pwd)
cd "$ROOT"

for path in ecosystem/hey_sqlite ecosystem/hey_mysql
do
  if [ -e "$path" ]; then
    echo "database implementation remains inside the language repository: $path" >&2
    exit 1
  fi
done

if grep -R -n -E 'sqlite3_|MYSQL_OPT_|mysql_real_connect|mysql_store_result' runtime stdlib tools 2>/dev/null; then
  echo 'database-specific native implementation leaked into language-owned runtime/stdlib/tooling' >&2
  exit 1
fi

for path in \
  runtime/jyt_native_abi.h \
  stdlib/Native.jyt \
  test/fixtures/native/math/jyt.native.json \
  test/regression_native_ffi_generation.sh \
  test/regression_native_ffi_loader.sh \
  docs/developers/databases.md \
  docs/developers/native-extensions.md \
  docs/developers/3rd-party-packages.md
do
  test -f "$path" || { echo "generic native-extension boundary missing $path" >&2; exit 1; }
done

for marker in \
  'Jayotee owns generic plumbing' \
  'Potentially blocking native functions must declare `blocking: true`.' \
  'The Jayotee documentation describes these foundations only.'
do
  grep -F "$marker" docs/developers/databases.md >/dev/null || {
    echo "database foundation guide omitted $marker" >&2
    exit 1
  }
done

if grep -E 'pkg:hey_|Mysql\.|Sqlite3\.|HeyRecord|Current guide versions' docs/developers/databases.md >/dev/null; then
  echo 'database foundation guide duplicated package APIs or versions' >&2
  exit 1
fi

if grep -R -n -E "import ['\"]\.\./ecosystem/hey_(sqlite|mysql)" docs/developers examples specs test tools 2>/dev/null; then
  echo 'maintained user/compiler surfaces still depend on removed database implementations' >&2
  exit 1
fi

printf 'external database package boundary ok language_owns=ffi_loader_packages_jobs docs=foundations_only drivers=external\n'
