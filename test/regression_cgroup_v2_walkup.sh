#!/bin/sh
# The governing memory limit must come from the process's OWN cgroup-v2 path walked UP to the mount root, never from a hardcoded root file, which is ENOENT under any systemd MemoryMax scope.

# The walkup is Linux-only platform-conditional code; skip with a loud receipt and exit 0 elsewhere.
case "$(uname -s)" in
  Linux) : ;;
  *) echo "cgroup v2 walkup regression skipped host=$(uname -s) cgroup_v2_required=true certifying_venue=linux"; exit 0 ;;
esac

set -eu
ROOT=$(CDPATH= cd -- "$(dirname -- "$0")/.." && pwd)
cd "$ROOT"

tmp=$(mktemp -d)
trap 'rm -rf "$tmp"' EXIT HUP INT TERM

base="$tmp/cgroup"
leaf="$base/system.slice/hey.service/leafscope"
mkdir -p "$leaf"
printf '0::/system.slice/hey.service/leafscope\n' > "$tmp/selfcgroup"

probe="$tmp/probe.jyt"
cat > "$probe" <<'HEY'
program
  let t = memory_total_bytes()
  says t
end
HEY

run_probe() {
  JYT_CGROUP_BASE="$base" JYT_CGROUP_SELF_FILE="$tmp/selfcgroup" \
    ./build/jayotee "$probe" 2>/dev/null | tail -1
}

# --- 1: ancestor-only limit (root has NO memory.max, like a real host) ---
printf '536870912\n' > "$base/system.slice/hey.service/memory.max"
got=$(run_probe)
[ "$got" = "536870912" ] || { echo "FAIL walkup: ancestor limit not found (got '$got')"; exit 1; }
echo "PASS ancestor limit found via walk (536870912)"

# --- 2: minimum over ancestors wins ---
printf '268435456\n' > "$base/system.slice/memory.max"
got=$(run_probe)
[ "$got" = "268435456" ] || { echo "FAIL walkup: minimum over ancestors not taken (got '$got')"; exit 1; }
echo "PASS minimum ancestor wins (268435456)"

# --- 3: 'max' levels are skipped, tighter deeper limit still found ---
printf 'max\n' > "$base/system.slice/memory.max"
printf '134217728\n' > "$leaf/memory.max"
got=$(run_probe)
[ "$got" = "134217728" ] || { echo "FAIL walkup: 'max' level not skipped or leaf missed (got '$got')"; exit 1; }
echo "PASS 'max' skipped, leaf limit found (134217728)"

# --- 4: no limit anywhere -> never fabricate ---
rm -f "$base/system.slice/hey.service/memory.max" "$base/system.slice/memory.max" "$leaf/memory.max"
got=$(run_probe)
case "$got" in
  0|nil|"") echo "PASS no-limit reports cannot-determine ($got)";;
  *) # a real machine-RAM fallback is also legitimate for memory_limit's
     # SURFACE -- but it must equal the machine total, not a cgroup number.
     total=$(awk '/MemTotal/{print $2*1024}' /proc/meminfo)
     [ "$got" = "$total" ] || { echo "FAIL no-limit case fabricated '$got'"; exit 1; }
     echo "PASS no-limit falls back to machine total ($got)";;
esac

echo "cgroup v2 walk-up regression ok"
