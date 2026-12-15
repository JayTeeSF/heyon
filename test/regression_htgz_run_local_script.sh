#!/usr/bin/env bash
set -euo pipefail
ROOT="$(CDPATH= cd -- "$(dirname -- "$0")/.." && pwd)"
OUT="$ROOT/build/regression-htgz-run-local-script"
rm -rf "$OUT"
mkdir -p "$OUT"
cat > "$OUT/local-tool.hey" <<'TOOL'
#!/usr/bin/env sh
printf '%s\n' local-tool-ran
TOOL
chmod +x "$OUT/local-tool.hey"
(
  cd "$OUT"
  . "$ROOT/libexec/htgz-env.sh"
  [ "$(htgz_run local-tool.hey)" = 'local-tool-ran' ]
)
printf '%s\n' 'PASS: htgz_run normalizes an executable file in the current directory'
