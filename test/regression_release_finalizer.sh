#!/usr/bin/env sh
set -eu
ROOT=$(CDPATH= cd -- "$(dirname -- "$0")/.." && pwd)
work=$(mktemp -d "${TMPDIR:-/tmp}/hey-release-finalizer-regression.XXXXXX")
trap 'rm -rf "$work"' EXIT HUP INT TERM
make_repo() {
  repo=$1
  mkdir -p "$repo/bin/lib" "$repo/libexec" "$repo/stdlib" "$repo/tools" "$repo/build"
  cp "$ROOT/bin/lib/hey-version-lib" "$repo/bin/lib/hey-version-lib"
  cp "$ROOT/libexec/hey-finalize-release" "$repo/libexec/hey-finalize-release"
  cp "$ROOT/tools/hey_finalize_release.hey" "$repo/tools/hey_finalize_release.hey"
  chmod 0755 "$repo/libexec/hey-finalize-release"
  printf 'build/\n' > "$repo/.gitignore"
  cat > "$repo/stdlib/Version.hey" <<'HEY'
module Version
  fn current()
    return '0.99.382a'
  end
end
HEY
  git -C "$repo" init -q
  git -C "$repo" config user.name Test
  git -C "$repo" config user.email test@example.com
  git -C "$repo" add -A
  git -C "$repo" commit -q -m 'WIP: checkpoint v0.99.382a (KNOWN BUGS)'
}
pass="$work/pass"
make_repo "$pass"
cat > "$work/fake-pass.sh" <<'SH2'
#!/usr/bin/env sh
set -eu
mkdir -p build
printf '0\n' > build/hey-finalize-status
printf 'HEY RELEASE VERIFICATION PASSED\n'
SH2
chmod 0755 "$work/fake-pass.sh"
(cd "$pass" && PATH="$ROOT/bin:$PATH" HEY_FINALIZE_VERIFY_COMMAND="$work/fake-pass.sh" ./libexec/hey-finalize-release >/dev/null)
case "$(git -C "$pass" log -1 --pretty=%s)" in 'Release v0.99.382a:'*) ;; *) echo 'release finalizer did not amend successful WIP' >&2; exit 1 ;; esac
[ -z "$(git -C "$pass" status --short)" ]

fail="$work/fail"
make_repo "$fail"
base=$(git -C "$fail" rev-parse HEAD)
cat > "$work/fake-fail.sh" <<'SH2'
#!/usr/bin/env sh
set -eu
mkdir -p build
printf '23\n' > build/hey-finalize-status
printf 'verification failed\n'
exit 23
SH2
chmod 0755 "$work/fake-fail.sh"
set +e
(cd "$fail" && PATH="$ROOT/bin:$PATH" HEY_FINALIZE_VERIFY_COMMAND="$work/fake-fail.sh" ./libexec/hey-finalize-release >/dev/null 2>&1)
status=$?
set -e
[ "$status" -ne 0 ]
[ "$(git -C "$fail" rev-parse HEAD)" = "$base" ]
[ "$(git -C "$fail" log -1 --pretty=%s)" = 'WIP: checkpoint v0.99.382a (KNOWN BUGS)' ]
printf 'release finalizer regression ok success_amends=true failure_preserves=true promotion_required=true\n'
