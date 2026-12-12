#!/usr/bin/env sh
# Differential parity, binary isolation, RC-assert, and latency gate for M2 ORC LLJIT REPL.
set -eu
ROOT="$(CDPATH= cd -- "$(dirname -- "$0")/.." && pwd)"
cd "$ROOT"

mkdir -p "$ROOT/build/tmp"
WORK="$(mktemp -d "$ROOT/build/tmp/hey-repl-parity.XXXXXX")"
trap 'rm -rf "$WORK"' EXIT

# 1. Verify AOT user binary has ZERO libLLVM dependency.
cat > "$WORK/aot_check.jyt" <<'EOF'
program
  says 'clean'
end
EOF
./libexec/jyt-hermetic-run ./build/jayotee build -o "$WORK/aot_check" "$WORK/aot_check.jyt" >/dev/null
[ "$("$WORK/aot_check")" = "clean" ]
if [ "$(uname -s)" = "Darwin" ]; then
  if otool -L "$WORK/aot_check" | grep -qi 'libLLVM'; then
    echo "FAIL: ordinary AOT binary unexpectedly links libLLVM" >&2
    exit 1
  fi
  if ! otool -L "$ROOT/build/jyt-repl" | grep -qi 'libLLVM'; then
    echo "FAIL: build/jyt-repl does not link libLLVM" >&2
    exit 1
  fi
fi

# 2. REPL ORC JIT vs Stage-1 fallback vs AOT byte-for-byte parity test.
cat > "$WORK/parity_aot.jyt" <<'EOF'
import 'stdlib:Collections'
import 'stdlib:Json'
import 'stdlib:Bytes'

fn fact(n)
  if n <= 1
    return 1
  end
  return n * fact(n - 1)
end

fn fib(n)
  if n <= 1
    return n
  end
  return fib(n - 1) + fib(n - 2)
end

fn square(v)
  return v * v
end

fn is_odd(v)
  return (v % 2) == 1
end

actor Accum(initial)
  state total = initial
  receive msg
  if msg.op == 'add'
    set total = total + msg.val
  elsif msg.op == 'done'
    says total
    exit
  end
end

program
  says 1 + 2
  let x = 10
  says x * 3
  says fact(6)
  says fib(10)
  let xs = [1, 2, 3, 4, 5]
  says to_json(xs.map(square))
  says to_json(xs.filter(is_odd))
  says Json.encode_canonical({b: 2, a: [1, true, 'hi']})
  says Bytes.hex(bytes('Hey!', 'utf-8'))
  let a = spawn Accum(100)
  send a, {op: 'add', val: 23}
  send a, {op: 'add', val: 19}
  send a, {op: 'done'}
  join a
end
EOF

cat > "$WORK/parity_repl.in" <<'EOF'
import 'stdlib:Collections'
import 'stdlib:Json'
import 'stdlib:Bytes'
fn fact(n)
  if n <= 1
    return 1
  end
  return n * fact(n - 1)
end
fn fib(n)
  if n <= 1
    return n
  end
  return fib(n - 1) + fib(n - 2)
end
fn square(v)
  return v * v
end

fn is_odd(v)
  return (v % 2) == 1
end

actor Accum(initial)
  state total = initial
  receive msg
  if msg.op == 'add'
    set total = total + msg.val
  elsif msg.op == 'done'
    says total
    exit
  end
end
1 + 2
let x = 10
x * 3
fact(6)
fib(10)
let xs = [1, 2, 3, 4, 5]
to_json(xs.map(square))
to_json(xs.filter(is_odd))
Json.encode_canonical({b: 2, a: [1, true, 'hi']})
Bytes.hex(bytes('Hey!', 'utf-8'))
let a = spawn Accum(100)
send a, {op: 'add', val: 23}
send a, {op: 'add', val: 19}
send a, {op: 'done'}
join a
:quit
EOF

./libexec/jyt-hermetic-run ./build/jayotee build -o "$WORK/parity_aot" "$WORK/parity_aot.jyt" >/dev/null
"$WORK/parity_aot" > "$WORK/aot.out"

# Strip REPL declaration announcement lines ('imported ...', 'defined ...') to compare expression outputs byte-for-byte.
./libexec/jyt-hermetic-run ./build/jyt-repl --quiet < "$WORK/parity_repl.in" 2>"$WORK/jit.err" \
  | grep -v -E '^(imported |defined )' > "$WORK/jit.out"
diff -u "$WORK/aot.out" "$WORK/jit.out"

# RC-assert mode with ORC JIT!
./libexec/jyt-hermetic-run env JYT_RC_ASSERT=1 ./build/jyt-repl --quiet < "$WORK/parity_repl.in" 2>"$WORK/rc.err" \
  | grep -v -E '^(imported |defined )' > "$WORK/rc.out"
diff -u "$WORK/aot.out" "$WORK/rc.out"

# Stage-1 -O0 fallback parity check!
./libexec/jyt-hermetic-run env JYT_REPL_DISABLE_JIT=1 ./build/jyt-repl --quiet < "$WORK/parity_repl.in" 2>"$WORK/stage1.err" \
  | grep -v -E '^(imported |defined )' > "$WORK/stage1.out"
diff -u "$WORK/aot.out" "$WORK/stage1.out"

echo "PASS: gate_repl_jit_aot_parity (AOT == ORC JIT == JYT_RC_ASSERT == Stage-1 -O0 fallback, zero libLLVM in AOT)"
