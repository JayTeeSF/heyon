# Run-length encoding

**Difficulty:** beginner  
**Concepts:** strings, loops, immutable output construction

Write `run_length_encode(text)` so each consecutive run becomes its character
followed by its count. Examples: `aaabbc -> a3b2c1` and an empty string stays
empty.

Start from `starter.jyt`. Run the maintained correctness fixture against the editorial solution with:

```sh
./bin/jayotee challenge verify run-length
```

The editorial solution is included for local study, but multiple correct
strategies are welcome.


To check your own candidate without replacing repository files:

```sh
./bin/jayotee challenge check run-length path/to/my_run_length.jyt
```
