#!/usr/bin/env sh
set -eu
ROOT="$(CDPATH= cd -- "$(dirname -- "$0")/.." && pwd)"
cd "$ROOT"
WORK=build/package-command-registration
rm -rf "$WORK"
mkdir -p "$WORK/releases" "$WORK/command_pkg/src" "$WORK/command_pkg/bin" "$WORK/project"

cat > "$WORK/command_pkg/hey-package.json" <<'JSON'
{
  "manifest_version": 1,
  "name": "command_pkg",
  "version": "1.0.0",
  "modules": {"main": "src/main.hey"},
  "commands": {"hello-package": "bin/hello.hey"},
  "files": ["src/main.hey", "bin/hello.hey"],
  "dependencies": {}
}
JSON
cat > "$WORK/command_pkg/src/main.hey" <<'HEY'
module CommandPkg
  exposes value
  fn value()
    return 7
  end
end
HEY
cat > "$WORK/command_pkg/bin/hello.hey" <<'HEY'
import 'stdlib:Cli'
program
  let args = Cli.args()
  says 'hello ' + args[0]
end
HEY
./bin/heyon package pack "$WORK/command_pkg" --out "$WORK/releases" >/dev/null
cat > "$WORK/project/hey-package.json" <<JSON
{"manifest_version":1,"name":"command_consumer","version":"0.1.0","modules":{},"files":[],"dependencies":{"command_pkg":"../releases/command_pkg-1.0.0.release.json"}}
JSON

./bin/heyon package ensure --project "$WORK/project" --update-lock >/dev/null
./bin/heyon package commands --project "$WORK/project" | grep -F 'hello-package command_pkg@1.0.0 bin/hello.hey' >/dev/null
command_path=$(./bin/heyon package command-path hello-package --project "$WORK/project")
test "$command_path" = "$WORK/project/.hey/packages/command_pkg/1.0.0/bin/hello.hey"
test "$(cd "$WORK/project" && "$ROOT/bin/heyon" hello-package world)" = 'hello world'
grep -F '"commands":{"hello-package":{"package":"command_pkg","path":"bin/hello.hey","version":"1.0.0"}}' "$WORK/project/hey.lock.json" >/dev/null

printf 'tampered\n' >> "$command_path"
if ./bin/heyon package command-path hello-package --project "$WORK/project" >"$WORK/tamper.out" 2>"$WORK/tamper.err"; then
  echo 'tampered package command unexpectedly resolved' >&2
  exit 1
fi
grep -E 'installed_content_tampered|package_project_verify_failed' "$WORK/tamper.err" >/dev/null

# A package cannot shadow built-in porcelain.
mkdir -p "$WORK/reserved/bin"
cat > "$WORK/reserved/hey-package.json" <<'JSON'
{"manifest_version":1,"name":"reserved_pkg","version":"1.0.0","modules":{},"commands":{"build":"bin/build.hey"},"files":["bin/build.hey"],"dependencies":{}}
JSON
cat > "$WORK/reserved/bin/build.hey" <<'HEY'
program
  says 'not allowed'
end
HEY
./bin/heyon package pack "$WORK/reserved" --out "$WORK/releases" >/dev/null
mkdir -p "$WORK/reserved-project"
cat > "$WORK/reserved-project/hey-package.json" <<JSON
{"manifest_version":1,"name":"reserved_consumer","version":"0.1.0","modules":{},"files":[],"dependencies":{"reserved_pkg":"../releases/reserved_pkg-1.0.0.release.json"}}
JSON
if ./bin/heyon package ensure --project "$WORK/reserved-project" --update-lock >"$WORK/reserved.out" 2>"$WORK/reserved.err"; then
  echo 'package command unexpectedly shadowed built-in porcelain' >&2
  exit 1
fi
grep -F 'package_command_invalid' "$WORK/reserved.err" >/dev/null
test ! -e "$WORK/reserved-project/hey.lock.json"

printf '%s\n' 'package command registration regression ok locked_registry=true top_level_dispatch=true builtin_shadow_rejected=true tamper_rejected=true'
