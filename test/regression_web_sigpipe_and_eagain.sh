#!/usr/bin/env sh
# The SIGPIPE disposition must be tested with `kill -PIPE`, not a socket reset: on Darwin a mid-response reset reports ECONNRESET, which raises no signal, so a reset-based test is green forever.
set -eu
ROOT="$(CDPATH= cd -- "$(dirname -- "$0")/.." && pwd)"
cd "$ROOT"

WORK=build/regression-web-sigpipe
rm -rf "$WORK"
mkdir -p "$WORK"

FIXTURE=test/fixtures/web_sigpipe/serve_sigpipe.jyt
# Servers are built by the product (`hey build`; formerly build/heyc build, stage 0 deleted).
HEY=./bin/jayotee
SERVER="$WORK/serve_sigpipe"

STEP="startup"
step() { STEP="$1"; printf 'step: %s\n' "$1"; }
fail() { printf 'FAIL (%s): %s\n' "$STEP" "$1" >&2; exit 1; }

SRV_PID=""
cleanup() {
  [ -n "$SRV_PID" ] && kill "$SRV_PID" 2>/dev/null || true
  # Sweep by path too: an aborted earlier run leaves a server on the port and the readiness probe would measure THAT one.
  pkill -f "$ROOT/$SERVER" 2>/dev/null || true
  SRV_PID=""
}
trap cleanup EXIT INT TERM

[ -x build/jyt-selfc ] || fail "missing build/jyt-selfc (run make build/jyt-selfc)"
[ -f "$FIXTURE" ] || fail "missing fixture $FIXTURE"
command -v ruby >/dev/null 2>&1 || fail "ruby is required: only a raw socket client can RST a connection mid-response"
command -v lsof >/dev/null 2>&1 || fail "lsof is required to prove the process under measurement owns the listener"

PORT="${HEY_WEB_SIGPIPE_TEST_PORT:-$(ruby -rsocket -e 's = TCPServer.new("127.0.0.1", 0); puts s.addr[1]; s.close')}"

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

cat > "$WORK/reset_mid_response.rb" <<'RUBY'
require_relative 'socket_support'
port = Integer(ARGV.fetch(0),10)
socket = GateSocket.new(port,10)
socket.sendall("GET /big HTTP/1.1\r\nhost: reset\r\nconnection: close\r\n\r\n".b)
got = 0
begin
  while got < 2048
    chunk = socket.recv(1024)
    break if chunk.empty?
    got += chunk.bytesize
  end
rescue StandardError => error
  puts "recv_exception=#{gate_error_name(error)}"
end
puts "read_before_reset=#{got}"
socket.setsockopt(Socket::SOL_SOCKET, Socket::SO_LINGER, [1,0].pack('ii'))
socket.close
puts 'reset_sent=1'
STDOUT.flush
sleep 0.5
RUBY

cat > "$WORK/fullread.rb" <<'RUBY'
require_relative 'socket_support'
port, path = Integer(ARGV.fetch(0),10), ARGV.fetch(1)
slow = ARGV.length > 2 ? Float(ARGV[2]) : 0.0
socket = GateSocket.new(port,30)
socket.sendall("GET #{path} HTTP/1.1\r\nhost: drain\r\nconnection: close\r\n\r\n".encode('UTF-8').b)
buffer = ''.b
begin
  until buffer.include?("\r\n\r\n".b)
    chunk = socket.recv(65_536)
    break if chunk.empty?
    buffer << chunk
  end
rescue StandardError => error
  puts "status=RECV_ERR/#{gate_error_name(error)}"
  exit 0
end
head, separator, rest = buffer.partition("\r\n\r\n".b)
length = 0
head.split("\r\n".b,-1).each do |line|
  length = Integer(line.split(':'.b,-1)[1].strip,10) if line.downcase.start_with?('content-length:'.b)
end
status = head.include?('200 OK'.b) ? '200' : 'OTHER'
got = rest.bytesize
begin
  while got < length
    sleep slow if slow > 0
    chunk = socket.recv(65_536)
    break if chunk.empty?
    got += chunk.bytesize
  end
rescue StandardError => error
  puts "status=#{status} content_length=#{length} body_bytes=#{got} complete=#{got == length ? 'True' : 'False'} recv_err=#{gate_error_name(error)}"
  exit 0
end
socket.close
puts "status=#{status} content_length=#{length} body_bytes=#{got} complete=#{got == length ? 'True' : 'False'}"
RUBY

start_server() {   # start_server [EXTRA_ENV=value ...]
  cleanup
  sleep 1
  ( env HEY_PROBE_PORT="$PORT" HEY_PROBE_WORKERS=2 "$@" \
      "$SERVER" >"$WORK/server.log" 2>&1 & echo $! > "$WORK/pid" )
  SRV_PID=$(cat "$WORK/pid")
  # Readiness must be a real TCP connect, not a log line: `says` is block buffered into a file.
  i=0
  while [ "$i" -lt 40 ]; do
    if ruby -rsocket -e 'begin; Socket.tcp("127.0.0.1", Integer(ARGV.fetch(0),10), connect_timeout: 1).close; rescue StandardError; exit 1; end' "$PORT" 2>/dev/null; then return 0; fi
    kill -0 "$SRV_PID" 2>/dev/null || break
    i=$((i+1)); sleep 1
  done
  cat "$WORK/server.log" >&2
  fail "server did not come up on port $PORT"
}

# A reachable port is NOT proof it is OUR server: assert pid ownership of the LISTEN socket before measuring through it.
assert_owns_listener() {
  _ok=0
  _try=0
  while [ "$_try" -lt 10 ]; do
    if lsof -nP -p "$SRV_PID" 2>/dev/null | grep 'LISTEN' | grep -q ":$PORT"; then
      _ok=1
      break
    fi
    _try=$((_try + 1))
    sleep 0.2
  done
  [ "$_ok" -eq 1 ] \
    || fail "pid $SRV_PID does not own the LISTEN socket on :$PORT -- a stale server is answering and every result below would describe IT"
}

# ============================================== SIGPIPE does not kill it ==
step "sigpipe-ignored"
start_server
assert_owns_listener
BEFORE="$SRV_PID"

# The current in-process runtime must not spawn an unexpected child that could alter signal state.
KIDS=$(pgrep -P "$BEFORE" 2>/dev/null | tr '\n' ' ')
printf '  child processes of the server: [%s]\n' "$KIDS"
[ -z "$(echo "$KIDS" | tr -d ' ')" ] \
  || fail "the server spawned an unexpected child ($KIDS); a child could alter signal state and invalidate this probe"

# Positive control must run FIRST, or a later failure could be a server that never worked.
PRE=$(ruby "$WORK/fullread.rb" "$PORT" /alive)
printf '  pre-signal probe: %s\n' "$PRE"
echo "$PRE" | grep -q 'status=200 content_length=5 body_bytes=5 complete=True' \
  || fail "the server was not serving correctly BEFORE the signal, so this step proves nothing: $PRE"

kill -PIPE "$BEFORE" 2>/dev/null || fail "could not deliver SIGPIPE to pid $BEFORE"
sleep 2
kill -0 "$BEFORE" 2>/dev/null \
  || { cat "$WORK/server.log" >&2; fail "THE SERVER DIED ON SIGPIPE (pid $BEFORE is gone). Under the default disposition any peer that hangs up mid-response terminates the whole process -- the listener, every pool thread, and every other in-flight connection"; }
printf '  server survived SIGPIPE\n'

# ============================================== and it still serves after it ==
step "keeps-serving"
assert_owns_listener
POST=$(ruby "$WORK/fullread.rb" "$PORT" /alive)
printf '  post-signal probe: %s\n' "$POST"
echo "$POST" | grep -q 'status=200 content_length=5 body_bytes=5 complete=True' \
  || fail "the server survived the signal as a process but no longer serves: $POST"
[ "$SRV_PID" = "$BEFORE" ] \
  || fail "the pid changed ($BEFORE -> $SRV_PID): something restarted the server, so 'survived' is not what was measured"

# ============================================ surviving is not unkillability ==
step "clean-exit"
# The fix must ignore SIGPIPE and nothing else: survival bought by breaking SIGTERM is not survival.
kill -TERM "$BEFORE" 2>/dev/null || fail "could not signal the server"
i=0
while kill -0 "$BEFORE" 2>/dev/null && [ "$i" -lt 20 ]; do i=$((i+1)); sleep 0.5; done
kill -0 "$BEFORE" 2>/dev/null \
  && fail "the server ignored SIGTERM -- the SIGPIPE fix must not make the process unkillable"
printf '  server terminated on SIGTERM as expected\n'
SRV_PID=""

# ================================== a reset peer costs exactly one connection ==
step "reset-contained"
# This step witnesses CONTAINMENT, not the signal: on Darwin the write reports ECONNRESET rather than EPIPE.
start_server
assert_owns_listener
RESET_PID="$SRV_PID"
RST=$(ruby "$WORK/reset_mid_response.rb" "$PORT")
printf '  %s\n' "$(echo "$RST" | tr '\n' ' ')"
echo "$RST" | grep -q 'read_before_reset=2048' \
  || fail "the client did not read into the body before resetting, so the server was not provably mid-response: $RST"
echo "$RST" | grep -q 'reset_sent=1' || fail "the client never sent the reset: $RST"
sleep 2
kill -0 "$RESET_PID" 2>/dev/null \
  || { cat "$WORK/server.log" >&2; fail "the server died when one peer reset its connection mid-response (pid $RESET_PID is gone)"; }
STILL=$(ruby "$WORK/fullread.rb" "$PORT" /alive)
printf '  post-reset probe: %s\n' "$STILL"
echo "$STILL" | grep -q 'complete=True' \
  || fail "the server no longer serves after one peer reset its connection: $STILL"

# ==================================================== a big body is not lost ==
step "no-truncation"
start_server
assert_owns_listener
# Positive control: a small response on this same server, so a failure below is the write loop and not a broken server.
SMALL=$(ruby "$WORK/fullread.rb" "$PORT" /health)
printf '  small response: %s\n' "$SMALL"
echo "$SMALL" | grep -q 'complete=True' \
  || fail "the small response was already wrong, so the big-body assertion below would be vacuous: $SMALL"

BIG=$(ruby "$WORK/fullread.rb" "$PORT" /big)
printf '  big response:   %s\n' "$BIG"
echo "$BIG" | grep -q 'status=200' \
  || fail "the big response did not come back 200: $BIG"
echo "$BIG" | grep -q 'complete=True' \
  || fail "TRUNCATED RESPONSE: $BIG -- the server announced a content-length it then failed to deliver. That is jyt_web_writev_all treating EAGAIN as failure on a non-blocking accepted socket"
# Vacuity guard: the body must exceed a socket buffer pair, or the write loop never iterated.
BIG_CL=$(echo "$BIG" | sed -n 's/.*content_length=\([0-9]*\).*/\1/p')
[ -n "$BIG_CL" ] && [ "$BIG_CL" -ge 1048576 ] \
  || fail "the /big body is only ${BIG_CL:-<none>} bytes -- too small to force a partial writev, so this step proves nothing"

# ============================================== and not lost to a slow reader ==
step "slow-reader"
# The per-recv stall is required: a reader that keeps up perfectly can drain a big body even on the broken code.
SLOW=$(ruby "$WORK/fullread.rb" "$PORT" /big 0.02)
printf '  slow reader:    %s\n' "$SLOW"
echo "$SLOW" | grep -q 'complete=True' \
  || fail "TRUNCATED RESPONSE to a slow reader: $SLOW -- the EAGAIN retry is not bounded-waiting, it is giving up"

cleanup
printf 'regression_web_sigpipe_and_eagain: PASS\n'
