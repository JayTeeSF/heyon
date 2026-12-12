#!/usr/bin/env bash
# Assert sha256 of the delivered bytes, never status or length: a status survives both truncation shapes and a length survives the partial one; the payload's NUL at byte 0 and byte 737 is what makes either reproducible.
set -u

root="$(cd "$(dirname "$0")/.." && pwd)"
cd "$root"
work="$(mktemp -d)"
PORT="${HEY_BINBODY_PORT:-3099}"
srv=""
cleanup() { [ -n "$srv" ] && kill -9 "$srv" 2>/dev/null; wait "$srv" 2>/dev/null; rm -rf "$work"; }
trap cleanup EXIT

fail() { echo "web-binary-body: FAIL: $*" >&2; exit 1; }
cell() { echo "web-binary-body: cell $*"; }

sha() { shasum -a 256 "$1" 2>/dev/null | awk '{print $1}' || sha256sum "$1" | awk '{print $1}'; }
fsize() { wc -c < "$1" | tr -d ' '; }

# --- the payload -------------------------------------------------------------
ruby - "$work/payload.bin" <<'RUBY'
n = 4096
# Fixed byte ramp, including two NUL bytes that expose strlen truncation.
bytes = Array.new(n) { |i| ((i * 7 + 11) % 255) + 1 }
bytes[0] = 0
bytes[737] = 0
File.binwrite(ARGV.fetch(0), bytes.pack('C*'))
RUBY
[ "$(fsize "$work/payload.bin")" = "4096" ] || fail "payload generation produced the wrong size"

cat > "$work/fixture.jyt" <<'HEY'
import 'stdlib:Web'
import 'stdlib:Files'
import 'stdlib:Io'
import 'stdlib:Env'

fn bytes_whole(request)
  let opened = Files.open_mapping(Env.default('HEY_BINBODY_FILE', ''))
  let body = Io.mapping_bytes(opened.value)
  return {status: 200, headers: {'content-type': 'application/octet-stream'}, body: body.value}
end

fn bytes_range(request)
  let opened = Files.open_mapping(Env.default('HEY_BINBODY_FILE', ''))
  let body = Io.mapping_slice(opened.value, 100, 1124)
  return {status: 206, headers: {'content-type': 'application/octet-stream'}, body: body.value}
end

fn string_body(request)
  return {status: 200, headers: {'content-type': 'text/plain'}, body: 'hello world'}
end

fn no_body(request)
  return {status: 204, headers: {'content-type': 'text/plain'}}
end

program
  Web.serve(Web.routes([
    Web.get('/bytes-whole', bytes_whole),
    Web.get('/bytes-range', bytes_range),
    Web.get('/string', string_body),
    Web.get('/nobody', no_body)
  ]), {host: '127.0.0.1', port: 3099, workers: 1})
end
HEY

start_server() { # $1 = binary, $2 = label
  if lsof -nP -iTCP:"$PORT" -sTCP:LISTEN >/dev/null 2>&1; then
    fail "port $PORT already in use before starting $2 -- a stale server would answer for it"
  fi
  HEY_BINBODY_FILE="$work/payload.bin" "$1" > "$work/$2.log" 2>&1 &
  srv=$!
  local i=0
  while [ $i -lt 60 ]; do
    lsof -nP -iTCP:"$PORT" -sTCP:LISTEN >/dev/null 2>&1 && break
    sleep 0.25; i=$((i+1))
  done
  local owner
  owner=$(lsof -nP -iTCP:"$PORT" -sTCP:LISTEN 2>/dev/null | awk 'NR==2{print $2}')
  [ -n "$owner" ] || fail "$2 never bound port $PORT: $(tail -3 "$work/$2.log")"
  [ "$owner" = "$srv" ] || fail "port $PORT held by pid $owner, not the $2 server we spawned (pid $srv)"
}

stop_server() { [ -n "$srv" ] && kill -9 "$srv" 2>/dev/null; wait "$srv" 2>/dev/null; srv=""; sleep 1; }

clen() { curl -s -D - -o /dev/null "http://127.0.0.1:$PORT/$1" \
  | awk 'BEGIN{IGNORECASE=1}/^content-length:/{gsub(/\r/,"");print $2}'; }

# --- GREEN ARM ---------------------------------------------------------------
cell '1-4: the shipping runtime serves bytes verbatim'
# Built by the product (`hey build --keep-ir`, which leaves green.ll for the red arm; formerly heyc build, stage 0
# deleted).
[ -x build/jyt-selfc ] && [ -x build/jyt-toolchain ] || fail 'build/jyt-selfc and build/jyt-toolchain are required (run make)'
./bin/jayotee build --keep-ir "$work/fixture.jyt" -o "$work/green" > "$work/green.build" 2>&1 \
  || fail "fixture failed to build: $(tail -5 "$work/green.build")"
start_server "$work/green" green

curl -s -o "$work/w.bin" "http://127.0.0.1:$PORT/bytes-whole"
[ "$(sha "$work/w.bin")" = "$(sha "$work/payload.bin")" ] \
  || fail "cell 1: whole body is not byte-identical (got $(fsize "$work/w.bin") of 4096 bytes)"
[ "$(clen bytes-whole)" = "4096" ] || fail "cell 2: content-length is $(clen bytes-whole), expected 4096"

dd if="$work/payload.bin" bs=1 skip=100 count=1024 of="$work/expect_range.bin" 2>/dev/null
curl -s -o "$work/r.bin" "http://127.0.0.1:$PORT/bytes-range"
[ "$(sha "$work/r.bin")" = "$(sha "$work/expect_range.bin")" ] \
  || fail "cell 3: range body is not byte-identical (got $(fsize "$work/r.bin") of 1024 bytes)"

# Negative controls: these must hold in EVERY arm, including the red ones, or they are not controls.
curl -s -o "$work/s.bin" "http://127.0.0.1:$PORT/string"
[ "$(cat "$work/s.bin")" = "hello world" ] || fail "control: a string body was disturbed"
[ "$(clen nobody)" = "0" ] || fail "control: a response with no body key reported content-length $(clen nobody)"
cell '4: negative controls hold (string body, missing body)'
stop_server

# RED ARM: the product toolchain compiles the runtime that sits beside its executable (tc_runtime_dir), so a copy of
# build/jyt-toolchain in the scratch lab relinks the SAME program IR against the patched runtime COPY; the tracked
# tree is never modified. (Formerly heyc preferred ./runtime in its cwd.)
cell '5: falsification -- body_len reverted to strlen must break both bodies'
mkdir -p "$work/lab"
cp -R runtime "$work/lab/runtime"
mkdir -p "$work/lab/build"
cp build/jyt-toolchain "$work/lab/build/jyt-toolchain"
chmod +x "$work/lab/build/jyt-toolchain"
ruby - "$work/lab/runtime/pal_web.c" <<'RUBY'
p = ARGV.fetch(0)
s = File.read(ARGV.fetch(0)).gsub(/\r\n?/, "\n")
old = '    body_len = jyt_bytes_value_length(body_v);'
count = s.scan(Regexp.new(Regexp.escape(old))).length
abort "falsification anchor is stale: found #{count} occurrences of the bytes-length assignment" unless count == 1
File.write(p, s.sub(old, '    body_len = strlen(body);'))
RUBY

JYT_COMPILER_BUILD_DIR="$root/build" JYT_RUNTIME_OBJECT_CACHE_DIR="$work/lab/runtime-objects" \
  "$work/lab/build/jyt-toolchain" link-ll "$work/green.ll" -o "$work/red" > "$work/red.build" 2>&1 \
  || fail "the mutated runtime failed to build, so the arm cannot be observed: $(tail -5 "$work/red.build")"
start_server "$work/red" red

curl -s -o "$work/wr.bin" "http://127.0.0.1:$PORT/bytes-whole"
red_whole=$(fsize "$work/wr.bin")
curl -s -o "$work/rr.bin" "http://127.0.0.1:$PORT/bytes-range"
red_range=$(fsize "$work/rr.bin")

# Assert the EXACT truncation points (0 and 637), not merely "something went wrong".
[ "$red_whole" = "0" ] \
  || fail "falsification did not reproduce the whole-file stop: got $red_whole bytes, expected 0"
[ "$red_range" = "637" ] \
  || fail "falsification did not reproduce the partial stop: got $red_range bytes, expected 637 (the first NUL inside the range)"
[ "$(sha "$work/rr.bin")" != "$(sha "$work/expect_range.bin")" ] \
  || fail "the mutated range body is still byte-identical; the mutation was not observed"

# The controls must STILL pass under mutation, or they are not controls.
curl -s -o "$work/sr.bin" "http://127.0.0.1:$PORT/string"
[ "$(cat "$work/sr.bin")" = "hello world" ] \
  || fail "the string control moved under mutation, so it does not isolate the bytes path"
[ "$(clen nobody)" = "0" ] || fail "the no-body control moved under mutation"
cell '6: controls held under mutation (string body, missing body)'
stop_server

echo "web-binary-body: PASS (6 cells)"
