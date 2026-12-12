Run `ruby test/gate_map_put_key_children.rb /path/to/heyc /tmp/map-key-children`.

The `put` consumer evaluates its KEY operand in that operand's own
representation and selects the runtime shim from the result: a str carrier
takes json_put_key_value, an i64 carrier json_put_index_value, a boxed carrier
json_put_value (runtime kind dispatch). A bound local keeps its binding's
representation; every other key -- an index read such as `columns[index]`,
a field, a call -- is a boxed expression evaluated by the boxed evaluator
with its child IR intact, and a carrier those lines minted is released after
the put. There is no key-spelling lookup and no subscript scan: the twin of
the target-operand repair (45374c75c).

Local and literal keys keep their exact emitted instructions (pinned here
from before the repair). A key whose binding representation has no put shim
(bool) refuses; withdrawing the key's binding refuses.

program.jyt is the hey_sqlite3 row-builder shape and an indexed-array key.
It must build and print what the
interpreter prints.

This is a compiler-helper gate plus one zero-fallback build; not a native
allocation acceptance.
