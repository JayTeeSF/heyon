# Imported-source sidecar identity

The fixed-point compiler caches semantic HIR and ABI MIR by content identity. The key includes the root source, compiler pipeline, and every imported Jayotee source discovered by an uncached parser traversal.

This matters for ordinary multi-file applications:

```jayotee
import './src/message.jyt'

program
  says Message.value()
end
```

Changing only `src/message.jyt` must produce a new sidecar key and executable even when the root file is byte-identical. Applications never need to clear `.jyt/cache` or `build/compiler-sidecars` to observe dependency changes.

The graph fingerprint is conservative. It improves cache correctness without changing program semantics.
