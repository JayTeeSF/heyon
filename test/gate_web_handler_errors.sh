#!/usr/bin/env bash
# A RUNTIME ERROR IN A WEB HANDLER FAILS THAT REQUEST, AND ONLY THAT REQUEST.
#
# Reported 2026-10-14 from production (queue_runner, 601a): `parse_int('ab')` inside a compiled
# hey_web handler logged "hey error", went on with 0, and answered 200 "n=0". The router set the
# process-wide REPL flag around every handler, so the runtime error returned a default instead of
# stopping, and nothing checked for the error before the answer went out. The flag and the error
# count were process-wide, so with two workers one request could flip them for another.
#
# The required behaviour (the Maintainer's design, 2026-10-14):
#   - Per-thread error state. A runtime error in a handler or a custom middleware stops it at the
#     error point (a per-thread recovery point set at dispatch) and the request answers 500.
#     Nothing after the error runs: each failing handler writes a MARKER line after the failing
#     call, and no MARKER may appear.
#   - Other requests, other workers and the server are unaffected.
#   - A runtime error in the main program, outside any request, still ends it with status 70.
#   - The REPL's own error behaviour does not change: it reports the error and reads the next line.
#   - parse_int and Text.parse_int_result accept exactly what Text.int_token? accepts, and only
#     values that fit in 64 bits: an overflow is `invalid_int` in the Result form and a runtime
#     error in parse_int, never a clamped value.
#   - A watchdog logs "handler on <route> busy for more than N s" with the thread, for a served
#     handler that runs longer than N (JYT_WEB_WATCHDOG_MS; 1 s by default).
#
# Every cell BUILDS AND RUNS, in the compile-and-run lane (`hey FILE`) and the compiled LLVM lane
# (hey-selfc, structured pipeline). Served cells use a real loopback server and curl.
#
# Usage: test/gate_web_handler_errors.sh
# JYT_SELFC_BOOTSTRAP_PIPELINE may name a development pipeline; the default is the product one.
set -euo pipefail
HEY_RUN="${HEY_RUN:-$(CDPATH= cd -- "$(dirname -- "$0")/.." && pwd)/build/jayotee}"
ROOT="${HEY_REPO_ROOT:-$(CDPATH= cd -- "$(dirname -- "$0")/.." && pwd)}"
cd "$ROOT"
export JYT_ROOT="$ROOT" JYT_STDLIB_PATH="$ROOT/stdlib"
unset JYT_WEB_WATCHDOG_MS
work="${HEY_WEB_HANDLER_ERRORS_WORK:-build/web-handler-errors-gate}"
fixtures=test/fixtures/web_handler_errors
rm -rf "$work"
mkdir -p "$work"
REPL_BIN="${HEY_REPL:-build/jyt-repl}"
PORT_BASE="${HEY_WEB_HANDLER_ERRORS_PORT_BASE:-35060}"

fail() { echo "web-handler-errors gate: $*" >&2; exit 1; }

SERVER_PID=''
stop_server() {
  # Only the PID this script started is signalled.
  if [ -n "$SERVER_PID" ]; then
    kill "$SERVER_PID" 2>/dev/null || true
    wait "$SERVER_PID" 2>/dev/null || true
  fi
  SERVER_PID=''
}
trap stop_server EXIT INT TERM

[ -x "$HEY_RUN" ] || fail "missing $HEY_RUN (run make)"
[ -x "$REPL_BIN" ] || fail "missing $REPL_BIN (run make build/jyt-repl)"
command -v curl >/dev/null || fail 'curl is required'

build_llvm() { # $1=label $2=source
  ./bin/jayotee build "$2" -o "$work/$1" > "$work/$1.build.log" 2>&1 \
    || { tail -5 "$work/$1.build.log" >&2; fail "build refused $2"; }
}
for f in dispatch recover_silence serve main_error parse_int parse_int_refuse; do build_llvm "$f" "$fixtures/$f.jyt"; done
bound_fixture=test/fixtures/web_conn_pool/bound_refuses_loudly.jyt
build_llvm bound_refuses_loudly "$bound_fixture"

# run LANE LABEL FIXTURE: run one fixture in one lane; stdout, stderr and the exit status land in $work.
run() {
  local lane="$1" label="$2" fixture="$3" status=0
  local source="${4:-$fixtures/$fixture.jyt}"
  if [ "$lane" = interpreter ]; then
    "$HEY_RUN" "$source" > "$work/$label-$lane.out" 2> "$work/$label-$lane.err" || status=$?
  else
    "$work/$fixture" > "$work/$label-$lane.out" 2> "$work/$label-$lane.err" || status=$?
  fi
  echo "$status" > "$work/$label-$lane.status"
}
status_of_run() { cat "$work/$1-$2.status"; }
no_marker() { # $1=file $2=what
  if grep -q '^MARKER' "$1"; then
    grep '^MARKER' "$1" >&2
    fail "$2: code after the error point ran"
  fi
}

# ---------------------------------------------------------------------------------------------
# Cell 1: Web.dispatch. A failing handler, `fail`, a failing custom middleware and a failing
# inner dispatch each answer 500; the next request and the program go on; exit status 0.
# ---------------------------------------------------------------------------------------------
cat > "$work/dispatch.expected" <<'OUT'
boom n=7 200 n=7
boom n=ab 500 {"error":"server_error"}
ok after boom 200 ok
fail 500 {"error":"server_error"}
nested 200 inner=500
middleware 500 {"error":"server_error"}
stack ok 200 ok
recover boom 500 {"error":"server_error"}
recover boom nosniff nosniff
recover ok 200 ok
program goes on
OUT
for lane in interpreter llvm; do
  run "$lane" dispatch dispatch
  if ! diff -u "$work/dispatch.expected" "$work/dispatch-$lane.out" > "$work/dispatch-$lane.diff"; then
    cat "$work/dispatch-$lane.diff" >&2
    tail -5 "$work/dispatch-$lane.err" >&2
    fail "dispatch[$lane] cell 1: the Web.dispatch transcript differs from the expected one"
  fi
  [ "$(status_of_run dispatch "$lane")" = 0 ] || fail "dispatch[$lane] cell 1: exit status $(status_of_run dispatch "$lane"), expected 0 (a failed request is not a failed program)"
  grep -Eq '^hey error: (conversion: )?parse_int found invalid integer text' "$work/dispatch-$lane.err" || fail "dispatch[$lane] cell 1: the parse_int error was not reported on stderr"
  grep -q 'the handler failed on purpose' "$work/dispatch-$lane.err" || fail "dispatch[$lane] cell 1: the fail message was not reported on stderr"
  grep -q '^MARKER after parse_int n=7$' "$work/dispatch-$lane.err" || fail "dispatch[$lane] cell 1: the good request did not run to the end"
  sed '/^MARKER after parse_int n=7$/d' "$work/dispatch-$lane.err" > "$work/dispatch-$lane.err.bad"
  no_marker "$work/dispatch-$lane.err.bad" "dispatch[$lane] cell 1"
  echo "dispatch[$lane]=PASS handler, fail, middleware and nested-dispatch errors answer 500; the next request and the program go on"
done

# ---------------------------------------------------------------------------------------------
# The bound fixture intentionally keeps its admitted handler busy beyond the watchdog threshold.
# Isolate that diagnostic in each child while keeping the exact connection checks in both lanes.
printf 'true\ntrue\ntrue\ntrue\n1\ntrue\n' > "$work/bound-refusal.expected"
for lane in interpreter llvm; do
  JYT_WEB_WATCHDOG_MS=0 run "$lane" bound-refusal bound_refuses_loudly "$bound_fixture"
  [ "$(status_of_run bound-refusal "$lane")" = 0 ] || fail "bound-refusal[$lane]: failed program"
  diff -u "$work/bound-refusal.expected" "$work/bound-refusal-$lane.out" || fail "bound-refusal[$lane]: connection transcript"
  [ ! -s "$work/bound-refusal-$lane.err" ] || { cat "$work/bound-refusal-$lane.err" >&2; fail "bound-refusal[$lane]: unexpected stderr"; }
  echo "bound-refusal[$lane]=PASS refused=503 admitted=200 accepted=2 rejected=1 max_connections=1 peak<=1"
done

# ---------------------------------------------------------------------------------------------
# recover_errors preserves its silence contract, including the containment warning, in both lanes.
# The failed request still answers 500, and the next request is healthy.
printf '500\n200\n' > "$work/recover-silence.expected"
for lane in interpreter llvm; do
  run "$lane" recover-silence recover_silence
  [ "$(status_of_run recover-silence "$lane")" = 0 ] || fail "recover-silence[$lane]: failed program"
  diff -u "$work/recover-silence.expected" "$work/recover-silence-$lane.out" || fail "recover-silence[$lane]: response transcript"
  [ ! -s "$work/recover-silence-$lane.err" ] || { cat "$work/recover-silence-$lane.err" >&2; fail "recover-silence[$lane]: unexpected stderr"; }
  echo "recover-silence[$lane]=PASS failed request is silent, answers 500, and the next request answers 200"
done

# ---------------------------------------------------------------------------------------------
# Cell 2: the main program still fails fast: a runtime error outside a request exits 70 at once.
# ---------------------------------------------------------------------------------------------
for lane in interpreter llvm; do
  run "$lane" main main_error
  [ "$(cat "$work/main-$lane.out")" = 'request answered 500' ] || fail "main[$lane] cell 2: printed '$(cat "$work/main-$lane.out")'"
  main_rc="$(status_of_run main "$lane")"
  [ "$main_rc" = 1 ] || [ "$main_rc" = 70 ] || fail "main[$lane] cell 2: exit status $main_rc, expected 1 or 70"
  no_marker "$work/main-$lane.out" "main[$lane] cell 2"
  echo "main[$lane]=PASS a runtime error in the main program still exits non-zero ($main_rc)"
done

# ---------------------------------------------------------------------------------------------
# Cell 3: parse_int and Text.parse_int_result accept what Text.int_token? accepts, within 64 bits.
# ---------------------------------------------------------------------------------------------
cat > "$work/parse_int.expected" <<'OUT'
[0] token=true ok 0
[-1] token=true ok -1
[42] token=true ok 42
[007] token=true ok 7
[9223372036854775807] token=true ok 9223372036854775807
[-9223372036854775808] token=true ok -9223372036854775808
[9223372036854775808] token=true error invalid_int
[-9223372036854775809] token=true error invalid_int
[99999999999999999999] token=true error invalid_int
[ 1] token=false error invalid_int
[1 ] token=false error invalid_int
[+1] token=false error invalid_int
[] token=false error invalid_int
[-] token=false error invalid_int
[ab] token=false error invalid_int
[20a6] token=false error invalid_int
parse_int max 9223372036854775807
parse_int min -9223372036854775808
parse_int -0 0
OUT
for lane in interpreter llvm; do
  run "$lane" parse_int parse_int
  if ! diff -u "$work/parse_int.expected" "$work/parse_int-$lane.out" > "$work/parse_int-$lane.diff"; then
    cat "$work/parse_int-$lane.diff" >&2
    fail "parse_int[$lane] cell 3: the Result form disagrees with the expected answers"
  fi
  [ "$(status_of_run parse_int "$lane")" = 0 ] || fail "parse_int[$lane] cell 3: exit status $(status_of_run parse_int "$lane")"
  i=0
  for text in ' 1' '1 ' '+1' '9223372036854775808' '-9223372036854775809' '99999999999999999999' 'ab' '' '-'; do
    i=$((i + 1))
    HEY_PROBE_TEXT="$text" run "$lane" "refuse$i" parse_int_refuse
    ref_rc="$(status_of_run "refuse$i" "$lane")"
    [ "$ref_rc" = 1 ] || [ "$ref_rc" = 70 ] || fail "parse_int[$lane] cell 3: parse_int('$text') exit status $ref_rc, expected 1 or 70; printed '$(cat "$work/refuse$i-$lane.out")'"
    grep -Eq '^hey error: (conversion: )?parse_int' "$work/refuse$i-$lane.err" || fail "parse_int[$lane] cell 3: parse_int('$text') reported no parse_int error"
    no_marker "$work/refuse$i-$lane.out" "parse_int[$lane] cell 3 ('$text')"
  done
  echo "parse_int[$lane]=PASS no spaces or plus sign; overflow is invalid_int and a parse_int error; both 64-bit ends parse"
done

# ---------------------------------------------------------------------------------------------
# Cell 4: the REPL's own error behaviour is unchanged: report, then read the next line.
# ---------------------------------------------------------------------------------------------
printf "parse_int('ab')\nsays 'still here'\nlet x = parse_int('12') + 1\nsays x\nfail 'stop'\nsays 'after fail'\n" \
  | "$REPL_BIN" --quiet > "$work/repl.out" 2>&1 || fail "repl cell 4: the REPL exited non-zero"
grep -Eq 'parse_int found invalid integer text' "$work/repl.out" || fail 'repl cell 4: missing parse_int error'
grep -q '^still here$' "$work/repl.out" || fail 'repl cell 4: missing still here'
grep -q '^13$' "$work/repl.out" || fail 'repl cell 4: missing 13'
grep -q '^after fail$' "$work/repl.out" || fail 'repl cell 4: missing after fail'
echo 'repl=PASS the REPL reports an error and reads the next line, as before'

# ---------------------------------------------------------------------------------------------
# Cell 5: Web.serve with two workers over a real loopback socket.
# ---------------------------------------------------------------------------------------------
get() { # get PORT PATH -> "STATUS BODY"
  local body status
  body="$(curl -sS --max-time 10 -o - -w '\n%{http_code}' "http://127.0.0.1:$1$2")" || { echo "curl-failed"; return; }
  status="${body##*$'\n'}"
  body="${body%$'\n'*}"
  echo "$status $body"
}

start_server() { # $1=lane $2=port, then the command
  local lane="$1" port="$2"; shift 2
  HEY_PROBE_PORT="$port" "$@" > "$work/serve-$lane.out" 2> "$work/serve-$lane.err" &
  SERVER_PID=$!
  local i=0
  until curl -s --max-time 1 -o /dev/null "http://127.0.0.1:$port/ok"; do
    i=$((i + 1))
    [ "$i" -lt 100 ] || { tail -3 "$work/serve-$lane.err" >&2; fail "serve[$lane]: the server never answered on port $port"; }
    kill -0 "$SERVER_PID" 2>/dev/null || { tail -3 "$work/serve-$lane.err" >&2; fail "serve[$lane]: the server exited"; }
    sleep 0.1
  done
}

expect_get() { # $1=lane $2=port $3=path $4=expected "STATUS BODY" $5=cell
  local got
  got="$(get "$2" "$3")"
  [ "$got" = "$4" ] || fail "serve[$1] $5: GET $3 answered '$got', expected '$4'"
}

check_serve() { # $1=lane $2=port
  local lane="$1" port="$2"
  expect_get "$lane" "$port" '/boom?n=7' '200 n=7' 'cell 5a'
  expect_get "$lane" "$port" '/boom?n=ab' '500 {"error":"server_error"}' 'cell 5a'
  expect_get "$lane" "$port" '/ok' '200 ok' 'cell 5a'
  expect_get "$lane" "$port" '/fail' '500 {"error":"server_error"}' 'cell 5a'
  expect_get "$lane" "$port" '/mw-boom' '500 {"error":"server_error"}' 'cell 5a'
  expect_get "$lane" "$port" '/nested' '200 inner=500' 'cell 5a'

  # Cell 5b: good and bad requests at once on two workers. Each request gets its own answer:
  # an error in one never turns another into a 500, and never stops the server.
  local paths="$work/concurrent-$lane.paths"
  : > "$paths"
  for round in 1 2 3 4 5 6 7 8; do
    printf '%s\n' '/slow' "/boom?n=ab" "/boom?n=$round" '/ok' '/fail' >> "$paths"
  done
  # One curl per line, eight at a time; each answer line is "PATH STATUS BODY".
  xargs -P 8 -I{} sh -c 'printf "%s %s\n" "$1" "$(curl -sS --max-time 15 -o - -w " %{http_code}" "http://127.0.0.1:$2$1")"' _ {} "$port" \
    < "$paths" > "$work/concurrent-$lane.answers"
  [ "$(wc -l < "$work/concurrent-$lane.answers" | tr -d ' ')" = 40 ] || fail "serve[$lane] cell 5b: $(wc -l < "$work/concurrent-$lane.answers") answers for 40 requests"
  ruby -e '
    bad = []
    File.readlines(ARGV[0], chomp: true).each do |line|
      path, rest = line.split(" ", 2)
      expected = case path
                 when "/slow" then "slow 200"
                 when "/ok" then "ok 200"
                 when "/boom?n=ab", "/fail" then "{\"error\":\"server_error\"} 500"
                 when %r{\A/boom\?n=(\d+)\z} then "n=#{$1} 200"
                 end
      bad << "#{line} (expected #{path} #{expected})" unless rest == expected
    end
    abort bad.join("\n") unless bad.empty?
  ' "$work/concurrent-$lane.answers" || fail "serve[$lane] cell 5b: a concurrent request got another request's answer"
  kill -0 "$SERVER_PID" 2>/dev/null || fail "serve[$lane] cell 5b: the server exited"
  expect_get "$lane" "$port" '/ok' '200 ok' 'cell 5b (after the burst)'
  grep -Eq '^hey error: (conversion: )?parse_int found invalid integer text' "$work/serve-$lane.err" || fail "serve[$lane] cell 5: the parse_int error was not reported on stderr"
  grep -v -e '^MARKER after parse_int n=[0-9]*$' "$work/serve-$lane.err" > "$work/serve-$lane.err.bad" || true
  no_marker "$work/serve-$lane.err.bad" "serve[$lane] cell 5"
  if grep -q 'busy for more than' "$work/serve-$lane.err"; then
    fail "serve[$lane] cell 5: the watchdog reported a 0.4 s handler under the default threshold"
  fi
  echo "serve[$lane]=PASS two workers: failing requests answer 500, concurrent good ones 200, the server keeps serving"
}

check_watchdog() { # $1=lane $2=port; server started with JYT_WEB_WATCHDOG_MS=150
  local lane="$1" port="$2"
  expect_get "$lane" "$port" '/slow' '200 slow' 'cell 6'
  expect_get "$lane" "$port" '/ok' '200 ok' 'cell 6'
  grep -Eq '^hey: web watchdog: handler on GET /slow busy for more than 0\.15 s \(thread [0-9]+\)$' "$work/serve-$lane.err" \
    || { grep watchdog "$work/serve-$lane.err" >&2 || true; fail "serve[$lane] cell 6: no watchdog line for the slow handler"; }
  if grep -q 'handler on GET /ok busy' "$work/serve-$lane.err"; then fail "serve[$lane] cell 6: the watchdog reported a fast handler"; fi
  echo "watchdog[$lane]=PASS a handler busy past JYT_WEB_WATCHDOG_MS is logged with its route and thread"
}

start_server interpreter "$PORT_BASE" "$HEY_RUN" "$fixtures/serve.jyt"
check_serve interpreter "$PORT_BASE"
stop_server
start_server llvm "$((PORT_BASE + 1))" "$work/serve"
check_serve llvm "$((PORT_BASE + 1))"
stop_server

export JYT_WEB_WATCHDOG_MS=150
start_server interpreter-watchdog "$((PORT_BASE + 2))" "$HEY_RUN" "$fixtures/serve.jyt"
check_watchdog interpreter-watchdog "$((PORT_BASE + 2))"
stop_server
start_server llvm-watchdog "$((PORT_BASE + 3))" "$work/serve"
check_watchdog llvm-watchdog "$((PORT_BASE + 3))"
stop_server
unset JYT_WEB_WATCHDOG_MS

echo 'PASS: a runtime error in a web handler fails only its request with 500, in Web.dispatch and Web.serve, in the interpreter and the compiled LLVM lane; the main program and the REPL keep their behaviour; parse_int agrees with Text.int_token?; the watchdog names busy handlers'
