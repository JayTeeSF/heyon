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
#   JYT_CRUFT_BUILD_DIR=<dir>             where the prebuilt toolchain lives (default: $ROOT/build).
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
DRIVER_FILES="tools/jyt_selfc_pipeline.jyt tools/jyt_resolve_program.jyt stdlib/JytHir.jyt stdlib/JytMir.jyt stdlib/JytMirLowering.jyt stdlib/JytMirPhysical.jyt stdlib/JytMirOwnership.jyt stdlib/JytMirVerify.jyt stdlib/JytMirLlvm.jyt stdlib/JytMirC.jyt"
# Entry points a USER build goes through (minimal C11 launcher + pure-Hey compiler driver).
if [ -f runtime/jyt_cli_driver.c ]; then
  ENTRY_FILES="runtime/jyt_cli_driver.c runtime/jyt_run_fast.c runtime/driver_common.c tools/jyt_driver.jyt tools/jyt_driver_cli.jyt tools/jyt_driver_pipeline.jyt tools/jyt_driver_runtime_cache.jyt tools/jyt_driver_targets.jyt"
else
  ENTRY_FILES="bin/subcmds/jayotee-compile bin/subcmds/jayotee-phase bin/subcmds/jayotee-selfc"
fi
# Class 2's screen runs over every production .hey source, because an optional-artifact hatch can be
# introduced in any module the drivers call into.
ARTIFACT_FILES="$(ls tools/*.jyt stdlib/*.jyt 2>/dev/null)"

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
    JYT_ROOT|JYT_HOME|JYT_STDLIB_PATH|JYT_COMPILER_BUILD_DIR|JYT_PROJECT_ROOT|JYT_PACKAGE_PATH|JYT_LOCKFILE|\
    JYT_CACHE_HOME|JYT_PARSER_CACHE_DIR|JYT_RUNTIME_OBJECT_CACHE_DIR|JYT_SDK_COMPILER_BUILD_DIR|\
    JYT_RUN_CACHE_DIR|JYT_SOURCE_INDEX_CACHE_DIR|JYT_RUN_FULL|JYT_RUN_MODE|JYT_RUN_TRACE|\
    JYT_PIPELINE_BIN|JYT_SELFC_BOOTSTRAP_PIPELINE|JYT_SELFC_DRIVER|JYT_SELFC_RESOLVER) return 0 ;;
    # --- diagnostics/telemetry only: they change what is PRINTED, not what is EMITTED. ---
    JYT_SELFC_PROGRESS|JYT_SELFC_PROGRESS_LOG|JYT_SELFC_PROFILE_JSON|\
    JYT_SELFC_HEARTBEAT_SECONDS|JYT_PHASE_PROFILE) return 0 ;;
    # --- host/cross C/LLVM toolchain & SDK paths inside the ONE canonical LLVM->native link path. ---
    JYT_OPTIMIZATION|JYT_TARGET|JYT_LLVM_CC|JYT_RELEASE_RUNTIME|JYT_OPENSSL_PREFIX|\
    JYT_TARGET_CC|JYT_TARGET_DIRECT_LINKER|JYT_TARGET_LINKER|JYT_TARGET_LLC|\
    JYT_TARGET_OPENSSL_PREFIX|JYT_TARGET_RUNTIME_OBJECT|JYT_TARGET_RUNTIME_ARCHIVE|JYT_CODEGEN_STUBS_DIR|JYT_TARGET_SDK_DIR|JYT_TARGET_SYSROOT|\
    JYT_WINDOWS_LINK_LIBS|JYT_WINDOWS_SDK_DIR|JYT_ZIG|\
    JYT_THINLTO|JYT_EMIT_BC|JYT_DISABLE_LLD|JYT_DISABLE_FAST_LLC|\
    JYT_HOST_LLD|JYT_HOST_LLC|JYT_HOST_LLVM_AS) return 0 ;;
    # --- user-requested warning/export/entry flags forwarded from jyt-selfc to jyt-compile/hey-phase. ---
    JYT_WARNINGS_DENY|JYT_WARNINGS_ALLOW|JYT_BUILD_EXPORTS|JYT_HOST_CONTRACTS|JYT_ENTRY_SYMBOL) return 0 ;;
    # --- version REPORTING only; cannot change what is emitted (bin/lib/jyt-version-lib). ---
    JYT_VERSION_MODE|JYT_VERSION_BOOTSTRAP_FALLBACK) return 0 ;;
  esac
  return 1
}

# Class 2: `<ident> == ''` sites that are not "proceed without a required artifact".
exclude_artifact() {
  case "$1" in
    # Fails CLOSED on empty -- the opposite of a hatch (tools/check_source_archive.jyt -- `fail 'source archive version is empty'`).
    "tools/check_source_archive.jyt	archive_version") return 0 ;;
    # Filesystem predicates (tc_accessible_file? / tc_readable? return false), PATH env splitting (tc_executable_path),
    # and SDK-vs-checkout layout inspection (tc_link_inputs returns exit 70 when runtime inputs are incomplete).
    "tools/jyt_toolchain_core.jyt	path") return 0 ;;
    # A string-derivation helper (namespace from a path); no artifact is read (hey_names_namespace_from_path_value).
    "stdlib/JytNames.jyt	import_path") return 0 ;;
    # Refuses on empty: compiler execution input without a path and digest (JytCompilerExecution).
    "tools/jyt_compiler_execution.jyt	path") return 0 ;;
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
      | grep -oE "Env\.default\('JYT_[A-Z0-9_]+'|getenv\(\"JYT_[A-Z0-9_]+\"|\\\$\{JYT_[A-Z0-9_]+:-" \
      | grep -oE "JYT_[A-Z0-9_]+" \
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
# Rebuilds jyt-selfc-pipeline, jyt-full (hey_run.hey), and jyt-package fail-closed through jyt-compile.
CLASS4_MEASURED=0
count_unlowered_target() {
  BD="${JYT_CRUFT_BUILD_DIR:-$ROOT/build}"
  for need in jyt-selfc-pipeline-product jyt-resolve; do
    [ -x "$BD/$need" ] || { CLASS4_MEASURED=0; return 0; }
  done
  CLASS4_MEASURED=1
  out="$WORK/c4"; mkdir -p "$out"
  ( ulimit -s 65520 2>/dev/null || true
    unset JYT_ROOT JYT_STDLIB_PATH JYT_COMPILER_BUILD_DIR
    export JYT_ROOT="$ROOT" JYT_STDLIB_PATH="$ROOT/stdlib" JYT_COMPILER_BUILD_DIR="$out/bd"
    export JYT_PIPELINE_BIN="$BD/jyt-selfc-pipeline-product"

    if ! ruby -rjson -rdigest -e '
      bd, root = ARGV
      prod = File.join(bd, "jyt-selfc-pipeline-product")
      rec_path = "#{prod}.build-cache.json"
      src_path = File.join(root, "tools/jyt_selfc_pipeline.jyt")
      exit 1 unless File.file?(prod) && File.file?(rec_path) && File.file?(src_path)
      rec = JSON.parse(File.read(rec_path))
      exit 1 unless rec["fixpoint"] == "verified" && !rec["first_ll_sha256"].to_s.empty? && rec["first_ll_sha256"] == rec["second_ll_sha256"]
      exit 1 unless rec["product_sha256"] == Digest::SHA256.file(prod).hexdigest
      inputs = Array(rec.dig("execution_inputs", "inputs"))
      entry = inputs.find { |i| i.is_a?(Hash) && File.expand_path(i["path"].to_s) == File.expand_path(src_path) }
      exit 1 unless entry && entry["sha256"] == Digest::SHA256.file(src_path).hexdigest
    ' "$BD" "$ROOT" 2>/dev/null; then
      "$ROOT/bin/subcmds/jayotee-compile" build --keep-ir tools/jyt_selfc_pipeline.jyt -o "$out/jyt-selfc-pipeline" >"$out/jyt-selfc-pipeline.log" 2>&1 \
        || printf 'jyt-selfc-pipeline\ttools/jyt_selfc_pipeline.jyt\n'
    fi

    "$ROOT/bin/subcmds/jayotee-compile" build --keep-ir tools/jyt_run.jyt -o "$out/jyt-full" >"$out/jyt-full.log" 2>&1 \
      || printf 'jyt-full\ttools/jyt_run.jyt\n'

    "$ROOT/bin/subcmds/jayotee-compile" build --keep-ir tools/jyt_package.jyt -o "$out/jyt-package" >"$out/jyt-package.log" 2>&1 \
      || printf 'jyt-package\ttools/jyt_package.jyt\n'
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
    printf '  %-18s UNMEASURED  budget=%s  (prebuilt toolchain not found under %s -- set JYT_CRUFT_BUILD_DIR)\n' \
      "$class" "$budget" "${JYT_CRUFT_BUILD_DIR:-$ROOT/build}"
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
