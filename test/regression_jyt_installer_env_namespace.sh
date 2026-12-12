#!/bin/sh
# Exercise the real env-file generator in a disposable SDK. Stub artifacts only
# satisfy --no-build installer preconditions; this is not compiler qualification.
set -eu
HEY_ENV_TEST_ROOT=$(CDPATH= cd -- "$(dirname -- "$0")/.." && pwd)
HEY_ENV_TEST_LOADER=libexec/htgz-env.sh
[ -f "$HEY_ENV_TEST_ROOT/$HEY_ENV_TEST_LOADER" ] || HEY_ENV_TEST_LOADER=bin/htgz-env.sh
HEY_ENV_TEST_TEMP=$(mktemp -d "${TMPDIR:-/tmp}/hey-installer-env.XXXXXX")
HEY_ENV_TEST_TEMP=$(CDPATH= cd -- "$HEY_ENV_TEST_TEMP" && pwd -P)
trap 'rm -rf "$HEY_ENV_TEST_TEMP"' EXIT HUP INT TERM
HEY_ENV_TEST_SDK="$HEY_ENV_TEST_TEMP/hey-lang-sdk"
mkdir -p "$HEY_ENV_TEST_SDK/bin/subcmds" "$HEY_ENV_TEST_SDK/bin/lib" "$HEY_ENV_TEST_SDK/build" "$HEY_ENV_TEST_SDK/stdlib" "$HEY_ENV_TEST_TEMP/home"
cp "$HEY_ENV_TEST_ROOT/bin/jayotee-install" "$HEY_ENV_TEST_SDK/bin/jayotee-install"
cp "$HEY_ENV_TEST_ROOT/bin/lib/jyt-cache-lib" "$HEY_ENV_TEST_SDK/bin/lib/jyt-cache-lib"
cp "$HEY_ENV_TEST_ROOT/bin/subcmds/jayotee-openssl-flags" "$HEY_ENV_TEST_SDK/bin/subcmds/jayotee-openssl-flags"
cat > "$HEY_ENV_TEST_SDK/build/jayotee" <<'STUB'
#!/bin/sh
case "$*" in
  --version) echo installer-test-stub ;;
  'cache path') printf '%s\n' "$JYT_CACHE_HOME" ;;
  *) exit 64 ;;
esac
STUB
chmod +x "$HEY_ENV_TEST_SDK/build/jayotee"
# The stub SDK carries the commands bin/jayotee-install requires; stage 0 (bin/heyc, build/heyc) is deleted and not stubbed.
cp "$HEY_ENV_TEST_SDK/build/jayotee" "$HEY_ENV_TEST_SDK/bin/jayotee"
cp "$HEY_ENV_TEST_SDK/build/jayotee" "$HEY_ENV_TEST_SDK/build/jyt-full"
cp "$HEY_ENV_TEST_SDK/build/jayotee" "$HEY_ENV_TEST_SDK/build/jyt-repl"
env -i HOME="$HEY_ENV_TEST_TEMP/home" PATH=/opt/homebrew/bin:/usr/bin:/bin SHELL=/bin/sh \
  "$HEY_ENV_TEST_SDK/bin/jayotee-install" --user --no-build --no-packages --no-profile --no-links \
  --cache-home "$HEY_ENV_TEST_TEMP/cache" > "$HEY_ENV_TEST_TEMP/install.log"
for HEY_ENV_TEST_SHELL in /bin/sh /bin/bash /bin/zsh; do
  [ -x "$HEY_ENV_TEST_SHELL" ] || continue
  env -i HOME="$HEY_ENV_TEST_TEMP/home" PATH=/usr/bin:/bin \
    "$HEY_ENV_TEST_SHELL" -c '
      set -eu
      ROOT=caller-root DIR=caller-dir SCRIPT_PATH=caller-script CACHE_BASE=caller-cache
      . "$1/home/.config/hey/env.sh"
      test "$JYT_ROOT" = "$2"
      test "$JYT_HTGZ_ROOT" = "$JYT_ROOT"
      test "$HTGZ_ROOT" = "$JYT_HTGZ_ROOT" || { echo "RED generated legacy alias is not canonical root" >&2; exit 1; }
      test "$ROOT|$DIR|$SCRIPT_PATH|$CACHE_BASE" = "caller-root|caller-dir|caller-script|caller-cache"
      cd "$3"
      XDG_CACHE_HOME="$1/checkout-cache"
      . "$3/$4"
      command -v uname >/dev/null
      command -v mkdir >/dev/null
      test "$JYT_ROOT" = "$3"
      test "$JYT_HTGZ_ROOT" = "$3"
      test "$HTGZ_ROOT" = "$3"
      test "$ROOT|$DIR|$SCRIPT_PATH|$CACHE_BASE" = "caller-root|caller-dir|caller-script|caller-cache"
      case "$PATH" in *"$2"*) echo "RED installed SDK path survived checkout switch" >&2; exit 1 ;; esac
      test "$JYT_CACHE_HOME" = "$1/checkout-cache/Hey/$(basename "$3")"
    ' sh "$HEY_ENV_TEST_TEMP" "$HEY_ENV_TEST_SDK" "$HEY_ENV_TEST_ROOT" "$HEY_ENV_TEST_LOADER"
done
printf '%s\n' 'PASS: real installer env generation, aliases, caller sentinels and installed-SDK to checkout switch (stub artifacts; no compiler promotion)'
