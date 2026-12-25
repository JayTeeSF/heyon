#!/usr/bin/env bash
# The Docker build context admits exactly the top-level paths git tracks (see .dockerignore): untracked
# folders such as .worktrees/ or .claude/ can never enter it, and a new tracked folder cannot be forgotten.
set -eu
ROOT="$(CDPATH= cd -- "$(dirname -- "$0")/.." && pwd)"
cd "$ROOT"
want=$(git ls-tree --name-only HEAD | grep -v '^\.dockerignore$' | sort)
have=$(sed -n 's/^!\([^*/][^*]*\)$/\1/p' .dockerignore | sort)
[ "$(sed -n '/^[^#]/{p;q;}' .dockerignore)" = '*' ] || { echo 'RED: .dockerignore must start by excluding everything (*)'; exit 1; }
if [ "$want" != "$have" ]; then
  echo 'RED: .dockerignore admits a different set of paths than git tracks:'
  diff <(printf '%s\n' "$want") <(printf '%s\n' "$have") || true
  exit 1
fi
for bad in .worktrees .claude build scratchpad; do
  printf '%s\n' "$have" | grep -qx "$bad" && { echo "RED: $bad is admitted"; exit 1; }
done
echo 'gate_dockerignore_allowlist: PASS'
