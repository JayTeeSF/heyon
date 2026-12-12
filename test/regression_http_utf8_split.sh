#!/usr/bin/env bash
# HTTP must not decode each socket read independently: UTF-8 codepoints may straddle reads.
set -euo pipefail
root="$(cd "$(dirname "$0")/.." && pwd)"
cd "$root"
. ./libexec/htgz-env.sh
work="$(mktemp -d)"
trap 'rm -rf "$work"' EXIT
cat >"$work/probe.jyt" <<'HEY'
import 'stdlib:Http'
import 'stdlib:Bytes'
import 'stdlib:Binary'

program
  let empty = Bytes.from_text('', 'utf-8')
  let a_chunk = Binary.from_integers([65, 195])
  let a = http_utf8_decode_read_value(empty, a_chunk)
  let b_chunk = Binary.from_integers([169, 66])
  let b = http_utf8_decode_read_value(a.pending, b_chunk)
  says a.text + '|' + len(a.pending)
  says b.text + '|' + len(b.pending)
  let c_chunk = Binary.from_integers([226, 130])
  let c = http_utf8_decode_read_value(empty, c_chunk)
  let d_chunk = Binary.from_integers([172, 33])
  let d = http_utf8_decode_read_value(c.pending, d_chunk)
  says c.text + '|' + len(c.pending)
  says d.text + '|' + len(d.pending)
  let e_chunk = Binary.from_integers([240, 159, 152])
  let e = http_utf8_decode_read_value(empty, e_chunk)
  let f_chunk = Binary.from_integers([128, 33])
  let f = http_utf8_decode_read_value(e.pending, f_chunk)
  says e.text + '|' + len(e.pending)
  says f.text + '|' + len(f.pending)
end
HEY
cat >"$work/expected" <<'OUT'
A|1
éB|0
|2
€!|0
|3
😀!|0
OUT
./bin/jayotee "$work/probe.jyt" >"$work/interp.out"
cmp -s "$work/expected" "$work/interp.out" || { diff -u "$work/expected" "$work/interp.out"; exit 1; }
echo 'http-utf8-split: PASS (source lane: 2/3/4-byte codepoints straddle reads; compiled Http is gated by final stdlib archive)'
