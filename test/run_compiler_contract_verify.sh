#!/bin/sh
set -eu
ROOT=$(CDPATH= cd -- "$(dirname -- "$0")/.." && pwd)
cd "$ROOT"

jobs=${JYT_COMPILER_CONTRACT_JOBS:-4}
case "$jobs" in
  ''|*[!0-9]*|0)
    echo "JYT_COMPILER_CONTRACT_JOBS must be a positive integer" >&2
    exit 2
    ;;
esac
if [ "$jobs" -gt 32 ]; then
  echo "JYT_COMPILER_CONTRACT_JOBS must be at most 32" >&2
  exit 2
fi

work=$(mktemp -d)
trap 'rm -rf "$work"' EXIT HUP INT TERM
find specs/compiler -maxdepth 1 -type f -name '*.jyt' -print | LC_ALL=C sort > "$work/specs"

# These contracts mutate shared launcher paths or run timing-sensitive stress, so they stay mandatory but must never overlap another compiler contract.
cat > "$work/serial-specs" <<'EOF'
specs/compiler/966_named_jobs_durable_product_contract.jyt
specs/compiler/969_named_jobs_adaptive_scaling_product_contract.jyt
specs/compiler/971_stream_resequencing_product_contract.jyt
specs/compiler/975_scheduler_contention_reduction_contract.jyt
specs/compiler/976_generation2_scheduler_contract.jyt
specs/compiler/977_persistent_reactor_shutdown_contract.jyt
specs/compiler/978_linux_sdk_toolchain_closure_contract.jyt
specs/compiler/979_unix_sdk_target_closure_contract.jyt
specs/compiler/1102_script_startup_benchmark_contract.jyt
specs/compiler/1266_product_matrix_registration_contract.jyt
EOF
grep -F -x -v -f "$work/serial-specs" "$work/specs" > "$work/parallel-specs"

ROOT=$ROOT WORK=$work export ROOT WORK
xargs -n 1 -P "$jobs" sh -c '
  spec=$1
  name=$(basename "$spec" .jyt)
  log="$WORK/$name.log"
  if "$ROOT/bin/jayotee" test "$spec" >"$log" 2>&1; then
    : > "$WORK/$name.ok"
  else
    : > "$WORK/$name.failed"
  fi
' sh < "$work/parallel-specs"

while IFS= read -r spec
do
  name=$(basename "$spec" .jyt)
  log="$work/$name.log"
  if ./bin/jayotee test "$spec" >"$log" 2>&1; then
    : > "$work/$name.ok"
  else
    : > "$work/$name.failed"
  fi
done < "$work/serial-specs"

status=0
count=0
while IFS= read -r spec
do
  name=$(basename "$spec" .jyt)
  count=$((count + 1))
  if [ -f "$work/$name.log" ]; then
    cat "$work/$name.log"
  else
    echo "compiler contract produced no log: $spec" >&2
    status=1
  fi
  if [ ! -f "$work/$name.ok" ]; then
    echo "compiler contract failed: $spec" >&2
    status=1
  fi
done < "$work/specs"

if [ "$status" -ne 0 ]; then
  exit "$status"
fi

serial_count=$(wc -l < "$work/serial-specs" | tr -d ' ')
printf 'compiler_contracts_ok=true specs=%s jobs=%s serial=%s\n' "$count" "$jobs" "$serial_count"
