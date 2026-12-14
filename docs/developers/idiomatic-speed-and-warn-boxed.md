# Writing idiomatic fast JAyoTee and auditing hot loops with `--warn-boxed`

Suppose you write a log analyzer that hashes millions of lines, tallies per-route counts in a `Map`, and parses integer timestamps out of a multi-gigabyte file. You don't want to litter your source with explicit integer type annotations, borrow lifetimes, or `unsafe` blocks just to get compiled speed.

JAyoTee never asks for user type annotations. Through Static Single Assignment (`MIR-SSA -> LLVM SSA`) and the cached Link-Time Optimization (`ThinLTO`) Operating System Platform Abstraction Layer (`PAL`, `pal.bc`), ordinary JAyoTee compiles to CPU registers, contiguous unboxed arrays, single-probe flat maps, and zero-copy byte views when you lean on five idioms—and `jayotee check --warn-boxed` points out any hot loop that slipped back to dynamic dispatch.

## 1. Keep integer and bitwise math in CPU registers (`InlineInt`, `Bits`, `Binary`)

What would you predict happens when a loop shifts and XORs a 64-bit hash accumulator without a single type annotation?

In `v0.1.6`, JAyoTee keeps integers off the heap across two tiers before touching arbitrary-precision limbs:

```text
Tier 1 — Proven i64 (JytMirFacts interval proof):
  [ 64-bit signed two's-complement CPU register ]  -> 1-cycle add / mul / and / shl

Tier 2 — Unbounded 63-bit InlineInt (register-tagged in LSB):
  bits 63..1: signed 63-bit payload (±4.61e18)   | bit 0 = 1 (inline register value)
  bits 63..1: aligned JytBigInt* heap pointer    | bit 0 = 0 (overflow past 63 bits)
```

- **Bounded loops and specialized workers run in raw `i64`/`i32` registers:** When `JytMirFacts` proves an expression fits 64 bits—counted-loop induction variables, `IntArray` accumulators, guard-narrowed branches, `Bytes.at` values in `0..255`, masked hashes, or `seed_range` specialized worker parameters—`JytMirLlvm` emits raw hardware instructions (`add`, `mul`, `and`, `or`, `xor`, `shl`, `ashr`).
- **Unbounded integers use 63-bit Least Significant Bit (`LSB`) `InlineInt`:** Even when static bounds aren't proven, integers in `[-2^62, 2^62 - 1]` stay in one 64-bit CPU register with `(word & 1) != 0` and zero heap allocation, promoting to a heap `BigInt` only when a hardware overflow flag fires.
- **Bitwise and word-level intrinsics:** `& | ^ << >>` operate on two's-complement integers (a negative shift count exits with status `70`; `<<` past 63 bits promotes cleanly to `BigInt`; `>>` by 63 or more yields `0` or `-1`). For explicit fixed-width unsigned word math and little-endian header decoding, use `Bits.ctz64`, `Bits.clz64`, `Bits.popcount64`, `Bits.bswap64`, wrapping `Bits.u64_add` / `Bits.u64_sub` / `Bits.u64_mul` / `Bits.u64_shr`, and `Binary.read_u64_le` / `Binary.read_i64_le` / `Binary.read_u32_le`:

```jayotee
import 'stdlib:Binary'
import 'stdlib:Bits'

fn fingerprint_header(packet)
  let word = Binary.read_i64_le(packet, 0)
  let mixed = Bits.u64_mul(word ^ Bits.u64_shr(word, 32), 0x517cc1b727220a95)
  return {
    low32: mixed & 0xffffffff,
    ones: Bits.popcount64(word),
    first_set: Bits.ctz64(word)
  }
end
```

## 2. Keep hot `Array`s homogeneous and rebind sole-owned locals

Mixing strings, records, and integers inside the same hot array forces boxed `JytValue` elements. Keep hot arrays homogeneous instead:

- All `Int`s (`JYT_ARRAY_REPR_I64`, contiguous `int64_t[]`)
- All `Float`s (`JYT_ARRAY_REPR_F64`, contiguous `double[]`)
- All `Bool`s (`JYT_ARRAY_REPR_BOOL`, contiguous `uint8_t[]`)
- All records with identical static field keys (sharing one `shape_id` so field access hits the 5-instruction ThinLTO shaped-record borrow inline cache)

When you update a local array by rebinding its sole owner (`set counts = counts.put(idx, counts[idx] + 1)`), the compiler hoists `{ data_ptr, len }` out of the loop, eliminates proven bounds checks (including cyclic integer-array ranges), and mutates the backing buffer in place when it's uniquely owned (`refcount == 1`). Temporary tuples and small containers also benefit from scalar replacement (unboxing fields straight into registers), small records (`<= 4` fields) store entries inline without a secondary allocation, and counted numeric loops lower to SIMD reductions and `musttail` calls where eligible.

When you send a large immutable array or record to an actor, JAyoTee freezes it onto an atomic reference count with zero copying — or moves it straight across the mailbox if it's your last use of a uniquely owned value.

## 3. Replace three-probe map updates with `Map.increment` and `Map.update`

Writing `if counts.has?(k)` followed by `counts[k]` and `counts.put(k, ...)` hashes and probes the table three times per iteration:

```text
Slow (3 probes):  m.has?(k) -> m[k] -> m.put(k, v + 1)
Fast (1 probe):   Map.increment(m, k, 1)  or  Map.update(m, k, seed, updater)
```

Use `Map.increment(map, key, delta)` for integer counters and `Map.update(map, key, default_value, updater)` (passing extra context with `bind`) for structured rollups:

```jayotee
import 'stdlib:Map'

fn merge_sample(latency_ms, cur)
  let lo = cur.min
  if latency_ms < lo
    set lo = latency_ms
  end
  let hi = cur.max
  if latency_ms > hi
    set hi = latency_ms
  end
  return {min: lo, max: hi, sum: cur.sum + latency_ms, count: cur.count + 1}
end

fn record_sample(rollups, route, latency_ms)
  let seed = {min: latency_ms, max: latency_ms, sum: latency_ms, count: 1}
  return Map.update(rollups, route, seed, bind(merge_sample, latency_ms))
end
```

When `rollups` has `refcount == 1`, `Map.increment` and `Map.update` (and compiler-fused map upserts) probe the hash slot once and overwrite the value slot in place.

## 4. Scan large inputs with zero-copy `Bytes` offsets

Calling `Text.lines` and `Text.split` on a 500 MB log allocates millions of short-lived strings. Scan `Bytes` offsets directly instead:

```text
Files.map_readonly(path) -> [ shared read-only mmap pages ]
                               ^            ^
                    Bytes.each_line   Bytes.parse_int_slice(buf, off, len)
                    (zero copies)     (parses ASCII digits in registers)
```

- **Fits in RAM (including `> 4 GiB` inputs):** `Files.map_readonly(path)` maps the file read-only (`mmap`) with full 64-bit `len(buf)`, `Bytes.slice`, and `Bytes.find_byte` offsets; `Bytes.slice` views stay `O(1)` zero-copy across functions, actors, and `Jobs`.
- **Larger than RAM:** Stream fixed chunks with `Files.read_bytes_at(path, offset, 2097152)` (`pread`) so resident memory stays flat.
- **Zero-copy line and number parsing:** Walk lines with `Bytes.find_byte` or `Bytes.each_line(buf, callback)` (which passes `(start, end_off)` byte offsets via `memchr` without allocating slices), compare keys with `Bytes.slice_equals?`, and parse numbers in registers with `Bytes.parse_int_slice(buf, offset, length)` and `Bytes.parse_fixed_slice(buf, offset, length, scale)`.

```jayotee
import 'stdlib:Bytes'
import 'stdlib:Files'

fn parse_metric_row(buf, sep, line_end)
  return Bytes.parse_fixed_slice(buf, sep + 1, line_end - sep - 1, 1)
end

fn sum_first_two_lines(path)
  let buf = Files.map_readonly(path).value
  let nl1 = Bytes.find_byte(buf, 10, 0)
  let sep1 = Bytes.find_byte(buf, 59, 0)
  let nl2 = Bytes.find_byte(buf, 10, nl1 + 1)
  let sep2 = Bytes.find_byte(buf, 59, nl1 + 1)
  return parse_metric_row(buf, sep1, nl1) + parse_metric_row(buf, sep2, nl2)
end
```

## 5. Audit hot modules with `jayotee check --warn-boxed` and `jayotee explain`

Run `jayotee check --warn-boxed FILE.jyt` (or `jayotee build --warn-boxed FILE.jyt -o app`) to see where a loop slipped back to dynamic dispatch, or run `jayotee explain --ownership --regions --warn-boxed FILE.jyt` to see per-binding escape reasons, scalar replacement, and region spans in one view. The compiler reports two opt-in warning codes with `file:line:col` spans and actionable fixes:

- **`[boxed_fallback]`** — a loop operation, accumulator, or indexed read/write fell back to dynamic `JytValue` dispatch because an input arrived with an unconstrained dynamic type or heterogeneous array carrier:
  ```text
  /tmp/sum_dynamic.jyt:5:17: warning[boxed_fallback]: loop add uses boxed fallback (operands: dynamic, Int); narrow loop inputs to Int/Float before the loop for unboxed native speed
  ```
  Fix by narrowing external inputs once at the boundary before the loop (`let limit = raw_limit.to_i`, `let rate = raw_rate.to_f`) and keeping hot arrays homogeneous.
- **`[managed_int_fallback]`** — a loop integer operation or shift (`<<` / `>>`) could not prove 64-bit hardware register bounds (for example an unmasked shift count `x << k` where `k` isn't proven in `0..62`) and emitted a 63-bit `InlineInt` overflow check. Fix by masking shift counts (`let shift = k & 63`) or using `Bits.u64_add` / `Bits.u64_mul` when fixed-width wrapping 64-bit math is what you mean.

Once a hot module is clean, lock that guarantee in your file header or Continuous Integration (`CI`) check so future edits can't reintroduce boxing:

```jayotee
warnings deny: [:boxed_fallback, :managed_int_fallback]
```

See [Building and checking programs](jayoteec.md), [Operators and arithmetic](operators-and-arithmetic.md), and [Bytes and binary scanning](stdlib/bytes.md).
