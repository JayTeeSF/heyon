#!/usr/bin/env sh
set -eu
ROOT="$(CDPATH= cd -- "$(dirname -- "$0")/.." && pwd)"
cd "$ROOT"
mkdir -p build/regression-cli-argv
# Built with the product compiler (`hey build`; it was heyc stage0-build). A missing product compiler fails.
[ -x "$ROOT/build/hey-selfc" ] || { echo 'cli runtime argv: build/hey-selfc is missing; run make build/hey-selfc' >&2; exit 1; }
cat > build/regression-cli-argv/app.hey <<'HEY'
import '../../stdlib/Cli.hey'

program
  let parsed = Cli.current()
  says parsed['command']
  says Cli.parsed_flag(parsed, 'name', '')
  says Cli.parsed_int(parsed, 'limit', 0)
  says to_json(Cli.parsed_positionals(parsed))
end
HEY
./bin/heyon build build/regression-cli-argv/app.hey -o build/regression-cli-argv/app >/dev/null
build/regression-cli-argv/app serve --name=Ada --limit -3 file.txt > build/regression-cli-argv/out.txt
grep -x 'serve' build/regression-cli-argv/out.txt >/dev/null
grep -x 'Ada' build/regression-cli-argv/out.txt >/dev/null
grep -x -- '-3' build/regression-cli-argv/out.txt >/dev/null
grep -F -x '["serve","file.txt"]' build/regression-cli-argv/out.txt >/dev/null
