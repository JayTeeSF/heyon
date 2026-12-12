#!/usr/bin/env sh
# Web.serve's `workers` is NOT a cap on simultaneously served connections: the cap being gone is proven at the KERNEL with lsof (fds the process owns) rather than by timing, and the connection bound is a FRACTION of the governing descriptor limit proven by MOVING that limit, because a reintroduced constant derives the same number twice.
set -eu
ROOT="$(CDPATH= cd -- "$(dirname -- "$0")/.." && pwd)"
cd "$ROOT"

WORK=build/regression-web-connection-pool
rm -rf "$WORK"
mkdir -p "$WORK"

FIXTURE=test/fixtures/web_conn_pool/serve_pool.jyt
# Servers are built by the product (`hey build`; formerly build/heyc build, stage 0 deleted).
HEY=./bin/jayotee
SERVER="$WORK/serve_pool"

STEP="startup"
step() { STEP="$1"; printf 'step: %s\n' "$1"; }
fail() { printf 'FAIL (%s): %s\n' "$STEP" "$1" >&2; exit 1; }

SRV_PID=""
cleanup() {
  [ -n "$SRV_PID" ] && kill "$SRV_PID" 2>/dev/null || true
  # Also sweep by path: an earlier aborted run can leave a server holding the port, and the readiness probe would then connect to THAT server and measure it instead.
  pkill -f "$ROOT/$SERVER" 2>/dev/null || true
  pkill -f "$WORK/hold_idle.rb" 2>/dev/null || true
  SRV_PID=""
}
trap cleanup EXIT INT TERM

[ -x build/jyt-selfc ] || fail "missing build/jyt-selfc (run make build/jyt-selfc)"
[ -f "$FIXTURE" ] || fail "missing fixture $FIXTURE"
command -v lsof >/dev/null 2>&1 || fail "lsof is required: this regression proves the fix at the KERNEL, not by timing"
command -v ruby >/dev/null 2>&1 || fail "ruby is required for the concurrent client"

# Deliberately a fixed port rather than ephemeral: the per-worker SO_REUSEPORT listener path (Linux default) is only taken when port > 0, and that is the path whose per-listener queues used to be un-stealable by an idle worker.
PORT="${HEY_WEB_POOL_TEST_PORT:-39751}"
WORKERS=4
OFFERED=16          # 4x workers
CAP_SMALL=8
CAP_OFFERED=24      # 3x the small cap

step "build-fixture"
"$HEY" build "$FIXTURE" -o "$SERVER" >"$WORK/build.log" 2>&1 \
  || { cat "$WORK/build.log" >&2; fail "fixture did not build"; }
[ -x "$SERVER" ] || fail "fixture built but produced no executable"

# ---------------------------------------------------------------- clients ---
cat > "$WORK/socket_support.rb" <<'RUBY'
require 'socket'
require 'timeout'
# Socket timeouts apply per recv and to the complete sendall, as in the original client.
class GateSocket
  def initialize(port, seconds)
    @timeout = seconds
    @socket = Socket.tcp('127.0.0.1', port, connect_timeout: seconds)
  end
  def settimeout(seconds)
    @timeout = seconds
  end
  def wait_io(direction, deadline)
    remaining = deadline - Process.clock_gettime(Process::CLOCK_MONOTONIC)
    raise Timeout::Error, 'timed out' if remaining <= 0
    readers, writers = direction == :read ? [[@socket], nil] : [nil, [@socket]]
    raise Timeout::Error, 'timed out' unless IO.select(readers, writers, nil, remaining)
  end
  def recv(size)
    deadline = Process.clock_gettime(Process::CLOCK_MONOTONIC) + @timeout
    loop do
      value = @socket.recv_nonblock(size, exception: false)
      return value || ''.b unless value == :wait_readable
      wait_io(:read, deadline)
    end
  end
  def sendall(data)
    data = data.b
    offset = 0
    deadline = Process.clock_gettime(Process::CLOCK_MONOTONIC) + @timeout
    while offset < data.bytesize
      wrote = @socket.write_nonblock(data.byteslice(offset, data.bytesize - offset), exception: false)
      if wrote == :wait_writable
        wait_io(:write, deadline)
      else
        offset += wrote
      end
    end
  end
  def setsockopt(*args)
    @socket.setsockopt(*args)
  end
  def close
    @socket.close
  end
end

def gate_error_name(error)
  case error
  when Timeout::Error, Errno::ETIMEDOUT then 'TimeoutError'
  when Errno::ECONNRESET then 'ConnectionResetError'
  when Errno::ECONNREFUSED then 'ConnectionRefusedError'
  when Errno::EPIPE then 'BrokenPipeError'
  else error.class.name.split('::').last
  end
end
RUBY

cat > "$WORK/hold_idle.rb" <<'RUBY'
require_relative 'socket_support'
port, number, seconds = Integer(ARGV.fetch(0), 10), Integer(ARGV.fetch(1), 10), Float(ARGV.fetch(2))
sockets = []
number.times do
  socket = GateSocket.new(port, 10)
  socket.sendall("GET /health HTTP/1.1\r\nhost: probe\r\nconnection: keep-alive\r\n\r\n".b)
  sockets << socket
end
puts "held=#{sockets.length}"
STDOUT.flush
sleep seconds
RUBY

cat > "$WORK/cold.rb" <<'RUBY'
require_relative 'socket_support'
port, seconds = Integer(ARGV.fetch(0), 10), Float(ARGV.fetch(1))
start = Time.now.to_f
begin
  socket = GateSocket.new(port, seconds)
  socket.sendall("GET /health HTTP/1.1\r\nhost: cold\r\nconnection: close\r\n\r\n".b)
  buffer = ''.b
  until buffer.include?("\r\n\r\n".b)
    chunk = socket.recv(4096)
    break if chunk.empty?
    buffer << chunk
  end
  socket.close
  puts "cold_status=#{buffer.include?('200 OK'.b) ? '200' : 'BAD'} cold_ms=#{((Time.now.to_f-start)*1000).to_i}"
rescue StandardError => error
  puts "cold_status=HANG/#{gate_error_name(error)} cold_ms=#{((Time.now.to_f-start)*1000).to_i}"
end
RUBY

cat > "$WORK/burst.rb" <<'RUBY'
require_relative 'socket_support'
port, number, path, seconds = Integer(ARGV.fetch(0),10), Integer(ARGV.fetch(1),10), ARGV.fetch(2), Float(ARGV.fetch(3))
results = Array.new(number)
sockets = []
number.times do
  socket = GateSocket.new(port, seconds)
  socket.sendall("GET #{path} HTTP/1.1\r\nhost: probe\r\nconnection: close\r\n\r\n".encode('UTF-8').b)
  sockets << socket
end
threads = number.times.map do |index|
  Thread.new do
    socket = sockets[index]
    buffer = ''.b
    begin
      until buffer.include?("\r\n\r\n".b)
        chunk = socket.recv(4096)
        break if chunk.empty?
        buffer << chunk
      end
      results[index] = if buffer.include?('200 OK'.b) then '200'
        elsif buffer.include?(' 503 '.b) then '503'
        elsif buffer.empty? then 'EMPTY' else 'OTHER' end
    rescue StandardError => error
      results[index] = "HANG/#{gate_error_name(error)}"
    ensure
      begin socket.close; rescue StandardError; end
    end
  end
end
threads.each(&:join)
counts = results.tally
puts counts.keys.sort.map { |key| "#{key}=#{counts[key]}" }.join(' ')
RUBY

start_server() {   # start_server [EXTRA_ENV=value ...]   (honours $POOL_NOFILE)
  cleanup
  sleep 1
  # `env` rather than a VAR=v prefix, because prefix assignments cannot come from an expansion and "$@" there would be run as a COMMAND; POOL_NOFILE lowers RLIMIT_NOFILE for the server only, which is how the relative-derivation step moves the governing limit.
  ( if [ -n "${POOL_NOFILE:-}" ]; then ulimit -n "$POOL_NOFILE" || exit 1; fi
    env JYT_WEB_BACKEND=poll HEY_PROBE_PORT="$PORT" HEY_PROBE_WORKERS="$WORKERS" HEY_PROBE_SLOW_MS=1500 \
        JYT_WEB_CONN_IDLE_MS="${POOL_IDLE_MS:-60000}" "$@" "$SERVER" >"$WORK/server.log" 2>&1 & echo $! > "$WORK/pid" )
  SRV_PID=$(cat "$WORK/pid")
  # Readiness is a real TCP connect, not a log line: `says` output is block buffered into a file, so waiting on it would be waiting on libc.
  i=0
  while [ "$i" -lt 40 ]; do
    if ruby -rsocket -e 'begin; Socket.tcp("127.0.0.1", Integer(ARGV.fetch(0),10), connect_timeout: 1).close; rescue StandardError; exit 1; end' "$PORT" 2>/dev/null; then return 0; fi
    kill -0 "$SRV_PID" 2>/dev/null || break
    i=$((i+1)); sleep 1
  done
  cat "$WORK/server.log" >&2
  fail "server did not come up on port $PORT"
}

# A reachable port is NOT proof it is OUR server: assert the process under measurement owns the LISTEN socket before measuring it.
assert_owns_listener() {
  lsof -nP -p "$SRV_PID" 2>/dev/null | grep 'LISTEN' | grep -q ":$PORT" \
    || fail "pid $SRV_PID does not own the LISTEN socket on :$PORT -- a stale server is answering and every number below would describe IT"
}

# The server pid: the direct child is the fixture itself (no shell wrapper).
server_tcp_fds() { lsof -nP -p "$SRV_PID" 2>/dev/null | grep -c 'TCP' || true; }
server_estab_fds() { lsof -nP -p "$SRV_PID" 2>/dev/null | grep 'TCP' | grep -c 'ESTABLISHED' || true; }

# ============================================================== cap is gone ==
step "cap-gone"
start_server
assert_owns_listener
ruby "$WORK/hold_idle.rb" "$PORT" "$OFFERED" 30 >"$WORK/held.log" 2>&1 &
HOLD_PID=$!
# Give the server time to accept everything it is going to accept; the old code was still pinned at `workers` seven seconds in, so this wait cannot rescue it.
sleep 4

ESTAB=$(server_estab_fds)
printf '  server-owned ESTABLISHED fds = %s (offered %s, workers %s)\n' "$ESTAB" "$OFFERED" "$WORKERS"
# The defect's signature is EXACTLY `workers`, so assert the fix with a threshold the old code provably fails: it held 4.
[ "$ESTAB" -ge "$OFFERED" ] \
  || fail "server owns only $ESTAB ESTABLISHED fds for $OFFERED offered connections -- the accept cap is back (pre-fix value was $WORKERS)"

# Cross-check the other way -- the kernel must agree the connections exist; if this is 0 the client failed and the assertion above proved nothing.
KERNEL_EP=$(netstat -an -p tcp 2>/dev/null | grep "$PORT" | grep -c 'ESTABLISHED' || true)
if [ "${KERNEL_EP:-0}" -eq 0 ]; then
  KERNEL_EP=$(lsof -nP -iTCP:"$PORT" -sTCP:ESTABLISHED 2>/dev/null | grep -c 'ESTABLISHED' || true)
fi
printf '  kernel ESTABLISHED endpoints on :%s = %s\n' "$PORT" "$KERNEL_EP"
[ "$KERNEL_EP" -ge "$OFFERED" ] \
  || fail "netstat sees only $KERNEL_EP endpoints -- the client never offered $OFFERED connections, so the lsof assertion is vacuous"

# ========================================================= bounded cold path ==
step "cold-arrival"
# Every one of the $OFFERED connections above is still held OPEN and IDLE: under the defect the cold peer waited keepalive_idle_ms (5000 ms measured) or was never served at all.
COLD=$(ruby "$WORK/cold.rb" "$PORT" 20)
printf '  %s\n' "$COLD"
echo "$COLD" | grep -q 'cold_status=200' \
  || fail "cold arrival during sustained held-connection load did not get a 200: $COLD"
COLD_MS=$(echo "$COLD" | sed 's/.*cold_ms=//')
# 1000 ms is far below the 5002 ms the defect produced and far above the 0-1 ms the fix produces, so the bound is decisive in both directions.
[ "$COLD_MS" -lt 1000 ] \
  || fail "cold arrival took ${COLD_MS}ms -- that is the keepalive_idle_ms starvation signature, not a bounded response"

kill "$HOLD_PID" 2>/dev/null || true
wait "$HOLD_PID" 2>/dev/null || true

# ================================================= every connection answered ==
step "all-served"
# 4x workers offered at once on the SLOW route so each occupies its serving thread for the whole handler; the assertion is not on timing but on EVERY connection getting a correct response.
BURST=$(ruby "$WORK/burst.rb" "$PORT" "$OFFERED" /slow 25)
printf '  %s\n' "$BURST"
[ "$BURST" = "200=$OFFERED" ] \
  || fail "expected all $OFFERED concurrent /slow connections to answer 200, got: $BURST"

# ============================================================ the cap is loud ==
step "cap-is-loud"
start_server JYT_WEB_MAX_CONNECTIONS="$CAP_SMALL"
assert_owns_listener
OVER=$(ruby "$WORK/burst.rb" "$PORT" "$CAP_OFFERED" /slow 25)
printf '  over-cap outcomes: %s\n' "$OVER"
# Nothing may hang or come back empty: a connection over the cap is answered and closed, never parked holding unread request bytes.
echo "$OVER" | grep -q 'HANG' && fail "a connection over the cap HUNG -- that is the defect, relocated: $OVER"
echo "$OVER" | grep -q 'EMPTY' && fail "a connection over the cap was closed with NO response -- the refusal must be loud: $OVER"
echo "$OVER" | grep -q "200=$CAP_SMALL " \
  || fail "expected exactly $CAP_SMALL connections served at cap $CAP_SMALL, got: $OVER"
echo "$OVER" | grep -q "503=$((CAP_OFFERED - CAP_SMALL))" \
  || fail "expected $((CAP_OFFERED - CAP_SMALL)) connections refused with 503 above cap $CAP_SMALL, got: $OVER"

step "cap-positive-control"
# Positive control, same server and same cap: at EXACTLY the cap nothing may be refused, or the step above would pass for a server that 503s everything.
ATCAP=$(ruby "$WORK/burst.rb" "$PORT" "$CAP_SMALL" /slow 25)
printf '  at-cap outcomes: %s\n' "$ATCAP"
[ "$ATCAP" = "200=$CAP_SMALL" ] \
  || fail "at exactly cap $CAP_SMALL every connection must be served, got: $ATCAP -- the 503s above are not the cap firing"

# ==================================================== the bound is RELATIVE ==
step "bound-is-relative"
# The bound is a FRACTION of the governing descriptor limit, proven by MOVING the limit rather than asserted; both values are small enough that the descriptor anchor binds on any box, and the vacuity check below is an assertion because the memory anchor would otherwise clamp both to the same number.
announced_bound() {   # announced_bound <nofile> -> ANNOUNCED
  # A plain assignment, NOT a `VAR=v start_server` prefix: whether a prefix assignment survives a shell FUNCTION call is unspecified in POSIX, so the prefix form would silently derive the box's own bound twice on some shells.
  POOL_NOFILE="$1"
  start_server
  POOL_NOFILE=""
  assert_owns_listener
  ANNOUNCED=$(sed -n 's/.*web connection pool armed -- max_connections=\([0-9]*\) .*/\1/p' \
                "$WORK/server.log" | head -1)
  [ -n "$ANNOUNCED" ] || { cat "$WORK/server.log" >&2; fail "the server did not announce its connection bound at RLIMIT_NOFILE=$1 -- an operator cannot answer 'why that number' from the log"; }
  grep -q "web connection pool armed -- max_connections=$ANNOUNCED (derived" "$WORK/server.log" \
    || { grep 'connection pool armed' "$WORK/server.log" >&2; fail "the bound at RLIMIT_NOFILE=$1 did not announce itself as DERIVED -- provenance must be reported, never implied"; }
  grep -q "RLIMIT_NOFILE=$1 " "$WORK/server.log" \
    || { grep 'connection pool armed' "$WORK/server.log" >&2; fail "the announcement does not name RLIMIT_NOFILE=$1 as the limit it read, so the derivation cannot be checked against its own input"; }
}
NOFILE_SMALL=256
NOFILE_LARGE=2048
announced_bound "$NOFILE_SMALL"; BOUND_SMALL=$ANNOUNCED
announced_bound "$NOFILE_LARGE"; BOUND_LARGE=$ANNOUNCED
printf '  derived bound: %s at RLIMIT_NOFILE=%s, %s at RLIMIT_NOFILE=%s\n' \
  "$BOUND_SMALL" "$NOFILE_SMALL" "$BOUND_LARGE" "$NOFILE_LARGE"
[ "$BOUND_SMALL" -lt "$BOUND_LARGE" ] \
  || fail "the derived bound did not move when the governing limit moved ($BOUND_SMALL at $NOFILE_SMALL vs $BOUND_LARGE at $NOFILE_LARGE) -- that is an absolute default wearing a derivation's announcement"
# Each bound must leave at least half its own descriptor table to the handlers: admitting connections until the table is full turns a flood into EMFILE inside an ALREADY-ADMITTED request, which is worse than refusing at the door.
[ $(( BOUND_SMALL * 2 )) -le "$NOFILE_SMALL" ] \
  || fail "bound $BOUND_SMALL is more than half of RLIMIT_NOFILE=$NOFILE_SMALL -- no descriptor budget is left for the handlers"
[ $(( BOUND_LARGE * 2 )) -le "$NOFILE_LARGE" ] \
  || fail "bound $BOUND_LARGE is more than half of RLIMIT_NOFILE=$NOFILE_LARGE -- no descriptor budget is left for the handlers"
# Vacuity check: if some other anchor clamped BOTH values, the comparison above proved nothing about the descriptor anchor.
[ "$BOUND_LARGE" -gt "$BOUND_SMALL" ] && [ "$BOUND_SMALL" -gt 1 ] \
  || fail "one of the bounds collapsed to the floor, so this box cannot distinguish the descriptor anchor from a clamp"
POOL_NOFILE=""

# ================================================ the bound holds under load ==
step "saturation"
# Several times the bound, offered all at once, repeatedly; the properties are survival and policy, NOT throughput.
SAT_CAP=16
SAT_OFFERED=96          # 6x the bound
SAT_WAVES=4
start_server JYT_WEB_MAX_CONNECTIONS="$SAT_CAP" JYT_WEB_SELFLOG_MS=500
assert_owns_listener
SAT_PID_BEFORE="$SRV_PID"
w=1
while [ "$w" -le "$SAT_WAVES" ]; do
  WAVE=$(ruby "$WORK/burst.rb" "$PORT" "$SAT_OFFERED" /slow 30)
  printf '  wave %s/%s: %s\n' "$w" "$SAT_WAVES" "$WAVE"
  echo "$WAVE" | grep -q 'HANG' && fail "wave $w: a connection HUNG under saturation -- over-bound connections must be refused, not parked"
  echo "$WAVE" | grep -q 'EMPTY' && fail "wave $w: a connection was closed with no response under saturation -- the refusal must be loud"
  echo "$WAVE" | grep -q 'OTHER' && fail "wave $w: a connection got neither 200 nor 503 under saturation: $WAVE"
  # Accounting must close: every offered connection is accounted for by exactly one of the two outcomes, so nothing was silently dropped.
  GOT200=$(echo "$WAVE" | sed -n 's/.*200=\([0-9]*\).*/\1/p'); GOT200=${GOT200:-0}
  GOT503=$(echo "$WAVE" | sed -n 's/.*503=\([0-9]*\).*/\1/p'); GOT503=${GOT503:-0}
  [ $(( GOT200 + GOT503 )) -eq "$SAT_OFFERED" ] \
    || fail "wave $w: $GOT200 served + $GOT503 refused != $SAT_OFFERED offered -- connections went missing: $WAVE"
  [ "$GOT503" -gt 0 ] \
    || fail "wave $w: offering $SAT_OFFERED connections against a bound of $SAT_CAP refused NONE, so the bound did not engage and this step proves nothing: $WAVE"
  w=$((w+1))
done
# SURVIVAL: the process that answered the first wave answers the last one.
kill -0 "$SAT_PID_BEFORE" 2>/dev/null || fail "the server did not survive saturation (pid $SAT_PID_BEFORE is gone)"
assert_owns_listener
SURV=$(ruby "$WORK/cold.rb" "$PORT" 20)
printf '  post-saturation probe: %s\n' "$SURV"
echo "$SURV" | grep -q 'cold_status=200' || fail "the server survived as a process but no longer serves after saturation: $SURV"
# The bound held: the server's own high-water mark of serving threads, reported every JYT_WEB_SELFLOG_MS, never exceeded the bound.
PEAK=$(sed -n 's/.*conn_peak=\([0-9]*\).*/\1/p' "$WORK/server.log" | sort -n | tail -1)
printf '  server-reported peak serving threads = %s (bound %s)\n' "${PEAK:-<none>}" "$SAT_CAP"
[ -n "$PEAK" ] || { cat "$WORK/server.log" >&2; fail "the server never reported conn_peak, so the bound holding is unwitnessed"; }
[ "$PEAK" -le "$SAT_CAP" ] \
  || fail "serving threads peaked at $PEAK against a bound of $SAT_CAP -- the bound does not bound"
[ "$PEAK" -gt 1 ] \
  || fail "serving threads peaked at $PEAK, so saturation never actually loaded the pool and the assertion above is vacuous"
REJ=$(sed -n 's/.*conn_rejected=\([0-9]*\).*/\1/p' "$WORK/server.log" | sort -n | tail -1)
printf '  server-reported refusals = %s\n' "${REJ:-<none>}"
[ -n "$REJ" ] && [ "$REJ" -gt 0 ] \
  || fail "the server reported no refusals after saturation, so its own instrument disagrees with the clients' 503s"

# ================================================ a spike does not persist ==
step "threads-retire"
# Pool threads retire on an idle timeout so a spike's cost is TEMPORARY, reported as live serving-thread COUNTS before and after because a thread count is what this slice actually controls.
POOL_IDLE_MS=2000
start_server JYT_WEB_SELFLOG_MS=500
POOL_IDLE_MS=""
assert_owns_listener
SPIKE=48
ruby "$WORK/hold_idle.rb" "$PORT" "$SPIKE" 6 >"$WORK/held_spike.log" 2>&1 &
SPIKE_PID=$!
sleep 4
grep -q "held=$SPIKE" "$WORK/held_spike.log" \
  || fail "client did not hold $SPIKE connections: $(cat "$WORK/held_spike.log")"
DURING=$(sed -n 's/.*conn_threads=\([0-9]*\)\/.*/\1/p' "$WORK/server.log" | sort -n | tail -1)
printf '  live serving threads during the spike = %s (offered %s)\n' "${DURING:-<none>}" "$SPIKE"
[ -n "$DURING" ] && [ "$DURING" -ge "$SPIKE" ] \
  || fail "only $DURING serving threads for $SPIKE held connections, so the spike never happened and the retirement assertion below would be vacuous"
# Let the holders go and give the idle timeout room to fire.
kill "$SPIKE_PID" 2>/dev/null || true
wait "$SPIKE_PID" 2>/dev/null || true
sleep 8
AFTER=$(sed -n 's/.*conn_threads=\([0-9]*\)\/.*/\1/p' "$WORK/server.log" | tail -1)
PEAK_SEEN=$(sed -n 's/.*conn_peak=\([0-9]*\).*/\1/p' "$WORK/server.log" | sort -n | tail -1)
printf '  live serving threads after the spike = %s (peak high-water mark still %s)\n' \
  "${AFTER:-<none>}" "${PEAK_SEEN:-<none>}"
[ -n "$AFTER" ] || { cat "$WORK/server.log" >&2; fail "the server stopped reporting conn_threads"; }
# Retirement must be real, not cosmetic: a handful of threads may still be inside their final read, but the spike's worth of threads must be gone.
[ "$AFTER" -le $(( SPIKE / 4 )) ] \
  || fail "$AFTER serving threads are still resident $((8))s after a $SPIKE-connection spike released and an idle timeout of ${POOL_IDLE_MS:-2000}ms -- threads are not retiring, so one spike costs the process permanently"
# The high-water mark must NOT be reset by retirement: it is the record of what happened, and an instrument that forgets is worse than no instrument.
[ -n "$PEAK_SEEN" ] && [ "$PEAK_SEEN" -ge "$SPIKE" ] \
  || fail "conn_peak reads $PEAK_SEEN after a $SPIKE-connection spike -- the high-water mark was lost, so the spike is now unwitnessed"

# ====================================================== the stack size is real ==
step "explicit-thread-stack"
# The pool sets pthread_attr_setstacksize explicitly rather than inheriting RLIMIT_STACK (this project's launchers raise it to `ulimit -s 65520` = 64 MB), proven by per-connection RESERVED address space tracking the configured stack 1:1; deliberately NOT a command substitution, since a subshell would strand SRV_PID and swallow fail's exit.
PER_CONN_KB=0
measure_vsz_per_conn() {   # measure_vsz_per_conn <stack_kb> <conns> -> PER_CONN_KB
  kb="$1"; n="$2"
  start_server JYT_WEB_CONN_STACK_KB="$kb"
  assert_owns_listener
  v0=$(ps -o vsz= -p "$SRV_PID" 2>/dev/null | tr -dc '0-9')
  [ -n "$v0" ] || fail "could not read baseline VSZ for pid $SRV_PID (stack=${kb}KB)"
  ruby "$WORK/hold_idle.rb" "$PORT" "$n" 25 >"$WORK/held_$kb.log" 2>&1 &
  hp=$!
  sleep 5
  v1=$(ps -o vsz= -p "$SRV_PID" 2>/dev/null | tr -dc '0-9')
  [ -n "$v1" ] || fail "server died while holding $n connections at stack=${kb}KB"
  grep -q "held=$n" "$WORK/held_$kb.log" \
    || fail "client did not hold $n connections at stack=${kb}KB: $(cat "$WORK/held_$kb.log")"
  kill "$hp" 2>/dev/null || true
  wait "$hp" 2>/dev/null || true
  PER_CONN_KB=$(( (v1 - v0) / n ))
}
SMALL_KB=512
LARGE_KB=4096
NCONN=64
measure_vsz_per_conn "$SMALL_KB" "$NCONN"; PER_SMALL=$PER_CONN_KB
measure_vsz_per_conn "$LARGE_KB" "$NCONN"; PER_LARGE=$PER_CONN_KB
printf '  VSZ per held connection: %s KB at stack=%sKB, %s KB at stack=%sKB\n' \
  "$PER_SMALL" "$SMALL_KB" "$PER_LARGE" "$LARGE_KB"
# The difference must be the stack difference: generous slack for the non-stack per-connection mappings, but the 3584 KB signal is 100x any noise.
DELTA=$(( PER_LARGE - PER_SMALL ))
EXPECT=$(( LARGE_KB - SMALL_KB ))
LO=$(( EXPECT - EXPECT / 4 ))
[ "$DELTA" -ge "$LO" ] \
  || fail "raising JYT_WEB_CONN_STACK_KB from $SMALL_KB to $LARGE_KB moved reserved space per connection by only ${DELTA}KB (expected ~${EXPECT}KB) -- pthread_attr_setstacksize is NOT being applied, so the cap does not bound memory"
# Negative control: the small setting must NOT already be the large one.
[ "$PER_SMALL" -lt "$LARGE_KB" ] \
  || fail "at stack=${SMALL_KB}KB the per-connection reservation is already ${PER_SMALL}KB -- the stack size is being ignored"

cleanup
printf 'regression_web_connection_pool: PASS\n'
