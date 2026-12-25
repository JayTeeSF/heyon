#!/usr/bin/env sh
set -eu
ROOT="$(CDPATH= cd -- "$(dirname -- "$0")/.." && pwd)"
cd "$ROOT"
WORK=build/package-project-ensure
rm -rf "$WORK"
mkdir -p "$WORK/releases" "$WORK/alpha/src" "$WORK/zeta/src" "$WORK/project"

cat > "$WORK/alpha/hey-package.json" <<'JSON'
{"manifest_version":1,"name":"alpha_pkg","version":"1.2.3","modules":{"main":"src/main.hey"},"files":["src/main.hey"],"dependencies":{}}
JSON
cat > "$WORK/alpha/src/main.hey" <<'HEY'
module AlphaPkg
  exposes value
  fn value()
    return 20
  end
end
HEY
cat > "$WORK/zeta/hey-package.json" <<'JSON'
{"manifest_version":1,"name":"zeta_pkg","version":"2.0.0","modules":{"main":"src/main.hey"},"files":["src/main.hey"],"dependencies":{}}
JSON
cat > "$WORK/zeta/src/main.hey" <<'HEY'
module ZetaPkg
  exposes value
  fn value()
    return 22
  end
end
HEY

./bin/heyon package pack "$WORK/alpha" --out "$WORK/releases" >/dev/null
./bin/heyon package pack "$WORK/zeta" --out "$WORK/releases" >/dev/null

cat > "$WORK/project/hey-package.json" <<'JSON'
{
  "manifest_version": 1,
  "name": "package_consumer",
  "version": "0.1.0",
  "modules": {"main": "app.hey"},
  "files": ["app.hey"],
  "dependencies": {
    "zeta_pkg": {"version": "2.0.0", "release": "../releases/zeta_pkg-2.0.0.release.json"},
    "alpha_pkg": "../releases/alpha_pkg-1.2.3.release.json"
  }
}
JSON
cat > "$WORK/project/app.hey" <<'HEY'
import 'pkg:alpha_pkg@1.2.3/main'
import 'pkg:zeta_pkg@2.0.0/main'
program
  says AlphaPkg.value() + ZetaPkg.value()
end
HEY

update_output=$(./bin/heyon package ensure --project "$WORK/project" --update-lock)
printf '%s\n' "$update_output" | grep -F 'ensured alpha_pkg@1.2.3' >/dev/null
printf '%s\n' "$update_output" | grep -F 'ensured zeta_pkg@2.0.0' >/dev/null
printf '%s\n' "$update_output" | grep -F 'updated '"$WORK/project/hey.lock.json" >/dev/null

test -f "$WORK/project/.hey/packages/alpha_pkg/1.2.3/.hey-package-install.json"
test -f "$WORK/project/.hey/packages/zeta_pkg/2.0.0/.hey-package-install.json"
grep -F '"release":"../releases/alpha_pkg-1.2.3.release.json"' "$WORK/project/hey.lock.json" >/dev/null
grep -F '"version":"2.0.0"' "$WORK/project/hey.lock.json" >/dev/null

run_output=$(HEY_PACKAGE_PATH="$WORK/project/.hey/packages" HEY_LOCKFILE="$WORK/project/hey.lock.json" ./bin/heyon "$WORK/project/app.hey")
test "$run_output" = 42

cp "$WORK/project/hey.lock.json" "$WORK/lock.before"
rm -rf "$WORK/project/.hey/packages"
locked_output=$(./bin/heyon package ensure --project "$WORK/project" --locked)
printf '%s\n' "$locked_output" | grep -F 'restored alpha_pkg@1.2.3' >/dev/null
printf '%s\n' "$locked_output" | grep -F 'restored zeta_pkg@2.0.0' >/dev/null
cmp "$WORK/lock.before" "$WORK/project/hey.lock.json"
./bin/heyon package verify --project "$WORK/project" | grep -F 'verified project packages=2' >/dev/null

printf '\n# tampered\n' >> "$WORK/project/.hey/packages/alpha_pkg/1.2.3/src/main.hey"
if ./bin/heyon package verify --project "$WORK/project" >"$WORK/tamper.out" 2>"$WORK/tamper.err"; then
  echo 'tampered project package unexpectedly verified' >&2
  exit 1
fi
grep -E 'installed_content_tampered|package_project_verify_failed' "$WORK/tamper.err" >/dev/null
./bin/heyon package ensure --project "$WORK/project" --locked >/dev/null
./bin/heyon package verify --project "$WORK/project" >/dev/null
cmp "$WORK/lock.before" "$WORK/project/hey.lock.json"

cp "$WORK/project/hey-package.json" "$WORK/project/hey-package.before.json"
sed 's/"version": "2.0.0"/"version": "2.0.1"/' "$WORK/project/hey-package.before.json" > "$WORK/project/hey-package.json"
if ./bin/heyon package ensure --project "$WORK/project" --locked >"$WORK/mismatch.out" 2>"$WORK/mismatch.err"; then
  echo 'manifest/lock version mismatch unexpectedly restored' >&2
  exit 1
fi
grep -E 'package_lock_mismatch|lock_mismatch' "$WORK/mismatch.err" >/dev/null
cmp "$WORK/lock.before" "$WORK/project/hey.lock.json"
mv "$WORK/project/hey-package.before.json" "$WORK/project/hey-package.json"

# Patch both stored-ZIP filename records without changing their fixed width.
mkdir -p "$WORK/unsafe/src" "$WORK/unsafe-project"
cat > "$WORK/unsafe/hey-package.json" <<'JSON'
{"manifest_version":1,"name":"unsafe_pkg","version":"1.0.0","modules":{"main":"src/main.hey"},"files":["src/main.hey"],"dependencies":{}}
JSON
cat > "$WORK/unsafe/src/main.hey" <<'HEY'
fn unsafe_value()
  return 1
end
HEY
./bin/heyon package pack "$WORK/unsafe" --out "$WORK/releases" >/dev/null
cp "$WORK/releases/unsafe_pkg-1.0.0.zip" "$WORK/releases/unsafe_pkg-1.0.0-traversal.zip"
for offset in $(LC_ALL=C grep -abo 'src/main\.hey' "$WORK/releases/unsafe_pkg-1.0.0-traversal.zip" | cut -d: -f1 | tail -n 2); do
  printf '../evils.hey' | dd of="$WORK/releases/unsafe_pkg-1.0.0-traversal.zip" bs=1 seek="$offset" conv=notrunc status=none
done
sha256_file() {
  if command -v sha256sum >/dev/null 2>&1; then sha256sum "$1" | awk '{print $1}'; else shasum -a 256 "$1" | awk '{print $1}'; fi
}
unsafe_sha=$(sha256_file "$WORK/releases/unsafe_pkg-1.0.0-traversal.zip")
original_release="$WORK/releases/unsafe_pkg-1.0.0.release.json"
manifest_sha=$(sed -n 's/.*"manifest_sha256":"\([^"]*\)".*/\1/p' "$original_release")
content_sha=$(sed -n 's/.*"content_sha256":"\([^"]*\)".*/\1/p' "$original_release")
cat > "$WORK/releases/unsafe_pkg-1.0.0-traversal.release.json" <<JSON
{"release_version":1,"kind":"hey_package","name":"unsafe_pkg","version":"1.0.0","archive":"unsafe_pkg-1.0.0-traversal.zip","archive_sha256":"$unsafe_sha","manifest_sha256":"$manifest_sha","content_sha256":"$content_sha"}
JSON
cat > "$WORK/unsafe-project/hey-package.json" <<'JSON'
{"manifest_version":1,"name":"unsafe_consumer","version":"0.1.0","modules":{"main":"app.hey"},"files":["app.hey"],"dependencies":{"unsafe_pkg":"../releases/unsafe_pkg-1.0.0-traversal.release.json"}}
JSON
: > "$WORK/unsafe-project/app.hey"
if ./bin/heyon package ensure --project "$WORK/unsafe-project" --update-lock >"$WORK/unsafe.out" 2>"$WORK/unsafe.err"; then
  echo 'unsafe project archive unexpectedly installed' >&2
  exit 1
fi
grep 'archive_entry_unsafe' "$WORK/unsafe.err" >/dev/null
test ! -e "$WORK/evils.hey"
test ! -e "$WORK/unsafe-project/hey.lock.json"

printf '%s\n' 'package project ensure regression ok update_lock=true locked_restore=true lock_immutable=true verify_bytes=true tamper_rejected=true unsafe_archive_rejected=true packages=2'
