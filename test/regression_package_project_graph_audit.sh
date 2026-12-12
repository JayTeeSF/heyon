#!/usr/bin/env sh
set -eu
ROOT="$(CDPATH= cd -- "$(dirname -- "$0")/.." && pwd)"
cd "$ROOT"
WORK=build/package-project-graph-audit
rm -rf "$WORK"
mkdir -p "$WORK/releases" "$WORK/registry" "$WORK/leaf-100/src" "$WORK/leaf-110/src" "$WORK/middle/src" "$WORK/project"

sha256_file() {
  if command -v sha256sum >/dev/null 2>&1; then
    sha256sum "$1" | awk '{print $1}'
  else
    shasum -a 256 "$1" | awk '{print $1}'
  fi
}
release_field() {
  sed -n 's/.*"'"$2"'":"\([^"]*\)".*/\1/p' "$1"
}

cat > "$WORK/leaf-100/jyt-package.json" <<'JSON'
{"manifest_version":1,"name":"leaf_pkg","version":"1.0.0","modules":{"main":"src/main.jyt"},"files":["src/main.jyt"],"dependencies":{}}
JSON
cat > "$WORK/leaf-100/src/main.jyt" <<'HEY'
module LeafPkg
  exposes value
  fn value()
    return 10
  end
end
HEY
cat > "$WORK/leaf-110/jyt-package.json" <<'JSON'
{"manifest_version":1,"name":"leaf_pkg","version":"1.1.0","modules":{"main":"src/main.jyt"},"files":["src/main.jyt"],"dependencies":{}}
JSON
cat > "$WORK/leaf-110/src/main.jyt" <<'HEY'
module LeafPkg
  exposes value
  fn value()
    return 11
  end
end
HEY
cat > "$WORK/middle/jyt-package.json" <<'JSON'
{"manifest_version":1,"name":"middle_pkg","version":"2.0.0","modules":{"main":"src/main.jyt"},"files":["src/main.jyt"],"dependencies":{"leaf_pkg":">=1.0.0 <2.0.0"}}
JSON
cat > "$WORK/middle/src/main.jyt" <<'HEY'
import 'pkg:leaf_pkg@1.1.0/main'
module MiddlePkg
  exposes value
  fn value()
    return LeafPkg.value() + 20
  end
end
HEY

./bin/jayotee package pack "$WORK/leaf-100" --out "$WORK/releases" >/dev/null
./bin/jayotee package pack "$WORK/leaf-110" --out "$WORK/releases" >/dev/null
./bin/jayotee package pack "$WORK/middle" --out "$WORK/releases" >/dev/null

registry_version_entry() {
  release="$1"
  release_sha=$(sha256_file "$release")
  archive=$(release_field "$release" archive)
  archive_sha=$(release_field "$release" archive_sha256)
  manifest_sha=$(release_field "$release" manifest_sha256)
  content_sha=$(release_field "$release" content_sha256)
  printf '{"release":"../releases/%s","release_sha256":"%s","archive":"../releases/%s","archive_sha256":"%s","manifest_sha256":"%s","content_sha256":"%s"}' \
    "$(basename "$release")" "$release_sha" "$archive" "$archive_sha" "$manifest_sha" "$content_sha"
}
leaf100=$(registry_version_entry "$WORK/releases/leaf_pkg-1.0.0.release.json")
leaf110=$(registry_version_entry "$WORK/releases/leaf_pkg-1.1.0.release.json")
middle200=$(registry_version_entry "$WORK/releases/middle_pkg-2.0.0.release.json")
cat > "$WORK/registry/index.json" <<JSON
{"registry_version":1,"packages":{"leaf_pkg":{"1.0.0":$leaf100,"1.1.0":$leaf110},"middle_pkg":{"2.0.0":$middle200}}}
JSON

cat > "$WORK/project/jyt-package.json" <<'JSON'
{
  "manifest_version": 1,
  "name": "graph_consumer",
  "version": "0.1.0",
  "modules": {"main": "app.jyt"},
  "files": ["app.jyt"],
  "registry": "../registry/index.json",
  "dependencies": {"middle_pkg": ">=2.0.0 <3.0.0"}
}
JSON
cat > "$WORK/project/app.jyt" <<'HEY'
import 'pkg:middle_pkg@2.0.0/main'
program
  says MiddlePkg.value()
end
HEY

update_output=$(./bin/jayotee package ensure --project "$WORK/project" --update-lock)
printf '%s\n' "$update_output" | grep -F 'ensured leaf_pkg@1.1.0' >/dev/null
printf '%s\n' "$update_output" | grep -F 'ensured middle_pkg@2.0.0' >/dev/null
grep -F '"lock_version":2' "$WORK/project/jyt.lock.json" >/dev/null
grep -F '"packages":2' "$WORK/project/jyt.lock.json" >/dev/null
grep -F '"edges":1' "$WORK/project/jyt.lock.json" >/dev/null
grep -F '"version":"1.1.0"' "$WORK/project/jyt.lock.json" >/dev/null

test "$(JYT_PACKAGE_PATH="$WORK/project/.jyt/packages" JYT_LOCKFILE="$WORK/project/jyt.lock.json" ./bin/jayotee "$WORK/project/app.jyt")" = 31
./bin/jayotee package verify --project "$WORK/project" | grep -F 'verified project packages=2' >/dev/null
./bin/jayotee package audit --project "$WORK/project" | grep -F 'audited project packages=2' >/dev/null

cp "$WORK/project/jyt.lock.json" "$WORK/lock.before"
rm -rf "$WORK/project/.jyt/packages"
cp "$WORK/registry/index.json" "$WORK/registry/index.offline"
rm "$WORK/registry/index.json"
cp "$WORK/releases/leaf_pkg-1.1.0.release.json" "$WORK/releases/leaf_pkg-1.1.0.release.offline"
rm "$WORK/releases/leaf_pkg-1.1.0.release.json"
cp "$WORK/releases/middle_pkg-2.0.0.release.json" "$WORK/releases/middle_pkg-2.0.0.release.offline"
rm "$WORK/releases/middle_pkg-2.0.0.release.json"
./bin/jayotee package ensure --project "$WORK/project" --locked | grep -F 'restored locked project packages=2' >/dev/null
cmp "$WORK/lock.before" "$WORK/project/jyt.lock.json"
./bin/jayotee package verify --project "$WORK/project" >/dev/null
cp "$WORK/registry/index.offline" "$WORK/registry/index.json"
rm "$WORK/registry/index.offline"
cp "$WORK/releases/leaf_pkg-1.1.0.release.offline" "$WORK/releases/leaf_pkg-1.1.0.release.json"
rm "$WORK/releases/leaf_pkg-1.1.0.release.offline"
cp "$WORK/releases/middle_pkg-2.0.0.release.offline" "$WORK/releases/middle_pkg-2.0.0.release.json"
rm "$WORK/releases/middle_pkg-2.0.0.release.offline"

# Same-version release replacement must be rejected by both audit and update-lock.
printf ' ' >> "$WORK/releases/leaf_pkg-1.1.0.release.json"
if ./bin/jayotee package audit --project "$WORK/project" >"$WORK/audit-replaced.out" 2>"$WORK/audit-replaced.err"; then
  echo 'same-version release replacement unexpectedly passed audit' >&2
  exit 1
fi
grep -E 'package_content_replaced|checksum_mismatch|package_audit_failed' "$WORK/audit-replaced.err" >/dev/null
if ./bin/jayotee package ensure --project "$WORK/project" --update-lock >"$WORK/update-replaced.out" 2>"$WORK/update-replaced.err"; then
  echo 'same-version release replacement unexpectedly updated the lock' >&2
  exit 1
fi
grep -E 'package_content_replaced|checksum_mismatch|package_ensure_failed' "$WORK/update-replaced.err" >/dev/null
cmp "$WORK/lock.before" "$WORK/project/jyt.lock.json"

printf '%s\n' 'package graph audit regression ok graph=true highest_compatible=true compound_constraints=true registry_index=true audit=true locked_offline=true same_version_rejected=true packages=2 edges=1'
