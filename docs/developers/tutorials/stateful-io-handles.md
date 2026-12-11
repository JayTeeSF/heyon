# Stateful files, mappings, and byte search

Jayotee represents live operating-system resources with opaque `io_handle` values. Files, process streams, pipes, TCP connections, mappings, and cancellation handles are not JSON descriptors.

```text
Bytes / byte views / byte buffers
              |
              v
       opaque io_handle
              |
   +----------+----------+----------+----------+
   |          |          |          |          |
 files      pipes     processes     TCP      mappings
```

Construct files with `stdlib:Files`; import `stdlib:Io` for the common receiver-oriented operation surface.

```jayotee
import 'stdlib:Bytes'
import 'stdlib:Files'
import 'stdlib:Io'
```

## Result-shaped reads

Fallible I/O returns a Result. Successful reads contain explicit byte data, count, and EOF metadata.

```jayotee
let opened = Files.open('notes.txt', 'read')

if opened.ok
  let file = opened.value
  let read = file.read(4096)

  if read.ok
    says Bytes.decode(read.value.data, 'utf-8')
    says read.value.count
    says read.value.eof
  else
    warn read.error
  end

  file.close()
else
  warn opened.error
end
```

A successful zero-byte read is distinct from an error.

## Stateful sequential files

Supported public modes include `read`, `write`, `append`, `read_write`, and `create_read_write`.

```jayotee
let file = Files.open('events.log', 'read').value
let first = file.read(1024)
let second = file.read(1024)
file.close()
```

Each sequential read advances the file offset.

### Exact and bounded reads

```jayotee
let header = file.read_exact(16)
let line = file.read_line(1.mebibyte)
let framed = file.read_until(10, 1.mebibyte) # newline byte
```

Limits prevent malformed or hostile input from causing unbounded allocation.

### Seek, tell, and positioned I/O

```jayotee
file.seek(0, 'start')
says file.tell().value

file.seek(100, 'start')
file.seek(-10, 'current')
file.seek(0, 'end')

let block = file.read_at(4096, 1024)
file.write_at(128, replacement_bytes)
```

Positioned operations do not change the shared sequential offset. They are appropriate when actors own independent file ranges.

### Writing and durability

```jayotee
let file = Files.open('output.txt', 'write').value
file.write_all("Hello from Jayotee\n")
file.flush()
file.sync()
file.truncate(4096)
file.close()
```

`close` is idempotent. Operations after close return a clean error.

```jayotee
says file.closed?
says file.eof?
```

## Automatic-lifetime read-only mappings

For large immutable files, map bytes instead of decoding the entire source as text.

```jayotee
let mapped = Files.map_readonly('../1brc/measurements.txt')

if mapped.ok
  let data = mapped.value
  let separator = Bytes.find_byte(data, 59, 0) # ASCII semicolon
  let newline = Bytes.find_byte(data, 10, separator + 1)
  let station = Bytes.slice(data, 0, separator)
  says Bytes.decode(station, 'utf-8')
end
```

`Bytes.find_byte(value, byte, start)` searches from `start` through the end and returns a plain integer offset.

For line-oriented or delimiter-oriented formats, walk each record from a cursor:

```jayotee
let separator = Bytes.find_byte(data, 59, cursor)

if separator >= 0
  let newline = Bytes.find_byte(data, 10, separator + 1)
  let station = Bytes.slice(data, cursor, separator - cursor)
end
```

`-1` means the byte was not found.

Mapped slices retain their backing storage and do not copy.

## Explicit mapping lifecycle

Use `Files.open_mapping` when the owner must close the mapping handle explicitly.

```jayotee
let mapping = Files.open_mapping('measurements.txt').value
let shard = mapping.mapping_slice(0, 1.mebibyte).value

says mapping.capabilities().value.kind
mapping.close()

# Existing retained views remain valid.
consume(shard)

# Closed mappings cannot create new views.
says mapping.mapping_slice(0, 1).ok
```

Physical unmapping occurs after the mapping handle and every retained byte view release their references.

## Streams versus mappings

Use stateful streams for bounded-memory sequential processing, interactive protocols, process pipes, sockets, and files that may change while being read.

Use read-only mappings for large immutable files, random access, independent actor-owned byte ranges, direct byte parsing, and workloads such as 1BRC.

A single actor sending one message per input line serializes the workload. Mapped or positioned ranges allow workers to scan independently and return one aggregate per range.

See [`stdlib:Files`](../stdlib/files.md), [`stdlib:Io`](../stdlib/io.md), and [process/network handles](processes-pipes-and-networking.md).
