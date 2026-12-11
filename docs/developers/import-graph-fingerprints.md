# Fast imported-source fingerprints

Application HIR/MIR sidecars are keyed by the complete imported Jayotee source graph. The fingerprint pass deliberately scans only top-level `import` lines, resolves the same standard-library, package, absolute, and relative forms as the compiler, normalizes `.` and `..` path segments, and hashes each unique source file once.

It does **not** parse or lower every dependency merely to discover imports. That keeps cache validation proportional to source bytes instead of compiler work while preserving dependency-sensitive invalidation.

```text
root source
  -> lightweight recursive import scan
  -> normalized unique paths
  -> SHA-256 per source
  -> deterministic source-graph SHA-256
  -> application sidecar key
```

Changing only an imported module changes the application sidecar key. Rebuilding an unchanged graph produces the same key. A maintained regression exercises a 121-file graph and is bounded by the compiler contract timeout.
