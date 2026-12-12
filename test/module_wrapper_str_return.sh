#!/usr/bin/env sh
# A module function delegating to a bare top-level function must preserve a raw `str` return.
#
#   module M
#     fn wrapped(v: str) -> str
#       return inner_value(v)        <- BARE, unqualified
#     end
#   end
#   fn inner_value(v: str) -> str
#     return Text.trim(v)
#   end
#
# This end-to-end contract compares the interpreter and compiled product so a backend return-kind
# regression cannot hide behind a cached parser tree.
set -eu
HEY_RUN="${HEY_RUN:-$(CDPATH= cd -- "$(dirname -- "$0")/.." && pwd)/build/jayotee}"
REPO_ROOT="$(CDPATH= cd -- "$(dirname -- "$0")/.." && pwd)"
cd "$REPO_ROOT"
HEY="$REPO_ROOT/bin/jayotee"
# A missing product compiler is a failure, never a skip.
[ -x "$REPO_ROOT/build/jyt-selfc" ] || { echo "module_wrapper_str_return=RED build/jyt-selfc is missing (run make build/jyt-selfc)" >&2; exit 1; }

WORK="$(mktemp -d "${TMPDIR:-/tmp}/hey-modwrap.XXXXXX")"
trap 'rm -rf "$WORK"' EXIT INT TERM

cat > "$WORK/probe.jyt" <<'HEY'
import 'stdlib:Text'
fn inner_value(v)
  return Text.trim(v)
end
module M
  fn wrapped(v)
    return inner_value(v)
  end
end
program
  says M.wrapped("  padded  ")
end
HEY

interpreted="$("$HEY_RUN" "$WORK/probe.jyt" 2>/dev/null | tail -1)"
"$HEY" build "$WORK/probe.jyt" -o "$WORK/probe" >"$WORK/build.log" 2>&1 || {
  echo "module_wrapper_str_return: RED probe did not build" >&2; exit 1; }
compiled="$("$WORK/probe" 2>/dev/null | tail -1)"

# Both lanes answer the pinned transcript, not merely each other: two lanes that both lost the
# return (an empty line) would agree.
if [ "$interpreted" = padded ] && [ "$compiled" = padded ]; then
  echo "module_wrapper_str_return=PASS interpreted=[$interpreted] compiled=[$compiled]"
  exit 0
fi
echo "module_wrapper_str_return=RED interpreted=[$interpreted] compiled=[$compiled]" >&2
echo "  a module fn delegating to a bare top-level fn loses its str return when compiled" >&2
exit 1
