# Imported-source sidecar identity

The fixed-point compiler caches semantic HIR and ABI MIR by content identity. The key includes the root source, compiler pipeline, and every imported Heyon source discovered by an uncached parser traversal.

This matters for ordinary multi-file applications:

```heyon
import './src/message.hey'

program
  says Message.value()
end
```

Changing only `src/message.hey` must produce a new sidecar key and executable even when the root file is byte-identical. Applications never need to clear `.hey/cache` or `build/compiler-sidecars` to observe dependency changes.

The graph fingerprint is conservative. It improves cache correctness without changing program semantics.
