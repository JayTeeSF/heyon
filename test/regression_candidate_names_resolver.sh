#!/usr/bin/env sh
# The resolver consumes admitted trees and emits declared compact fact families.
set -eu
REPO_ROOT="$(CDPATH= cd -- "$(dirname -- "$0")/.." && pwd)"
cd "$REPO_ROOT"
. ./libexec/htgz-env.sh
# FRONTEND is a `hey` launcher: sources are checked with `FRONTEND check FILE` (the product compiler's `hey check`);
if [ "$#" = 2 ] && [ "$1" = '--frontend' ]; then
  FRONTEND="$2"
elif [ "$#" = 0 ]; then
  FRONTEND="$REPO_ROOT/bin/jayotee"
else
  printf '%s\n' 'usage: regression_candidate_names_resolver.sh [--frontend PATH]' >&2
  exit 2
fi

# A missing product tool is a failure (never a skip, never an implicit build).
for tool in build/jyt-selfc; do
  [ -x "$REPO_ROOT/$tool" ] || { printf '%s\n' "$tool is missing; run make $tool" >&2; exit 1; }
done

WORK_DIR="$(mktemp -d "${TMPDIR:-/tmp}/candidate-names-resolver.XXXXXX")"
trap 'rm -rf "$WORK_DIR"' EXIT INT HUP TERM

# 1. Default-outer authority lives in the canonical module exposure projection. The
# resolver may not carry a second spelling table that can drift from it.
if grep -R -F 'candidate_names_outer_exposure' compiler/generated/final_syntax stdlib/JytNames.jyt >/dev/null 2>&1; then
  printf '%s\n' 'candidate resolver retained a duplicate default-outer exposure authority' >&2
  exit 1
fi

# 2. Sources parse.
"$FRONTEND" check compiler/generated/final_syntax/JytFinalSyntaxNames.jyt
"$FRONTEND" check stdlib/JytNames.jyt

# 3. Isolation: the resolver consumes already-built nodes only, and may not reach back to the active parser.
for needle in \
  "import 'stdlib:HeyParser'" \
  'read_source_text_into_tokens' \
  'read_source_file_into_tokens' \
  'make_synthetic_source_text_file' \
  'final_syntax_node:'
do
  if grep -F "$needle" stdlib/JytNames.jyt >/dev/null; then
    printf '%s\n' "candidate resolver crossed its isolation boundary: $needle" >&2
    exit 1
  fi
done

# 4. Representation: fail closed if a node worklist re-enters immutable accumulator state.
if grep -E 'queue:|\[\.\.\..*\.queue' stdlib/JytNames.jyt >/dev/null; then
  printf '%s\n' 'candidate resolver reintroduced a node worklist in accumulator state' >&2
  exit 1
fi
# 5. Public fact transport has no mixed-stride decoder.
if grep -E 'fact_stride|fact_index \* 10|cursor \+ 12' \
  stdlib/JytNames.jyt compiler/generated/final_syntax/JytFinalSyntaxNames.jyt >/dev/null
then
  printf '%s\n' 'resolver retained a mixed-stride public fact path' >&2
  exit 1
fi

# 6. Executable contracts.
for spec in specs/compiler/1270_candidate_names_resolver_contract.jyt \
            specs/compiler/1271_candidate_names_diagnostics_contract.jyt \
            specs/compiler/1263_agent60_final_names_contract.jyt; do
  ./bin/jayotee test "$spec"
done

printf '%s\n' 'PASS: resolver is generated, isolated, deterministic, and uses declared fact families'
