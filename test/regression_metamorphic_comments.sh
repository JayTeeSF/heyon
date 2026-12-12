#!/usr/bin/env sh
# A comment must be semantically inert: half A pins which line shapes tolerate a trailing comment through `./bin/jayotee build` (the SHIPPING command; formerly `./bin/heyc build` -- the MIR recipe answered correctly while `heyc build` did not), half B requires orig/strip/deco variants of every examples/*.jyt to agree byte for byte. Tunables: HEY_METAMORPHIC_JOBS, HEY_METAMORPHIC_TIMEOUT, HEY_METAMORPHIC_WORK.
set -u
ROOT="$(CDPATH= cd -- "$(dirname -- "$0")/.." && pwd)"
cd "$ROOT"

JOBS="${HEY_METAMORPHIC_JOBS:-6}"
DEADLINE="${HEY_METAMORPHIC_TIMEOUT:-30}"
WORK="${HEY_METAMORPHIC_WORK:-$ROOT/build/metamorphic-comments}"

rm -rf "$WORK"
mkdir -p "$WORK/logs" "$WORK/verdicts" "$WORK/probe"

# HALF A: each row is inert (builds and agrees with the interpreter), refused (build fails today) or wrong (builds and disagrees); a refused/wrong row that stops reproducing is a FAILURE and must be removed with its exclusion in the landing that fixed it.
probe_pass=0; probe_fail=0; probe_notes=""

probe() { # $1=tag  $2=expectation(inert|refused|wrong)  $3=source
  _t=$1; _e=$2; _s=$3
  printf '%s' "$_s" > "$WORK/probe/$_t.jyt"
  _interp=$(./bin/jayotee "$WORK/probe/$_t.jyt" 2>&1)
  ./bin/jayotee build "$WORK/probe/$_t.jyt" -o "$WORK/probe/$_t.bin" > "$WORK/probe/$_t.build" 2>&1
  _brc=$?
  if [ "$_brc" -eq 0 ]; then
    _built=$("$WORK/probe/$_t.bin" 2>&1)
  else
    _built="<BUILD-REFUSED>"
  fi
  case "$_e" in
    inert)
      if [ "$_brc" -eq 0 ] && [ "$_built" = "$_interp" ]; then probe_pass=$((probe_pass + 1)); return 0; fi
      probe_fail=$((probe_fail + 1))
      probe_notes="$probe_notes\n  PROBE-RED $_t: a trailing comment is NOT inert here. build=[$_built] interpreter=[$_interp]"
      ;;
    refused)
      if [ "$_brc" -ne 0 ]; then probe_pass=$((probe_pass + 1)); return 0; fi
      probe_fail=$((probe_fail + 1))
      probe_notes="$probe_notes\n  PROBE-RED $_t: this shape NO LONGER REFUSES -- the defect it pins looks fixed. Drop this row AND the matching exclusion in the decorate arm of the transformer, in the landing that fixed it."
      ;;
    wrong)
      if [ "$_brc" -eq 0 ] && [ "$_built" != "$_interp" ]; then probe_pass=$((probe_pass + 1)); return 0; fi
      probe_fail=$((probe_fail + 1))
      if [ "$_brc" -eq 0 ]; then
        probe_notes="$probe_notes\n  PROBE-RED $_t: the defect this row pins APPEARS FIXED (build now agrees with the interpreter: [$_built]). Change the row to 'inert', drop the matching KNOWN_REDS entries, cite the landing."
      else
        probe_notes="$probe_notes\n  PROBE-RED $_t: the defect CHANGED SHAPE -- it now refuses to build rather than answering wrongly. That is a NEW finding, not the catalogued one."
      fi
      ;;
  esac
  return 1
}

# --- inert: the shapes a trailing comment must not disturb -------------------
probe let    inert "$(printf 'program\n  let a = 25 # m\n  let b = 2\n  says a - b * 10\nend\n')"
probe set    inert "$(printf 'program\n  let a = 25\n  set a = a + 1 # m\n  says a\nend\n')"
probe says   inert "$(printf 'program\n  let a = 25\n  let b = 2\n  says a - b * 10 # m\nend\n')"
probe print  inert "$(printf "program\n  print 'hi' # m\nend\n")"
probe fn     inert "$(printf 'fn f(a, b) # m\n  return a - b * 10 # m\nend\n\nprogram\n  says f(25, 2)\nend\n')"
probe if     inert "$(printf 'program\n  let a = 3\n  if a > 1 # m\n    says 9\n  end\nend\n')"
probe while  inert "$(printf 'program\n  let i = 0\n  while i < 2 # m\n    set i = i + 1\n  end\n  says i\nend\n')"
probe import inert "$(printf "import 'stdlib:Text' # m\n\nprogram\n  says 'ok'\nend\n")"
probe spec   inert "$(printf "spec 'p' # m\n  expect stdout \"hi\\\\n\" # m\nend\n\nprogram\n  says 'hi'\nend\n")"
# The F1 shape itself, bare AND decorated: both must answer 5, not 230.
probe f1bare inert "$(printf 'program\n  let a = 25\n  let b = 2\n  says a - b * 10\nend\n')"
probe f1deco inert "$(printf 'program\n  let a = 25\n  let b = 2\n  says a - b * 10 # m\nend\n')"

# F6a keyword-only lines, cured: the frontend strips the comment before hey_syntax_line_kind_value, and its exact-equality matching stays as is (starts_with? would accept `endless`).
probe f6a_program inert "$(printf 'program # m\n  says 1\nend\n')"
probe f6a_end     inert "$(printf 'program\n  says 1\nend # m\n')"
probe f6a_else    inert "$(printf 'program\n  let a = 1\n  if a > 5\n    says 1\n  else # m\n    says 2\n  end\nend\n')"
probe f6a_exit    inert "$(printf 'actor e\n  receive m\n  says m\n  exit # m\nend\n\nprogram\n  let p = spawn e\n  send p, 1\n  stop p\nend\n')"

# F6b declaration headers, cured (`fn` headers were always fine).
probe f6b_actor inert "$(printf 'actor echo # m\n  receive msg\n  says msg\nend\n\nprogram\n  let p = spawn echo\n  send p, 1\n  stop p\nend\n')"

# F6c continuation lines, cured: the comment is gone before hey_parser_delim_step_value counts delimiters.
probe f6c_brace inert "$(printf 'program\n  let d = {a: 1, # m\n    b: 2,\n  }\n  says d.a\nend\n')"
# f6c_paren still refuses, but NOT for a comment reason: the bare multi-line `fn` header is equally refused, so this row justifies no exclusion in the transformer.
probe f6c_paren refused "$(printf 'fn add(a,\n  b) # m\n  return a + b\nend\n\nprogram\n  says add(1, 2)\nend\n')"

# F6b (cont.): a `job N ... end` body is declaration syntax; cured.
probe f6b_jobbody inert "$(printf "import 'stdlib:Jobs'\n\nworker Double(message)\n  return message * 2\nend\n\njob Doubles\n  worker Double\n  count: 2 # m\nend\n\nprogram\n  says 1\nend\n")"

# F3 boolean-scan leak (a standalone `and`/`or` in a comment retyped the statement to bool), cured at the root; these two rows are why the decoration text must stay ` # m` -- one letter, no English words.
probe f3_or  inert "$(printf 'program\n  let a = 25\n  let b = 2\n  says a + b   # or maybe not\nend\n')"
probe f3_and inert "$(printf 'program\n  let a = 25\n  let b = 2\n  let x = a - b   # and then some\n  says x\nend\n')"

# F7: a comment on the head of a leading-dot method chain silently truncated the continuation (exit 0, no diagnostic) -- cured, and the strongest row here because it answered wrongly rather than refusing.
probe f7_chain inert "$(printf "import 'stdlib:Streams'\n\nfn dbl(v)\n  return v * 2\nend\n\nprogram\n  let vals = [1, 2, 3, 4] # m\n    .map(dbl, workers: 2) # m\n    .collect() # m\n  says join(vals, ',') # m\nend\n")"

# F8: a decorated dynamic-index `put` took the string-key fast path and died at runtime; same family as F3, cured.
probe f8_put inert "$(printf 'program\n  let slots = 3 # m\n  let acc = [0, 0, 0] # m\n  let slot = 0 # m\n  let row = 0 # m\n  while row < 6 # m\n    set acc = put(acc, slot, row) # m\n    set slot = slot + 1 # m\n    if slot >= slots # m\n      set slot = slot - slots # m\n    end\n    set row = row + 1 # m\n  end\n  says acc[0] # m\nend\n')"

echo "invariance probe: pass=$probe_pass red=$probe_fail"
if [ "$probe_fail" -ne 0 ]; then
  printf "$probe_notes\n"
fi

# HALF B corpus relation. The transformer must stay syntax-aware and mirror stdlib/HeySyntax.jyt: a naive `sed 's/#.*//'` corrupts `"a#b"`, interpolation, heredoc bodies and triple-quoted blocks, and a corrupted variant reports a harness bug as a compiler divergence.
XFORM="$WORK/xform.awk"
cat > "$XFORM" <<'METAMORPHIC_AWK'
BEGIN { if (MODE == "") MODE = "strip"; NOTE = " # m"; tq = 0; tqd = ""; hd = ""; hd_dedent = 0; depth = 0; in_job = 0 }
function trim(s) { sub(/^[ \t\r]+/, "", s); sub(/[ \t\r]+$/, "", s); return s }
function ident_char(c) { return (c ~ /[A-Za-z0-9_]/) }
# Sets globals: cut (1-based index of the comment '#', or 0), opened_hd,
# hd_tag, hd_dedent_new; carries tq/tqd across lines.
function scan(line,   i, n, c, c3, q, j, cur, dedent, quote, tag_start, tag, rest) {
  cut = 0; opened_hd = 0; hd_tag = ""; hd_dedent_new = 0
  n = length(line); i = 1; q = ""
  while (i <= n) {
    if (tq) {
      if (substr(line, i, 3) == tqd) { tq = 0; tqd = ""; i += 3; continue }
      i++; continue
    }
    if (q != "") {
      c = substr(line, i, 1)
      if (c == "\\") { i += 2; continue }
      if (c == q) { q = ""; i++; continue }
      i++; continue
    }
    c3 = substr(line, i, 3)
    if (c3 == "\"\"\"" || c3 == "'''") { tq = 1; tqd = c3; i += 3; continue }
    c = substr(line, i, 1)
    if (c == "#") { cut = i; return }
    if (c == "\"" || c == "'") { q = c; i++; continue }
    if (substr(line, i, 2) == "<<") {
      cur = i + 2; dedent = 0; quote = ""
      if (substr(line, cur, 1) == "~") { dedent = 1; cur++ }
      c = substr(line, cur, 1)
      if (c == "'" || c == "\"") { quote = c; cur++ }
      tag_start = cur
      while (cur <= n && ident_char(substr(line, cur, 1))) cur++
      if (cur > tag_start) {
        tag = substr(line, tag_start, cur - tag_start)
        if (quote == "" || substr(line, cur, 1) == quote) {
          if (quote != "") cur++
          rest = trim(substr(line, cur))
          if (rest == "" || substr(rest, 1, 1) == "#") {
            opened_hd = 1; hd_tag = tag; hd_dedent_new = dedent
            j = index(substr(line, cur), "#")
            if (j > 0) cut = cur + j - 1
            return
          }
        }
      }
      i++; continue
    }
    if (c == "(" || c == "[" || c == "{") depth++
    else if (c == ")" || c == "]" || c == "}") { if (depth > 0) depth-- }
    i++
  }
}
{
  line = $0
  if (hd != "") {                       # heredoc body: verbatim; terminator ends it
    cand = hd_dedent ? trim(line) : line
    if (cand == hd) hd = ""
    print line
    next
  }
  was_tq = tq
  start_depth = depth
  scan(line)
  code = (cut > 0) ? substr(line, 1, cut - 1) : line
  sub(/[ \t\r]+$/, "", code)
  bare = trim(code)
  # ------------------------------------------------------------------
  # WHAT COUNTS AS A STATEMENT LINE. EVERY code line is decorated. Until the
  # F3 landing (frontend strips trailing comments before HIR emission) three
  # shapes had to be excluded, because the frontend gave their trailing text a
  # grammatical meaning -- F6a keyword-only lines (`end`/`else`/`program`/
  # `exit`, matched by exact string equality), F6b declaration headers and
  # job-block bodies, F6c continuation lines counted by the delimiter scanner.
  # All three are CURED and their exclusions are GONE: half A's witnesses now
  # assert those same shapes are inert, and half B decorates them corpus-wide.
  # The ONLY line still left alone is a heredoc OPENER, whose trailing text is
  # part of the opener grammar in BOTH front doors by design (native's
  # hey_heredoc_open_scan accepts nothing but blank or `#` after the tag).
  # ------------------------------------------------------------------
  if (was_tq || tq) {
    print line                          # begins or ends inside a """ block
  } else if (bare == "") {
    print line                          # blank, or a whole-line comment
  } else if (MODE == "decorate" && !opened_hd) {
    print code NOTE
  } else {
    print code
  }
  if (opened_hd) { hd = hd_tag; hd_dedent = hd_dedent_new }
}
METAMORPHIC_AWK

# Each variant needs the same tree shape at the same depth: examples import relative to their own path, and identical basenames leave the root as the only observable difference (normalized out below).
for v in orig strip deco; do
  mkdir -p "$WORK/$v"
  cp -R examples "$WORK/$v/examples" || exit 1
  ln -s "$ROOT/stdlib" "$WORK/$v/stdlib" || exit 1
done

names=""
trivial_strip=0; trivial_deco=0; ncorpus=0
for src in examples/*.jyt; do
  name=$(basename "$src" .jyt)
  ncorpus=$((ncorpus + 1))
  names="$names $name"
  awk -v MODE=strip    -f "$XFORM" "$src" > "$WORK/strip/examples/$name.jyt"
  awk -v MODE=decorate -f "$XFORM" "$src" > "$WORK/deco/examples/$name.jyt"
done

# Self-check, no compiler involved: strip(deco(x)) == strip(x) catches a transformer that mangled a string, and deco(x) != strip(x) catches a decorator that annotated nothing and would make half B vacuous.
selfcheck_fail=0
for name in $names; do
  awk -v MODE=strip -f "$XFORM" "$WORK/deco/examples/$name.jyt" > "$WORK/logs/$name.decostrip"
  if ! cmp -s "$WORK/logs/$name.decostrip" "$WORK/strip/examples/$name.jyt"; then
    echo "TRANSFORMER-BUG $name: strip(deco(x)) != strip(x)"
    diff "$WORK/strip/examples/$name.jyt" "$WORK/logs/$name.decostrip" | head -6
    selfcheck_fail=1
  fi
  if cmp -s "$WORK/deco/examples/$name.jyt" "$WORK/strip/examples/$name.jyt"; then
    echo "TRANSFORMER-BUG $name: decorator annotated nothing (half B would be vacuous)"
    selfcheck_fail=1
  fi
  rm -f "$WORK/logs/$name.decostrip"
  cmp -s "$WORK/orig/examples/$name.jyt" "$WORK/strip/examples/$name.jyt" && trivial_strip=$((trivial_strip + 1))
  cmp -s "$WORK/orig/examples/$name.jyt" "$WORK/deco/examples/$name.jyt"  && trivial_deco=$((trivial_deco + 1))
done
if [ "$selfcheck_fail" -ne 0 ]; then
  echo "metamorphic-comments: FAILED (transformer self-check) -- no compiler verdict was taken"
  exit 1
fi
echo "transformer self-check ok: corpus=$ncorpus strip_is_noop=$trivial_strip deco_is_noop=$trivial_deco"
if [ "$trivial_deco" -ne 0 ]; then
  echo "metamorphic-comments: FAILED (deco is a no-op on $trivial_deco file(s))"
  exit 1
fi

# Warm the shipping pipeline ONCE before the fan-out: the first `bin/jayotee build` in a fresh tree compiles the self-hosted LLVM sidecar, and a racing pool repeats that per worker.
./bin/jayotee build "$WORK/orig/examples/hello.jyt" -o "$WORK/logs/_warm" > "$WORK/logs/_warm.log" 2>&1
warm_rc=$?
if [ "$warm_rc" -ne 0 ]; then
  echo "metamorphic-comments: FAILED (cannot build examples/hello.jyt at all; see $WORK/logs/_warm.log)"
  tail -20 "$WORK/logs/_warm.log"
  exit 1
fi

# One example end-to-end per process, so the three variants of the SAME program never run concurrently over a shared file or port.
cat > "$WORK/worker.sh" <<'METAMORPHIC_WORKER'
#!/bin/sh
set -u
name=$1
cd "$MM_ROOT" || exit 1
W="$MM_WORK"
verdict="$W/verdicts/$name"

# rc is captured DIRECTLY, never through a pipe (a gate transcript whose rc
# passed through a pipe is not a receipt).
run_bounded() { # $1=seconds $2=stdout-file $3=stderr-file; rest = argv
  _s=$1; _o=$2; _e=$3; shift 3
  "$@" >"$_o" 2>"$_e" </dev/null &
  _p=$!
  _i=0
  while kill -0 "$_p" 2>/dev/null; do
    _i=$((_i + 1))
    if [ "$_i" -gt $((_s * 5)) ]; then
      kill -9 "$_p" 2>/dev/null   # only ever a PID this shell spawned
      wait "$_p" 2>/dev/null
      return 124
    fi
    sleep 0.2
  done
  wait "$_p"
}

# stdout and stderr are captured to SEPARATE files and concatenated with a
# marker. Merging them into one stream made examples/io_statements report a
# false divergence: `warn` and `print` interleave differently under different
# buffering, which is a property of the pipe, not of the compiler.
capture() { # $1=variant $2=tag -> normalized output+status at $W/logs/$name.$2.out
  _v=$1; _t=$2
  run_bounded "$MM_DEADLINE" "$W/logs/$name.$_t.raw" "$W/logs/$name.$_t.err" "$W/$_v/app_$name"
  _rc=$?
  { echo "--- stdout ---"
    sed -e "s|$W/orig|<V>|g" -e "s|$W/strip|<V>|g" -e "s|$W/deco|<V>|g" \
        -e "s|$MM_ROOT/||g" "$W/logs/$name.$_t.raw"
    echo "--- stderr ---"
    sed -e "s|$W/orig|<V>|g" -e "s|$W/strip|<V>|g" -e "s|$W/deco|<V>|g" \
        -e "s|$MM_ROOT/||g" "$W/logs/$name.$_t.err"
    echo "__exit__=$_rc"
  } > "$W/logs/$name.$_t.out"
  return $_rc
}

build() { # $1=variant
  ./bin/jayotee build "$W/$1/examples/$name.jyt" -o "$W/$1/app_$name" \
    > "$W/logs/$name.$1.build" 2>&1
}

build orig || { echo "SKIP $name build-refused-original :: $(tail -1 "$W/logs/$name.orig.build" | tr -d '\n')" > "$verdict"; exit 0; }

capture orig a
if [ $? -eq 124 ]; then
  echo "SKIP $name long-running :: unmodified binary exceeded ${MM_DEADLINE}s" > "$verdict"; exit 0
fi
capture orig b
if [ $? -eq 124 ]; then
  echo "SKIP $name long-running :: unmodified binary exceeded ${MM_DEADLINE}s on the second run" > "$verdict"; exit 0
fi
if ! cmp -s "$W/logs/$name.a.out" "$W/logs/$name.b.out"; then
  echo "SKIP $name nondeterministic :: two runs of the UNMODIFIED binary already disagree" > "$verdict"; exit 0
fi

for v in strip deco; do
  if cmp -s "$W/orig/examples/$name.jyt" "$W/$v/examples/$name.jyt"; then
    echo "TRIVIAL $name $v" >> "$W/logs/$name.notes"
    continue
  fi
  if ! build "$v"; then
    echo "RED $name build-failure/$v :: $(tail -1 "$W/logs/$name.$v.build" | tr -d '\n' | cut -c1-160)" > "$verdict"; exit 0
  fi
  capture "$v" "$v"
  if [ $? -eq 124 ]; then
    echo "RED $name hang/$v :: variant exceeded ${MM_DEADLINE}s where the original did not" > "$verdict"; exit 0
  fi
  if ! cmp -s "$W/logs/$name.a.out" "$W/logs/$name.$v.out"; then
    echo "RED $name output-divergence/$v :: $(diff "$W/logs/$name.a.out" "$W/logs/$name.$v.out" | head -4 | tr '\n' ' ' | cut -c1-200)" > "$verdict"; exit 0
  fi
done

echo "PASS $name" > "$verdict"
METAMORPHIC_WORKER
chmod +x "$WORK/worker.sh"

MM_ROOT="$ROOT"; MM_WORK="$WORK"; MM_DEADLINE="$DEADLINE"
export MM_ROOT MM_WORK MM_DEADLINE
started=$(date +%s)
printf '%s\n' $names | xargs -n 1 -P "$JOBS" "$WORK/worker.sh"
elapsed=$(( $(date +%s) - started ))

# Known-red registry, `example|signature-substring|defect`, EMPTY today: a row suppresses a failure only on a matching verdict line, and a row whose example has started PASSING is itself a failure.
KNOWN_REDS='
'

known_red_defect() { # $1=example $2=verdict-line -> echoes defect if matched
  printf '%s\n' "$KNOWN_REDS" | while IFS='|' read -r _n _sig _cls; do
    [ -z "$_n" ] && continue
    [ "$_n" = "$1" ] || continue
    case "$2" in *"$_sig"*) printf '%s' "$_cls"; return 0 ;; esac
  done
  return 0
}
known_red_listed() { # $1=example
  printf '%s\n' "$KNOWN_REDS" | grep -q "^$1|"
}

pass=0; skip=0; red=0; xred=0; reds=""; skips=""; xreds=""; stale=""
for name in $names; do
  v="$WORK/verdicts/$name"
  if [ ! -f "$v" ]; then
    red=$((red + 1)); reds="$reds\n  RED $name worker-produced-no-verdict"; continue
  fi
  line=$(cat "$v")
  case "$line" in
    PASS*)
      pass=$((pass + 1))
      if known_red_listed "$name"; then
        stale="$stale\n  STALE-ENTRY $name: listed as a known red but it now PASSES. Delete its KNOWN_REDS row and cite the landing."
      fi
      ;;
    SKIP*) skip=$((skip + 1)); skips="$skips\n  $line" ;;
    *)
      _d=$(known_red_defect "$name" "$line")
      if [ -n "$_d" ]; then
        xred=$((xred + 1)); xreds="$xreds\n  EXPECTED-RED $name :: $_d"
      else
        red=$((red + 1)); reds="$reds\n  $line"
      fi
      ;;
  esac
done

echo "--------------------------------------------------------------"
echo "corpus relation: corpus=$ncorpus pass=$pass expected_red=$xred skip=$skip red=$red  (${elapsed}s, jobs=$JOBS)"
[ "$skip" -gt 0 ]  && { echo "SKIPPED, with receipts:"; printf "$skips\n"; }
[ "$xred" -gt 0 ]  && { echo "EXPECTED RED (registered defects, still reproducing):"; printf "$xreds\n"; }
[ -n "$stale" ]    && { echo "REGISTRY IS STALE:"; printf "$stale\n"; }
if [ "$red" -gt 0 ]; then
  echo "RED -- a comment changed the program, and it is NOT a registered defect:"
  printf "$reds\n"
  echo "logs: $WORK/logs"
fi
echo "--------------------------------------------------------------"
if [ "$red" -ne 0 ] || [ "$probe_fail" -ne 0 ] || [ -n "$stale" ]; then
  echo "metamorphic-comments: FAILED (probe_red=$probe_fail corpus_red=$red)"
  exit 1
fi
echo "metamorphic-comments: PASS -- $probe_pass invariance rows pinned; original/stripped/decorated agree on all $pass compared examples ($xred registered defects still red)"
exit 0
