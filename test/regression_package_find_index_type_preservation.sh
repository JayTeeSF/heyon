#!/usr/bin/env sh
set -eu
HEY_RUN="${HEY_RUN:-$(CDPATH= cd -- "$(dirname -- "$0")/.." && pwd)/build/heyon}"

ROOT="$(CDPATH= cd -- "$(dirname -- "$0")/.." && pwd)"
WORK="${OUT:-$ROOT/build/regression-package-find-index-type-preservation}"
HEY="$ROOT/bin/heyon"
PIPELINE="${PIPELINE:-$ROOT/build/hey-selfc-pipeline-product}"
TOOLCHAIN="${TOOLCHAIN:-$ROOT/build/hey-toolchain}"

fail() {
  printf 'package find index type-preservation regression failed: %s\n' "$*" >&2
  exit 1
}

sha256_file() {
  if command -v shasum >/dev/null 2>&1; then
    shasum -a 256 "$1" | awk '{print $1}'
  elif command -v sha256sum >/dev/null 2>&1; then
    sha256sum "$1" | awk '{print $1}'
  else
    fail 'no SHA-256 command is available'
  fi
}

[ -x "$ROOT/build/hey-toolchain" ] || fail "missing toolchain: build/hey-toolchain (run make build/hey-toolchain)"
rm -rf "$WORK"
mkdir -p "$WORK/.hey/packages/header_find/1.0.0"


cat > "$WORK/helper.hey" <<'HEY'
fn header_value(raw)
  let at = find(raw, ':')
  if at < 1
    return ''
  end
  return slice(raw, at + 1, len(raw) - at - 1)
end
HEY

cat > "$WORK/same_source.hey" <<'HEY'
fn header_value(raw)
  let at = find(raw, ':')
  if at < 1
    return ''
  end
  return slice(raw, at + 1, len(raw) - at - 1)
end

program
  says header_value('Name:ok')
end
HEY

cat > "$WORK/.hey/packages/header_find/1.0.0/main.hey" <<'HEY'
module HeaderFind
  fn header_value(raw)
    let at = find(raw, ':')
    if at < 1
      return ''
    end
    return slice(raw, at + 1, len(raw) - at - 1)
  end
end
HEY

module_hash="$(sha256_file "$WORK/.hey/packages/header_find/1.0.0/main.hey")"
cat > "$WORK/.hey/packages/header_find/1.0.0/.hey-package-install.json" <<JSON
{"content_sha256":"$module_hash","file_sha256":{"main.hey":"$module_hash"},"install_version":1,"modules":{"main":"main.hey"},"name":"header_find","version":"1.0.0"}
JSON
cat > "$WORK/hey.lock.json" <<JSON
{"lock_version":1,"packages":{"header_find":{"content_sha256":"$module_hash","name":"header_find","version":"1.0.0"}}}
JSON
chmod 0444 "$WORK/.hey/packages/header_find/1.0.0/main.hey" \
  "$WORK/.hey/packages/header_find/1.0.0/.hey-package-install.json" \
  "$WORK/hey.lock.json"

cat > "$WORK/package_app.hey" <<'HEY'
import 'pkg:header_find@1.0.0/main'

program
  says HeaderFind.header_value('Name:ok')
end
HEY

run_env() {
  (
    cd "$WORK"
    HEY_ROOT="$ROOT" \
    HEY_STDLIB_PATH="$ROOT/stdlib" \
    HEY_PACKAGE_PATH="$WORK/.hey/packages" \
    HEY_LOCKFILE="$WORK/hey.lock.json" \
    "$@"
  )
}

same_source_run="$(run_env "$HEY_RUN" same_source.hey)"
[ "$same_source_run" = 'ok' ] || fail "same-source interpreter output was: $same_source_run"
package_run="$(run_env "$HEY_RUN" package_app.hey)"
[ "$package_run" = 'ok' ] || fail "package interpreter output was: $package_run"

# Original source admission owns identity; no statement tree/text-HIR bridge.
for base in same_source package_app; do
  run_env "$PIPELINE" resolve-source "$WORK/$base.hey" "$WORK/$base.resolved.json"
  run_env "$PIPELINE" emit-hir "$WORK/$base.resolved.json" "$WORK/$base.hir"
  run_env "$PIPELINE" compile-mir "$WORK/$base.hir" "$WORK/$base.mir"
  run_env "$PIPELINE" emit-llvm "$WORK/$base.mir" "$WORK/$base.ll"
  run_env "$TOOLCHAIN" link-ll "$WORK/$base.ll" -o "$WORK/$base"
  [ "$("$WORK/$base")" = 'ok' ] || fail "$base direct LLVM execution failed"
done
ruby - "$WORK/same_source.hir" "$WORK/package_app.hir" <<'RUBY_CHECK'
require 'json'
same_hir = JSON.parse(File.read(ARGV[0]))
pkg_hir = JSON.parse(File.read(ARGV[1]))
same_at = same_hir.fetch('bindings').find { |b| b['label'] == 'at' }
pkg_at = pkg_hir.fetch('bindings').find { |b| b['label'] == 'at' }
raise 'find result did not remain Int' unless same_at && pkg_at && pkg_at['semantic_type'] == same_at['semantic_type'] && pkg_at['semantic_type'].is_a?(Integer) && pkg_at['semantic_type'] != 12
raise 'string result type lost' unless pkg_hir.fetch('functions').any? { |f| f['result_type'] == 6 }
RUBY_CHECK
grep -Fq "let at = find(raw, ':')" "$WORK/.hey/packages/header_find/1.0.0/main.hey" || fail 'package fixture no longer uses ordinary find'
if grep -Eq 'Text\.find|value\.i64|parse_int|boxed' "$WORK/package_app.hey"; then
  fail 'application contains a type-conversion workaround'
fi

printf '%s\n' 'package find index type-preservation regression ok same_source_run=true same_source_direct_llvm=true package_run=true package_hir_typed=true package_mir_typed=true package_direct_llvm=true find_result_i64=true no_app_workaround=true'
