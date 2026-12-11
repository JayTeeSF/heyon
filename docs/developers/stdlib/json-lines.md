# JSON Lines

Import `stdlib:Jsonl` for newline-delimited JSON files. Each nonblank physical line is one complete JSON value.

```jayotee
import 'stdlib:Jsonl'

let records = Jsonl.read('events.jsonl')
Jsonl.write('copy.jsonl', records)
```

## API

- `Jsonl.decode(text)` decodes all nonblank lines into an array.
- `Jsonl.encode(records)` encodes one JSON value per line and appends a trailing newline to nonempty output.
- `Jsonl.encode_canonical(records)` uses canonical JSON key ordering.
- `Jsonl.read(path)` reads and decodes a file.
- `Jsonl.write(path, records)` replaces a file.
- `Jsonl.write_atomic(path, records)` publishes through the filesystem's atomic-write contract and returns a result value.
- `Jsonl.append(path, record)` appends one encoded record and one newline.

Malformed nonblank lines fail immediately rather than being silently skipped. Blank lines are ignored while decoding.

## Sorting records

JSONL parsing and record ordering remain separate general-purpose features:

```jayotee
import 'stdlib:Collections'
import 'stdlib:Jsonl'

fn compare_events(left, right)
  return Collections.compare_chain([
    Collections.compare_desc(left.important, right.important),
    Collections.compare_desc(left.elapsed_ms, right.elapsed_ms)
  ])
end

let events = Jsonl.read('events.jsonl')
print Jsonl.encode(events.sort(compare_events))
```

The sort is stable, so records with equal keys keep their original file order.
