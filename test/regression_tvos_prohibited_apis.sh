#!/usr/bin/env sh
# Calling a __TVOS_PROHIBITED symbol is a hard COMPILE error, so half A audits guard coverage structurally and NEVER skips (it is the half that works on a host that cannot build for tvOS at all), while half B does the real tvOS compile — both with and without -DHEY_RUNTIME_NO_PROCESS_SPAWN, since the guard is also derived from TargetConditionals — and skips WITH A RECEIPT, exit 0, when the SDK is absent.

set -eu
ROOT="$(CDPATH= cd -- "$(dirname -- "$0")/.." && pwd)"
cd "$ROOT"

SRC=runtime/jyt_runtime_bundle.c
tmp=$(mktemp -d)
trap 'rm -rf "$tmp"' EXIT HUP INT TERM

# Half A: a call is COVERED only in the guard half tvOS never compiles — spawn family in the #else of `#if defined(JYT_RUNTIME_NO_PROCESS_SPAWN)`, sigaltstack in the #if of `#if !defined(JYT_RUNTIME_NO_SIGALTSTACK)`.
audit() {
  awk '
    function strip(l) {            # crude but sufficient comment/# removal
      sub(/\/\/.*/, "", l)
      gsub(/\/\*[^*]*\*\//, "", l)
      return l
    }
    BEGIN { depth = 0; inblock = 0 }
    {
      line = $0
      # track /* ... */ spanning lines: skip bodies of block comments
      if (inblock) { if (line ~ /\*\//) { inblock = 0; sub(/^.*\*\//, "", line) } else next }
      if (line ~ /\/\*/ && line !~ /\*\//) { inblock = 1; sub(/\/\*.*$/, "", line) }
      line = strip(line)

      # Preprocessor structure. NB: no \b anywhere -- like \<, it is a GNU
      # extension the macOS (BWK) awk does not honor (there it means
      # backspace), so \b-anchored directive matching silently never fires,
      # depth stays 0, and EVERY site reads as unguarded. Both halves of that
      # mistake were made and caught while writing this gate. Explicit
      # non-word-character alternation only. Order matters: #endif and
      # #else/#elif are tested before #if.
      if (line ~ /^[ \t]*#[ \t]*endif([^A-Za-z0-9_]|$)/) {
        if (depth > 0) { kind[depth] = ""; branch[depth] = ""; depth-- }
        next
      }
      if (line ~ /^[ \t]*#[ \t]*el(se|if)([^A-Za-z0-9_]|$)/) {
        if (depth > 0) branch[depth] = "else"
        next
      }
      if (line ~ /^[ \t]*#[ \t]*if(def|ndef)?([^A-Za-z0-9_]|$)/) {
        depth++
        if (line ~ /JYT_RUNTIME_NO_PROCESS_SPAWN/ && line !~ /!defined/) kind[depth] = "spawn"
        else if (line ~ /JYT_RUNTIME_NO_SIGALTSTACK/ && line ~ /!defined/) kind[depth] = "sigalt"
        else kind[depth] = "other"
        branch[depth] = "then"
        next
      }
      if (line ~ /^[ \t]*#/) next          # any other directive

      # is this line inside a covering guard?
      spawn_ok = 0; sigalt_ok = 0
      for (i = 1; i <= depth; i++) {
        if (kind[i] == "spawn"  && branch[i] == "else") spawn_ok = 1
        if (kind[i] == "sigalt" && branch[i] == "then") sigalt_ok = 1
      }

      # NB: use an explicit leading-boundary alternation, never \< -- that is
      # a GNU extension the macOS (BWK) awk silently does not honor, and an
      # early draft of this gate reported "ok" on the very source that fails
      # to compile because of it. A gate has to be seen red.
      if (line ~ /(^|[^A-Za-z0-9_])sigaltstack[ \t]*\(/ && !sigalt_ok)
        printf "UNGUARDED %s:%d sigaltstack (needs JYT_RUNTIME_NO_SIGALTSTACK)\n", FILENAME, FNR
      if (line ~ /(^|[^A-Za-z0-9_])(posix_spawn|posix_spawnp|posix_spawn_file_actions_[a-z0-9_]+|posix_spawnattr_[a-z0-9_]+|execv|execve|execvp|execvP|execl|execlp|execle|fork|vfork|system)[ \t]*\(/ && !spawn_ok)
        printf "UNGUARDED %s:%d prohibited-spawn-family (needs JYT_RUNTIME_NO_PROCESS_SPAWN)\n", FILENAME, FNR
    }
  ' "$1"
}

printf 'tvos-prohibited-apis: half A structural audit (host=%s)\n' "$(uname -s)"
: > "$tmp/audit.txt"
for u in runtime/hey_rt_*.c runtime/pal_*.c; do
  audit "$u" >> "$tmp/audit.txt" 2>&1 || true
done
if [ -s "$tmp/audit.txt" ]; then
  cat "$tmp/audit.txt" >&2
  echo "regression: $SRC calls a tvOS/watchOS-prohibited API outside its guard." >&2
  echo "Wrap it like hey_command_run_direct (spawn) or jyt_web_install_fatal_handlers (sigaltstack)." >&2
  exit 1
fi
echo "tvos-prohibited-apis: half A ok — every prohibited call site is guard-covered"

# Half B: the reporter's standalone tvOS compile.
skip() {
  printf 'tvos-prohibited-apis: half B SKIPPED host=%s %s certifying_venue=macos+tvOS-platform\n' \
    "$(uname -s)" "$1"
  echo "tvos-prohibited-apis ok (structural half green; compile half skipped with receipt)"
  exit 0
}

[ "$(uname -s)" = Darwin ] || skip "reason=not-darwin tvos_sdk_required=true"
command -v xcrun >/dev/null 2>&1 || skip "reason=no-xcrun tvos_sdk_required=true"
SDK=$(xcrun --sdk appletvos --show-sdk-path 2>/dev/null || true)
[ -n "$SDK" ] && [ -d "$SDK" ] || \
  skip "reason=no-appletvos-sdk hint='xcodebuild -downloadPlatform tvOS'"
CLANG=$(xcrun --sdk appletvos --find clang 2>/dev/null || true)
[ -n "$CLANG" ] || skip "reason=no-tvos-clang"

# The runtime includes <openssl/*.h> unconditionally and the Apple TV SDK has no OpenSSL, so find the headers or skip with a reason.
SSL_INC=""
for cand in $(printf '%s' "${CPATH:-}" | tr ':' ' ') \
            /opt/homebrew/include /usr/local/include \
            "$( (brew --prefix openssl@3 2>/dev/null || true) )/include"; do
  [ -n "$cand" ] || continue
  if [ -f "$cand/openssl/err.h" ]; then SSL_INC="-I$cand"; break; fi
done
[ -n "$SSL_INC" ] || skip "reason=no-openssl-headers hint='brew install openssl@3, or set CPATH'"

TRIPLE=arm64-apple-tvos18.0
run_compile() { # $1=label  $2...=extra flags
  _label="$1"; shift
  rm -f "$tmp/hey_runtime_tvos.o"   # so the "object exists" check below means it
  # Capture rc DIRECTLY, never through a pipe, and via `|| _rc=$?` so `set -e` cannot abort before the diagnostics print.
  _rc=0
  "$CLANG" --target="$TRIPLE" -isysroot "$SDK" -Iruntime $SSL_INC "$@" -O1 -w \
    -c "$SRC" -o "$tmp/hey_runtime_tvos.o" > "$tmp/$_label.log" 2>&1 || _rc=$?
  _errs=$(grep -c 'error:' "$tmp/$_label.log" 2>/dev/null || true)
  printf 'tvos-prohibited-apis: %s rc=%s errors=%s\n' "$_label" "$_rc" "${_errs:-0}"
  if [ "$_rc" -ne 0 ] || [ "${_errs:-0}" -ne 0 ]; then
    grep 'error:' "$tmp/$_label.log" >&2 || tail -20 "$tmp/$_label.log" >&2
    echo "regression: runtime object does not compile for tvOS ($_label)." >&2
    exit 1
  fi
  [ -s "$tmp/hey_runtime_tvos.o" ] || {
    echo "regression: tvOS compile reported success but produced no object ($_label)." >&2
    exit 1
  }
}

printf 'tvos-prohibited-apis: half B compile sdk=%s triple=%s\n' "$(basename "$SDK")" "$TRIPLE"
run_compile with-define -DHEY_RUNTIME_NO_PROCESS_SPAWN   # hey_ios_tv's exact line
run_compile fail-closed                                  # -D omitted on purpose

# The object must not even REFERENCE a prohibited symbol: a guard that compiles but still emits the undefined fails at link on device.
if nm -u "$tmp/hey_runtime_tvos.o" 2>/dev/null \
   | grep -E '_(sigaltstack|posix_spawn|posix_spawn_file_actions_|posix_spawnattr_|execve|execvp|fork|vfork|system)$' >"$tmp/undef.txt"; then
  cat "$tmp/undef.txt" >&2
  echo "regression: tvOS runtime object references a prohibited symbol." >&2
  exit 1
fi
echo "tvos-prohibited-apis: half B ok — object clean, no prohibited symbol references"
echo "tvos-prohibited-apis ok"
