A top-level predicate (`ok?`) and a module-member predicate (`Probe.row?`) beside a plain
member. HIR must stamp every definition header with its resolver identity (` @t<unit>.<fn>`);
before the repair the `sig` fold hand-joined `Module__member` and rejected any name the
parser canonicalises (`?`/`!` -> `__`), so predicate definitions emitted without identity,
were named by the legacy `hey_fn_` fallback, and every call site (`hey_f<u>_<f>`) failed to link.
