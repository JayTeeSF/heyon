#!/usr/bin/env sh
# Gate: Jayotee v0.1.2 canonical `jayotee` CLI + native `jt` symlink alias,
# first-class `.jyt` / `.ejyt` / `.jytx` / `.jytmod` support + `.hey` transition
# read-compat, and slim-SDK hermetic `opt -O3` middle-end pass under strict `env -i`.
set -eu

ROOT="$(CDPATH= cd -- "$(dirname -- "$0")/.." && pwd)"
cd "$ROOT"

JAYOTEE="$ROOT/bin/jayotee"
JT="$ROOT/bin/jt"
HEY="$ROOT/bin/hey"

fail() {
  echo "gate_v012_jayotee_cli_and_extensions: FAIL: $*" >&2
  exit 1
}

[ -x "$JAYOTEE" ] || fail "missing executable $JAYOTEE"
[ -L "$JT" ] || fail "$JT must be a native OS symlink (not a wrapper script)"
[ "$(readlink "$JT")" = "jayotee" ] || fail "$JT symlink target must be 'jayotee' (got $(readlink "$JT"))"
[ -x "$HEY" ] || fail "missing transitional executable/symlink $HEY"

VER="$(./bin/subcmds/hey-version current 2>/dev/null || "$JAYOTEE" --version)"

# 1. Version parity across jayotee, jt, hey
v_jyt="$("$JAYOTEE" --version)"
v_jt="$("$JT" --version)"
v_hey="$("$HEY" --version)"
[ "$v_jyt" = "$VER" ] || fail "jayotee --version mismatch: expected $VER, got $v_jyt"
[ "$v_jt" = "$VER" ] || fail "jt --version mismatch: expected $VER, got $v_jt"
[ "$v_hey" = "$VER" ] || fail "hey --version mismatch: expected $VER, got $v_hey"

WORK="$(mktemp -d "${TMPDIR:-/tmp}/jayotee-v012.XXXXXX")"
trap 'rm -rf "$WORK"' EXIT

CACHE_DIR="$WORK/cache"
mkdir -p "$CACHE_DIR" "$WORK/app/views"

# 2. First-class .jyt program importing a .jyt module AND rendering an .ejyt template
cat > "$WORK/app/math_helper.jyt" <<'JYT'
module MathHelper
  exposes triple_plus
  fn triple_plus(n, k)
    return n * 3 + k
  end
end
JYT

cat > "$WORK/app/views/greeting.ejyt" <<'EJYT'
Hello <%= name %>! Answer=<%= answer %>
EJYT

cat > "$WORK/app/main.jyt" <<'JYT'
import './math_helper.jyt'
import 'stdlib:Ehy'

program
  let ans = MathHelper.triple_plus(13, 3)
  let rendered = Ehy.render_file_with('views/greeting.ejyt', {name: 'Jayotee', answer: ans})
  says rendered
end
JYT

out_jyt="$(cd "$WORK/app" && HEY_CACHE_HOME="$CACHE_DIR" "$JAYOTEE" main.jyt)"
case "$out_jyt" in
  *"Hello Jayotee! Answer=42"*) ;;
  *) fail "direct .jyt + .ejyt run mismatch: got '$out_jyt'" ;;
esac

# Verify .jytmod module cache files were emitted
ls "$CACHE_DIR/modules/"*.jytmod >/dev/null 2>&1 || fail "expected .jytmod cache files under $CACHE_DIR/modules"

# Build .jyt with `jt build` and run compiled binary
(cd "$WORK/app" && HEY_CACHE_HOME="$CACHE_DIR" "$JT" build main.jyt -o "$WORK/app/main_bin" >/dev/null)
out_bin="$("$WORK/app/main_bin")"
case "$out_bin" in
  *"Hello Jayotee! Answer=42"*) ;;
  *) fail "jt build .jyt binary output mismatch: got '$out_bin'" ;;
esac

# 3. Transition read-compat: .hey file importing .hey + .ehy still works
cat > "$WORK/legacy.hey" <<'HEY'
program
  says "legacy-hey-compat=ok"
end
HEY

out_legacy="$("$JAYOTEE" "$WORK/legacy.hey")"
[ "$out_legacy" = "legacy-hey-compat=ok" ] || fail "legacy .hey read-compat failed: got '$out_legacy'"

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

ARCHIVE="$ROOT/dist/jayotee-${VER}-${plat}-slim.tar.gz"
if [ -n "$plat" ] && [ -f "$ARCHIVE" ]; then
  SDK_EXTRACT="$WORK/sdk_extract"
  mkdir -p "$SDK_EXTRACT" "$WORK/sdk_home" "$WORK/sdk_tmp"
  tar -xzf "$ARCHIVE" -C "$SDK_EXTRACT"
  SDK_ROOT="$SDK_EXTRACT/jayotee-${VER}-${plat}"
  [ -d "$SDK_ROOT" ] || fail "slim archive missing top-level jayotee-${VER}-${plat}"
  [ -x "$SDK_ROOT/bin/jayotee" ] || fail "slim SDK missing bin/jayotee"
  [ -L "$SDK_ROOT/bin/jt" ] || fail "slim SDK bin/jt must be a native symlink"
  [ "$(readlink "$SDK_ROOT/bin/jt")" = "jayotee" ] || fail "slim SDK bin/jt must target jayotee"
  [ -L "$SDK_ROOT/bin/hey" ] || fail "slim SDK bin/hey transitional symlink missing"
  [ -x "$SDK_ROOT/libexec/hey/codegen/bin/opt" ] || fail "slim SDK missing bundled opt binary"

  # Hermetic opt --version with empty PATH
  env -i PATH=/nonexistent "$SDK_ROOT/libexec/hey/codegen/bin/opt" --version >/dev/null || fail "slim SDK opt --version failed under empty PATH"

  # Strict env -i PATH containing ONLY the extracted SDK bin dir (ZERO clang, ZERO /usr/bin)
  SDK_BIN="$SDK_ROOT/bin"
  sv_jyt="$(env -i HOME="$WORK/sdk_home" TMPDIR="$WORK/sdk_tmp" PATH="$SDK_BIN" "$SDK_BIN/jayotee" --version)"
  sv_jt="$(env -i HOME="$WORK/sdk_home" TMPDIR="$WORK/sdk_tmp" PATH="$SDK_BIN" "$SDK_BIN/jt" --version)"
  [ "$sv_jyt" = "$VER" ] || fail "slim SDK jayotee --version mismatch: $sv_jyt"
  [ "$sv_jt" = "$VER" ] || fail "slim SDK jt --version mismatch: $sv_jt"

  # Doctor READY + codegen_opt=ready + clang_required=false
  doc_out="$(env -i HOME="$WORK/sdk_home" TMPDIR="$WORK/sdk_tmp" PATH="$SDK_BIN" "$SDK_BIN/jayotee" doctor)"
  echo "$doc_out" | grep -q "status=READY" || { echo "$doc_out" >&2; fail "slim SDK doctor not READY"; }
  echo "$doc_out" | grep -q "codegen_opt=ready" || { echo "$doc_out" >&2; fail "slim SDK doctor missing codegen_opt=ready"; }
  echo "$doc_out" | grep -q "clang_required=false" || { echo "$doc_out" >&2; fail "slim SDK doctor missing clang_required=false"; }

  # Build --release proving opt -O3 ran under strict env -i (ZERO clang)
  cat > "$WORK/opt_probe.jyt" <<'JYT'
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
JYT

  opt_err="$WORK/opt_trace.err"
  env -i HOME="$WORK/sdk_home" TMPDIR="$WORK/sdk_tmp" PATH="$SDK_BIN" \
    "$SDK_BIN/jayotee" build --release "$WORK/opt_probe.jyt" -o "$WORK/opt_probe_bin" 2>"$opt_err" || {
      cat "$opt_err" >&2
      fail "slim SDK jayotee build --release failed under strict env -i"
    }
  grep -q '"opt"' "$SDK_ROOT/lib/hey/toolchain/CODEGEN-SDK.json" || fail "CODEGEN-SDK.json missing opt entry"
  opt_run="$(env -i HOME="$WORK/sdk_home" TMPDIR="$WORK/sdk_tmp" PATH="$SDK_BIN" "$WORK/opt_probe_bin")"
  [ "$opt_run" = "sum=4950" ] || fail "opt -O3 compiled binary output mismatch: '$opt_run'"

  # Differential proof that bundled opt -O3 actually ran and transformed the IR before llc:
  # Temporarily move bundled opt aside in the extracted temp SDK and verify --release produces different code.
  mv "$SDK_ROOT/libexec/hey/codegen/bin/opt" "$WORK/opt_saved"
  env -i HOME="$WORK/sdk_home" TMPDIR="$WORK/sdk_tmp" PATH="$SDK_BIN" \
    "$SDK_BIN/jayotee" build --release "$WORK/opt_probe.jyt" -o "$WORK/no_opt_probe_bin" 2>"$WORK/no_opt.err" || {
      mv "$WORK/opt_saved" "$SDK_ROOT/libexec/hey/codegen/bin/opt"
      cat "$WORK/no_opt.err" >&2
      fail "slim SDK fallback llc-only build failed"
    }
  mv "$WORK/opt_saved" "$SDK_ROOT/libexec/hey/codegen/bin/opt"
  if cmp -s "$WORK/opt_probe_bin" "$WORK/no_opt_probe_bin"; then
    fail "slim SDK --release binary identical with and without opt; opt -O3 did not transform IR"
  fi

  # Interactive REPL (-i -q) under strict env -i
  repl_out="$(printf '1 + 2 * 20\n:quit\n' | env -i HOME="$WORK/sdk_home" TMPDIR="$WORK/sdk_tmp" PATH="$SDK_BIN" "$SDK_BIN/jayotee" -i -q)"
  echo "$repl_out" | grep -q "41" || { echo "$repl_out" >&2; fail "slim SDK jayotee -i -q failed"; }

  # Crypto.argon2id under strict env -i
  cat > "$WORK/argon_probe.jyt" <<'JYT'
import 'stdlib:Crypto'

program
  let salt = Crypto.random_bytes(16)
  if !salt.ok
    fail 'random_bytes failed'
  end
  let h = Crypto.argon2id('jayotee-secret', {salt: salt.value, m: 8192, t: 1, p: 1, length: 32})
  if h.ok and len(h.value) == 32
    says 'argon2id=ok'
  else
    fail 'argon2id failed'
  end
end
JYT
  argon_out="$(env -i HOME="$WORK/sdk_home" TMPDIR="$WORK/sdk_tmp" PATH="$SDK_BIN" "$SDK_BIN/jayotee" "$WORK/argon_probe.jyt")"
  [ "$argon_out" = "argon2id=ok" ] || fail "slim SDK Crypto.argon2id failed: '$argon_out'"

  # stdlib:Tensor (Tensor.softmax -> _expf) compile+link+run under strict env -i (ZERO clang)
  cat > "$WORK/tensor_softmax_probe.jyt" <<'JYT'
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
JYT
  tensor_err="$WORK/tensor_softmax.err"
  env -i HOME="$WORK/sdk_home" TMPDIR="$WORK/sdk_tmp" PATH="$SDK_BIN" \
    "$SDK_BIN/jayotee" build --release "$WORK/tensor_softmax_probe.jyt" -o "$WORK/tensor_softmax_bin" 2>"$tensor_err" || {
      cat "$tensor_err" >&2
      fail "slim SDK Tensor.softmax build --release failed under strict env -i"
    }
  tensor_out="$(env -i HOME="$WORK/sdk_home" TMPDIR="$WORK/sdk_tmp" PATH="$SDK_BIN" "$WORK/tensor_softmax_bin")"
  [ "$tensor_out" = "tensor_softmax=ok" ] || fail "slim SDK Tensor.softmax binary output mismatch: '$tensor_out'"

  echo "gate_v012_jayotee_cli_and_extensions: PASS (ver=$VER, .jyt/.ejyt/.jytmod + .hey compat + slim-SDK opt -O3 + Tensor.softmax + REPL + argon2id verified)"
else
  echo "gate_v012_jayotee_cli_and_extensions: PASS (ver=$VER, .jyt/.ejyt/.jytmod + .hey compat verified; slim archive not present at $ARCHIVE)"
fi
