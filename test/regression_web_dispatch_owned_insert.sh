#!/usr/bin/env sh
# The change is allocation-only, so responses must stay byte-identical while the removed clones stay removed. It must be driven over a real loopback socket: Web.dispatch's in-process form is lowered by the interpreter to its own dispatcher and never reaches hey_web_dispatch_with_handler.
set -eu
ROOT="$(CDPATH= cd -- "$(dirname -- "$0")/.." && pwd)"
cd "$ROOT"
WORK=build/regression-web-dispatch-owned-insert
rm -rf "$WORK"
mkdir -p "$WORK"

STEP="startup"
step() { STEP="$1"; printf 'step: %s\n' "$1"; }
fail() { printf 'regression_web_dispatch_owned_insert FAILED at [%s]: %s\n' "$STEP" "$1" >&2; exit 1; }
value_of() { awk -v k="$1" 'p==1 {print; exit} $0==k {p=1}' "$2"; }

# Every driver is built by the product (`hey build`; formerly heyc build --backend llvm, stage 0 deleted).
[ -x build/jyt-selfc ] || fail 'build/jyt-selfc is missing (run make build/jyt-selfc)'

step "1/7 build the live-dispatch driver"
cat > "$WORK/dispatch.jyt" <<'HEY'
import 'stdlib:Web'
import 'stdlib:Net'

module H
  fn show(request)
    return Web.text('ok')
  end
end

module Drive
  fn once(listener, path)
    let connected = Net.connect_loopback(listener)
    let conn = connected['value']
    let wrote = Net.write_all(conn, 'GET ' + path + " HTTP/1.1\r\nhost: hey.test\r\n\r\n")
    let read = Net.read_some_timeout(conn, 4096, 2000)
    let closed = Net.close_fd(conn)
    return read['value']['data']
  end
end

actor plain_server(listener)
  receive routes
    let served = Web.serve(routes, {listener: listener, max_requests: 3, workers: 1, read_timeout_ms: 1000})
    exit
end

actor secure_server(listener)
  receive routes
    let served = Web.serve(routes, {listener: listener, max_requests: 1, workers: 1, read_timeout_ms: 1000})
    exit
end

program
  # Eight routes with the SAME handler and the SAME descriptor shape, so a
  # request matching route 8 scans seven more routes than one matching route 1
  # while every other cost (route-tree size, handler work, response bytes) is
  # identical. Any per-scanned-route allocation therefore shows up as a
  # non-zero scan_delta.
  let eight = Web.routes([
    Web.get('/r1', H.show),
    Web.get('/r2', H.show),
    Web.get('/r3', H.show),
    Web.get('/r4', H.show),
    Web.get('/r5', H.show),
    Web.get('/r6', H.show),
    Web.get('/r7', H.show),
    Web.get('/r8', H.show)
  ])

  let listener_a = Net.listen_loopback()['value']
  let server_a = spawn plain_server(listener_a)
  send server_a, eight
  sleep 20

  # Warm the connection/parse paths so the measured round trips allocate only
  # steady-state work.
  let warm = Drive.once(listener_a, '/r1')

  let ig1 = reset_allocations()
  let data_first = Drive.once(listener_a, '/r1')
  let stat_first = allocations()

  let ig2 = reset_allocations()
  let data_last = Drive.once(listener_a, '/r8')
  let stat_last = allocations()

  join server_a

  let listener_b = Net.listen_loopback()['value']
  let server_b = spawn secure_server(listener_b)
  send server_b, Web.stack([Web.secure_headers()], eight)
  sleep 20

  let ig3 = reset_allocations()
  let data_secure = Drive.once(listener_b, '/r1')
  let stat_secure = allocations()

  join server_b

  let c_first = stat_first['clones']
  let c_last = stat_last['clones']
  let c_secure = stat_secure['clones']

  says 'clones_route1_of_8'
  says c_first
  says 'clones_route8_of_8'
  says c_last
  says 'scan_delta'
  says c_last - c_first
  says 'clones_secure'
  says c_secure
  says 'secure_delta'
  says c_secure - c_first
  says 'raw_first'
  says data_first
  says 'raw_secure'
  says data_secure
end
HEY
./bin/jayotee build "$WORK/dispatch.jyt" -o "$WORK/dispatch" > "$WORK/build.log" 2>&1 ||
  { cat "$WORK/build.log" >&2; fail "driver build failed"; }

step "2/7 run one dispatch per shape and collect allocation receipts"
JYT_ALLOC_STATS=1 "$WORK/dispatch" > "$WORK/stdout.txt" 2> "$WORK/stderr.txt" ||
  { cat "$WORK/stderr.txt" >&2; fail "driver run failed"; }

CLONES_FIRST="$(value_of clones_route1_of_8 "$WORK/stdout.txt")"
CLONES_LAST="$(value_of clones_route8_of_8 "$WORK/stdout.txt")"
SCAN_DELTA="$(value_of scan_delta "$WORK/stdout.txt")"
CLONES_SECURE="$(value_of clones_secure "$WORK/stdout.txt")"
SECURE_DELTA="$(value_of secure_delta "$WORK/stdout.txt")"
printf 'receipt: clones/dispatch route1_of_8=%s route8_of_8=%s scan_delta=%s secure=%s secure_delta=%s\n' \
  "$CLONES_FIRST" "$CLONES_LAST" "$SCAN_DELTA" "$CLONES_SECURE" "$SECURE_DELTA"
[ -n "$CLONES_FIRST" ] && [ -n "$SCAN_DELTA" ] && [ -n "$SECURE_DELTA" ] || fail "receipts missing from driver output"

step "3/7 route scan performs ZERO allocations per scanned route (borrowed field reads)"
# Exact and implementation-independent: seven extra scanned routes must cost nothing (this was 84 before the borrow reads, 12 clones per scanned route).
[ "$SCAN_DELTA" -eq 0 ] || fail "route scan allocates: scan_delta=$SCAN_DELTA (expected 0)"

step "4/7 uniquely-owned in-place insert keeps the per-dispatch clone budget down"
# Upper bounds ~10% over the measured 143/180/37, not equalities; a full revert goes red (170 > 157, 211 > 198, 41 > 40), and SECURE_DELTA sits only 3 over on purpose because it is the bound that isolates the borrowed status read.
[ "$CLONES_FIRST" -le 157 ] || fail "per-dispatch clones regressed: $CLONES_FIRST > 157 (hidden put_key clone back?)"
[ "$CLONES_SECURE" -le 198 ] || fail "secure-headers dispatch clones regressed: $CLONES_SECURE > 198"
[ "$SECURE_DELTA" -le 40 ] || fail "secure-headers chain clones regressed: $SECURE_DELTA > 40 (was 56 with the hidden clones, 41 with the whole-response status clone)"

step "5/7 response bytes are byte-identical to the pinned wire format"
# The change is allocation-only, so a moved response byte is a failure of the ownership work, never a pin to update.
sed -n '/^raw_first$/,$p' "$WORK/stdout.txt" > "$WORK/raw.txt"
# printf, not a heredoc: the wire bytes are CRLF-terminated and are compared exactly.
{
  printf 'raw_first\n'
  printf 'HTTP/1.1 200 OK\r\ncontent-type: text/plain\r\ncontent-length: 2\r\nconnection: close\r\n\r\nok\n'
  printf 'raw_secure\n'
  printf 'HTTP/1.1 200 OK\r\ncontent-type: text/plain\r\n'
  printf 'x-content-type-options: nosniff\r\nx-frame-options: DENY\r\n'
  printf 'referrer-policy: no-referrer\r\ncontent-security-policy: default-src '"'"'self'"'"'\r\n'
  printf 'content-length: 2\r\nconnection: close\r\n\r\nok\n'
} > "$WORK/raw.expected"
cmp "$WORK/raw.expected" "$WORK/raw.txt" || fail "served response bytes changed"

step "6/7 JYT_ALLOC_STATS gate: off-state semantics and opt-in restore"
# Off-state contract: with JYT_ALLOC_STATS unset the six allocation-path counters read ZERO (never a stale snapshot) while every OTHER counter keeps working, which specs 250/270/365/645 depend on.
cat > "$WORK/gate.jyt" <<'HEY'
program
  let ignored = reset_allocations()
  let doc = {name: 'Ada'}
  let alias = doc
  let next = put(doc, 'visits', 1)
  let value = get(next, 'visits')
  let keep = get(alias, 'name')
  let stats = allocations()
  says stats['clones']
  says stats['xmalloc_calls']
  says stats['strdup_calls']
  says stats['releases']
  says stats['json_puts'] + stats['json_put_key_fast'] >= 1
  says stats['json_gets'] + stats['json_get_key_fast'] >= 1
end
HEY
./bin/jayotee build "$WORK/gate.jyt" -o "$WORK/gate" > "$WORK/gate-build.log" 2>&1 ||
  { cat "$WORK/gate-build.log" >&2; fail "gate driver build failed"; }

env -u JYT_ALLOC_STATS "$WORK/gate" > "$WORK/gate-off.txt" 2>/dev/null || fail "gate driver failed with the flag off"
printf '0\n0\n0\n0\ntrue\ntrue\n' > "$WORK/gate-off.expected"
cmp "$WORK/gate-off.expected" "$WORK/gate-off.txt" || fail "off-state allocation-counter semantics changed"

JYT_ALLOC_STATS=1 "$WORK/gate" > "$WORK/gate-on.txt" 2>/dev/null || fail "gate driver failed with the flag on"
GATE_ON_CLONES="$(sed -n '1p' "$WORK/gate-on.txt")"
GATE_ON_XMALLOC="$(sed -n '2p' "$WORK/gate-on.txt")"
[ "$GATE_ON_CLONES" -gt 0 ] || fail "JYT_ALLOC_STATS=1 did not re-enable the clone counter"
[ "$GATE_ON_XMALLOC" -gt 0 ] || fail "JYT_ALLOC_STATS=1 did not re-enable the xmalloc counter"
printf 'receipt: gate off -> clones=0 xmalloc_calls=0; gate on -> clones=%s xmalloc_calls=%s\n' \
  "$GATE_ON_CLONES" "$GATE_ON_XMALLOC"

step "7/7 explicit put / indexed store route through the owned in-place inserts"
# Steps 2-4 cannot see the ABI put routings (the served path builds its response in C), so this is their only gate; at n=8 the object put-chain measures 36 clones / 28 xmalloc (was 64/43) and the indexed store 72 / 18 (was 136/26), and the bounds below sit ~20% over.
cat > "$WORK/abi.jyt" <<'HEY'
program
  let ig1 = reset_allocations()
  let o = {}
  set o = put(o, 'k0', 0)
  set o = put(o, 'k1', 1)
  set o = put(o, 'k2', 2)
  set o = put(o, 'k3', 3)
  set o = put(o, 'k4', 4)
  set o = put(o, 'k5', 5)
  set o = put(o, 'k6', 6)
  set o = put(o, 'k7', 7)
  let so = allocations()

  let a = [0, 1, 2, 3, 4, 5, 6, 7]
  let ig2 = reset_allocations()
  set a = put(a, 0, 10)
  set a = put(a, 1, 11)
  set a = put(a, 2, 12)
  set a = put(a, 3, 13)
  set a = put(a, 4, 14)
  set a = put(a, 5, 15)
  set a = put(a, 6, 16)
  set a = put(a, 7, 17)
  let sa = allocations()

  says 'obj_keys'
  says len(keys(o))
  says 'obj_last'
  says get(o, 'k7')
  says 'arr_len'
  says len(a)
  says 'arr_last'
  says get(a, 7)
  says 'obj_clones'
  says so['clones']
  says 'obj_xmalloc'
  says so['xmalloc_calls']
  says 'obj_put_key_fast'
  says so['json_put_key_fast']
  says 'arr_clones'
  says sa['clones']
  says 'arr_xmalloc'
  says sa['xmalloc_calls']
  says 'arr_json_puts'
  says sa['json_puts']
end
HEY
./bin/jayotee build "$WORK/abi.jyt" -o "$WORK/abi" > "$WORK/abi-build.log" 2>&1 ||
  { cat "$WORK/abi-build.log" >&2; fail "abi driver build failed"; }
JYT_ALLOC_STATS=1 "$WORK/abi" > "$WORK/abi.txt" 2>/dev/null || fail "abi driver run failed"

OBJ_KEYS="$(value_of obj_keys "$WORK/abi.txt")"
OBJ_LAST="$(value_of obj_last "$WORK/abi.txt")"
ARR_LEN="$(value_of arr_len "$WORK/abi.txt")"
ARR_LAST="$(value_of arr_last "$WORK/abi.txt")"
OBJ_CLONES="$(value_of obj_clones "$WORK/abi.txt")"
OBJ_XMALLOC="$(value_of obj_xmalloc "$WORK/abi.txt")"
OBJ_PUT_KEY_FAST="$(value_of obj_put_key_fast "$WORK/abi.txt")"
ARR_CLONES="$(value_of arr_clones "$WORK/abi.txt")"
ARR_XMALLOC="$(value_of arr_xmalloc "$WORK/abi.txt")"
ARR_JSON_PUTS="$(value_of arr_json_puts "$WORK/abi.txt")"
printf 'receipt: put-chain clones=%s xmalloc=%s put_key_fast=%s; indexed clones=%s xmalloc=%s json_puts=%s\n' \
  "$OBJ_CLONES" "$OBJ_XMALLOC" "$OBJ_PUT_KEY_FAST" "$ARR_CLONES" "$ARR_XMALLOC" "$ARR_JSON_PUTS"

# Semantics first: an allocation-only change must produce exactly what the cloning path produced.
[ "$OBJ_KEYS" = "8" ] || fail "put-chain lost keys: len(keys(o))=$OBJ_KEYS (expected 8)"
[ "$OBJ_LAST" = "7" ] || fail "put-chain wrong value: o['k7']=$OBJ_LAST (expected 7)"
[ "$ARR_LEN" = "8" ] || fail "indexed store changed array length: $ARR_LEN (expected 8)"
[ "$ARR_LAST" = "17" ] || fail "indexed store wrong value: a[7]=$ARR_LAST (expected 17)"

# Counter parity: the owned helpers must bump their fast-path counter exactly once per call on BOTH branches, since specs 250/365/645 read the same counters.
[ "$OBJ_PUT_KEY_FAST" = "8" ] || fail "json_put_key_fast parity broken: $OBJ_PUT_KEY_FAST (expected 8)"
[ "$ARR_JSON_PUTS" = "8" ] || fail "json_puts parity broken: $ARR_JSON_PUTS (expected 8)"

# ALLOCATION BUDGET: the hidden second deep copy must stay gone.
[ "$OBJ_CLONES" -le 45 ] || fail "put-chain clones regressed: $OBJ_CLONES > 45 (hidden jyt_json_object_clone back in jyt_llvm_json_put_key_*?)"
[ "$OBJ_XMALLOC" -le 34 ] || fail "put-chain xmalloc regressed: $OBJ_XMALLOC > 34"
[ "$ARR_CLONES" -le 88 ] || fail "indexed-store clones regressed: $ARR_CLONES > 88 (hidden jyt_json_array_clone back in hey_llvm_json_put_index_*?)"
[ "$ARR_XMALLOC" -le 21 ] || fail "indexed-store xmalloc regressed: $ARR_XMALLOC > 21"

echo 'web dispatch owned-insert + borrowed route scan regression ok'
