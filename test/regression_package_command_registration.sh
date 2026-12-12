#!/usr/bin/env sh
set -eu
ROOT="$(CDPATH= cd -- "$(dirname -- "$0")/.." && pwd)"
cd "$ROOT"
WORK=build/package-command-registration
rm -rf "$WORK"
mkdir -p "$WORK/releases" "$WORK/command_pkg/src" "$WORK/command_pkg/bin" "$WORK/project"

cat > "$WORK/command_pkg/jyt-package.json" <<'JSON'
{
  "manifest_version": 1,
  "name": "command_pkg",
  "version": "1.0.0",
  "modules": {"main": "src/main.jyt"},
  "commands": {"hello-package": "bin/hello.jyt"},
  "files": ["src/main.jyt", "bin/hello.jyt"],
  "dependencies": {}
}
JSON
cat > "$WORK/command_pkg/src/main.jyt" <<'HEY'
module CommandPkg
  exposes value
  fn value()
    return 7
  end
end
HEY
cat > "$WORK/command_pkg/bin/hello.jyt" <<'HEY'
import 'stdlib:Cli'
program
  let args = Cli.args()
  says 'hello ' + args[0]
end
HEY
./bin/jayotee package pack "$WORK/command_pkg" --out "$WORK/releases" >/dev/null
cat > "$WORK/project/jyt-package.json" <<JSON
{"manifest_version":1,"name":"command_consumer","version":"0.1.0","modules":{},"files":[],"dependencies":{"command_pkg":"../releases/command_pkg-1.0.0.release.json"}}
JSON

./bin/jayotee package ensure --project "$WORK/project" --update-lock >/dev/null
./bin/jayotee package commands --project "$WORK/project" | grep -F 'hello-package command_pkg@1.0.0 bin/hello.jyt' >/dev/null
command_path=$(./bin/jayotee package command-path hello-package --project "$WORK/project")
test "$command_path" = "$WORK/project/.jyt/packages/command_pkg/1.0.0/bin/hello.jyt"
test "$(cd "$WORK/project" && "$ROOT/bin/jayotee" hello-package world)" = 'hello world'
grep -F '"commands":{"hello-package":{"package":"command_pkg","path":"bin/hello.jyt","version":"1.0.0"}}' "$WORK/project/jyt.lock.json" >/dev/null

printf 'tampered\n' >> "$command_path"
if ./bin/jayotee package command-path hello-package --project "$WORK/project" >"$WORK/tamper.out" 2>"$WORK/tamper.err"; then
  echo 'tampered package command unexpectedly resolved' >&2
  exit 1
fi
grep -E 'installed_content_tampered|package_project_verify_failed' "$WORK/tamper.err" >/dev/null

# A package cannot shadow built-in porcelain.
mkdir -p "$WORK/reserved/bin"
cat > "$WORK/reserved/jyt-package.json" <<'JSON'
{"manifest_version":1,"name":"reserved_pkg","version":"1.0.0","modules":{},"commands":{"build":"bin/build.jyt"},"files":["bin/build.jyt"],"dependencies":{}}
JSON
cat > "$WORK/reserved/bin/build.jyt" <<'HEY'
program
  says 'not allowed'
end
HEY
./bin/jayotee package pack "$WORK/reserved" --out "$WORK/releases" >/dev/null
mkdir -p "$WORK/reserved-project"
cat > "$WORK/reserved-project/jyt-package.json" <<JSON
{"manifest_version":1,"name":"reserved_consumer","version":"0.1.0","modules":{},"files":[],"dependencies":{"reserved_pkg":"../releases/reserved_pkg-1.0.0.release.json"}}
JSON
if ./bin/jayotee package ensure --project "$WORK/reserved-project" --update-lock >"$WORK/reserved.out" 2>"$WORK/reserved.err"; then
  echo 'package command unexpectedly shadowed built-in porcelain' >&2
  exit 1
fi
grep -F 'package_command_invalid' "$WORK/reserved.err" >/dev/null
test ! -e "$WORK/reserved-project/jyt.lock.json"

printf '%s\n' 'package command registration regression ok locked_registry=true top_level_dispatch=true builtin_shadow_rejected=true tamper_rejected=true'
