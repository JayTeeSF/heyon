The1,000,000-iteration workload executes the variant under comparison every
iteration and accumulates its result. No unrelated delay/hash/busy loop is added.
Case/if and unless/if-not alternate input0 and1, checking both returned values via
an independent16,500,000 checksum. For/while executes the whole0..<4 sum each
iteration, checksum6,000,000. Interpolation/concat constructs and observes the
length of each actual rendered String, checksum11,000,000. Spread/plain invokes
the corresponding call shape each time, checksum33,000,000.

Putting the common workload declarations first stabilizes fixture BindingIDs.
It is neither a production transformation nor permission to alpha-rename IDs,
delete statements or normalize away costs in the comparator. LLVM instruction
counts are static diagnostic counts; native metrics remain actual dynamic
retired whole-process instructions. Actual LLVM/native artifacts must show that
the workload retains variant work after optimization. Missing/unreliable native
counter evidence fails; static counts are not a replacement. MIR divergences
remain first-stage failures even if a later native cost happens to match.
