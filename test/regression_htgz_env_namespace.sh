#!/bin/sh
# A sourced loader owns only its HEY_ namespace; caller scratch names are unrelated.
set -eu
HEY_ENV_TEST_ROOT=$(CDPATH= cd -- "$(dirname -- "$0")/.." && pwd)
HEY_ENV_TEST_LOADER=libexec/htgz-env.sh
[ -f "$HEY_ENV_TEST_ROOT/$HEY_ENV_TEST_LOADER" ] || HEY_ENV_TEST_LOADER=bin/htgz-env.sh
HEY_ENV_TEST_GUARD=libexec/jyt-hermetic-env.sh
[ -f "$HEY_ENV_TEST_ROOT/$HEY_ENV_TEST_GUARD" ] || HEY_ENV_TEST_GUARD=bin/hey-hermetic-env.sh
HEY_ENV_TEST_TEMP=$(mktemp -d "${TMPDIR:-/tmp}/hey-env-namespace.XXXXXX")
HEY_ENV_TEST_TEMP=$(CDPATH= cd -- "$HEY_ENV_TEST_TEMP" && pwd -P)
trap 'rm -rf "$HEY_ENV_TEST_TEMP"' EXIT HUP INT TERM
for HEY_ENV_TEST_SHELL in /bin/sh /bin/bash /bin/zsh /bin/ksh; do
  [ -x "$HEY_ENV_TEST_SHELL" ] || continue
  env -i HOME="$HOME" PATH=/usr/bin:/bin XDG_CACHE_HOME="$HEY_ENV_TEST_TEMP/default" \
    "$HEY_ENV_TEST_SHELL" -c '
      set -eu
      cd "$1"
      ROOT=caller-root DIR=caller-dir SCRIPT_PATH=caller-script CACHE_BASE=caller-cache
      hey_env_entry=caller-entry htgz_command=caller-command
      IFS="|,"
      . "$1/$3"
      test "${ROOT-MISSING}" = caller-root || { echo "RED caller ROOT was clobbered" >&2; exit 1; }
      test "${DIR-MISSING}" = caller-dir || { echo "RED caller DIR was clobbered" >&2; exit 1; }
      test "${SCRIPT_PATH-MISSING}" = caller-script || { echo "RED caller SCRIPT_PATH was clobbered" >&2; exit 1; }
      test "${CACHE_BASE-MISSING}" = caller-cache || { echo "RED caller CACHE_BASE was clobbered" >&2; exit 1; }
      test "$hey_env_entry" = caller-entry
      htgz_run /usr/bin/true
      test "$htgz_command" = caller-command
      test "$IFS" = "|,"
      test "$XDG_CACHE_HOME" = "$2/default"
      test "$JYT_ROOT" = "$1" || { echo "RED wrong checkout root: $JYT_ROOT" >&2; exit 1; }
      test "$JYT_HTGZ_ROOT" = "$1"
      test "$HTGZ_ROOT" = "$JYT_HTGZ_ROOT"
      test "$JYT_CACHE_HOME" = "$2/default/Hey/$(basename "$1")"
      test "${HEY_HTGZ_CHECKOUT_ROOT+x}${HEY_HTGZ_SCRIPT_DIR+x}${HEY_HTGZ_SCRIPT_PATH+x}${HEY_HTGZ_CACHE_BASE+x}" = ""
    ' sh "$HEY_ENV_TEST_ROOT" "$HEY_ENV_TEST_TEMP" "$HEY_ENV_TEST_LOADER"
  for HEY_ENV_TEST_POLICY in primary legacy both; do
    env -i HOME="$HOME" PATH=/usr/bin:/bin JYT_CACHE_HOME="$HEY_ENV_TEST_TEMP/shared" \
      "$HEY_ENV_TEST_SHELL" -c '
        set -eu
        cd "$1"
        case "$2" in
          primary) JYT_HTGZ_KEEP_CACHE_HOME=1 ;;
          legacy) HTGZ_KEEP_CACHE_HOME=1 ;;
          both) JYT_HTGZ_KEEP_CACHE_HOME=1 HTGZ_KEEP_CACHE_HOME=1 ;;
        esac
        . "$1/$4"
        test "$JYT_CACHE_HOME" = "$3/shared"
        test "$JYT_PARSER_CACHE_DIR" = "$3/shared/parser"
      ' sh "$HEY_ENV_TEST_ROOT" "$HEY_ENV_TEST_POLICY" "$HEY_ENV_TEST_TEMP" "$HEY_ENV_TEST_LOADER"
  done
  for HEY_ENV_TEST_PRIMARY in 0 1; do
    env -i HOME="$HOME" PATH=/usr/bin:/bin JYT_ROOT=caller-sdk JYT_CACHE_HOME="$HEY_ENV_TEST_TEMP/not-created" \
      JYT_HTGZ_KEEP_CACHE_HOME="$HEY_ENV_TEST_PRIMARY" HTGZ_KEEP_CACHE_HOME="$((1 - HEY_ENV_TEST_PRIMARY))" \
      "$HEY_ENV_TEST_SHELL" -c '
        set -eu
        cd "$1"
        ROOT=caller-root DIR=caller-dir SCRIPT_PATH=caller-script CACHE_BASE=caller-cache
        HEY_ENV_TEST_BEFORE=$(env | sort)
        if . "$1/$2"; then echo "RED conflicting cache inputs accepted" >&2; exit 1; else HEY_ENV_TEST_STATUS=$?; fi
        test "$HEY_ENV_TEST_STATUS" = 64
        HEY_ENV_TEST_AFTER=$(env | sort)
        test "$HEY_ENV_TEST_BEFORE" = "$HEY_ENV_TEST_AFTER" || { echo "RED conflict mutated exported environment" >&2; exit 1; }
        test "$ROOT|$DIR|$SCRIPT_PATH|$CACHE_BASE" = "caller-root|caller-dir|caller-script|caller-cache"
        test ! -e "$JYT_CACHE_HOME"
      ' sh "$HEY_ENV_TEST_ROOT" "$HEY_ENV_TEST_LOADER"
  done
  env -i HOME="$HOME" PATH=/usr/bin:/bin JYT_ROOT=caller-sdk JYT_HTGZ_KEEP_CACHE_HOME=1 HTGZ_KEEP_CACHE_HOME=0 \
    "$HEY_ENV_TEST_SHELL" -c '
      set -eu
      cd "$1"
      HEY_ENV_TEST_BEFORE=$(env | sort)
      if . "$1/$2"; then echo "RED hermetic cache conflict accepted" >&2; exit 1; else HEY_ENV_TEST_STATUS=$?; fi
      test "$HEY_ENV_TEST_STATUS" = 64
      test "$HEY_ENV_TEST_BEFORE" = "$(env | sort)" || { echo "RED hermetic conflict mutated environment" >&2; exit 1; }
    ' sh "$HEY_ENV_TEST_ROOT" "$HEY_ENV_TEST_GUARD"
done
mkdir -p "$HEY_ENV_TEST_TEMP/legacy/bin"
cp "$HEY_ENV_TEST_ROOT/$HEY_ENV_TEST_LOADER" "$HEY_ENV_TEST_TEMP/legacy/bin/htgz-env.sh"
for HEY_ENV_TEST_SHELL in /bin/sh /bin/bash /bin/zsh /bin/ksh; do
  [ -x "$HEY_ENV_TEST_SHELL" ] || continue
  env -i HOME="$HOME" PATH=/usr/bin:/bin XDG_CACHE_HOME="$HEY_ENV_TEST_TEMP/legacy-cache" \
    "$HEY_ENV_TEST_SHELL" -c 'set -eu; cd "$1"; ROOT=caller-root; . ./bin/htgz-env.sh; test "$JYT_HTGZ_ROOT" = "$1"; test "$ROOT" = caller-root' sh "$HEY_ENV_TEST_TEMP/legacy"
done
printf '%s\n' 'PASS: caller sentinels, standard variables, canonical/legacy roots, primary/fallback/equal/conflicting cache inputs; current and legacy loader paths (sh/bash/zsh/ksh where available)'
