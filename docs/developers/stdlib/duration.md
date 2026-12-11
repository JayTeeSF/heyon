# Duration

`stdlib:Duration` provides immutable, explicit time spans rather than passing
plain integers whose unit is unclear.

```jayotee
import 'stdlib:Duration'

let timeout = 5.minutes
let retry_delay = Duration.add(2.seconds, 500.milliseconds)

says Duration.to_milliseconds(timeout)     # 300000
says Duration.to_milliseconds(retry_delay) # 2500
```

The numeric receiver forms are syntax sugar for constructors:

```jayotee
5.minutes == Duration.minutes(5)
2.days == Duration.days(2)
```

A Duration is an immutable object with `kind: 'duration'` and an exact integer
`total_milliseconds` field. Use `Duration.add`, `Duration.subtract`, and
`Duration.scale` for arithmetic. This avoids silently mixing wall-clock values,
monotonic timestamps, and unitless integers.
