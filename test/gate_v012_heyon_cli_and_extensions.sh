#!/usr/bin/env sh
# Gate: Heyon v0.1.2 canonical `heyon` CLI + native `hey` symlink alias,
# first-class `.hey` / `.ehey` / `.heyx` / `.heymod` support + `.hey` transition
# read-compat, and slim-SDK hermetic `opt -O3` middle-end pass under strict `env -i`.
set -eu

ROOT="$(CDPATH= cd -- "$(dirname -- "$0")/.." && pwd)"
cd "$ROOT"

HEYON="$ROOT/bin/heyon"
JT="$ROOT/bin/hey"

fail() {
  echo "gate_v012_heyon_cli_and_extensions: FAIL: $*" >&2
  exit 1
}

[ -x "$HEYON" ] || fail "missing executable $HEYON"
[ -L "$JT" ] || fail "$JT must be a native OS symlink (not a wrapper script)"
[ "$(readlink "$JT")" = "heyon" ] || fail "$JT symlink target must be 'heyon' (got $(readlink "$JT"))"

VER="$(./bin/subcmds/heyon-version current 2>/dev/null || "$HEYON" --version)"

# 1. Version parity across heyon and jt
v_hey="$("$HEYON" --version)"
v_jt="$("$JT" --version)"
[ "$v_hey" = "$VER" ] || fail "heyon --version mismatch: expected $VER, got $v_hey"
[ "$v_jt" = "$VER" ] || fail "hey --version mismatch: expected $VER, got $v_jt"

WORK="$(mktemp -d "${TMPDIR:-/tmp}/heyon-v012.XXXXXX")"
trap 'rm -rf "$WORK"' EXIT

CACHE_DIR="$WORK/cache"
mkdir -p "$CACHE_DIR" "$WORK/app/views"

# 2. First-class .hey program importing a .hey module AND rendering an .ehey template
cat > "$WORK/app/math_helper.hey" <<'HEY'
module MathHelper
  exposes triple_plus
  fn triple_plus(n, k)
    return n * 3 + k
  end
end
HEY

cat > "$WORK/app/views/greeting.ehey" <<'EHEY'
Hello <%= name %>! Answer=<%= answer %>
EHEY

cat > "$WORK/app/main.hey" <<'HEY'
import './math_helper.hey'
import 'stdlib:Ehy'

program
  let ans = MathHelper.triple_plus(13, 3)
  let rendered = Ehy.render_file_with('views/greeting.ehey', {name: 'Heyon', answer: ans})
  says rendered
end
HEY

out_hey="$(cd "$WORK/app" && HEY_CACHE_HOME="$CACHE_DIR" "$HEYON" main.hey)"
case "$out_hey" in
  *"Hello Heyon! Answer=42"*) ;;
  *) fail "direct .hey + .ehey run mismatch: got '$out_hey'" ;;
esac

# Verify .heymod module cache files were emitted
ls "$CACHE_DIR/modules/"*.heymod >/dev/null 2>&1 || fail "expected .heymod cache files under $CACHE_DIR/modules"

# Build .hey with `hey build` and run compiled binary
(cd "$WORK/app" && HEY_CACHE_HOME="$CACHE_DIR" "$JT" build main.hey -o "$WORK/app/main_bin" >/dev/null)
out_bin="$("$WORK/app/main_bin")"
case "$out_bin" in
  *"Hello Heyon! Answer=42"*) ;;
  *) fail "hey build .hey binary output mismatch: got '$out_bin'" ;;
esac

# 3. Direct .hey execution works cleanly
cat > "$WORK/hello.hey" <<'HEY'
program
  says "hey-direct=ok"
end
HEY

out_direct="$("$HEYON" "$WORK/hello.hey")"
[ "$out_direct" = "hey-direct=ok" ] || fail "direct .hey run failed: got '$out_direct'"

# 4. Slim SDK hermetic verification under strict env -i (ZERO clang on PATH)
os_s="$(uname -s)"
arch_s="$(uname -m)"
plat=""
case "$os_s:$arch_s" in
  Darwin:arm64) plat="darwin-arm64" ;;
  Darwin:x86_64) plat="darwin-x64" ;;
  Linux:x86_64|Linux:amd64) plat="linux-x64" ;;
  Linux:arm64|Linux:aarch64) plat="linux-arm64" ;;
esac

ARCHIVE="$ROOT/dist/heyon-${VER}-${plat}-slim.tar.gz"
if [ -n "$plat" ] && [ -f "$ARCHIVE" ]; then
  SDK_EXTRACT="$WORK/sdk_extract"
  mkdir -p "$SDK_EXTRACT" "$WORK/sdk_home" "$WORK/sdk_tmp"
  tar -xzf "$ARCHIVE" -C "$SDK_EXTRACT"
  SDK_ROOT="$SDK_EXTRACT/heyon-${VER}-${plat}"
  [ -d "$SDK_ROOT" ] || fail "slim archive missing top-level heyon-${VER}-${plat}"
  [ -x "$SDK_ROOT/bin/heyon" ] || fail "slim SDK missing bin/heyon"
  [ -L "$SDK_ROOT/bin/hey" ] || fail "slim SDK bin/hey must be a native symlink"
  [ "$(readlink "$SDK_ROOT/bin/hey")" = "heyon" ] || fail "slim SDK bin/hey must target heyon"
  [ -x "$SDK_ROOT/libexec/hey/codegen/bin/opt" ] || fail "slim SDK missing bundled opt binary"

  # Hermetic opt --version with empty PATH
  env -i PATH=/nonexistent "$SDK_ROOT/libexec/hey/codegen/bin/opt" --version >/dev/null || fail "slim SDK opt --version failed under empty PATH"

  # Strict env -i PATH containing ONLY the extracted SDK bin dir (ZERO clang, ZERO /usr/bin)
  SDK_BIN="$SDK_ROOT/bin"
  sv_hey="$(env -i HOME="$WORK/sdk_home" TMPDIR="$WORK/sdk_tmp" PATH="$SDK_BIN" "$SDK_BIN/heyon" --version)"
  sv_jt="$(env -i HOME="$WORK/sdk_home" TMPDIR="$WORK/sdk_tmp" PATH="$SDK_BIN" "$SDK_BIN/hey" --version)"
  [ "$sv_hey" = "$VER" ] || fail "slim SDK heyon --version mismatch: $sv_hey"
  [ "$sv_jt" = "$VER" ] || fail "slim SDK hey --version mismatch: $sv_jt"

  # Doctor READY + codegen_opt=ready + clang_required=false
  doc_out="$(env -i HOME="$WORK/sdk_home" TMPDIR="$WORK/sdk_tmp" PATH="$SDK_BIN" "$SDK_BIN/heyon" doctor)"
  echo "$doc_out" | grep -q "status=READY" || { echo "$doc_out" >&2; fail "slim SDK doctor not READY"; }
  echo "$doc_out" | grep -q "codegen_opt=ready" || { echo "$doc_out" >&2; fail "slim SDK doctor missing codegen_opt=ready"; }
  echo "$doc_out" | grep -q "clang_required=false" || { echo "$doc_out" >&2; fail "slim SDK doctor missing clang_required=false"; }

  # Build --release proving opt -O3 ran under strict env -i (ZERO clang)
  cat > "$WORK/opt_probe.hey" <<'HEY'
fn compute(n)
  let acc = 0
  let i = 0
  while i < n
    set acc = acc + i
    set i = i + 1
  end
  return acc
end

program
  says "sum=" + to_s(compute(100))
end
HEY

  opt_err="$WORK/opt_trace.err"
  env -i HOME="$WORK/sdk_home" TMPDIR="$WORK/sdk_tmp" PATH="$SDK_BIN" \
    "$SDK_BIN/heyon" build --release "$WORK/opt_probe.hey" -o "$WORK/opt_probe_bin" 2>"$opt_err" || {
      cat "$opt_err" >&2
      fail "slim SDK heyon build --release failed under strict env -i"
    }
  grep -q '"opt"' "$SDK_ROOT/lib/hey/toolchain/CODEGEN-SDK.json" || fail "CODEGEN-SDK.json missing opt entry"
  opt_run="$(env -i HOME="$WORK/sdk_home" TMPDIR="$WORK/sdk_tmp" PATH="$SDK_BIN" "$WORK/opt_probe_bin")"
  [ "$opt_run" = "sum=4950" ] || fail "opt -O3 compiled binary output mismatch: '$opt_run'"

  # Differential proof that bundled opt -O3 actually ran and transformed the IR before llc:
  # Temporarily move bundled opt aside in the extracted temp SDK and verify --release produces different code.
  mv "$SDK_ROOT/libexec/hey/codegen/bin/opt" "$WORK/opt_saved"
  env -i HOME="$WORK/sdk_home" TMPDIR="$WORK/sdk_tmp" PATH="$SDK_BIN" \
    "$SDK_BIN/heyon" build --release "$WORK/opt_probe.hey" -o "$WORK/no_opt_probe_bin" 2>"$WORK/no_opt.err" || {
      mv "$WORK/opt_saved" "$SDK_ROOT/libexec/hey/codegen/bin/opt"
      cat "$WORK/no_opt.err" >&2
      fail "slim SDK fallback llc-only build failed"
    }
  mv "$WORK/opt_saved" "$SDK_ROOT/libexec/hey/codegen/bin/opt"
  if cmp -s "$WORK/opt_probe_bin" "$WORK/no_opt_probe_bin"; then
    fail "slim SDK --release binary identical with and without opt; opt -O3 did not transform IR"
  fi

  # Interactive REPL (-i -q) under strict env -i
  repl_out="$(printf '1 + 2 * 20\n:quit\n' | env -i HOME="$WORK/sdk_home" TMPDIR="$WORK/sdk_tmp" PATH="$SDK_BIN" "$SDK_BIN/heyon" -i -q)"
  echo "$repl_out" | grep -q "41" || { echo "$repl_out" >&2; fail "slim SDK heyon -i -q failed"; }

  # Crypto.argon2id under strict env -i
  cat > "$WORK/argon_probe.hey" <<'HEY'
import 'stdlib:Crypto'

program
  let salt = Crypto.random_bytes(16)
  if !salt.ok
    fail 'random_bytes failed'
  end
  let h = Crypto.argon2id('heyon-secret', {salt: salt.value, m: 8192, t: 1, p: 1, length: 32})
  if h.ok and len(h.value) == 32
    says 'argon2id=ok'
  else
    fail 'argon2id failed'
  end
end
HEY
  argon_out="$(env -i HOME="$WORK/sdk_home" TMPDIR="$WORK/sdk_tmp" PATH="$SDK_BIN" "$SDK_BIN/heyon" "$WORK/argon_probe.hey")"
  [ "$argon_out" = "argon2id=ok" ] || fail "slim SDK Crypto.argon2id failed: '$argon_out'"

  # stdlib:Tensor (Tensor.softmax -> _expf) compile+link+run under strict env -i (ZERO clang)
  cat > "$WORK/tensor_softmax_probe.hey" <<'HEY'
import 'stdlib:Tensor'

program
  let t32 = Tensor.from_array_with([1.0, 2.0, 3.0], [3], 'f32', 'cpu')
  let s32 = Tensor.softmax(t32)
  let v32 = Tensor.to_flat_array(s32)
  let total = v32[0] + v32[1] + v32[2]
  if total > 0.999 and total < 1.001 and v32[2] > v32[1] and v32[1] > v32[0]
    says 'tensor_softmax=ok'
  else
    fail 'tensor softmax out of range'
  end
end
HEY
  tensor_err="$WORK/tensor_softmax.err"
  env -i HOME="$WORK/sdk_home" TMPDIR="$WORK/sdk_tmp" PATH="$SDK_BIN" \
    "$SDK_BIN/heyon" build --release "$WORK/tensor_softmax_probe.hey" -o "$WORK/tensor_softmax_bin" 2>"$tensor_err" || {
      cat "$tensor_err" >&2
      fail "slim SDK Tensor.softmax build --release failed under strict env -i"
    }
  tensor_out="$(env -i HOME="$WORK/sdk_home" TMPDIR="$WORK/sdk_tmp" PATH="$SDK_BIN" "$WORK/tensor_softmax_bin")"
  [ "$tensor_out" = "tensor_softmax=ok" ] || fail "slim SDK Tensor.softmax binary output mismatch: '$tensor_out'"

  # Slim SDK CLI subcommands from outside the source repo under strict env -i
  (cd "$WORK" && env -i HOME="$WORK/sdk_home" TMPDIR="$WORK/sdk_tmp" PATH="$SDK_BIN" \
    "$SDK_BIN/heyon" package init hello_slim --path "$WORK/hello_slim" >/dev/null) \
    || fail "slim SDK heyon package init failed under strict env -i"
  grep -q '"registry": "https://www.heyon.dev/packages/registry-v1.json"' "$WORK/hello_slim/hey-package.json" \
    || fail "slim SDK package init hey-package.json missing default registry URL"
  env -i HOME="$WORK/sdk_home" TMPDIR="$WORK/sdk_tmp" PATH="$SDK_BIN" \
    "$SDK_BIN/heyon" doc --list | grep -q "Packages.manifest" \
    || fail "slim SDK heyon doc --list failed under strict env -i"
  env -i HOME="$WORK/sdk_home" TMPDIR="$WORK/sdk_tmp" PATH="$SDK_BIN" \
    "$SDK_BIN/heyon" doc --reserved | grep -q "print" \
    || fail "slim SDK heyon doc --reserved failed under strict env -i"
  env -i HOME="$WORK/sdk_home" TMPDIR="$WORK/sdk_tmp" PATH="$SDK_BIN" \
    "$SDK_BIN/heyon" expressions | grep -q "." \
    || fail "slim SDK heyon expressions failed under strict env -i"
  env -i HOME="$WORK/sdk_home" TMPDIR="$WORK/sdk_tmp" PATH="$SDK_BIN:/usr/bin:/bin" \
    "$SDK_BIN/heyon" cache path | grep -q "cache_home=" \
    || fail "slim SDK heyon cache path failed"

  # Slim SDK offline registry override (both explicit --registry and HEYON_PACKAGE_REGISTRY env)
  mkdir -p "$WORK/offline_releases" "$WORK/offline_consumer_cli" "$WORK/offline_consumer_env"
  (cd "$WORK" && env -i HOME="$WORK/sdk_home" TMPDIR="$WORK/sdk_tmp" PATH="$SDK_BIN" \
    "$SDK_BIN/heyon" package pack "$WORK/hello_slim" --out "$WORK/offline_releases" >/dev/null) \
    || fail "slim SDK package pack failed under strict env -i"
  ruby - "$WORK/offline_releases" "$WORK/offline_registry.json" <<'RUBY'
require 'json'
require 'digest'
rel_dir, out_path = ARGV
rel_path = File.join(rel_dir, 'hello_slim-0.1.0.release.json')
zip_path = File.join(rel_dir, 'hello_slim-0.1.0.zip')
rel = JSON.parse(File.read(rel_path))
reg = {
  'registry_version' => 1,
  'packages' => {
    'hello_slim' => {
      '0.1.0' => {
        'release' => rel_path,
        'release_sha256' => Digest::SHA256.file(rel_path).hexdigest,
        'archive' => zip_path,
        'archive_sha256' => rel.fetch('archive_sha256'),
        'manifest_sha256' => rel.fetch('manifest_sha256'),
        'content_sha256' => rel.fetch('content_sha256')
      }
    }
  }
}
File.write(out_path, JSON.generate(reg) + "\n")
RUBY
  for cdir in "$WORK/offline_consumer_cli" "$WORK/offline_consumer_env"; do
    cat > "$cdir/hey-package.json" <<'JSON'
{"manifest_version":2,"name":"offline_consumer","version":"0.1.0","dependencies":{"hello_slim":"0.1.0"}}
JSON
  done
  (cd "$WORK/offline_consumer_cli" && env -i HOME="$WORK/sdk_home" TMPDIR="$WORK/sdk_tmp" PATH="$SDK_BIN" \
    "$SDK_BIN/heyon" package ensure --project . --update-lock --registry "$WORK/offline_registry.json" >/dev/null) \
    || fail "slim SDK explicit --registry offline ensure failed"
  (cd "$WORK/offline_consumer_env" && env -i HOME="$WORK/sdk_home" TMPDIR="$WORK/sdk_tmp" PATH="$SDK_BIN" \
    HEYON_PACKAGE_REGISTRY="$WORK/offline_registry.json" \
    "$SDK_BIN/heyon" package ensure --project . --update-lock >/dev/null) \
    || fail "slim SDK HEYON_PACKAGE_REGISTRY env override offline ensure failed"

  echo "gate_v012_heyon_cli_and_extensions: PASS (ver=$VER, .hey/.ehey/.heymod + .hey compat + slim-SDK opt -O3 + Tensor.softmax + REPL + argon2id + package init/offline-registry verified)"
else
  echo "gate_v012_heyon_cli_and_extensions: PASS (ver=$VER, .hey/.ehey/.heymod + .hey compat verified; slim archive not present at $ARCHIVE)"
fi
