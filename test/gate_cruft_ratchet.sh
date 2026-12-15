#!/usr/bin/env bash
# =====================================================================================================
# THE CRUFT RATCHET
# =====================================================================================================
# Removing compiler cruft one item at a time is whack-a-mole: there is always another syntactic
# workaround, and anything left reachable gets reused. This gate makes removal MONOTONIC and the
# worklist FINITE.
#
# It counts, per class, the ESCAPE HATCHES that let a compile SUCCEED ON A DEGRADED PATH -- not
# occurrences of the word "fallback", not comments, not error-message text. Each count is compared
# against a committed budget in test/cruft_budget.tsv, and the gate FAILS on all three of:
#
#   1. count > budget        a new escape hatch was added
#   2. count < budget        a hatch was removed but the budget was not lowered in the SAME commit
#   3. total(HEAD) < total(worktree)
#                            a budget was RAISED; budgets may only ever be lowered
#
# (1)+(2) together mean count must EQUAL budget: no slack can accumulate, so the budget file is always
# an exact, reviewable inventory of what remains. (3) is what makes it a ratchet rather than a dial.
#
#   Class 1  env-switch          An environment variable, read by a LOWERING DRIVER, whose value can
#                                select a degraded/legacy lowering strategy. Unit: (file, VAR).
#                                Screen: Env.default('HEY_...') / getenv("HEY_...") / ${HEY_...:-} in
#                                $DRIVER_FILES and $ENTRY_FILES.
#
#   Class 2  optional-artifact   A required compiler artifact that may be absent or empty-string, where
#                                the code PROCEEDS instead of failing.
#
#   Class 3  legacy-consumer     A NAMED non-canonical consumer/emitter selection in code position,
#                                reachable from an ordinary build.
#
#   Class 4  unlowered-target    The toolchain's OWN binaries that CANNOT be built by the Hey LLVM
#                                emitter (the only MIR consumer; a refusal fails the build).
#
# USAGE
#   test/gate_cruft_ratchet.sh            report + enforce (exit 1 on any violation)
#   test/gate_cruft_ratchet.sh --report   report only, always exit 0
#   HEY_CRUFT_BUILD_DIR=<dir>             where the prebuilt toolchain lives (default: $ROOT/build).
# =====================================================================================================
set -uo pipefail

ROOT="$(CDPATH= cd -- "$(dirname -- "$0")/.." && pwd)"
cd "$ROOT"

BUDGET_FILE=test/cruft_budget.tsv
REPORT_ONLY=0
[ "${1:-}" = "--report" ] && REPORT_ONLY=1

WORK_TMP_BASE="${TMPDIR:-/tmp}"
if ! mkdir -p "$WORK_TMP_BASE" 2>/dev/null || ! WORK="$(mktemp -d "$WORK_TMP_BASE/cruft-ratchet.XXXXXX" 2>/dev/null)"; then
  mkdir -p "$ROOT/build/tmp"
  WORK="$(mktemp -d "$ROOT/build/tmp/cruft-ratchet.XXXXXX")"
fi
trap 'rm -rf "$WORK"' EXIT

# The files that DECIDE how a program is lowered. Only these can permit a degraded lowering.
DRIVER_FILES="tools/hey_selfc_pipeline.hey tools/hey_resolve_program.hey stdlib/HeyHir.hey stdlib/HeyMir.hey stdlib/HeyMirLowering.hey stdlib/HeyMirPhysical.hey stdlib/HeyMirOwnership.hey stdlib/HeyMirVerify.hey stdlib/HeyMirLlvm.hey stdlib/HeyMirC.hey"
# Entry points a USER build goes through (minimal C11 launcher + pure-Hey compiler driver).
if [ -f runtime/hey_cli_driver.c ]; then
  ENTRY_FILES="runtime/hey_cli_driver.c runtime/hey_run_fast.c runtime/driver_common.c tools/hey_driver.hey tools/hey_driver_cli.hey tools/hey_driver_pipeline.hey tools/hey_driver_runtime_cache.hey tools/hey_driver_targets.hey"
else
  ENTRY_FILES="bin/subcmds/heyon-compile bin/subcmds/heyon-phase bin/subcmds/heyon-selfc"
fi
# Class 2's screen runs over every production .hey source, because an optional-artifact hatch can be
# introduced in any module the drivers call into.
ARTIFACT_FILES="$(ls tools/*.hey stdlib/*.hey 2>/dev/null)"

# Strip Hey/shell/C comments, preserving `#{...}` string interpolation.
strip_comments() {
  case "$1" in
    *.c|*.h) sed 's://.*$::' "$1" ;;
    *) sed 's/#[^{].*$//' "$1" ;;
  esac
}

# =====================================================================================================
# EXCLUSIONS -- each row is (key, reason). A row here is a claim a reviewer can check.
# =====================================================================================================

# Class 1: env vars read by a lowering driver or CLI entry that do NOT permit a degraded lowering.
exclude_env() {
  case "$1" in
    # --- pure location/cache/toolchain binary configuration: they say WHERE, never WHETHER. ---
    HEY_ROOT|HEY_HOME|HEY_STDLIB_PATH|HEY_COMPILER_BUILD_DIR|HEY_PROJECT_ROOT|HEY_PACKAGE_PATH|HEY_LOCKFILE|\
    HEY_CACHE_HOME|HEY_PARSER_CACHE_DIR|HEY_RUNTIME_OBJECT_CACHE_DIR|HEY_SDK_COMPILER_BUILD_DIR|\
    HEY_RUN_CACHE_DIR|HEY_SOURCE_INDEX_CACHE_DIR|HEY_RUN_FULL|HEY_RUN_MODE|HEY_RUN_TRACE|\
    HEY_PIPELINE_BIN|HEY_SELFC_BOOTSTRAP_PIPELINE|HEY_SELFC_DRIVER|HEY_SELFC_RESOLVER) return 0 ;;
    # --- diagnostics/telemetry only: they change what is PRINTED, not what is EMITTED. ---
    HEY_SELFC_PROGRESS|HEY_SELFC_PROGRESS_LOG|HEY_SELFC_PROFILE_JSON|\
    HEY_SELFC_HEARTBEAT_SECONDS|HEY_PHASE_PROFILE) return 0 ;;
    # --- host/cross C/LLVM toolchain & SDK paths inside the ONE canonical LLVM->native link path. ---
    HEY_OPTIMIZATION|HEY_TARGET|HEY_LLVM_CC|HEY_RELEASE_RUNTIME|HEY_OPENSSL_PREFIX|\
    HEY_TARGET_CC|HEY_TARGET_DIRECT_LINKER|HEY_TARGET_LINKER|HEY_TARGET_LLC|\
    HEY_TARGET_OPENSSL_PREFIX|HEY_TARGET_RUNTIME_OBJECT|HEY_TARGET_RUNTIME_ARCHIVE|HEY_CODEGEN_STUBS_DIR|HEY_TARGET_SDK_DIR|HEY_TARGET_SYSROOT|\
    HEY_WINDOWS_LINK_LIBS|HEY_WINDOWS_SDK_DIR|HEY_ZIG|\
    HEY_THINLTO|HEY_EMIT_BC|HEY_DISABLE_LLD|HEY_DISABLE_FAST_LLC|\
    HEY_HOST_LLD|HEY_HOST_LLC|HEY_HOST_LLVM_AS) return 0 ;;
    # --- user-requested warning/export/entry flags forwarded from hey-selfc to hey-compile/hey-phase. ---
    HEY_WARNINGS_DENY|HEY_WARNINGS_ALLOW|HEY_BUILD_EXPORTS|HEY_HOST_CONTRACTS|HEY_ENTRY_SYMBOL) return 0 ;;
    # --- version REPORTING only; cannot change what is emitted (bin/lib/hey-version-lib). ---
    HEY_VERSION_MODE|HEY_VERSION_BOOTSTRAP_FALLBACK) return 0 ;;
  esac
  return 1
}

# Class 2: `<ident> == ''` sites that are not "proceed without a required artifact".
exclude_artifact() {
  case "$1" in
    # Fails CLOSED on empty -- the opposite of a hatch (tools/check_source_archive.hey -- `fail 'source archive version is empty'`).
    "tools/check_source_archive.hey	archive_version") return 0 ;;
    # Filesystem predicates (tc_accessible_file? / tc_readable? return false), PATH env splitting (tc_executable_path),
    # and SDK-vs-checkout layout inspection (tc_link_inputs returns exit 70 when runtime inputs are incomplete).
    "tools/hey_toolchain_core.hey	path") return 0 ;;
    # A string-derivation helper (namespace from a path); no artifact is read (hey_names_namespace_from_path_value).
    "stdlib/HeyNames.hey	import_path") return 0 ;;
    # Refuses on empty: compiler execution input without a path and digest (HeyCompilerExecution).
    "tools/hey_compiler_execution.hey	path") return 0 ;;
  esac
  return 1
}

# Class 3 tokens. Identifiers and subcommand names; none appears in this tree's diagnostic strings.
LEGACY_TOKENS="direct-mir stage0-build build-mir stage0"

# =====================================================================================================
# COUNTERS -- each writes "<key>" lines to $WORK/<class>.rows
# =====================================================================================================

count_env_switch() {
  for f in $DRIVER_FILES $ENTRY_FILES; do
    [ -f "$f" ] || continue
    strip_comments "$f" \
      | grep -oE "Env\.default\('HEY_[A-Z0-9_]+'|getenv\(\"HEY_[A-Z0-9_]+\"|\\\$\{HEY_[A-Z0-9_]+:-" \
      | grep -oE "HEY_[A-Z0-9_]+" \
      | sort -u \
      | while read -r v; do
          exclude_env "$v" "$f" && continue
          printf '%s\t%s\n' "$f" "$v"
        done
  done | sort -u
}

count_optional_artifact() {
  # 2a -- empty-string sentinel on an artifact-named identifier.
  for f in $ARTIFACT_FILES; do
    [ -f "$f" ] || continue
    strip_comments "$f" \
      | grep -oE "[A-Za-z_]*(path|artifact|inventory|archive|manifest|resolution|sidecar)[A-Za-z_]* == ''" \
      | sed "s/ == ''//" | sort -u \
      | while read -r ident; do
          key="$(printf '%s\t%s' "$f" "$ident")"
          exclude_artifact "$key" && continue
          printf '%s\n' "$key"
        done
  done
  # 2b -- arity-tolerant dispatch: the shorter arity omits an artifact argument.
  for f in $ARTIFACT_FILES; do
    [ -f "$f" ] || continue
    strip_comments "$f" \
      | grep -oE "args\.length != [0-9]+( and args\.length != [0-9]+)+" \
      | sed 's/  */ /g' | sort -u \
      | while read -r d; do printf '%s\tarity: %s\n' "$f" "$d"; done
  done
  # 2c -- optional-argument accessor: returns the empty sentinel when the artifact was not passed.
  for f in $ARTIFACT_FILES; do
    [ -f "$f" ] || continue
    strip_comments "$f" \
      | grep -oE "args\.length >= [0-9]+" | sort -u \
      | while read -r d; do printf '%s\toptional-arg: %s\n' "$f" "$d"; done
  done
}

count_legacy_consumer() {
  for f in $DRIVER_FILES $ENTRY_FILES; do
    [ -f "$f" ] || continue
    body="$(strip_comments "$f")"
    for t in $LEGACY_TOKENS; do
      pat="(['\"]|[[:space:]])${t}(['\"]|[[:space:]]|\$)"
      hits="$(printf '%s\n' "$body" | grep -cE "$pat")"
      [ "${hits:-0}" -gt 0 ] && printf '%s\t%s\n' "$f" "$t"
    done
  done | sort -u
}

# --- Class 4: MEASURED, not grepped. -------------------------------------------------------------
# Rebuilds hey-selfc-pipeline, hey-full (hey_run.hey), and hey-package fail-closed through hey-compile.
CLASS4_MEASURED=0
count_unlowered_target() {
  BD="${HEY_CRUFT_BUILD_DIR:-$ROOT/build}"
  for need in hey-selfc-pipeline-product hey-resolve; do
    [ -x "$BD/$need" ] || { CLASS4_MEASURED=0; return 0; }
  done
  CLASS4_MEASURED=1
  out="$WORK/c4"; mkdir -p "$out"
  ( ulimit -s 65520 2>/dev/null || true
    unset HEY_ROOT HEY_STDLIB_PATH HEY_COMPILER_BUILD_DIR
    export HEY_ROOT="$ROOT" HEY_STDLIB_PATH="$ROOT/stdlib" HEY_COMPILER_BUILD_DIR="$out/bd"
    export HEY_PIPELINE_BIN="$BD/hey-selfc-pipeline-product"

    if ! ruby -rjson -rdigest -e '
      bd, root = ARGV
      prod = File.join(bd, "hey-selfc-pipeline-product")
      rec_path = "#{prod}.build-cache.json"
      src_path = File.join(root, "tools/hey_selfc_pipeline.hey")
      exit 1 unless File.file?(prod) && File.file?(rec_path) && File.file?(src_path)
      rec = JSON.parse(File.read(rec_path))
      exit 1 unless rec["fixpoint"] == "verified" && !rec["first_ll_sha256"].to_s.empty? && rec["first_ll_sha256"] == rec["second_ll_sha256"]
      exit 1 unless rec["product_sha256"] == Digest::SHA256.file(prod).hexdigest
      inputs = Array(rec.dig("execution_inputs", "inputs"))
      entry = inputs.find { |i| i.is_a?(Hash) && File.expand_path(i["path"].to_s) == File.expand_path(src_path) }
      exit 1 unless entry && entry["sha256"] == Digest::SHA256.file(src_path).hexdigest
    ' "$BD" "$ROOT" 2>/dev/null; then
      "$ROOT/bin/subcmds/heyon-compile" build --keep-ir tools/hey_selfc_pipeline.hey -o "$out/hey-selfc-pipeline" >"$out/hey-selfc-pipeline.log" 2>&1 \
        || printf 'hey-selfc-pipeline\ttools/hey_selfc_pipeline.hey\n'
    fi

    "$ROOT/bin/subcmds/heyon-compile" build --keep-ir tools/hey_run.hey -o "$out/hey-full" >"$out/hey-full.log" 2>&1 \
      || printf 'hey-full\ttools/hey_run.hey\n'

    "$ROOT/bin/subcmds/heyon-compile" build --keep-ir tools/hey_package.hey -o "$out/hey-package" >"$out/hey-package.log" 2>&1 \
      || printf 'hey-package\ttools/hey_package.hey\n'
  )
}

# =====================================================================================================
# RUN
# =====================================================================================================
count_env_switch        > "$WORK/env-switch.rows"
count_optional_artifact | sort -u > "$WORK/optional-artifact.rows"
count_legacy_consumer   > "$WORK/legacy-consumer.rows"
count_unlowered_target  > "$WORK/unlowered-target.rows"

[ -f "$BUDGET_FILE" ] || { echo "cruft-ratchet: missing $BUDGET_FILE" >&2; exit 2; }

fail=0
total_count=0
total_budget=0

printf '=== CRUFT RATCHET ===\n'
printf 'budget file: %s\n\n' "$BUDGET_FILE"

for class in env-switch optional-artifact legacy-consumer unlowered-target; do
  budget="$(awk -F'\t' -v c="$class" '$1==c{print $2}' "$BUDGET_FILE")"
  if [ -z "$budget" ]; then
    printf 'FAIL %-18s no budget row in %s\n' "$class" "$BUDGET_FILE"; fail=1; continue
  fi
  n="$(awk 'NF{c++} END{print c+0}' "$WORK/$class.rows" 2>/dev/null)"
  n=$(( ${n:-0} + 0 ))

  if [ "$class" = unlowered-target ] && [ "$CLASS4_MEASURED" -eq 0 ]; then
    printf '  %-18s UNMEASURED  budget=%s  (prebuilt toolchain not found under %s -- set HEY_CRUFT_BUILD_DIR)\n' \
      "$class" "$budget" "${HEY_CRUFT_BUILD_DIR:-$ROOT/build}"
    total_count=$((total_count + budget))
    total_budget=$((total_budget + budget))
    continue
  fi

  status=ok
  if   [ "$n" -gt "$budget" ]; then status='FAIL (new hatch: count exceeds budget)'; fail=1
  elif [ "$n" -lt "$budget" ]; then status='FAIL (budget not lowered in the same commit)'; fail=1
  fi
  printf '  %-18s count=%-4s budget=%-4s to-zero=%-4s %s\n' "$class" "$n" "$budget" "$n" "$status"
  while IFS= read -r row; do [ -n "$row" ] && printf '      %s\n' "$row"; done < "$WORK/$class.rows"
  total_count=$((total_count + n))
  total_budget=$((total_budget + budget))
done

printf '\n  %-18s count=%-4s budget=%-4s\n' TOTAL "$total_count" "$total_budget"

# --- the ratchet pawl: a budget may only ever be LOWERED. ---
head_total=""
if git rev-parse --verify -q HEAD >/dev/null 2>&1 && git cat-file -e "HEAD:$BUDGET_FILE" 2>/dev/null; then
  head_total="$(git show "HEAD:$BUDGET_FILE" | awk -F'\t' '$1 !~ /^#/ && NF>=2 {s+=$2} END{print s+0}')"
fi
if [ -n "$head_total" ]; then
  printf '  committed total at HEAD: %s\n' "$head_total"
  if [ "$total_budget" -gt "$head_total" ]; then
    printf 'FAIL the total budget ROSE (%s -> %s). Budgets may only be lowered.\n' "$head_total" "$total_budget"
    fail=1
  fi
else
  printf '  committed total at HEAD: (none -- first commit of the budget file)\n'
fi

printf '\n  DISTANCE TO ZERO: %s escape hatches remain.\n' "$total_count"
[ "$CLASS4_MEASURED" -eq 0 ] && printf '  NOTE: unlowered-target was UNMEASURED; the total above uses its budget.\n'

if [ "$REPORT_ONLY" -eq 1 ]; then printf '\n(--report: not enforcing)\n'; exit 0; fi
if [ "$fail" -ne 0 ]; then printf '\ncruft-ratchet: RED\n'; exit 1; fi
printf '\ncruft-ratchet: GREEN\n'
exit 0
