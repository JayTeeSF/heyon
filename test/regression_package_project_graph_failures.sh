#!/usr/bin/env sh
set -eu
ROOT="$(CDPATH= cd -- "$(dirname -- "$0")/.." && pwd)"
cd "$ROOT"
WORK=build/package-project-graph-failures
rm -rf "$WORK"
mkdir -p "$WORK/releases" "$WORK/registry"

sha256_file() {
  if command -v sha256sum >/dev/null 2>&1; then sha256sum "$1" | awk '{print $1}'; else shasum -a 256 "$1" | awk '{print $1}'; fi
}
release_field() { sed -n 's/.*"'"$2"'":"\([^"]*\)".*/\1/p' "$1"; }
make_package() {
  name=$1 version=$2 dependencies=$3 value=$4
  root="$WORK/$name-$version"
  mkdir -p "$root/src"
  cat > "$root/jyt-package.json" <<JSON
{"manifest_version":1,"name":"$name","version":"$version","modules":{"main":"src/main.jyt"},"files":["src/main.jyt"],"dependencies":$dependencies}
JSON
  cat > "$root/src/main.jyt" <<HEY
module Fixture
  exposes value
  fn value()
    return $value
  end
end
HEY
  ./bin/jayotee package pack "$root" --out "$WORK/releases" >/dev/null
}
entry() {
  release=$1
  printf '{"release":"../releases/%s","release_sha256":"%s","archive":"../releases/%s","archive_sha256":"%s","manifest_sha256":"%s","content_sha256":"%s"}' \
    "$(basename "$release")" "$(sha256_file "$release")" "$(release_field "$release" archive)" \
    "$(release_field "$release" archive_sha256)" "$(release_field "$release" manifest_sha256)" "$(release_field "$release" content_sha256)"
}

make_package shared 1.5.0 '{}' 15
make_package shared 2.1.0 '{}' 21
make_package root_left 1.0.0 '{"shared":">=1.0.0 <2.0.0"}' 1
make_package root_right 1.0.0 '{"shared":">=2.0.0 <3.0.0"}' 2
make_package cycle_a 1.0.0 '{"cycle_b":"=1.0.0"}' 1
make_package cycle_b 1.0.0 '{"cycle_a":"=1.0.0"}' 2

shared15=$(entry "$WORK/releases/shared-1.5.0.release.json")
shared21=$(entry "$WORK/releases/shared-2.1.0.release.json")
left=$(entry "$WORK/releases/root_left-1.0.0.release.json")
right=$(entry "$WORK/releases/root_right-1.0.0.release.json")
cycle_a=$(entry "$WORK/releases/cycle_a-1.0.0.release.json")
cycle_b=$(entry "$WORK/releases/cycle_b-1.0.0.release.json")
cat > "$WORK/registry/index.json" <<JSON
{"registry_version":1,"packages":{"shared":{"1.5.0":$shared15,"2.1.0":$shared21},"root_left":{"1.0.0":$left},"root_right":{"1.0.0":$right},"cycle_a":{"1.0.0":$cycle_a},"cycle_b":{"1.0.0":$cycle_b}}}
JSON

mkdir -p "$WORK/conflict" "$WORK/cycle"
cat > "$WORK/conflict/jyt-package.json" <<'JSON'
{"manifest_version":1,"name":"conflict_consumer","version":"0.1.0","modules":{},"files":[],"registry":"../registry/index.json","dependencies":{"root_left":"=1.0.0","root_right":"=1.0.0"}}
JSON
if ./bin/jayotee package ensure --project "$WORK/conflict" --update-lock >"$WORK/conflict.out" 2>"$WORK/conflict.err"; then
  echo 'incompatible transitive constraints unexpectedly resolved' >&2
  exit 1
fi
grep -F 'package_version_conflict' "$WORK/conflict.err" >/dev/null
test ! -e "$WORK/conflict/jyt.lock.json"
test ! -e "$WORK/conflict/.jyt/packages"

cat > "$WORK/cycle/jyt-package.json" <<'JSON'
{"manifest_version":1,"name":"cycle_consumer","version":"0.1.0","modules":{},"files":[],"registry":"../registry/index.json","dependencies":{"cycle_a":"=1.0.0"}}
JSON
if ./bin/jayotee package ensure --project "$WORK/cycle" --update-lock >"$WORK/cycle.out" 2>"$WORK/cycle.err"; then
  echo 'dependency cycle unexpectedly resolved' >&2
  exit 1
fi
grep -F 'package_dependency_cycle' "$WORK/cycle.err" >/dev/null
test ! -e "$WORK/cycle/jyt.lock.json"
test ! -e "$WORK/cycle/.jyt/packages"

printf '%s\n' 'package graph failure regression ok conflict_rejected=true cycle_rejected=true partial_publish=false'
