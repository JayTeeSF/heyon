#!/usr/bin/env sh
# HERMETIC ENVIRONMENT ASSERTION -- source this from the repository root, do not execute it:
#     . ./libexec/jyt-hermetic-env.sh
#
# WHY THIS EXISTS, precisely. libexec/htgz-env.sh sets JYT_STDLIB_PATH and PREPENDS this checkout to PATH, but it
# never REMOVES another checkout already on PATH, and it cannot help a caller who forgets to source it at all.
# Both holes were hit for real: a shell carrying $HOME/dev/hey-lang compiled an entire slice's
# measurements against THAT checkout's stdlib. Nothing failed -- the runs simply measured another compiler --
# and it surfaced only because one error message happened to print a foreign absolute path. Every conclusion
# drawn from those runs was void.
#
# WHAT COUNTS AS FOREIGN: a path holding a `hey-lang-*` COMPONENT naming a checkout other than this one. The
# comparison is per component, not a substring, because the cache home is legitimately namespaced by this
# checkout's own basename ($HOME/Library/Caches/Hey/hey-lang-tgz/...) and is not foreign at all.
#
# TWO DIFFERENT REMEDIES, on purpose:
#   - a foreign HEY_*/HTGZ_* VARIABLE is a HARD FAIL, checked on the INCOMING environment before
#     libexec/htgz-env.sh can repair it. A repair nobody sees is exactly how the slice above got contaminated, and
#     the shell that set the variable will set it again for the next command.
#   - a foreign PATH ENTRY is PURGED and reported. PATH legitimately carries many unrelated entries, so
#     removing the offending ones is the bounded fix; nothing else on PATH is touched.
#
# Subprocesses: everything asserted here is EXPORTED, so children and grandchildren inherit sanitized values.
# For a subprocess that must not inherit the ambient environment at all, use `hey_hermetic_exec`, which builds
# the child environment explicitly from `env -i` instead of filtering the current one.
#
# Proven by test/regression_hermetic_env_guard.sh, which INJECTS $HOME/dev/hey-lang and
# requires refusal. A guard nobody can prove rejects anything is not a guard: an earlier revision of this file
# used `sed -n 's/^\(HEY_...\|HTGZ_...\)=.*/\1/p'`, which BSD sed does not support, so the scan matched nothing
# and the guard silently passed everything. That regression is why the scan below uses grep -E.

# Match the loader's input preflight before this guard repairs PATH or exports.
if [ "${JYT_HTGZ_KEEP_CACHE_HOME+x}" = x ] && [ "${HTGZ_KEEP_CACHE_HOME+x}" = x ] &&
   [ "$JYT_HTGZ_KEEP_CACHE_HOME" != "$HTGZ_KEEP_CACHE_HOME" ]; then
  printf '%s\n' 'hermetic-env: JYT_HTGZ_KEEP_CACHE_HOME and deprecated HTGZ_KEEP_CACHE_HOME conflict' >&2
  return 64 2>/dev/null || exit 64
fi

if [ ! -f ./bootstrap.c ] || [ ! -d ./stdlib ]; then
  printf 'RED hermetic-env: source this from the repository root\n' >&2
  return 9 2>/dev/null || exit 9
fi

# The foreign-checkout scan itself now has ONE definition, in bin/lib/jyt-foreign-checkout-lib. It used to
# exist three times -- here, in libexec/jyt-hermetic-run, and in libexec/htgz-env.sh -- and this exact function has
# already been silently broken twice (an IFS leak that passed every entry, and a BSD-incompatible sed that
# matched nothing). Three copies of a check with that history is three chances to fix one and forget two.
# The rules it encodes are unchanged and are documented at the top of that file; nothing here reimplements
# them, and the receipt authority added alongside it does not add a fourth copy either.
. ./bin/lib/jyt-foreign-checkout-lib

# Kept as the name this file has always exported: nine test scripts and
# test/regression_hermetic_env_guard.sh call the guard through this interface.
hey_hermetic_foreign_path() {
  hey_foreign_to_checkout "$1" "$PWD"
}

# -- STEP 0: the INCOMING environment, before libexec/htgz-env.sh repairs any of it. -------------------------
_hh_bad=''
for _hh_v in $(env | grep -E '^(JYT_|JAYOTEE_|HEY_|HTGZ_)[A-Z0-9_]*=' | cut -d= -f1 | sort -u); do
  eval "_hh_val=\${$_hh_v:-}"
  if hey_hermetic_foreign_path "$_hh_val"; then
    _hh_bad="$_hh_bad
  $_hh_v=$_hh_val"
  fi
done
if [ -n "$_hh_bad" ]; then
  printf 'RED hermetic-env: the CALLING environment references a foreign Hey checkout; refusing to run.%s\n' "$_hh_bad" >&2
  printf 'hermetic-env: unset these, or start from a clean shell; a silent repair is what hid this last time.\n' >&2
  unset _hh_bad _hh_v _hh_val _hh_base _hh_rest _hh_comp _hfc_path _hfc_root _hfc_base _hfc_rest _hfc_comp
  return 9 2>/dev/null || exit 9
fi

# -- STEP 1: PURGE foreign checkouts from PATH, preserving order and every legitimate system location. ---
_hh_new_path=''
_hh_dropped=''
JYT_HTGZ_ENV_PATH_REST="$PATH"
while [ -n "$JYT_HTGZ_ENV_PATH_REST" ]; do
  case "$JYT_HTGZ_ENV_PATH_REST" in
    *:*) _hh_p="${JYT_HTGZ_ENV_PATH_REST%%:*}"; JYT_HTGZ_ENV_PATH_REST="${JYT_HTGZ_ENV_PATH_REST#*:}" ;;
    *) _hh_p="$JYT_HTGZ_ENV_PATH_REST"; JYT_HTGZ_ENV_PATH_REST='' ;;
  esac
  [ -n "$_hh_p" ] || continue
  if hey_hermetic_foreign_path "$_hh_p"; then
    _hh_dropped="$_hh_dropped $_hh_p"
  elif [ -z "$_hh_new_path" ]; then
    _hh_new_path="$_hh_p"
  else
    _hh_new_path="$_hh_new_path:$_hh_p"
  fi
done
PATH="$_hh_new_path"
export PATH
if [ -n "$_hh_dropped" ] && [ -z "${JYT_HERMETIC_QUIET:-}" ]; then
  printf 'hermetic-env: dropped foreign PATH entries:%s\n' "$_hh_dropped" >&2
fi

# -- STEP 2: make this checkout authoritative. ------------------------------------------------------------
# libexec/htgz-env.sh does not refuse a foreign value and never reads JYT_ALLOW_FOREIGN_ENV: it OVERWRITES
# JYT_ROOT, JYT_STDLIB_PATH and JYT_COMPILER_BUILD_DIR with the tree it is in, so sourcing it is itself
# the normalization. The hard stop with that escape hatch is `make checkout-env-receipt`;
# JYT_ALLOW_FOREIGN_ENV is still forced off here so nothing this file runs can be weakened by an exported
# value, and step 0 above has already refused anything foreign with no way through.
JYT_ALLOW_FOREIGN_ENV=0
export JYT_ALLOW_FOREIGN_ENV
export JYT_ROOT="$PWD"
export JYT_STDLIB_PATH="$PWD/stdlib"
export JYT_COMPILER_BUILD_DIR="$PWD/build"
export JYT_HTGZ_ROOT="$PWD"
export HTGZ_ROOT="$PWD"
if [ "${JYT_HTGZ_KEEP_CACHE_HOME-${HTGZ_KEEP_CACHE_HOME:-0}}" != '1' ]; then
  if [ "$(uname -s)" = 'Darwin' ]; then
    _hh_cache_base="${XDG_CACHE_HOME:-$HOME/Library/Caches}"
  else
    _hh_cache_base="${XDG_CACHE_HOME:-$HOME/.cache}"
  fi
  export JYT_CACHE_HOME="$_hh_cache_base/Hey/$(basename "$PWD")"
  export JYT_PARSER_CACHE_DIR="$JYT_CACHE_HOME/parser"
  export JYT_RUN_CACHE_DIR="$JYT_CACHE_HOME/run"
  export JYT_SOURCE_INDEX_CACHE_DIR="$JYT_CACHE_HOME/source-index"
  export JYT_RUNTIME_OBJECT_CACHE_DIR="$JYT_CACHE_HOME/runtime-objects"
  unset _hh_cache_base
else
  : "${JYT_CACHE_HOME:?JYT_HTGZ_KEEP_CACHE_HOME=1 requires JYT_CACHE_HOME}"
  export JYT_PARSER_CACHE_DIR="${JYT_PARSER_CACHE_DIR:-$JYT_CACHE_HOME/parser}"
  export JYT_RUN_CACHE_DIR="${JYT_RUN_CACHE_DIR:-$JYT_CACHE_HOME/run}"
  export JYT_SOURCE_INDEX_CACHE_DIR="${JYT_SOURCE_INDEX_CACHE_DIR:-$JYT_CACHE_HOME/source-index}"
  export JYT_RUNTIME_OBJECT_CACHE_DIR="${JYT_RUNTIME_OBJECT_CACHE_DIR:-$JYT_CACHE_HOME/runtime-objects}"
fi
mkdir -p "$JYT_PARSER_CACHE_DIR" "$JYT_RUN_CACHE_DIR" "$JYT_SOURCE_INDEX_CACHE_DIR" "$JYT_RUNTIME_OBJECT_CACHE_DIR"
case ":${PATH}:" in
  *":$PWD/build:"*) ;;
  *) export PATH="$PWD/build:$PWD/bin:$PATH" ;;
esac
. ./bin/lib/jyt-foreign-checkout-lib

# -- STEP 3: ASSERT the result -- variables, PATH, and the resolved toolchain. ----------------------------
for _hh_v in $(env | grep -E '^(JYT_|JAYOTEE_|HEY_|HTGZ_)[A-Z0-9_]*=' | cut -d= -f1 | sort -u); do
  eval "_hh_val=\${$_hh_v:-}"
  if hey_hermetic_foreign_path "$_hh_val"; then
    _hh_bad="$_hh_bad
  $_hh_v=$_hh_val"
  fi
done
JYT_HTGZ_ENV_PATH_REST="$PATH"
while [ -n "$JYT_HTGZ_ENV_PATH_REST" ]; do
  case "$JYT_HTGZ_ENV_PATH_REST" in
    *:*) _hh_p="${JYT_HTGZ_ENV_PATH_REST%%:*}"; JYT_HTGZ_ENV_PATH_REST="${JYT_HTGZ_ENV_PATH_REST#*:}" ;;
    *) _hh_p="$JYT_HTGZ_ENV_PATH_REST"; JYT_HTGZ_ENV_PATH_REST='' ;;
  esac
  [ -n "$_hh_p" ] || continue
  if hey_hermetic_foreign_path "$_hh_p"; then _hh_bad="$_hh_bad
  PATH entry $_hh_p"; fi
done
for _hh_exe in hey jyt-selfc; do
  _hh_res="$(command -v "$_hh_exe" 2>/dev/null || true)"
  if [ -n "$_hh_res" ] && hey_hermetic_foreign_path "$_hh_res"; then
    _hh_bad="$_hh_bad
  command -v $_hh_exe -> $_hh_res"
  fi
done
if [ "${JYT_STDLIB_PATH:-}" != "$JYT_HTGZ_ROOT/stdlib" ]; then
  _hh_bad="$_hh_bad
  JYT_STDLIB_PATH=${JYT_STDLIB_PATH:-<unset>} is not $JYT_HTGZ_ROOT/stdlib"
fi
if [ -n "$_hh_bad" ]; then
  printf 'RED hermetic-env: a foreign Hey checkout is still reachable; refusing to run.%s\n' "$_hh_bad" >&2
  unset _hh_bad _hh_v _hh_val _hh_p _hh_res _hh_exe _hh_base _hh_rest _hh_comp _hfc_path _hfc_root _hfc_base _hfc_rest _hfc_comp _hh_new_path _hh_dropped _hh_oldifs JYT_HTGZ_ENV_PATH_REST
  return 9 2>/dev/null || exit 9
fi

# Run a command with an EXPLICITLY CONSTRUCTED environment: `env -i` plus only what the Hey toolchain needs,
# so a grandchild cannot inherit anything ambient -- a foreign checkout included. The C-compiler variables are
# passed through because the gates legitimately need them; nothing else unrelated is carried.
hey_hermetic_exec() {
  env -i \
    PATH="$PATH" HOME="$HOME" \
    SHELL="${SHELL:-/bin/sh}" TERM="${TERM:-dumb}" \
    TMPDIR="${TMPDIR:-/tmp}" LANG="${LANG:-C}" \
    ${CC:+CC="$CC"} ${CLANG:+CLANG="$CLANG"} ${JYT_LLVM_CC:+JYT_LLVM_CC="$JYT_LLVM_CC"} \
    JYT_ROOT="$JYT_ROOT" JYT_HTGZ_ROOT="$JYT_HTGZ_ROOT" HTGZ_ROOT="$JYT_HTGZ_ROOT" \
    JYT_STDLIB_PATH="$JYT_STDLIB_PATH" \
    JYT_COMPILER_BUILD_DIR="$JYT_COMPILER_BUILD_DIR" \
    JYT_CACHE_HOME="$JYT_CACHE_HOME" \
    JYT_PARSER_CACHE_DIR="$JYT_PARSER_CACHE_DIR" \
    JYT_RUN_CACHE_DIR="$JYT_RUN_CACHE_DIR" \
    JYT_SOURCE_INDEX_CACHE_DIR="$JYT_SOURCE_INDEX_CACHE_DIR" \
    JYT_RUNTIME_OBJECT_CACHE_DIR="$JYT_RUNTIME_OBJECT_CACHE_DIR" \
    "$@"
}

unset _hh_bad _hh_v _hh_val _hh_p _hh_res _hh_exe _hh_rest _hh_comp _hfc_path _hfc_root _hfc_base _hfc_rest _hfc_comp _hh_new_path _hh_dropped _hh_oldifs JYT_HTGZ_ENV_PATH_REST
unset -f hey_foreign_to_checkout hey_foreign_checkout_name hey_checkout_env_names 2>/dev/null || true
[ -n "${JYT_HERMETIC_QUIET:-}" ] || printf 'hermetic-env: OK root=%s stdlib=%s\n' "$JYT_HTGZ_ROOT" "$JYT_STDLIB_PATH" >&2
