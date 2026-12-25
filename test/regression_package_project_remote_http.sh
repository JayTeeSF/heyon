#!/usr/bin/env sh
set -eu
ROOT="$(CDPATH= cd -- "$(dirname -- "$0")/.." && pwd)"
cd "$ROOT"
WORK=build/package-project-remote-http
PORT=$((26000 + ($$ % 16000)))
SERVER="$WORK/package-registry-server"
rm -rf "$WORK"
mkdir -p "$WORK/http/releases" "$WORK/leaf/src" "$WORK/root/src" "$WORK/project"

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

cat > "$WORK/leaf/hey-package.json" <<'JSON'
{"manifest_version":1,"name":"remote_leaf","version":"1.2.0","modules":{"main":"src/main.hey"},"files":["src/main.hey"],"dependencies":{}}
JSON
cat > "$WORK/leaf/src/main.hey" <<'HEY'
module RemoteLeaf
  exposes value
  fn value()
    return 12
  end
end
HEY
cat > "$WORK/root/hey-package.json" <<'JSON'
{"manifest_version":1,"name":"remote_root","version":"2.0.0","modules":{"main":"src/main.hey"},"files":["src/main.hey"],"dependencies":{"remote_leaf":"^1.0.0"}}
JSON
cat > "$WORK/root/src/main.hey" <<'HEY'
import 'pkg:remote_leaf@1.2.0/main'
module RemoteRoot
  exposes value
  fn value()
    return RemoteLeaf.value() + 20
  end
end
HEY

./bin/heyon package pack "$WORK/leaf" --out "$WORK/http/releases" >/dev/null
./bin/heyon package pack "$WORK/root" --out "$WORK/http/releases" >/dev/null

registry_entry() {
  release="$1"
  release_sha=$(sha256_file "$release")
  archive=$(release_field "$release" archive)
  archive_sha=$(release_field "$release" archive_sha256)
  manifest_sha=$(release_field "$release" manifest_sha256)
  content_sha=$(release_field "$release" content_sha256)
  printf '{"release":"releases/%s","release_sha256":"%s","archive":"releases/%s","archive_sha256":"%s","manifest_sha256":"%s","content_sha256":"%s"}' \
    "$(basename "$release")" "$release_sha" "$archive" "$archive_sha" "$manifest_sha" "$content_sha"
}
leaf=$(registry_entry "$WORK/http/releases/remote_leaf-1.2.0.release.json")
root=$(registry_entry "$WORK/http/releases/remote_root-2.0.0.release.json")
cat > "$WORK/http/index.json" <<JSON
{"registry_version":1,"packages":{"remote_leaf":{"1.2.0":$leaf},"remote_root":{"2.0.0":$root}}}
JSON

cat > "$WORK/project/hey-package.json" <<JSON
{"manifest_version":1,"name":"remote_consumer","version":"0.1.0","modules":{"main":"app.hey"},"files":["app.hey"],"registry":"http://127.0.0.1:$PORT/index.json","dependencies":{"remote_root":"^2.0.0"}}
JSON
cat > "$WORK/project/app.hey" <<'HEY'
import 'pkg:remote_root@2.0.0/main'
program
  says RemoteRoot.value()
end
HEY

# The registry server fixture is built by the product (formerly heyc stage0-build; stage 0 deleted).
./bin/heyon build test/fixtures/http/package_registry_server.hey -o "$SERVER" >/dev/null
READY="$WORK/server.ready"
"$SERVER" "$PORT" "$WORK/http" "$READY" >"$WORK/server.log" 2>&1 &
SERVER_PID=$!
cleanup() {
  kill "$SERVER_PID" 2>/dev/null || true
  wait "$SERVER_PID" 2>/dev/null || true
}
trap cleanup EXIT HUP INT TERM
attempt=0
while [ ! -s "$READY" ]; do
  if ! kill -0 "$SERVER_PID" 2>/dev/null; then
    echo 'package registry server exited before readiness' >&2
    cat "$WORK/server.log" >&2
    exit 1
  fi
  attempt=$((attempt + 1))
  if [ "$attempt" -ge 200 ]; then
    echo 'package registry server readiness timed out' >&2
    cat "$WORK/server.log" >&2
    exit 1
  fi
  sleep 0.05
done

./bin/heyon package ensure --project "$WORK/project" --update-lock | grep -F 'ensured remote_root@2.0.0' >/dev/null
./bin/heyon package audit --project "$WORK/project" | grep -F 'audited project packages=2' >/dev/null
./bin/heyon package verify --project "$WORK/project" >/dev/null
test "$(HEY_PACKAGE_PATH="$WORK/project/.hey/packages" HEY_LOCKFILE="$WORK/project/hey.lock.json" ./bin/heyon "$WORK/project/app.hey")" = 32
cp "$WORK/project/hey.lock.json" "$WORK/lock.before"
rm -rf "$WORK/project/.hey/packages"
./bin/heyon package ensure --project "$WORK/project" --locked | grep -F 'restored locked project packages=2' >/dev/null
cmp "$WORK/lock.before" "$WORK/project/hey.lock.json"
./bin/heyon package verify --project "$WORK/project" >/dev/null

grep -F 'http://127.0.0.1:' "$WORK/project/hey.lock.json" >/dev/null
printf '%s\n' 'package project remote HTTP regression ok registry_download=true release_download=true archive_download=true graph=true audit=true locked_restore=true lock_immutable=true bytes_verified=true readiness_handshake=true'
