# Ordered parallel map

**Difficulty:** intermediate  
**Concepts:** first-class functions, bounded streams, deterministic ordering

Implement `ordered_parallel_squares(values, worker_count)` with the maintained
worker-backed stream API. Work may execute concurrently, but the result must
match serial input order.

```sh
./bin/jayotee challenge verify ordered-parallel-map
```
