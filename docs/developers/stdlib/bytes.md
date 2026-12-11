# `stdlib:Bytes`, `stdlib:Binary`, and `stdlib:Bits`

Use immutable `Bytes` for binary payloads, memory-mapped files, and zero-copy scanning. Decode to `String` only at an explicit text boundary.

```jayotee
import 'stdlib:Bytes'
import 'stdlib:Files'

let mapped = Files.map_readonly('measurements.txt').value
let line_end = Bytes.find_byte(mapped, 10, 0)
let first_line = Bytes.slice(mapped, 0, line_end)
says Bytes.decode(first_line, 'utf-8')
```

`Bytes.slice(buf, offset, length)` is an `O(1)` borrowed view over the underlying `HeyBytesBacking` (or `mmap` region)—safe to pass across functions, actors, and `Jobs` without copying bytes.

## Zero-copy line and number scanning

When scanning multi-megabyte logs or CSV/telemetry streams, avoid splitting the whole file into `String` arrays. Scan byte offsets directly in CPU registers (out-of-bounds byte indexing fails fast rather than returning `nil`):

- `Bytes.find_byte(buf, byte_value, start_offset)` — scans forward via `memchr` and returns the index or `-1`.
- `Bytes.each_line(buf, callback)` — walks newline-delimited lines and calls `callback(start_offset, end_offset)` (stripping trailing `\r\n` or `\n`) with zero slice allocations.
- `Bytes.slice_equals?(buf, offset, other_bytes)` — compares the interior span starting at `offset` against `other_bytes` in place without allocating a slice.
- `Bytes.parse_int_slice(buf, offset, length)` — parses an ASCII signed integer directly from `[offset, offset + length)` into an `Int` register.
- `Bytes.parse_fixed_slice(buf, offset, length, scale)` — parses a fixed-point decimal (such as `-12.3` with `scale = 1` -> `-123`) directly into an `Int` register without float rounding or substring allocation.

```jayotee
import 'stdlib:Bytes'

fn parse_station_temp(buf, sep, line_end, station_bytes)
  if sep == station_bytes.length and Bytes.slice_equals?(buf, 0, station_bytes)
    return Bytes.parse_fixed_slice(buf, sep + 1, line_end - sep - 1, 1)
  end
  return 0
end
```

For inputs larger than available RAM, read fixed windows with `Files.read_bytes_at(path, offset, 2097152)` (`pread`) instead of mapping the entire file; see [Files](files.md).

## Endian word reads (`stdlib:Binary`) and 64-bit intrinsics (`stdlib:Bits`)

`stdlib:Binary` decodes fixed-width integers from `Bytes` without intermediate arrays (`Binary.read_u8`, `read_u16_le` / `be`, `read_u32_le` / `be`, `read_u64_le` / `be`, `read_i64_le` / `be`), and `stdlib:Bits` lowers hardware bit-manipulation and wrapping unsigned 64-bit arithmetic straight to LLVM intrinsics (`Bits.ctz64`, `clz64`, `popcount64`, `bswap64`, `rotate_left`, `rotate_right`, `u64_add`, `u64_sub`, `u64_mul`, `u64_shr`):

```jayotee
import 'stdlib:Binary'
import 'stdlib:Bits'

fn header_magic_ones(packet)
  let word = Binary.read_i64_le(packet, 0)
  return Bits.popcount64(Bits.bswap64(word))
end
```

See [Idiomatic speed and `--warn-boxed`](../idiomatic-speed-and-warn-boxed.md) for hot-loop recipes.

## No mutable byte buffer

Jayotee has no mutable byte-buffer type (`Bytes.buffer`, `Bytes.append`, and `Bytes.freeze` were permanently removed by Maintainer ruling so every `Bytes` value stays immutable and shareable across actors and `Jobs`). Build output from pieces by collecting chunks in an array and joining once:

```jayotee
import 'stdlib:Text'

let parts = []
set parts = [...parts, 'hello']
set parts = [...parts, 'world']
says Text.join(parts, "\n")
```
