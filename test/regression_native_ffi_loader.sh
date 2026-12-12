#!/bin/sh
set -eu
ROOT=$(CDPATH= cd -- "$(dirname -- "$0")/.." && pwd)
cd "$ROOT"

tmp=$(mktemp -d)
trap 'rm -rf "$tmp"' EXIT HUP INT TERM
out="$tmp/generated"

./bin/jayotee native \
  --manifest test/fixtures/native/math/jyt.native.json \
  --out "$out" \
  --target host > "$tmp/generate.out"

case "$(uname -s)" in
  Darwin)
    library="$tmp/libnative_math.dylib"
    cc -dynamiclib -fPIC -std=c11 -Wall -Wextra -Werror \
      -I"$out" -Itest/fixtures/native/math \
      "$out/native_math_ffi.c" test/fixtures/native/math/native_math.c \
      -o "$library"
    ;;
  Linux)
    library="$tmp/libnative_math.so"
    cc -shared -fPIC -std=c11 -Wall -Wextra -Werror \
      -I"$out" -Itest/fixtures/native/math \
      "$out/native_math_ffi.c" test/fixtures/native/math/native_math.c \
      -o "$library"
    ;;
  *)
    echo "native FFI loader regression unsupported on host: $(uname -s)" >&2
    exit 1
    ;;
esac

cat > "$tmp/native_loader.jyt" <<HEY
import 'stdlib:Native'

program
  let missing = Native.open('$library', 'missing_descriptor')
  says missing.code

  let opened = Native.open('$library', 'jyt_native_native_math_extension_v1')
  says opened.ok
  says opened.value.package
  says opened.value.abi_version

  let handle = opened.value.handle
  let status = Native.status(handle)
  says status.value.function_count

  let added = Native.call(handle, 'add_i64', [20, 22])
  says added.value

  let rejected = Native.call(handle, 'scale_i64', [7, 6])
  says rejected.code

  let scaled = Native.call_blocking(handle, 'scale_i64', [7, 6])
  says scaled.value

  says Native.close(handle).ok
  says Native.call(handle, 'add_i64', [1, 1]).code
end
HEY

cat > "$tmp/expected.out" <<'OUT'
native_descriptor_missing
true
native_math
2
2
42
native_call_blocking
42
true
native_handle_closed
OUT

./bin/jayotee "$tmp/native_loader.jyt" > "$tmp/interpreter.out"
cmp "$tmp/expected.out" "$tmp/interpreter.out"

# The native-C lane is gone: stage0 lane retired: stage 0 deleted.

# FAIL CLOSED: the Hey LLVM path must lower every Native.* call itself. With the legacy fallback
# allowed this line passed while Native.call/Native.call_blocking still reached the runtime through a
# stdlib sidecar in another process ("native extension handle is not open" in real binaries).
./bin/jayotee build "$tmp/native_loader.jyt" -o "$tmp/native-loader-llvm" > "$tmp/llvm-build.out"
"$tmp/native-loader-llvm" > "$tmp/llvm.out"
cmp "$tmp/expected.out" "$tmp/llvm.out"

printf 'native FFI loader regression ok abi=2 interpreter=42 llvm=42 stage0=retired blocking_guarded=true close_guarded=true descriptor_guarded=true\n'
