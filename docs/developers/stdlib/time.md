# Time

Use monotonic time for durations and Unix epoch time for persisted, cross-process, or cross-device revisions.

```jayotee
import 'stdlib:Time'

let started = Time.now_ns()
do_work()
says Time.elapsed_ns(started)

let persisted_at_ms = Time.unix_ms()
let generated_at = Time.utc_iso8601()
let epoch = Time.utc_iso8601_at(0)
```

## `Time.now_ns()`

Returns a monotonic nanosecond counter. It is appropriate for elapsed-time measurement, timeouts, and performance receipts. Its value has no portable meaning outside the current machine or boot.

## `Time.unix_ms()`

Returns wall-clock milliseconds since the Unix epoch. It is suitable as the physical component of persisted revision clocks, including cross-device synchronization.

A wall clock can repeat or move backward when a device clock is corrected. Distributed code must therefore not use the millisecond value alone as a unique or causally ordered revision. Combine it with a logical counter and a deterministic device identifier, as `stdlib:Sync` does.


## `Time.utc_iso8601()`

Returns the current UTC wall clock in whole-second ISO-8601 form:

```text
2026-07-19T03:47:21Z
```

Its output matches Ruby's `Time.now.utc.iso8601` and
`date -u '+%Y-%m-%dT%H:%M:%SZ'` without launching either command. Use it for
human-readable generated-at fields, receipts, and logs. It is wall-clock time,
so use `Time.now_ns()` rather than this string for elapsed durations.

## `Time.utc_iso8601_at(unix_ms)`

Formats Unix epoch milliseconds in UTC using the same whole-second shape.
Milliseconds are floored to the containing second, including values before the
Unix epoch:

```jayotee
says Time.utc_iso8601_at(0)
# 1970-01-01T00:00:00Z

says Time.utc_iso8601_at(946684800000)
# 2000-01-01T00:00:00Z
```

The implementation is a small runtime clock/calendar boundary used identically
by source execution, native-C validation, semantic HIR/MIR, and direct LLVM. It
does not depend on a shell, Ruby, or the host `date` executable.
