#!/usr/bin/env sh
set -eu
ROOT="$(CDPATH= cd -- "$(dirname -- "$0")/.." && pwd)"
cd "$ROOT"
WORK=build/package-project-backtracking
rm -rf "$WORK"
mkdir -p "$WORK/releases" "$WORK/registry" "$WORK/project"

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
make_package() {
  name=$1 version=$2 dependencies=$3 body=$4
  root="$WORK/${name}-${version}"
  mkdir -p "$root/src"
  cat > "$root/jyt-package.json" <<JSON
{"manifest_version":1,"name":"$name","version":"$version","modules":{"main":"src/main.jyt"},"files":["src/main.jyt"],"dependencies":$dependencies}
JSON
  printf '%s\n' "$body" > "$root/src/main.jyt"
  ./bin/jayotee package pack "$root" --out "$WORK/releases" >/dev/null
}
entry() {
  release=$1
  printf '{"release":"../releases/%s","release_sha256":"%s","archive":"../releases/%s","archive_sha256":"%s","manifest_sha256":"%s","content_sha256":"%s"}' \
    "$(basename "$release")" "$(sha256_file "$release")" "$(release_field "$release" archive)" \
    "$(release_field "$release" archive_sha256)" "$(release_field "$release" manifest_sha256)" "$(release_field "$release" content_sha256)"
}

make_package common_pkg 1.0.0 '{}' "module CommonPkg
  exposes value
  fn value()
    return 10
  end
end"
make_package common_pkg 2.0.0 '{}' "module CommonPkg
  exposes value
  fn value()
    return 20
  end
end"
make_package chooser_pkg 1.0.0 '{"common_pkg":"<2.0.0"}' "import 'pkg:common_pkg@1.0.0/main'
module ChooserPkg
  exposes value
  fn value()
    return CommonPkg.value() + 1
  end
end"
make_package chooser_pkg 2.0.0 '{"common_pkg":">=2.0.0"}' "import 'pkg:common_pkg@2.0.0/main'
module ChooserPkg
  exposes value
  fn value()
    return CommonPkg.value() + 2
  end
end"
make_package guard_pkg 1.0.0 '{"common_pkg":"<2.0.0"}' "import 'pkg:common_pkg@1.0.0/main'
module GuardPkg
  exposes value
  fn value()
    return 1
  end
end"

common1=$(entry "$WORK/releases/common_pkg-1.0.0.release.json")
common2=$(entry "$WORK/releases/common_pkg-2.0.0.release.json")
chooser1=$(entry "$WORK/releases/chooser_pkg-1.0.0.release.json")
chooser2=$(entry "$WORK/releases/chooser_pkg-2.0.0.release.json")
guard1=$(entry "$WORK/releases/guard_pkg-1.0.0.release.json")
cat > "$WORK/registry/index.json" <<JSON
{"registry_version":1,"packages":{"common_pkg":{"1.0.0":$common1,"2.0.0":$common2},"chooser_pkg":{"1.0.0":$chooser1,"2.0.0":$chooser2},"guard_pkg":{"1.0.0":$guard1}}}
JSON
cat > "$WORK/project/jyt-package.json" <<'JSON'
{"manifest_version":1,"name":"backtracking_consumer","version":"0.1.0","modules":{"main":"app.jyt"},"files":["app.jyt"],"registry":"../registry/index.json","dependencies":{"chooser_pkg":">=1.0.0 <3.0.0","guard_pkg":"=1.0.0"}}
JSON
cat > "$WORK/project/app.jyt" <<'HEY'
import 'pkg:chooser_pkg@1.0.0/main'
import 'pkg:guard_pkg@1.0.0/main'
program
  says ChooserPkg.value() + GuardPkg.value()
end
HEY

output=$(./bin/jayotee package ensure --project "$WORK/project" --update-lock)
printf '%s\n' "$output" | grep -F 'ensured chooser_pkg@1.0.0' >/dev/null
! printf '%s\n' "$output" | grep -F 'ensured chooser_pkg@2.0.0' >/dev/null
grep -F '"chooser_pkg":{"archive"' "$WORK/project/jyt.lock.json" >/dev/null
grep -F '"version":"1.0.0"' "$WORK/project/jyt.lock.json" >/dev/null
! grep -F '"version":"2.0.0"' "$WORK/project/jyt.lock.json" >/dev/null
test ! -e "$WORK/project/.jyt/packages/common_pkg/2.0.0"
test "$(JYT_PACKAGE_PATH="$WORK/project/.jyt/packages" JYT_LOCKFILE="$WORK/project/jyt.lock.json" ./bin/jayotee "$WORK/project/app.jyt")" = 12
./bin/jayotee package verify --project "$WORK/project" >/dev/null

printf '%s\n' 'package graph backtracking regression ok highest_first=true parent_fallback=true abandoned_tree_removed=true graph_verified=true packages=3 edges=2'
