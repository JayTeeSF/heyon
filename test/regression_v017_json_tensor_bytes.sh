#!/usr/bin/env sh
# Regression test for v0.1.7 Track C:
#   - Pillar 1: Pure-JAyoTee Json.decode / Json.decode_result (RFC 8259 + error parity + RC/scribble safety),
#               jyt_llvm_json_put_value_* array fast path + COW, jyt_float_parse_text exactness
#   - Pillar 2: Tensor.from_bytes_with, Tensor.to_bytes, Tensor.from_json_with (f64/f32/i64 bit-exactness + Result errors + lazy GPU probe)
#   - Pillar 3: Bytes.find_byte (SWAR+memchr), Bytes.hash_slice, Bytes.equals_slice,
#               Binary.read_* native loads, Bits.ctz64/clz64/popcount64/bswap64, multi-actor Streams.fold_lines
set -eu

ROOT="$(CDPATH= cd -- "$(dirname -- "$0")/.." && pwd)"
JYT="${JYT_BIN:-$ROOT/build/jayotee}"
WORK="${V017_TRACK_C_WORK:-$ROOT/build/regression-v017-json-tensor-bytes}"
rm -rf "$WORK"
mkdir -p "$WORK"

cat >"$WORK/test_v017_track_c.jyt" <<'JYT'
import 'stdlib:Binary'
import 'stdlib:Bits'
import 'stdlib:Bytes'
import 'stdlib:Cli'
import 'stdlib:Files'
import 'stdlib:Json'
import 'stdlib:Result'
import 'stdlib:Streams'
import 'stdlib:Tensor'
import 'stdlib:Text'

fn assert_eq(label, actual, expected)
  if actual != expected
    fail label + ': expected ' + to_s(expected) + ', got ' + to_s(actual)
  end
end

fn assert_true(label, cond)
  if !cond
    fail label + ': condition was false'
  end
end

fn test_pillar1_json_and_array_put()
  # 1a. Core scalar & container roundtrips + Int vs Float type preservation
  let mixed = Json.decode('[0, 1.5, -42, -0.0, true, false, null, "hello"]')
  assert_eq('mixed len', len(mixed), 8)
  assert_eq('mixed[0] type', type(mixed[0]), 'integer')
  assert_eq('mixed[0] val', mixed[0], 0)
  assert_eq('mixed[1] type', type(mixed[1]), 'float')
  assert_eq('mixed[1] val', mixed[1], 1.5)
  assert_eq('mixed[2] val', mixed[2], -42)
  assert_eq('mixed[3] neg zero', to_s(mixed[3]), '-0.0')
  assert_eq('mixed[4] bool', mixed[4], true)
  assert_eq('mixed[5] bool', mixed[5], false)
  assert_true('mixed[6] nil', mixed[6] == nil)
  assert_eq('mixed[7] str', mixed[7], 'hello')

  # 1b. Homogeneous unboxed arrays + INT64 boundaries + BigInt
  let ints = Json.decode('[-9223372036854775808, -1, 0, 1, 9223372036854775807]')
  assert_eq('int min', ints[0], -9223372036854775808)
  assert_eq('int max', ints[4], 9223372036854775807)
  let big = Json.decode('123456789012345678901234567890')
  assert_eq('bigint', to_s(big), '123456789012345678901234567890')

  # 1c. Exact IEEE-754 float parsing (Clinger + Eisel-Lemire + strtod fallback)
  let f_edge = Json.decode('[0.1, 0.2, 0.30000000000000004, 1.7976931348623157e308, 2.2250738585072014e-308, 5e-324, 0.5019607843137255, 0.0039215686274509803, 0.99607843137254903]')
  assert_eq('f0.1', Binary.float_to_bits(f_edge[0]), Binary.float_to_bits(0.1))
  assert_eq('f_max', Binary.float_to_bits(f_edge[3]), Binary.float_to_bits(1.7976931348623157e308))
  assert_eq('f_min_norm', Binary.float_to_bits(f_edge[4]), Binary.float_to_bits(2.2250738585072014e-308))
  assert_eq('f_subnorm', Binary.float_to_bits(f_edge[5]), Binary.float_to_bits(5e-324))
  assert_eq('f_128_255', Binary.float_to_bits(f_edge[6]), Binary.float_to_bits(128.0 / 255.0))
  assert_eq('f_1_255', Binary.float_to_bits(f_edge[7]), Binary.float_to_bits(1.0 / 255.0))
  assert_eq('f_254_255', Binary.float_to_bits(f_edge[8]), Binary.float_to_bits(254.0 / 255.0))

  # 1d. String escapes, surrogate pairs, long escaped string (>512 bytes), duplicate keys
  let esc = Json.decode('"a\\"b\\\\c\\/d\\be\\ff\\ng\\rh\\ti\\u0041\\u00e9\\u4e2d\\uD83D\\uDE00"')
  assert_true('esc quote', Text.contains?(esc, '"'))
  assert_true('esc slash', Text.contains?(esc, "\\"))
  assert_true('esc emoji', Text.contains?(esc, '😀'))
  assert_true('esc han', Text.contains?(esc, '中'))
  let long_esc = Json.decode('"' + Text.repeat('x\\ny', 200) + '"')
  assert_eq('long esc len', len(long_esc), 600)
  let dup = Json.decode('{"a":1,"b":2,"a":3}')
  assert_eq('dup key val', dup.a, 3)
  assert_eq('dup key order', to_json(keys(dup)), '["a","b"]')

  # 1e. Strict RFC 8259 / parity error cases (zero leaks on error)
  let e_nul = Json.decode_result("[\"a\u0000b\"]")
  assert_true('err nul', !e_nul.ok and e_nul.error == 'JSON text cannot contain NUL bytes')
  let e_unterm = Json.decode_result('"unterminated')
  assert_true('err unterm', !e_unterm.ok and e_unterm.error == 'unterminated JSON string')
  let e_esc = Json.decode_result('"\\x"')
  assert_true('err esc', !e_esc.ok and e_esc.error == 'bad JSON string escape')
  let e_hex = Json.decode_result('"\\u123G"')
  assert_true('err hex', !e_hex.ok and e_hex.error == 'bad JSON unicode escape')
  let e_hi = Json.decode_result('"\\uD800"')
  assert_true('err lone hi', !e_hi.ok and e_hi.error == 'bad JSON unicode surrogate pair')
  let e_lo = Json.decode_result('"\\uDC00"')
  assert_true('err lone lo', !e_lo.ok and e_lo.error == 'bad JSON unicode surrogate pair')
  let e_badpair = Json.decode_result('"\\uD800\\u0041"')
  assert_true('err bad pair', !e_badpair.ok and e_badpair.error == 'bad JSON unicode surrogate pair')
  let e_lz = Json.decode_result('01')
  assert_true('err leading zero', !e_lz.ok and e_lz.error == 'bad JSON number')
  let e_dot = Json.decode_result('1.')
  assert_true('err trailing dot', !e_dot.ok and e_dot.error == 'bad JSON number')
  let e_exp = Json.decode_result('1e')
  assert_true('err bad exp', !e_exp.ok and e_exp.error == 'bad JSON number')
  let e_inf = Json.decode_result('1e999')
  assert_true('err pos inf', !e_inf.ok and e_inf.error == 'JSON float out of range')
  let e_ninf = Json.decode_result('-1e999')
  assert_true('err neg inf', !e_ninf.ok and e_ninf.error == 'JSON float out of range')
  let e_extra = Json.decode_result('[1, 2] 3')
  assert_true('err extra', !e_extra.ok and e_extra.error == 'extra data after JSON value')
  let e_depth = Json.decode_result(Text.repeat('[', 260) + '1' + Text.repeat(']', 260))
  assert_true('err depth', !e_depth.ok and e_depth.error == 'JSON nesting depth exceeds maximum (256)')
  let e_non_str = Json.decode_result(123)
  assert_true('err non str', !e_non_str.ok and e_non_str.error == 'JSON text must be a string')
  let e_partial = Json.decode_result('{"ok":[1,2,{"nested":"keep"}], "bad": [1, 2, "oops')
  assert_true('err partial cleanup', !e_partial.ok)

  # 1f. In-place array put fast path + COW safety
  let box_arr = [0, 'a', true, nil, []]
  let i = 0
  while i < 100
    set box_arr = put(box_arr, 0, i)
    set box_arr = put(box_arr, 1, 'v' + to_s(i))
    set box_arr = put(box_arr, 4, [i])
    set i = i + 1
  end
  assert_eq('box_arr[0]', box_arr[0], 99)
  assert_eq('box_arr[1]', box_arr[1], 'v99')
  assert_eq('box_arr[4][0]', box_arr[4][0], 99)
  let shared = [10, 20, 30]
  let cow_copy = put(shared, 1, 999)
  assert_eq('shared untouched', shared[1], 20)
  assert_eq('cow updated', cow_copy[1], 999)
end

fn test_pillar2_tensor_direct_load()
  # 2a. f64 from_json_with -> to_bytes -> from_bytes_with bit-exact roundtrip
  let j_f64 = '[[0, 0.5019607843137255, -1.25], [1e-5, 0, 0.99607843137254903]]'
  let r_j64 = Tensor.from_json_with(j_f64, [2, 3], 'f64', 'cpu')
  assert_true('from_json f64 ok', Result.ok?(r_j64))
  let t64 = Result.value(r_j64)
  assert_eq('t64 shape', to_json(Tensor.shape(t64)), '[2,3]')
  assert_eq('t64 dtype', Tensor.dtype(t64), 'f64')
  assert_eq('t64[0,1] bits', Binary.float_to_bits(Tensor.at(t64, [0, 1])), Binary.float_to_bits(128.0 / 255.0))
  assert_eq('t64[1,2] bits', Binary.float_to_bits(Tensor.at(t64, [1, 2])), Binary.float_to_bits(254.0 / 255.0))

  let b64 = Tensor.to_bytes(t64)
  assert_eq('b64 len', len(b64), 48)
  let r_b64 = Tensor.from_bytes_with(b64, [2, 3], 'f64', 'cpu')
  assert_true('from_bytes f64 ok', Result.ok?(r_b64))
  let t64_rt = Result.value(r_b64)
  let b64_rt = Tensor.to_bytes(t64_rt)
  assert_true('b64 bit identical', Bytes.equals_slice(b64, 0, b64_rt, 0, len(b64)))

  # 2b. f32 and i64 from_json_with + from_bytes_with + inferred shape (shape = nil)
  let r_j32 = Tensor.from_json_with('[[1.5, -2.25], [0, 3.75]]', nil, 'f32', 'cpu')
  assert_true('from_json f32 inferred ok', Result.ok?(r_j32))
  let t32 = Result.value(r_j32)
  assert_eq('t32 shape', to_json(Tensor.shape(t32)), '[2,2]')
  assert_eq('t32 dtype', Tensor.dtype(t32), 'f32')
  let b32 = Tensor.to_bytes(t32)
  assert_eq('b32 len', len(b32), 16)
  let r_b32 = Tensor.from_bytes_with(b32, [2, 2], 'f32', 'cpu')
  assert_true('from_bytes f32 ok', Result.ok?(r_b32))
  assert_eq('t32[1,1]', Tensor.at(Result.value(r_b32), [1, 1]), 3.75)

  let r_ji64 = Tensor.from_json_with('[-9223372036854775808, 0, 42, 9223372036854775807]', [2, 2], 'i64', 'cpu')
  assert_true('from_json i64 ok', Result.ok?(r_ji64))
  let ti64 = Result.value(r_ji64)
  assert_eq('ti64[0,0]', Tensor.at(ti64, [0, 0]), -9223372036854775808)
  assert_eq('ti64[1,1]', Tensor.at(ti64, [1, 1]), 9223372036854775807)
  let bi64 = Tensor.to_bytes(ti64)
  assert_eq('bi64 len', len(bi64), 32)
  let r_bi64 = Tensor.from_bytes_with(bi64, [2, 2], 'i64', 'cpu')
  assert_true('from_bytes i64 ok', Result.ok?(r_bi64))
  assert_eq('ti64 rt [1,1]', Tensor.at(Result.value(r_bi64), [1, 1]), 9223372036854775807)

  # 2c. Strict Result error handling on invalid bytes & JSON inputs
  assert_true('bad bytes type', Result.error?(Tensor.from_bytes_with('not bytes', [1], 'f64', 'cpu')))
  assert_true('bad bytes len', Result.error?(Tensor.from_bytes_with(b64, [2, 4], 'f64', 'cpu')))
  assert_true('bad dtype', Result.error?(Tensor.from_bytes_with(b64, [2, 3], 'qint8', 'cpu')))
  assert_true('bad shape neg', Result.error?(Tensor.from_bytes_with(b64, [-1, 3], 'f64', 'cpu')))
  let nan_f64_bytes = Binary.from_integers([0, 0, 0, 0, 0, 0, 248, 127])
  assert_true('nan f64 rejected', Result.error?(Tensor.from_bytes_with(nan_f64_bytes, [1], 'f64', 'cpu')))
  let inf_f32_bytes = Binary.from_integers([0, 0, 128, 127])
  assert_true('inf f32 rejected', Result.error?(Tensor.from_bytes_with(inf_f32_bytes, [1], 'f32', 'cpu')))

  assert_true('json non-string', Result.error?(Tensor.from_json_with(42, [1], 'f64', 'cpu')))
  assert_true('json inf', Result.error?(Tensor.from_json_with('[1e999]', [1], 'f64', 'cpu')))
  assert_true('json f32 ovf', Result.error?(Tensor.from_json_with('[1e40]', [1], 'f32', 'cpu')))
  assert_true('json float in i64', Result.error?(Tensor.from_json_with('[1.5]', [1], 'i64', 'cpu')))
  assert_true('json non-num', Result.error?(Tensor.from_json_with('[1, "x"]', [2], 'f64', 'cpu')))
  assert_true('json ragged', Result.error?(Tensor.from_json_with('[[1, 2], [3]]', nil, 'f64', 'cpu')))
  assert_true('json count mismatch', Result.error?(Tensor.from_json_with('[1, 2, 3]', [2, 2], 'f64', 'cpu')))
  assert_true('json trailing', Result.error?(Tensor.from_json_with('[1, 2] 3', [2], 'f64', 'cpu')))
  assert_true('json depth', Result.error?(Tensor.from_json_with(Text.repeat('[', 260) + '1' + Text.repeat(']', 260), [1], 'f64', 'cpu')))

  # 2d. CPU-only matmul works with lazy GPU probe
  let a = Result.value(Tensor.from_json_with('[[1, 2], [3, 4]]', [2, 2], 'f64', 'cpu'))
  let b = Result.value(Tensor.from_json_with('[[5, 6], [7, 8]]', [2, 2], 'f64', 'cpu'))
  let c = Tensor.matmul(a, b)
  assert_eq('cpu matmul [0,0]', Tensor.at(c, [0, 0]), 19.0)
  assert_eq('cpu matmul [1,1]', Tensor.at(c, [1, 1]), 50.0)
end

fn count_line_len(acc, line)
  return acc + len(line)
end

actor line_counter_actor
  receive job
  let opened = Files.open(job.path, 'read')
  let h = Result.value(opened)
  let folded = Streams.fold_lines(0, h, 4096, 0, count_line_len)
  Files.close(h)
  let res = Result.value(folded)
  let _w = Files.write_text(job.out, to_s(res.rows) + ':' + to_s(res.value))
end

fn test_pillar3_bytes_swar_and_streams(tmp_file)
  # 3a. Bytes.find_byte across short (<8), medium (8..32), and long (>64) spans
  let long_buf = Bytes.from_text(Text.repeat('abcdefgh', 10) + ';tail' + Text.repeat('z', 64) + "\n", 'utf-8')
  assert_eq('find_byte short', Bytes.find_byte(long_buf, 100, 0), 3)
  assert_eq('find_byte med', Bytes.find_byte(long_buf, 59, 60), 80)
  assert_eq('find_byte long memchr', Bytes.find_byte(long_buf, 59, 0), 80)
  assert_eq('find_byte nl end', Bytes.find_byte(long_buf, 10, 0), len(long_buf) - 1)
  assert_eq('find_byte missing', Bytes.find_byte(long_buf, 64, 0), -1)
  assert_eq('find_byte past end', Bytes.find_byte(long_buf, 97, len(long_buf)), -1)

  # 3b. Bytes.hash_slice & Bytes.equals_slice across lengths 0..100
  let s1 = Bytes.from_text('prefix_AlphaBetaGammaDeltaEpsilon_0123456789_suffix', 'utf-8')
  let s2 = Bytes.from_text('ZZ_AlphaBetaGammaDeltaEpsilon_0123456789_END', 'utf-8')
  assert_true('equals_slice 0', Bytes.equals_slice(s1, 0, s2, 0, 0))
  assert_true('equals_slice 37', Bytes.equals_slice(s1, 7, s2, 3, 37))
  assert_true('equals_slice? alias', Bytes.equals_slice?(s1, 7, s2, 3, 37))
  assert_true('equals_slice neq', !Bytes.equals_slice(s1, 0, s2, 0, 10))
  assert_eq('hash_slice match 0', Bytes.hash_slice(s1, 0, 0), Bytes.hash_slice(s2, 5, 0))
  assert_eq('hash_slice match 37', Bytes.hash_slice(s1, 7, 37), Bytes.hash_slice(s2, 3, 37))
  assert_eq('hash_slice match 1', Bytes.hash_slice(s1, 7, 1), Bytes.hash_slice(s2, 3, 1))
  assert_eq('hash_slice match 4', Bytes.hash_slice(s1, 7, 4), Bytes.hash_slice(s2, 3, 4))
  assert_eq('hash_slice match 7', Bytes.hash_slice(s1, 7, 7), Bytes.hash_slice(s2, 3, 7))
  assert_eq('hash_slice match 8', Bytes.hash_slice(s1, 7, 8), Bytes.hash_slice(s2, 3, 8))
  assert_eq('hash_slice match 9', Bytes.hash_slice(s1, 7, 9), Bytes.hash_slice(s2, 3, 9))
  assert_eq('hash_slice match 16', Bytes.hash_slice(s1, 7, 16), Bytes.hash_slice(s2, 3, 16))
  assert_eq('hash_slice match 23', Bytes.hash_slice(s1, 7, 23), Bytes.hash_slice(s2, 3, 23))
  assert_true('hash_slice diff', Bytes.hash_slice(s1, 0, 10) != Bytes.hash_slice(s2, 0, 10))

  # 3c. Binary unaligned loads + Bits intrinsics
  let raw = Binary.from_integers([0, 1, 2, 3, 4, 5, 6, 7, 8, 255, 255, 255, 255, 255, 255, 255, 255])
  assert_eq('read_u16_le unaligned', Binary.read_u16_le(raw, 1), 513)
  assert_eq('read_u16_be unaligned', Binary.read_u16_be(raw, 1), 258)
  assert_eq('read_u32_le unaligned', Binary.read_u32_le(raw, 1), 67305985)
  assert_eq('read_u32_be unaligned', Binary.read_u32_be(raw, 1), 16909060)
  assert_eq('read_i64_le unaligned', Binary.read_i64_le(raw, 1), 578437695752307201)
  assert_eq('read_i64_be unaligned', Binary.read_i64_be(raw, 1), 72623859790382856)
  assert_eq('read_u64_le max', Binary.read_u64_le(raw, 9), 18446744073709551615)
  assert_eq('ctz64(0)', Bits.ctz64(0), 64)
  assert_eq('ctz64(48)', Bits.ctz64(48), 4)
  assert_eq('ctz64(min)', Bits.ctz64(-9223372036854775808), 63)
  assert_eq('clz64(0)', Bits.clz64(0), 64)
  assert_eq('clz64(1)', Bits.clz64(1), 63)
  assert_eq('clz64(-1)', Bits.clz64(-1), 0)
  assert_eq('popcount64(-1)', Bits.popcount64(-1), 64)
  assert_eq('bswap64', Bits.bswap64(0x0102030405060708), 578437695752307201)

  # 3d. Multi-actor Streams.fold_lines with actor-private file handles
  let _w = Files.write_text(tmp_file, Text.repeat("alpha;12.3\nbeta;-4.5\n", 200))
  let o1 = tmp_file + '.1'
  let o2 = tmp_file + '.2'
  let o3 = tmp_file + '.3'
  let o4 = tmp_file + '.4'
  let a1 = spawn line_counter_actor
  let a2 = spawn line_counter_actor
  let a3 = spawn line_counter_actor
  let a4 = spawn line_counter_actor
  send a1, {path: tmp_file, out: o1}
  send a2, {path: tmp_file, out: o2}
  send a3, {path: tmp_file, out: o3}
  send a4, {path: tmp_file, out: o4}
  stop a1
  stop a2
  stop a3
  stop a4
  assert_eq('actor 1 fold', Files.read_text(o1), '400:3800')
  assert_eq('actor 2 fold', Files.read_text(o2), '400:3800')
  assert_eq('actor 3 fold', Files.read_text(o3), '400:3800')
  assert_eq('actor 4 fold', Files.read_text(o4), '400:3800')
end

program
  let cli_args = Cli.args()
  test_pillar1_json_and_array_put()
  test_pillar2_tensor_direct_load()
  test_pillar3_bytes_swar_and_streams(cli_args[0])
  says 'PASS: regression_v017_json_tensor_bytes'
end
JYT

# 1. Debug build (--keep-ir) + JYT_RC_ASSERT=1 MallocScribble=1 + direct LLVM intrinsic check
"$JYT" build --keep-ir "$WORK/test_v017_track_c.jyt" -o "$WORK/test_debug"
OUT_DBG="$(JYT_RC_ASSERT=1 MallocScribble=1 "$WORK/test_debug" "$WORK/lines.txt")"
[ "$OUT_DBG" = 'PASS: regression_v017_json_tensor_bytes' ] || { echo "debug FAIL: $OUT_DBG" >&2; exit 1; }
if [ -f "$WORK/test_debug.ll" ]; then
  grep -q '@llvm.cttz.i64' "$WORK/test_debug.ll" || { echo "IR FAIL: missing @llvm.cttz.i64" >&2; exit 1; }
  grep -q '@llvm.ctlz.i64' "$WORK/test_debug.ll" || { echo "IR FAIL: missing @llvm.ctlz.i64" >&2; exit 1; }
  grep -q '@llvm.ctpop.i64' "$WORK/test_debug.ll" || { echo "IR FAIL: missing @llvm.ctpop.i64" >&2; exit 1; }
  grep -q '@llvm.bswap.i64' "$WORK/test_debug.ll" || { echo "IR FAIL: missing @llvm.bswap.i64" >&2; exit 1; }
  if grep -qE 'jyt_llvm_bits_|jyt_llvm_bytes_hash_slice_|jyt_llvm_tensor_from_json' "$WORK/test_debug.ll"; then
    echo "IR FAIL: unexpected removed C helper symbol in IR" >&2
    exit 1
  fi
fi

# 2. Release (ThinLTO) build + JYT_RC_ASSERT=1 MallocScribble=1
"$JYT" build --release "$WORK/test_v017_track_c.jyt" -o "$WORK/test_release"
OUT_REL="$(JYT_RC_ASSERT=1 MallocScribble=1 "$WORK/test_release" "$WORK/lines.txt")"
[ "$OUT_REL" = 'PASS: regression_v017_json_tensor_bytes' ] || { echo "release FAIL: $OUT_REL" >&2; exit 1; }

# 3. Direct script execution parity (`jayotee <script>`)
OUT_RUN="$(JYT_RC_ASSERT=1 MallocScribble=1 "$JYT" "$WORK/test_v017_track_c.jyt" "$WORK/lines.txt")"
[ "$OUT_RUN" = 'PASS: regression_v017_json_tensor_bytes' ] || { echo "run FAIL: $OUT_RUN" >&2; exit 1; }

echo 'PASS: regression_v017_json_tensor_bytes (debug + release + run + LLVM Bits intrinsics + JYT_RC_ASSERT=1 MallocScribble=1)'
