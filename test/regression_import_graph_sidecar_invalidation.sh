#!/usr/bin/env sh
set -eu
ROOT="$(CDPATH= cd -- "$(dirname -- "$0")/.." && pwd)"
cd "$ROOT"
HEY="$ROOT/bin/heyon"
tmp=$(mktemp -d)
trap 'rm -rf "$tmp"' EXIT HUP INT TERM
mkdir -p "$tmp/project/src"
cat > "$tmp/project/src/message.hey" <<'HEY'
module Message
  fn value()
    return 'first-import-version'
  end
end
HEY
cat > "$tmp/project/app.hey" <<'HEY'
import './src/message.hey'
program
  says Message.value()
end
HEY
"$HEY" build --receipt "$tmp/project/app.hey" -o "$tmp/first" > "$tmp/first.log"
test "$("$tmp/first")" = 'first-import-version'
cat > "$tmp/project/src/message.hey" <<'HEY'
module Message
  fn value()
    return 'second-import-version'
  end
end
HEY
"$HEY" build --receipt "$tmp/project/app.hey" -o "$tmp/second" > "$tmp/second.log"
test "$("$tmp/second")" = 'second-import-version'
first_key=$(sed -n 's/.*"llvm_sha256":"\([0-9a-f]*\)".*/\1/p' "$tmp/first.build-cache.json")
second_key=$(sed -n 's/.*"llvm_sha256":"\([0-9a-f]*\)".*/\1/p' "$tmp/second.build-cache.json")
test -n "$first_key"
test -n "$second_key"
test "$first_key" != "$second_key"
printf '%s\n' 'import graph sidecar invalidation regression ok root_unchanged=true import_changed=true sidecar_changed=true output_changed=true'
