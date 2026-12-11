# Self-tail-call elimination

Jayotee v0.99.356a recognizes scalar self-tail calls at the HIR-to-MIR boundary.

```jayotee
fn sum_down(remaining, total)
  if remaining == 0
    return total
  end
  return sum_down(remaining - 1, total + remaining)
end
```

The semantic return becomes an explicit ABI MIR operation:

```text
tail.self i64 call sum_down(remaining - 1, total + remaining)
```

The direct LLVM consumer emits a `musttail` call followed immediately by the matching return. LLVM therefore reuses the current stack frame for this supported scalar shape.

This is an optimization, not yet a universal language guarantee. The initial contract covers direct self-recursion where the function and every parameter use the same scalar `i64` ABI. Mutual recursion, boxed values, strings, actors, closures, and mixed ABI signatures remain ordinary calls until ownership and control-flow closure can prove them safe.
