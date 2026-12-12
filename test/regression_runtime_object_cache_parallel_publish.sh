#!/usr/bin/env sh
# Two concurrent product links (build/jyt-toolchain link-ll of the product's LLVM IR; formerly two concurrent
# bin/heyc stage0-build runs, stage 0 deleted) must compile the runtime object exactly once and publish it
# atomically. RED: a compile count other than 1, a second cached object, a leaked temporary or a held lock.
set -eu
ROOT="$(CDPATH= cd -- "$(dirname -- "$0")/.." && pwd)"
cd "$ROOT"
for tool in build/jyt-selfc build/jyt-toolchain build/jyt_runtime.o; do
  [ -e "$tool" ] || { echo "runtime object cache parallel publish: $tool is missing (run make $tool)" >&2; exit 1; }
done
OUT=build/regression-runtime-object-cache-parallel
CACHE="$OUT/missing/parents/runtime-objects"
rm -rf "$OUT"
mkdir -p "$OUT"
# The IR is produced first by the ordinary product build, so only the two links below race.
for program in hello functions; do
  ./bin/jayotee build --keep-ir "examples/$program.jyt" -o "$OUT/$program-ir" >"$OUT/$program-ir.log" 2>&1 \
    || { cat "$OUT/$program-ir.log" >&2; exit 1; }
done

# Proves publication and locking, not optimized-runtime speed: the real runtime is compiled at -O0 through a counting wrapper so parallel callers can be asserted to perform exactly one compilation.
# The toolchain compiles the runtime with its LLVM C compiler (JYT_LLVM_CC, then CLANG, then clang).
REAL_CC=$(command -v "${CLANG:-clang}")
CC_WRAPPER="$OUT/cc-counting-wrapper"
CC_COUNT="$OUT/runtime-compile-count"
printf '0\n' > "$CC_COUNT"
cat > "$CC_WRAPPER" <<WRAPPER
#!/usr/bin/env sh
set -eu
real_cc='$REAL_CC'
count_file='$ROOT/$CC_COUNT'
lock_dir='${ROOT}/${OUT}/cc-count.lock'
original_args=" \$* "
first=1
for arg in "\$@"
do
  [ "\$arg" = '-O3' ] && arg='-O0'
  if [ "\$first" -eq 1 ]; then
    set -- "\$arg"
    first=0
  else
    set -- "\$@" "\$arg"
  fi
done
case "\$original_args" in
  *' -c '*jyt_runtime_bundle.c*|*' -c '*hey_runtime.c*)
    while ! mkdir "\$lock_dir" 2>/dev/null; do sleep 0.01; done
    count=\$(cat "\$count_file")
    printf '%s\n' "\$((count + 1))" > "\$count_file"
    rmdir "\$lock_dir"
    ;;
esac
exec "\$real_cc" "\$@"
WRAPPER
chmod +x "$CC_WRAPPER"

JYT_LLVM_CC="$ROOT/$CC_WRAPPER" JYT_RUNTIME_OBJECT_CACHE_DIR="$CACHE" JYT_COMPILER_BUILD_DIR="$ROOT/build" \
  ./build/jyt-toolchain link-ll "$OUT/hello-ir.ll" -o "$OUT/hello" >"$OUT/hello.log" 2>&1 &
hello_pid=$!
JYT_LLVM_CC="$ROOT/$CC_WRAPPER" JYT_RUNTIME_OBJECT_CACHE_DIR="$CACHE" JYT_COMPILER_BUILD_DIR="$ROOT/build" \
  ./build/jyt-toolchain link-ll "$OUT/functions-ir.ll" -o "$OUT/functions" >"$OUT/functions.log" 2>&1 &
functions_pid=$!

status=0
wait "$hello_pid" || status=1
wait "$functions_pid" || status=1
if [ "$status" -ne 0 ]; then
  cat "$OUT/hello.log" >&2
  cat "$OUT/functions.log" >&2
  exit 1
fi

"$OUT/hello" | grep -F 'Hello, world' >/dev/null
"$OUT/functions" | grep -F '42' >/dev/null
test -d "$CACHE"
runtime_objects="$(find "$CACHE" -maxdepth 1 -type f -name '.hey_runtime-*.o' | wc -l | tr -d ' ')"
[ "$runtime_objects" -eq 1 ]
[ "$(cat "$CC_COUNT")" -eq 1 ] || {
  echo "parallel runtime cache compiled the runtime $(cat "$CC_COUNT") times; expected exactly once" >&2
  exit 1
}
if find "$CACHE" -maxdepth 1 -type f -name '*.tmp.*' | grep . >/dev/null; then
  echo 'runtime object temporary file leaked' >&2
  exit 1
fi
# The <object>.lock file stays by design (tc_runtime_object's Files.lock_exclusive: deleting it would let a later builder
# lock a new file while an earlier one still held the old). What must not outlive the builders is the LOCK: a
# fresh process must be able to take it at once.
cat > "$OUT/lock_free_probe.c" <<'PROBE'
#include <fcntl.h>
#include <string.h>
#include <unistd.h>
int main(int argc, char **argv) {
  int fd = open(argv[1], O_RDWR);
  if (fd < 0) return 2;
  struct flock request;
  memset(&request, 0, sizeof(request));
  request.l_type = F_WRLCK;
  request.l_whence = SEEK_SET;
  return fcntl(fd, F_SETLK, &request) == 0 ? 0 : 1;
}
PROBE
"$REAL_CC" -o "$OUT/lock_free_probe" "$OUT/lock_free_probe.c"
for lock in $(find "$CACHE" -maxdepth 1 -type f -name '*.lock'); do
  "$OUT/lock_free_probe" "$lock" || { echo "runtime object lock still held after the builders exited: $lock" >&2; exit 1; }
done
# Concurrent interpreter launchers rebuilding a stale build/jayotee must all run it: no worker may observe a missing or partially written interpreter.
cp -p tools/jyt_repl.jyt "$OUT/hey_repl.hey.timestamp"
restore_timestamp() { touch -r "$OUT/hey_repl.hey.timestamp" tools/jyt_repl.jyt 2>/dev/null || true; }
trap restore_timestamp EXIT HUP INT TERM
touch tools/jyt_repl.jyt
: >"$OUT/bootstrap-pids"
worker=1
while [ "$worker" -le 4 ]; do
  ./bin/jayotee test specs/language/000_core_smoke.jyt >"$OUT/bootstrap-$worker.log" 2>&1 &
  printf '%s\n' "$!" >>"$OUT/bootstrap-pids"
  worker=$((worker + 1))
done
status=0
while IFS= read -r pid; do wait "$pid" || status=1; done <"$OUT/bootstrap-pids"
restore_timestamp
trap - EXIT HUP INT TERM
if [ "$status" -ne 0 ]; then
  cat "$OUT"/bootstrap-*.log >&2
  exit 1
fi
grep -F 'PASS: core smoke' "$OUT"/bootstrap-1.log >/dev/null
if grep -E 'binary not found|Text file busy|Permission denied' "$OUT"/bootstrap-*.log >/dev/null; then
  cat "$OUT"/bootstrap-*.log >&2
  exit 1
fi
[ -x build/jayotee ]
[ -x build/jyt-repl ]
[ ! -d build/.hey-build.lock ]

printf 'parallel runtime and bootstrap publication regression ok runtime_object=true single_compile=true recursive_cache_parent=true atomic_interp=true workers=4\n'
