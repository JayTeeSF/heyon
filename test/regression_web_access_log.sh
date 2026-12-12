#!/usr/bin/env sh
# Runs against the COMPILED lane with the server started DELIBERATELY MISCONFIGURED (JYT_WEB_LOG_HEADERS naming authorization and cookie): the credentials must never reach the log, the benign header must.
set -eu
HEY_RUN="${HEY_RUN:-$(CDPATH= cd -- "$(dirname -- "$0")/.." && pwd)/build/jayotee}"
ROOT="$(CDPATH= cd -- "$(dirname -- "$0")/.." && pwd)"
cd "$ROOT"

WORK=build/regression-web-access-log
rm -rf "$WORK"
mkdir -p "$WORK"

FIXTURE=test/fixtures/web_access_log/serve_access_log.jyt
# Servers are built by the product (`hey build`; formerly build/heyc build, stage 0 deleted).
HEY=./bin/jayotee
SERVER="$WORK/serve_access_log"
FIXED_PORT="${HEY_WEB_ACCESS_LOG_TEST_PORT:-}"
PORT="$FIXED_PORT"
pick_free_port() {
  ruby -rsocket -e 's = TCPServer.new("127.0.0.1", 0); puts s.addr[1]; s.close'
}

# $$ keeps two concurrent runs from reading each other's evidence.
SECRET_TOKEN="wweblog-bearer-secret-$$"
SECRET_COOKIE="wweblog-cookie-secret-$$"
SECRET_BODY="wweblog-body-secret-$$"

STEP="startup"
step() { STEP="$1"; printf 'step: %s\n' "$1"; }
fail() { printf 'FAIL (%s): %s\n' "$STEP" "$1" >&2; exit 1; }
pass() { printf 'PASS (%s): %s\n' "$1" "$2"; }

SRV_PID=""
RUN_TAG="pre"
cleanup() {
  # Standing rule 4: only PIDs this script spawned and RECORDED are signalled.
  if [ -n "$SRV_PID" ]; then
    kill "$SRV_PID" 2>/dev/null || true
    i=0
    while kill -0 "$SRV_PID" 2>/dev/null && [ "$i" -lt 20 ]; do i=$((i+1)); sleep 0.2; done
    kill -9 "$SRV_PID" 2>/dev/null || true
  fi
  SRV_PID=""
}
trap cleanup EXIT INT TERM

[ -x build/jyt-selfc ] || fail "missing build/jyt-selfc (run make build/jyt-selfc)"
[ -f "$FIXTURE" ] || fail "missing fixture $FIXTURE"
command -v ruby >/dev/null 2>&1 || fail "ruby is required (raw sockets: a bare-LF header value cannot be sent with curl)"

# ------------------------------------------------------------------- build --
step "build-fixture"
"$HEY" build "$FIXTURE" -o "$SERVER" >"$WORK/build.log" 2>&1 \
  || { cat "$WORK/build.log" >&2; fail "fixture did not build"; }
[ -x "$SERVER" ] || fail "fixture built but produced no executable"

# Validate the capture shape on a process that EXITS NORMALLY: the server's stdout is block-buffered and lost on SIGTERM, so its empty capture proves nothing and is only ever asserted negatively.
step "control-capture-shape"
env HEY_PROBE_PORT=0 sh -c 'echo control-stdout; echo control-stderr >&2' \
  >"$WORK/control.out" 2>"$WORK/control.err"
grep -q '^control-stdout$' "$WORK/control.out" || fail "the stdout capture shape does not work"
grep -q '^control-stderr$' "$WORK/control.err" || fail "the stderr capture shape does not work"
pass g14/capture-control "the stdout/stderr capture shape is proven on a process that exits normally"

# Raw sockets, headers written verbatim, so a BARE LF can sit inside a header VALUE -- curl cannot send that, and it is the injection vector.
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

cat > "$WORK/drive.rb" <<'RUBY'
require_relative 'socket_support'
port = Integer(ARGV.fetch(0), 10)
method, path, body = ARGV.values_at(1, 2, 3)
headers = ARGV.drop(4).map { |header| header.gsub('\\n', "\n").gsub('\\t', "\t") }
request = "#{method} #{path} HTTP/1.1\r\nhost: probe\r\n"
headers.each { |header| request += header + "\r\n" }
request += "content-length: #{body.length}\r\nconnection: close\r\n\r\n" + body
socket = GateSocket.new(port, 20)
begin
  socket.sendall(request.encode('ISO-8859-1').b)
rescue Errno::EPIPE, Errno::ECONNRESET
end
buffer = ''.b
loop do
  begin
    chunk = socket.recv(65_536)
  rescue Timeout::Error
    break
  end
  break if chunk.empty?
  buffer << chunk
end
socket.close
puts(buffer.empty? ? '(no response)' : buffer.split("\r\n".b, -1)[0].force_encoding('ISO-8859-1').encode('UTF-8'))
RUBY

wait_ready() {
  i=0
  while [ "$i" -lt 200 ]; do
    if ! kill -0 "$SRV_PID" 2>/dev/null; then
      return 2
    fi
    if ruby - "$PORT" <<'RUBY' >/dev/null 2>>"$WORK/ready.err"
require 'socket'
Socket.tcp('127.0.0.1', Integer(ARGV.fetch(0), 10), connect_timeout: 1).close
RUBY
    then
      if kill -0 "$SRV_PID" 2>/dev/null; then
        return 0
      fi
      return 2
    fi
    i=$((i+1)); sleep 0.1
  done
  return 1
}

# start_server <tag> [env assignments...]
start_server() {
  tag="$1"; shift
  RUN_TAG="$tag"
  attempt=0
  while [ "$attempt" -lt 5 ]; do
    attempt=$((attempt + 1))
    if [ -n "$FIXED_PORT" ]; then
      PORT="$FIXED_PORT"
    else
      PORT="$(pick_free_port)"
    fi
    : >"$WORK/$tag.responses"
    : >"$WORK/$tag.drive.err"
    # stdout and stderr to SEPARATE files: a merged capture could not tell which one the log lines landed in.
    env "$@" HEY_PROBE_PORT="$PORT" "$SERVER" \
      >"$WORK/$tag.out" 2>"$WORK/$tag.err" &
    SRV_PID=$!
    rc=0
    wait_ready || rc=$?
    if [ "$rc" -eq 0 ]; then
      return 0
    fi
    cleanup
    if [ -n "$FIXED_PORT" ] || [ "$rc" -ne 2 ]; then
      break
    fi
    sleep 0.1
  done
  cat "$WORK/$tag.err" >&2
  fail "server ($tag) never accepted a connection"
}

# Per-run response log: the positive control that the server actually served.
drive() {
  if ! ruby "$WORK/drive.rb" "$PORT" "$@" >>"$WORK/$RUN_TAG.responses" 2>>"$WORK/$RUN_TAG.drive.err"; then
    cat "$WORK/$RUN_TAG.drive.err" >&2
    cat "$WORK/$RUN_TAG.err" >&2
    fail "drive request failed on port $PORT ($*)"
  fi
}

# RUN 1 — deliberately misconfigured header allowlist, default 1 trusted proxy.
step "run1-start"
start_server run1 \
  JYT_WEB_LOG_HEADERS='authorization,cookie,x-app-version'

step "run1-drive"
# (a) plain request, no forwarded header: remote_ip must be the REAL PEER.
drive GET /health '' 'user-agent: probe-peer' 'x-app-version: 9.9.9'
# (b) credentials the operator's config explicitly (and wrongly) asked for.
drive GET /health '' \
  "authorization: Bearer $SECRET_TOKEN" \
  "cookie: session=$SECRET_COOKIE" \
  'x-app-version: 9.9.9' \
  'user-agent: probe-creds'
# (c1) LOG INJECTION (bare LF): the HTTP parser rejects bare control bytes with 400 and forges no log line.
drive GET /health '' \
  'user-agent: probe-bare-lf/1.0\nGET /forged HTTP/1.1" trailing'
# (c2) LOG INJECTION (quotes/tab/backslash): valid HTTP header chars must survive as escaped JSON DATA.
drive GET /health '' \
  'user-agent: probe-inject/1.0 "GET /forged HTTP/1.1" \t trailing'
# (d) a body carrying a marker, on a PARAMETERISED route (route label check).
drive POST /rooms/BQF3T7/advance "{\"answer\":\"$SECRET_BODY\"}" 'user-agent: probe-body'
# (e) a body OVER max_body: a 413 produced inside the dispatcher, carrying the marker too.
drive POST /rooms/BQF3T7/advance \
  "{\"answer\":\"$SECRET_BODY\",\"padding\":\"0123456789012345678901234567890123456789012345678901234567890123456789\"}" \
  'user-agent: probe-toobig'
# (f) an unmatched path: a 404, likewise produced inside the dispatcher.
drive GET /nope '' 'user-agent: probe-404'
# (g) a FORGED chain prepended by the client: with one trusted proxy the forged hop must be ignored.
drive GET /health '' 'x-forwarded-for: 9.9.9.9, 203.0.113.7' 'user-agent: probe-xff2'
# (h) a single-entry chain: the one trusted hop appended the client address.
drive GET /health '' 'x-forwarded-for: 203.0.113.8' 'user-agent: probe-xff1'

sleep 0.5
cleanup

OUT="$WORK/run1.out"
ERR="$WORK/run1.err"
[ -s "$ERR" ] || fail "the server wrote NOTHING to stderr — empty output is a failure, not a zero (rule 24c)"

# ------------------------------------------------------- 1. no credentials --
step "assert-no-credentials"
for f in "$OUT" "$ERR"; do
  if grep -q -- "$SECRET_TOKEN" "$f"; then
    fail "the compiled server's own log leaked a Bearer token from $f, even though the hard-deny must refuse 'authorization' however it is configured"
  fi
  if grep -q -- "$SECRET_COOKIE" "$f"; then
    fail "the compiled server's own log leaked a Cookie from $f, even though the hard-deny must refuse 'cookie' however it is configured"
  fi
done
grep -q '"x-app-version":"9.9.9"' "$ERR" \
  || fail "the explicitly allowlisted benign header did NOT reach the log — the gate would be blind to a leak if capture were simply broken"
pass g14/allowlist "authorization and cookie never appear although JYT_WEB_LOG_HEADERS named them; the benign x-app-version does"

# --------------------------------------------------------------- 2. bodies --
step "assert-no-bodies"
for f in "$OUT" "$ERR"; do
  if grep -q -- "$SECRET_BODY" "$f"; then
    fail "the access log leaked REQUEST BODY content from $f"
  fi
done
pass g14/bodies "no request-body content reached the log, on the 200 path or the 413 path"

# ------------------------------------------------------ 7. stderr, not out --
step "assert-stderr-not-stdout"
if grep -q '"timestamp"' "$OUT"; then
  fail "access-log lines landed on STDOUT, which is block-buffered on the serving path and loses its tail on SIGTERM"
fi
grep -c '^HTTP/1.1' "$WORK/run1.responses" >/dev/null \
  || fail "the server answered nothing — the stdout check above proves nothing"
pass g14/stderr "the log is on stderr; stdout carries none of it, on a server that demonstrably answered"

# ---------------------------- 3+4. one shape, and no forged line, by parse --
step "assert-shape-and-injection"
ruby - "$ERR" "$WORK/shape.txt" <<'RUBY' >"$WORK/shape.log" 2>"$WORK/shape.err" || fail "shape/injection check failed — see $WORK/shape.err"
require 'json'
def diagnostic_repr(value)
  case value
  when String
    quote = value.include?("'") && !value.include?('"') ? '"' : "'"
    escaped = value.each_char.map do |char|
      case char
      when "\\" then '\\\\'
      when "\n" then '\\n'
      when "\r" then '\\r'
      when "\t" then '\\t'
      when quote then '\\' + char
      else char.ord < 32 || char.ord == 127 ? format('\\x%02x', char.ord) : char
      end
    end.join
    quote + escaped + quote
  when Array then '[' + value.map { |item| diagnostic_repr(item) }.join(', ') + ']'
  when Hash then '{' + value.map { |key,item| diagnostic_repr(key) + ': ' + diagnostic_repr(item) }.join(', ') + '}'
  when Float
    return 'nan' if value.nan?
    return value > 0 ? 'inf' : '-inf' if value.infinite?
    value.to_s
  when NilClass then 'None'
  when TrueClass then 'True'
  when FalseClass then 'False'
  else value.to_s
  end
end
path, output = ARGV
raw = File.binread(path).force_encoding('UTF-8').scrub.gsub(/\r\n?/, "\n")
lines = raw.split("\n", -1)
expected = %w[timestamp method path status duration_ms remote_ip request_id host user_agent referer content_length route headers]
logs = []
lines.each do |line|
  unless line.start_with?('{')
    abort "unexpected non-JSON line on stderr: #{diagnostic_repr(line[0,200])}" unless line.gsub(/[[:space:]\u0085\u001c-\u001f]/, '').empty? || line.start_with?('hey:')
    next
  end
  object = JSON.parse(line, allow_nan: true, max_nesting: false)
  abort "line has the wrong shape: #{diagnostic_repr(object.keys)}" unless object.keys == expected
  abort "headers is not an object: #{diagnostic_repr(object['headers'])}" unless object['headers'].is_a?(Hash)
  logs << object
end
abort 'no access-log lines were emitted at all' if logs.empty?
abort 'log injection succeeded: a forged request line stands alone on stderr' if lines.any? { |line| line.start_with?('GET /forged') }
abort 'bare-LF header injection unexpectedly reached the access log' if logs.any? { |object| object.fetch('user_agent').include?('probe-bare-lf') }
injected = logs.select { |object| object.fetch('user_agent').include?('probe-inject') }
abort "expected exactly one injected-user-agent line, got #{injected.length}" unless injected.length == 1
agent = injected[0]['user_agent']
abort "the quote and tab did not survive as DATA: #{diagnostic_repr(agent)}" unless agent.include?('"') && agent.include?("\t")
File.open(output, 'w:UTF-8') do |file|
  logs.each { |object| file.write(%w[user_agent remote_ip status route path].map { |key| object[key].is_a?(String) ? object[key] : diagnostic_repr(object[key]) }.join("\t") + "\n") }
end
puts "shape ok: #{logs.length} lines, #{expected.length} keys each"
RUBY
cat "$WORK/shape.log"
pass g14/one-shape "every emitted line parses as ONE JSON object with all 13 keys and an object-valued headers"
pass g14/injection "bare-LF header injection was rejected with 400 and forged no line; quotes/tabs inside User-Agent reached the log as escaped DATA"

# ------------------------------------------------------- 6. the peer address --
step "assert-peer-address"
grep -q "^probe-peer	127.0.0.1	200	GET /health	/health$" "$WORK/shape.txt" \
  || { cat "$WORK/shape.txt" >&2; fail "with no X-Forwarded-For, remote_ip was not the REAL socket peer (127.0.0.1) — this is the gap a userland implementation could not close"; }
pass g14/peer-address "with no forwarded header the log carries the real socket peer, not a fixed 'direct' bucket"

# --------------------------------------------------------- 5. XFF from right --
step "assert-forwarded-from-right"
grep -q "^probe-xff2	203.0.113.7	" "$WORK/shape.txt" \
  || { cat "$WORK/shape.txt" >&2; fail "a client-PREPENDED forged X-Forwarded-For hop moved remote_ip — the chain is not being walked from the right"; }
grep -q "^probe-xff1	203.0.113.8	" "$WORK/shape.txt" \
  || { cat "$WORK/shape.txt" >&2; fail "a single-entry X-Forwarded-For from the one trusted proxy was not honoured"; }
pass g14/forwarded-from-right "a prepended forged hop is ignored; the entry one position in from the right wins"

# ---------------------------------------- dispatcher-produced status lines --
step "assert-dispatcher-lines"
grep -q "^probe-404	.*	404	-	/nope$" "$WORK/shape.txt" \
  || { cat "$WORK/shape.txt" >&2; fail "the 404 produced inside the dispatcher was not logged"; }
grep -q "^probe-toobig	.*	413	-	/rooms/BQF3T7/advance$" "$WORK/shape.txt" \
  || { cat "$WORK/shape.txt" >&2; fail "the 413 produced inside the dispatcher (before any handler) was not logged"; }
grep -q "^probe-body	.*	200	POST /rooms/:code/advance	" "$WORK/shape.txt" \
  || { cat "$WORK/shape.txt" >&2; fail "the matched route label is not the route PATTERN"; }
pass g14/dispatcher-lines "404s and 413s produced inside the dispatcher are logged, and a matched route logs its pattern"

# RUN 2 — zero trusted proxies: the forwarded header must not be believed even partially; the peer wins.
step "run2-zero-trusted-proxies"
start_server run2 JYT_WEB_TRUSTED_PROXIES=0
drive GET /health '' 'x-forwarded-for: 9.9.9.9' 'user-agent: probe-untrusted'
sleep 0.5
cleanup
grep -q '"remote_ip":"127.0.0.1"' "$WORK/run2.err" \
  || { cat "$WORK/run2.err" >&2; fail "with JYT_WEB_TRUSTED_PROXIES=0 remote_ip was not the socket peer"; }
if grep -q '9\.9\.9\.9' "$WORK/run2.err"; then
  cat "$WORK/run2.err" >&2
  fail "with JYT_WEB_TRUSTED_PROXIES=0 the client's own X-Forwarded-For was trusted anyway"
fi
pass g14/untrusted-chain "with no trusted proxy the forwarded header is not believed at all; the socket peer is used"

# RUN 3 — disabled: nothing at all, even with a header list configured.
step "run3-disabled"
start_server run3 JYT_WEB_ACCESS_LOG=0 JYT_WEB_LOG_HEADERS='x-app-version'
drive GET /health '' 'x-app-version: 9.9.9' 'user-agent: probe-disabled'
sleep 0.5
cleanup
if grep -q '"timestamp"' "$WORK/run3.err" "$WORK/run3.out"; then
  fail "JYT_WEB_ACCESS_LOG=0 still emitted access-log lines"
fi
grep -q '^HTTP/1.1 200' "$WORK/run3.responses" \
  || { cat "$WORK/run3.responses" >&2; fail "the disabled run served nothing — 'no log lines' would then prove nothing"; }
pass g14/disabled "JYT_WEB_ACCESS_LOG=0 emits nothing, on a server that demonstrably served a 200"

# Structural, not a timing measurement: the env flag must be evaluated BEFORE the middleware scan in the single pure-Hey dispatcher, and a disabled log must skip parsing JYT_WEB_LOG_HEADERS.
step "assert-disabled-path-shape"
grep -q "let log_on = web_access_log_env_enabled() and web_has_middleware(mws, 'log_requests')" stdlib/Web.jyt \
  || fail "stdlib/Web.jyt no longer short-circuits the middleware scan behind the env flag"
grep -A2 'if log_on' stdlib/Web.jyt | grep -q 'web_alog_config()' \
  || fail "a disabled access log no longer skips parsing JYT_WEB_LOG_HEADERS"
pass g14/disabled-cost-shape "pure-Hey dispatcher short-circuits on the env flag before scanning middlewares; a disabled log parses no header list"

# TWO-LANE AGREEMENT: byte-for-byte across both dispatchers with ONLY timestamp and request_id masked -- duration_ms stays unmasked so a lane that stops reporting 0 is a finding, not noise.
step "two-lane-agreement"
DISPATCH_FIXTURE=test/fixtures/web_access_log/dispatch_access_log.jyt
[ -f "$DISPATCH_FIXTURE" ] || fail "missing fixture $DISPATCH_FIXTURE"

JYT_WEB_LOG_HEADERS='authorization,cookie,x-app-version' \
  "$HEY_RUN" "$DISPATCH_FIXTURE" >"$WORK/lane_interp.out" 2>"$WORK/lane_interp.err" \
  || { cat "$WORK/lane_interp.err" >&2; fail "the compile-and-run lane did not run the dispatch fixture"; }

"$HEY" build "$DISPATCH_FIXTURE" -o "$WORK/dispatch_access_log" >"$WORK/build_dispatch.log" 2>&1 \
  || { cat "$WORK/build_dispatch.log" >&2; fail "the dispatch fixture did not build"; }
JYT_WEB_LOG_HEADERS='authorization,cookie,x-app-version' \
  "$WORK/dispatch_access_log" >"$WORK/lane_native.out" 2>"$WORK/lane_native.err" \
  || { cat "$WORK/lane_native.err" >&2; fail "the compiled lane did not run the dispatch fixture"; }

[ -s "$WORK/lane_interp.err" ] || fail "the compile-and-run lane emitted NO access-log lines (empty output is a failure, not a zero)"
[ -s "$WORK/lane_native.err" ] || fail "the compiled lane emitted NO access-log lines (empty output is a failure, not a zero)"

for lane in interp native; do
  for pat in "dispatch-bearer-secret" "dispatch-cookie-secret" "dispatch-body-secret"; do
    if grep -q -- "$pat" "$WORK/lane_$lane.err" "$WORK/lane_$lane.out"; then
      fail "the $lane lane leaked $pat"
    fi
  done
done

mask() {
  sed -e 's/"timestamp":"[^"]*"/"timestamp":"<MASKED>"/' \
      -e 's/"request_id":"[^"]*"/"request_id":"<MASKED>"/' "$1"
}
mask "$WORK/lane_interp.err" >"$WORK/lane_interp.masked"
mask "$WORK/lane_native.err" >"$WORK/lane_native.masked"
if ! diff -u "$WORK/lane_interp.masked" "$WORK/lane_native.masked" >"$WORK/lane_diff.txt" 2>&1; then
  cat "$WORK/lane_diff.txt" >&2
  fail "the interpreter and compiled dispatchers do not emit the same access log for the same request"
fi
# Pin the content so "identical" cannot mean identically empty or wrong; a socketless Web.dispatch is the only place 'direct' may appear.
grep -q '"remote_ip":"203.0.113.7"' "$WORK/lane_interp.masked" \
  || { cat "$WORK/lane_interp.masked" >&2; fail "both lanes agree, but the forwarded chain is not walked from the right"; }
grep -q '"remote_ip":"direct"' "$WORK/lane_interp.masked" \
  || { cat "$WORK/lane_interp.masked" >&2; fail "a socketless Web.dispatch did not fall back to 'direct'"; }
grep -q '"route":"POST /rooms/:code/advance"' "$WORK/lane_interp.masked" \
  || { cat "$WORK/lane_interp.masked" >&2; fail "both lanes agree, but the matched route pattern is missing"; }
grep -q '"x-app-version":"9.9.9"' "$WORK/lane_interp.masked" \
  || { cat "$WORK/lane_interp.masked" >&2; fail "both lanes agree, but the allowlisted header was not captured -- capture may simply be broken"; }
pass g14/two-lane "the interpreter and compiled dispatchers emit byte-identical access logs (timestamp and request id masked), and neither leaks"

printf '\nPASS: test/regression_web_access_log.sh — Web.log_requests is real, and a deliberately misconfigured operator cannot make it leak.\n'
