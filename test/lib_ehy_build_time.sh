# Shared by the gate_ehy_* gates: build a Hey program with this checkout's self-hosted driver (no heyc), and run a
# built program the way a production server does: from an empty directory, no HEY_* in the environment, and a PATH
# whose only entries are a directory of recording stand-ins for every compiler front (hey, heyc, hey-full,
# hey-selfc, hey-toolchain, hey-resolve) and the system bin directories. A stand-in that runs appends its argv to
# $WORK/compiler-calls, so "no compiler ran" is observed, not assumed.
for v in $(env | sed -n 's/^\(HEY_[A-Za-z0-9_]*\)=.*/\1/p; s/^\(HTGZ_[A-Za-z0-9_]*\)=.*/\1/p'); do unset "$v"; done

ehy_build() { # ehy_build SOURCE OUTPUT LOG: compile from the source's directory (the project root)
  (cd "$(dirname -- "$1")" && env HEY_ROOT="$ROOT" HEY_STDLIB_PATH="$ROOT/stdlib" HEY_COMPILER_BUILD_DIR="$ROOT/build" \
    HEY_SELFC_SEED_COMPILER="$ROOT/build/hey-toolchain" HEY_SELFC_RESOLVER="$ROOT/build/hey-resolve" \
    "$ROOT/build/hey-selfc" \
    "$(basename -- "$1")" -o "$2") > "$3" 2>&1
}

ehy_stand_ins() { # ehy_stand_ins DIR
  mkdir -p "$1"
  for front in hey heyc hey-full hey-selfc hey-toolchain hey-resolve hey-selfc-pipeline-product; do
    printf '#!/bin/sh\nprintf "%%s %%s\\n" "$0" "$*" >> "%s/compiler-calls"\nexit 97\n' "$WORK" > "$1/$front"
    chmod +x "$1/$front"
  done
}

ehy_run_production() { # ehy_run_production BINARY STDOUT STDERR: prints the exit status
  mkdir -p "$WORK/run" "$WORK/fronts"
  ehy_stand_ins "$WORK/fronts"
  set +e
  (cd "$WORK/run" && env -i PATH="$WORK/fronts:/usr/bin:/bin" HOME="$WORK/run" TMPDIR="$WORK/run" "$1") > "$2" 2> "$3"
  status=$?
  set -e
  echo "$status"
}

ehy_no_compiler_ran() {
  [ ! -s "$WORK/compiler-calls" ] || { echo "a compiler front ran:"; cat "$WORK/compiler-calls"; return 1; }
}

ehy_run_dir_untouched() {
  left=$(cd "$WORK/run" && find . -mindepth 1 | head -5)
  [ -z "$left" ] || { echo "the program wrote into its working directory: $left"; return 1; }
}

ehy_resolve() { # ehy_resolve SOURCE OUT.resolution LOG: the build's resolution phase, run alone; its records land in OUT.errors
  (cd "$(dirname -- "$1")" && env HEY_ROOT="$ROOT" HEY_STDLIB_PATH="$ROOT/stdlib" HEY_COMPILER_BUILD_DIR="$ROOT/build" \
    "$ROOT/build/hey-resolve" "$(basename -- "$1")" "$2") > "$3" 2>&1
}

# ehy_error_record FILE.errors CODE: prints `path<TAB>line<TAB>column<TAB>message` of the one record with CODE, read
# from the resolver's diagnostic records (one canonical JSON object per line). Exits 1 unless exactly one record
# has that code.
ehy_error_record() {
  ruby -rjson -e '
    records = File.readlines(ARGV[0]).map(&:strip).reject(&:empty?).map { |line| JSON.parse(line) }
    found = records.select { |r| r["code"] == ARGV[1] }
    abort "#{found.length} #{ARGV[1]} records among #{records.map { |r| r["code"] }}" unless found.length == 1
    r = found[0]
    puts [r["path"], r["line"], r["column"], r["message"]].join("\t")
  ' "$1" "$2"
}
