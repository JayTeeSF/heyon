These are authored structural contracts, not output accepted by an update mode.
Both choose variants return11 for1 and22 otherwise. The two typed callers bind
one Int parameter and return Int; the public entry prints the two calls in order.
The HIR case contract retains the documented C9 syntax lowering's subject let.
The required MIR equivalence contract has one parameter, one scalar equality,
two literal returns and two ordered prints. Case's extra scalar local remains
an intentional RED against this contract until a separately reviewed generic
compiler-owned rewrite is proven. No harness statement deletion is allowed.

Only checked provenance header fields are excluded. All binding identities,
operations, branch/order structure, physical signatures and safepoints remain.
LLVM golden review is pending; absence is a failure, never an automatic update.

The workload function now precedes helper declarations, so its common locals
receive the same IDs without any comparison renumbering. It executes1,000,000
variant calls on alternating0/1 values and prints the independent checksum
16,500,000. Both branch outcomes therefore contribute. The old unmeasured
startup-only fixture receipts remain diagnostics for their exact earlier hashes.
Current HIR/MIR expectations are being extended for this authored workload;
missing/stale expected files stay RED until their full contracts are reviewed.
