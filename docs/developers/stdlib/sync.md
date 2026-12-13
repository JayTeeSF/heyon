# Field-level synchronization

`stdlib:Sync` provides deterministic, offline-first field revision primitives.
It is designed for encrypted applications that synchronize intermittently and
must merge independent fields without decrypting data on the server.

## Clocks

A persisted wall-clock millisecond is not unique. Two edits can happen during
the same millisecond, and device clocks can move backward. JAyoTee therefore uses a
hybrid logical clock with three ordered parts:

```jayotee
let clock = Sync.clock(Time.unix_ms(), 0, device_id)
let next = Sync.tick_for(clock, Time.unix_ms(), device_id)
```

The clock orders by physical milliseconds, then logical counter, then stable
device ID. The device ID is only a deterministic final tie-breaker; it is not an
authorization identity.

## Field revisions

Create and update each logical field independently:

```jayotee
import 'stdlib:Sync'
import 'stdlib:Time'

let service = Sync.first_revision(
  'service_name',
  'Example',
  Sync.clock(Time.unix_ms(), 0, device_id),
  revision_id
)

let renamed = Sync.edit(
  service,
  'Example Cloud',
  Sync.tick_for(service.clock, Time.unix_ms(), device_id),
  next_revision_id
)
```

A deletion is a tombstone revision, not an immediate physical removal:

```jayotee
let removed = Sync.delete(previous, clock, revision_id)
```

This prevents an offline device from resurrecting an older value accidentally.

## Merging

Applications merge each field separately:

```jayotee
let username = Sync.merge_field(local.username, remote.username)
let password = Sync.merge_field(local.password, remote.password)
let note = Sync.merge_field(local.note, remote.note)
```

A descendant revision wins without conflict. Concurrent revisions are retained
as `winner` and `alternate`; the deterministic winner keeps every replica
convergent while `conflict: true` tells the UI to request human confirmation.

```jayotee
if note.conflict
  show_merge_review(note.winner, note.alternate)
end
```

After a user resolves the conflict, create a revision that records both parents:

```jayotee
let resolved = Sync.resolve(
  note.winner,
  note.alternate,
  chosen_value,
  next_clock,
  next_revision_id
)
```

## Security boundary

Synchronization metadata is not encryption. Applications should encrypt each
field value independently and authenticate its immutable identity and revision
metadata as associated data. The server can then store and transport encrypted
revision envelopes without receiving the vault key.

See [Crypto](crypto.md), [Time](time.md), and the maintained VSS application for
a complete encrypted-envelope example.
