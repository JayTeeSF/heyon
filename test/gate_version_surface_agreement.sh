#!/usr/bin/env sh
# THE TWO REQUIRED VERSION SURFACES MUST AGREE, AND THE AGREEMENT MUST BE CHECKED WITHOUT A BUILD.
#
# CONTRACT: `specs/language/980_boxed_version_surface.jyt` pins, as literal text, the exact five
# lines `stdlib/Version.jyt` makes the compiler print -- current, current_tag, next, next_tag,
# c_define. Those two files are the REQUIRED version surfaces, and
# a bump that lands one without the other stamps two compilers with the same version.
#
# WHY IT IS CHECKED HERE AND NOT BY SPEC 980 ITSELF. Spec 980 is a language spec; `make test` does
# not run `language-specs`, so a 563a-vs-571a disagreement survived EIGHT consecutive bumps
# (23 commits) without one red anywhere. The version bumps for those eight rewrote only
# stdlib/Version.jyt, because the bump tool was being worked around by hand rather than run.
#
# WHY THE EXISTING VERSION CHECKS CANNOT CATCH IT. `make version-smoke` compares everything against
# $(VERSION), and $(VERSION) is itself `./bin/subcmds/jayotee-version current` -- read out of
# stdlib/Version.jyt. `hey_version_check` compares the Hey tool's answer to a shell parse of that
# same file. Both are self-referential: they prove the compiler agrees with the file it was built
# from, which is true no matter how far spec 980 has drifted.
#
# This gate therefore reads the FILE, never the built compiler -- the compiler is downstream of the
# thing under test -- and it reuses bin/lib/jyt-version-lib's parser rather than adding a second
# one, because a shell twin of the version parser is the drift this repo has already paid for once.
#
# The commit-distance receipt below is deliberately NON-FAILING. No gate can know when a "set of
# functionality" starts, so asserting a commit budget would red every unrelated landing and get the
# gate deleted. It reports a MEASURED number instead of restating one, so the distance is in front
# of whoever runs `make test` on the run it starts to matter.
set -eu
ROOT="$(CDPATH= cd -- "$(dirname -- "$0")/.." && pwd)"
cd "$ROOT"

VERSION_FILE="stdlib/Version.jyt"
SPEC_FILE="specs/language/980_boxed_version_surface.jyt"

for f in "$VERSION_FILE" "$SPEC_FILE" bin/lib/jyt-version-lib; do
  if [ ! -f "$f" ]; then
    printf 'gate_version_surface_agreement: FAIL - %s is missing\n' "$f" >&2
    exit 1
  fi
done

. "$ROOT/bin/lib/jyt-version-lib"

current="$(hey_version_current_fallback "$ROOT")" || {
  printf 'gate_version_surface_agreement: FAIL - could not parse a version out of %s\n' "$VERSION_FILE" >&2
  exit 1
}
next="$(hey_version_next_fallback "$current")"

# Literal backslash-n and backslash-quote: the spec pins the compiler's stdout as SOURCE TEXT.
expected="$(printf 'expect stdout "%s\\nv%s\\n%s\\nv%s\\n-DHEY_VERSION=\\"%s\\"\\n"' \
  "$current" "$current" "$next" "$next" "$current")"

if ! grep -Fq -- "$expected" "$SPEC_FILE"; then
  {
    printf 'gate_version_surface_agreement: FAIL - the two REQUIRED version surfaces disagree.\n\n'
    printf '  %s reports:  %s\n' "$VERSION_FILE" "$current"
    printf '  %s pins:\n' "$SPEC_FILE"
    grep -n 'expect stdout' "$SPEC_FILE" | sed 's/^/    /'
    printf '\n  expected that pin to be:\n    %s\n\n' "$expected"
    printf '  Update both stdlib/Version.jyt and specs/language/980_boxed_version_surface.jyt together.\n'
  } >&2
  exit 1
fi

printf 'gate_version_surface_agreement: OK - %s and spec 980 both pin %s (next %s)\n' \
  "$VERSION_FILE" "$current" "$next"

if git rev-parse --git-dir >/dev/null 2>&1; then
  stamped="$(git log -1 --format=%H -- "$VERSION_FILE" 2>/dev/null || true)"
  if [ -n "$stamped" ]; then
    all="$(git rev-list --count "$stamped"..HEAD 2>/dev/null || echo '?')"
    src="$(git rev-list --count "$stamped"..HEAD -- compiler stdlib runtime tools 2>/dev/null || echo '?')"
    printf 'gate_version_surface_agreement: %s has been the open version for %s commits (%s of them touching compiler sources).\n' \
      "$current" "$all" "$src"
    if [ "$src" != "0" ] && [ "$src" != "?" ]; then
      printf 'gate_version_surface_agreement: a version is opened when a set of functionality STARTS, not stamped on once it has landed.\n'
    fi
  fi
fi

