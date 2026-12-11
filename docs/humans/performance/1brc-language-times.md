# 1BRC language and algorithm timings

## Build and run separately

```sh
OUT="$HOME/hey-perf-results/one-brc-single"

./libexec/perf 1brc single \
  --data ../1brc/measurements.txt \
  --rows 1000000000 \
  --out "$OUT" \
  --build-only

./libexec/perf 1brc single \
  --data ../1brc/measurements.txt \
  --rows 1000000000 \
  --out "$OUT" \
  --run-only
```

The build command reports sidecar, link, and total build milliseconds. The run
command launches the already-built executable. `--rows` validates output size;
`--limit-rows` intentionally selects a prefix and reports its discovery cost.

## Reproducible equivalent-C comparison

```sh
./libexec/perf 1brc compare \
  --data ../1brc/measurements.txt \
  --rows 1000000000 \
  --warmup 1 \
  --repeat 3 \
  --out "$HOME/hey-perf-results/one-brc-compare"
```

The comparison requires byte-identical results and writes `comparison.tsv` plus
`machine.txt`. Tiny fixtures validate behavior but are dominated by process and
runtime startup; use a meaningful corpus for ratios.

Tiny fixtures are dominated by fixed process and runtime startup and must not be used for language ratios.

## Automatic tuning

```sh
./libexec/perf 1brc auto \
  --data ../1brc/measurements.txt \
  --rows 1000000000 \
  --cores "$(sysctl -n hw.logicalcpu)" \
  --calibration-rows 10000000 \
  --out "$HOME/hey-perf-results/one-brc-auto"
```

`auto` benchmarks every worker count from 1 through `--cores` on the calibration prefix, records `auto-tune.tsv`, and runs the full file with the measured winner.

## Worker efficiency

```sh
./libexec/perf 1brc scale \
  --data ../1brc/measurements.txt \
  --rows 1000000000 \
  --cores "$(sysctl -n hw.logicalcpu)" \
  --out "$HOME/hey-perf-results/one-brc-scale"
```

The exact-row form avoids prefix discovery and reports speedup and efficiency per
worker count, and checks every worker count prints the single-core answer. More workers can lose to memory bandwidth,
cache pressure, actor startup, and merge cost.

Track both:

- **language ratio:** Jayotee versus the standalone C reference (benchmarks/c/one_brc_reference.c);
- **challenge ratio:** Jayotee versus the fastest trusted implementation under the
  same machine/cache policy.

The first identifies compiler/runtime overhead. The second also includes
algorithm, SIMD, bucket layout, worker topology, and target tuning.
