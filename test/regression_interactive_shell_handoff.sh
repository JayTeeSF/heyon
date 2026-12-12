#!/usr/bin/env sh
set -eu
cd "$(CDPATH= cd -- "$(dirname -- "$0")/.." && pwd)"

source=tools/jyt_zip_source.jyt
workflow=docs/humans/language-developer-workflow.md

grep -F "if sh -eu <<'JYT_SOURCE_APPLY'" "$source" >/dev/null
if grep -F "says 'set -eu'" "$source" >/dev/null; then
  echo 'source ZIP helper still emits unscoped set -eu' >&2
  exit 1
fi
if grep -x 'set -eu' "$workflow" >/dev/null; then
  echo 'workflow documentation still enables errexit in the interactive shell' >&2
  exit 1
fi

before=$-
if sh -eu <<'HEY_SHELL_SCOPE'
value=ok
test "$value" = ok
HEY_SHELL_SCOPE
then
  :
else
  echo 'scoped strict shell unexpectedly failed' >&2
  exit 1
fi
after=$-
[ "$before" = "$after" ] || {
  echo "interactive shell options changed before=$before after=$after" >&2
  exit 1
}

printf 'interactive shell handoff regression ok strict_mode=scoped parent_options=preserved\n'
