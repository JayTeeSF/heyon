#!/usr/bin/env sh
# SPDX-License-Identifier: MPL-2.0
# Permanent zero-legacy-brand repository ratchet gate.
# Enforces 4 hard invariants across the entire jayotee repository (pure POSIX sh + git):
#   1. Zero tracked *.hey / *.ehy / *.heyx / *.heymod files.
#   2. Zero tracked filenames containing `hey` (case-insensitive).
#   3. Zero `module Hey*` declarations across compiler/ stdlib/ tools/ specs/ examples/ test/ challenges/ ecosystem/.
#   4. Zero tracked legacy manifest filenames (hey-package*, hey.lock*, hey.native*, hey-version-files).
set -eu

ROOT="$(CDPATH= cd -- "$(dirname -- "$0")/.." && pwd)"
cd "$ROOT"

FAIL=0

# Check 1: Legacy file extensions
c1_hits="$(git ls-files '*.hey' '*.ehy' '*.heyx' '*.heymod')"
if [ -n "$c1_hits" ]; then
  c1_count="$(printf '%s\n' "$c1_hits" | wc -l | tr -d ' ')"
  printf 'gate_zero_legacy_brand: FAIL [1/4] tracked legacy extension files: %s\n' "$c1_count" >&2
  printf '%s\n' "$c1_hits" | head -n 20 >&2
  FAIL=1
else
  c1_count=0
fi

# Check 2: Tracked filenames containing `hey` (case-insensitive)
c2_hits="$(git ls-files | grep -i 'hey' || true)"
if [ -n "$c2_hits" ]; then
  c2_count="$(printf '%s\n' "$c2_hits" | wc -l | tr -d ' ')"
  printf 'gate_zero_legacy_brand: FAIL [2/4] tracked filenames containing hey: %s\n' "$c2_count" >&2
  printf '%s\n' "$c2_hits" | head -n 20 >&2
  FAIL=1
else
  c2_count=0
fi

# Check 3: Legacy `module Hey*` declarations
if command -v rg >/dev/null 2>&1; then
  c3_hits="$(rg -n '^\s*module\s+Hey' compiler/ stdlib/ tools/ specs/ examples/ test/ challenges/ ecosystem/ || true)"
else
  c3_hits="$(git grep -nE '^[[:space:]]*module[[:space:]]+Hey' -- compiler/ stdlib/ tools/ specs/ examples/ test/ challenges/ ecosystem/ || true)"
fi
if [ -n "$c3_hits" ]; then
  c3_count="$(printf '%s\n' "$c3_hits" | wc -l | tr -d ' ')"
  printf 'gate_zero_legacy_brand: FAIL [3/4] legacy module Hey* declarations: %s\n' "$c3_count" >&2
  printf '%s\n' "$c3_hits" | head -n 20 >&2
  FAIL=1
else
  c3_count=0
fi

# Check 4: Tracked legacy manifest filenames
c4_hits="$(git ls-files | grep -iE '(^|/)(hey-package|hey\.lock|hey\.native|hey-version-files)' || true)"
if [ -n "$c4_hits" ]; then
  c4_count="$(printf '%s\n' "$c4_hits" | wc -l | tr -d ' ')"
  printf 'gate_zero_legacy_brand: FAIL [4/4] tracked legacy manifest files: %s\n' "$c4_count" >&2
  printf '%s\n' "$c4_hits" | head -n 20 >&2
  FAIL=1
else
  c4_count=0
fi

if [ "$FAIL" -ne 0 ]; then
  printf 'gate_zero_legacy_brand: RED (%s/%s/%s/%s)\n' "$c1_count" "$c2_count" "$c3_count" "$c4_count" >&2
  exit 1
fi

printf 'gate_zero_legacy_brand: PASS (0/0/0/0)\n'
exit 0
