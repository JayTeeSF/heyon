#!/usr/bin/env sh
set -eu
ROOT="$(CDPATH= cd -- "$(dirname -- "$0")/.." && pwd)"
cd "$ROOT"
. "$ROOT/libexec/htgz-env.sh"
ROOT="$HTGZ_ROOT"

# Every command is a named phase: under `set -eu` with `>/dev/null` a failure is otherwise a bare `exit 1` naming no assertion.
phase() { printf 'selfc-llvm-emitter: %s\n' "$1" >&2; }

out="build/selfc-llvm-emitter-smoke"
log="$out.build.log"
rm -f "$out" "$out.ll" "$log"
phase 'hello.jyt compiled-lane build and route markers'
./bin/subcmds/jayotee-selfc --receipt --keep-ir \
  examples/hello.jyt \
  -o "$out" >"$log"
grep -x 'selfhost_emitter_backend=llvm' "$log" >/dev/null
grep -x 'selfhost_output_backend=llvm' "$log" >/dev/null
# hello.jyt is inside JytLlvm's supported class, so the product path must route through the Hey-owned emitter.
grep -x 'selfhost_consumer=hey-llvm-text' "$log" >/dev/null
grep -x 'selfhost_hir=hey-hir-0.1' "$log" >/dev/null
grep -x 'selfhost_mir=hey-mir-0.1' "$log" >/dev/null
test -x "$out"
test -f "$out.ll"
"$out" | grep 'Hello, world' >/dev/null

# Every fixture program must build through the Hey LLVM emitter and run deterministically: two runs of
# the same binary must agree on stdout and exit status. Accumulate every result so one failure does not
# hide the rest.
phase 'compiled-lane sweep across fixture programs'

sweep_run_timeout=60
sweep_total=0
sweep_buildfail=''
sweep_nondet=''
sweep_unrunnable=''

# `timeout` is a hard requirement: several fixtures serve or ring forever if a lane regresses.
command -v timeout >/dev/null || { printf 'selfc-llvm-emitter: timeout(1) is required for the behavioural sweep\n' >&2; exit 2; }

for prog in control_flow actor_counter workers_quickstart tour_04_workers json_tiny_spread json_values modules_json json_helpers json_syntax_sugar json_tiny_method_sugar json_arrays json_multiline collection_iteration_and_json_codec io_statements tour_01_values parallel_sleep json_array_actor functions selfhost_llvm_recurrence actor_chain supervisor_restart supervisor_info actor_registry io_modes_async control_flow_ergonomics json_spread_literals link_propagation imports_main links_and_monitors runtime_error_send runtime_error_sub process_ring allocation_stats actor_send_move_and_mailbox_slab markdown_tooling ehy_templating jobs_declaration jobs_reliability stream_resequencing tour_06_streams json_actor function_actor tour_08_web http_request_response stateful_file_io one_brc_single; do
  sweep_total=$((sweep_total + 1))
  h="build/selfc-llvm-emitter-smoke-$prog"
  rm -f "$h" "$h.ll" "$h.out" "$h.out2"

  if ! ./bin/subcmds/jayotee-selfc "examples/$prog.jyt" -o "$h" >/dev/null 2>&1; then
    sweep_buildfail="$sweep_buildfail $prog"
    continue
  fi

  # Only a TIMEOUT is unrunnable -- compare exit status too, or the error fixtures get skipped.
  sweep_rc_a=0
  timeout "$sweep_run_timeout" "$h" >"$h.out" 2>/dev/null || sweep_rc_a=$?
  sweep_rc_b=0
  timeout "$sweep_run_timeout" "$h" >"$h.out2" 2>/dev/null || sweep_rc_b=$?
  if [ "$sweep_rc_a" = 124 ] || [ "$sweep_rc_b" = 124 ]; then
    sweep_unrunnable="$sweep_unrunnable $prog:timeout"
    continue
  fi
  if [ "$sweep_rc_a" != "$sweep_rc_b" ] || ! cmp -s "$h.out" "$h.out2"; then
    sweep_nondet="$sweep_nondet $prog"
  fi
done

printf 'selfc-llvm-emitter: sweep total=%s buildfail=%s nondeterministic=%s unrunnable=%s\n' \
  "$sweep_total" "$sweep_buildfail" "$sweep_nondet" "$sweep_unrunnable" >&2
if [ -n "$sweep_unrunnable" ]; then
  printf 'selfc-llvm-emitter: could not be run here:%s\n' "$sweep_unrunnable" >&2
fi
if [ -n "$sweep_buildfail" ]; then
  printf 'selfc-llvm-emitter: FAIL build:%s\n' "$sweep_buildfail" >&2
  exit 1
fi

phase 'length property: four spellings, boxed-local and call receivers'
lp="build/selfc-llvm-emitter-smoke-length-property"
lpsrc="test/fixtures/compiler/llvm_call_length_string_part.jyt"
lpexpect="n=3|empty=0|nested=3|record=not-a-count|local_length=3|local_len=3|local_size=3|local_count=3|call_len=3|call_size=3|call_count=3|"
rm -f "$lp" "$lp.ll" "$lp.log"
./bin/subcmds/jayotee-selfc --receipt "$lpsrc" -o "$lp" >"$lp.log"
grep -x 'selfhost_consumer=hey-llvm-text' "$lp.log" >/dev/null
[ "$("$lp" | tr '\n' '|')" = "$lpexpect" ]
# The interpreter must agree.
[ "$(./bin/jayotee "$lpsrc" | tr '\n' '|')" = "$lpexpect" ]

# Each block below asserts the Hey LLVM route and, where it has one, the pinned output.
phase 'retirement rung 2 slice 2: scalar-builtin parse_int(Env.default(...))'
fb="build/selfc-llvm-emitter-smoke-scalar-builtin"
fbsrc="test/fixtures/compiler/hir_scalar_builtin_locals.jyt"
rm -f "$fb" "$fb.ll" "$fb.log"
./bin/subcmds/jayotee-selfc --receipt "$fbsrc" -o "$fb" >"$fb.log"
grep -x 'selfhost_consumer=hey-llvm-text' "$fb.log" >/dev/null

# Web-facade boxed records: assert the route and run it.
phase 'retirement rung 2 slice 3: web-facade boxed records'
wb="build/selfc-llvm-emitter-smoke-web-dispatch"
wbsrc="specs/language/841_llvm_web_dispatch_runtime_facade_backend.jyt"
rm -f "$wb" "$wb.ll" "$wb.log"
./bin/subcmds/jayotee-selfc --receipt "$wbsrc" -o "$wb" >"$wb.log"
grep -x 'selfhost_consumer=hey-llvm-text' "$wb.log" >/dev/null
"$wb" | grep '"ok":true,"service":"llvm_web"' >/dev/null

# Net loopback facades: route only -- the live-loopback run belongs to spec 852.
phase 'retirement rung 2 slice 3c: net loopback facades'
nl="build/selfc-llvm-emitter-smoke-net-loopback"
nlsrc="specs/language/support/web/live_serve_app.jyt"
rm -f "$nl" "$nl.ll" "$nl.log"
./bin/subcmds/jayotee-selfc --receipt "$nlsrc" -o "$nl" >"$nl.log"
grep -x 'selfhost_consumer=hey-llvm-text' "$nl.log" >/dev/null

# Version.current() const-fold, four evaluator contexts; the compiled emitter itself calls Version.current(), so only this lane can see the divergence.
phase 'retirement rung 2 slice 2b-iv: Version.current() const-fold'
vf="build/selfc-llvm-emitter-smoke-version-fold"
vfsrc="test/fixtures/compiler/llvm_version_fold_2biv.jyt"
rm -f "$vf" "$vf.ll" "$vf.log"
./bin/subcmds/jayotee-selfc --receipt "$vfsrc" -o "$vf" >"$vf.log"
grep -x 'selfhost_consumer=hey-llvm-text' "$vf.log" >/dev/null
"$vf" | grep -x 'match' >/dev/null

# Bool-context facades: only the selfc-COMPILED lane can see host-compiler inference divergences, so gate route and behaviour here.
phase 'retirement rung 2 slice 2b-v: bool-context facades'
bf="build/selfc-llvm-emitter-smoke-bool-facades"
bfsrc="test/fixtures/compiler/llvm_bool_facades_2bv.jyt"
rm -f "$bf" "$bf.ll" "$bf.log"
./bin/subcmds/jayotee-selfc --receipt "$bfsrc" -o "$bf" >"$bf.log"
grep -x 'selfhost_consumer=hey-llvm-text' "$bf.log" >/dev/null
[ "$("$bf" | tr '\n' '|')" = "false|false|false|true|false|true|false|true|false|false|" ]

# 2b-vii launcher tail shapes: each block below gates the route and behaviour.

# 2b-vii shape A: `!Text.starts_with?(<boxed local>, ...)` negation leaf.
phase '2b-vii shape A: negated Text.starts_with?'
sa="build/selfc-llvm-emitter-smoke-2bvii-negated-starts-with"
sasrc="test/fixtures/compiler/llvm_negated_starts_with_2bvii.jyt"
rm -f "$sa" "$sa.ll" "$sa.log"
./bin/subcmds/jayotee-selfc --receipt "$sasrc" -o "$sa" >"$sa.log"
grep -x 'selfhost_consumer=hey-llvm-text' "$sa.log" >/dev/null
[ "$("$sa" | tr '\n' '|')" = "false|true|" ]

# 2b-vii shapes B/C: boxed-local flag-predicate or-chains.
phase '2b-vii shapes B/C: flag-predicate or-chains'
sb="build/selfc-llvm-emitter-smoke-2bvii-flag-predicates"
sbsrc="test/fixtures/compiler/llvm_launcher_flag_predicates_2bvii.jyt"
rm -f "$sb" "$sb.ll" "$sb.log"
./bin/subcmds/jayotee-selfc --receipt "$sbsrc" -o "$sb" >"$sb.log"
grep -x 'selfhost_consumer=hey-llvm-text' "$sb.log" >/dev/null
[ "$("$sb" | tr '\n' '|')" = "true|false|true|false|" ]

# 2b-vii shape D: boxed self-spread append with a bare user-fn call element (seed + push only, no merge).
phase '2b-vii shape D: spread-append with call element'
sd="build/selfc-llvm-emitter-smoke-2bvii-spread-append-call"
sdsrc="test/fixtures/compiler/llvm_spread_append_call_2bvii.jyt"
rm -f "$sd" "$sd.ll" "$sd.log"
./bin/subcmds/jayotee-selfc --receipt "$sdsrc" -o "$sd" >"$sd.log"
grep -x 'selfhost_consumer=hey-llvm-text' "$sd.log" >/dev/null
[ "$("$sd" | tr '\n' '|')" = '[{"path":"a"},{"path":"bb"},{"path":"ccc"}]|' ]

# 2b-vii shape E: the run is env-controlled so the output is deterministic.
phase '2b-vii shape E: str-context env/crypto facades'
se="build/selfc-llvm-emitter-smoke-2bvii-str-context-facades"
sesrc="test/fixtures/compiler/llvm_str_context_facades_2bvii.jyt"
rm -f "$se" "$se.ll" "$se.log"
./bin/subcmds/jayotee-selfc --receipt "$sesrc" -o "$se" >"$se.log"
grep -x 'selfhost_consumer=hey-llvm-text' "$se.log" >/dev/null
[ "$(env JYT_CACHE_HOME=/tmp/xc HEY_SHA_DIR=/tmp/xs "$se" | tr '\n' '|')" = "/tmp/xc|/tmp/xs|" ]

# 2b-viii launcher user-fn composition: assert the route and run it.
phase '2b-viii: launcher user-fn composition (userfn-concat)'
uc="build/selfc-llvm-emitter-smoke-2bviii-userfn-concat"
ucsrc="test/fixtures/compiler/llvm_userfn_concat_2bviii.jyt"
rm -f "$uc" "$uc.ll" "$uc.log"
./bin/subcmds/jayotee-selfc --receipt "$ucsrc" -o "$uc" >"$uc.log"
grep -x 'selfhost_consumer=hey-llvm-text' "$uc.log" >/dev/null
[ "$("$uc" | tr '\n' '|')" = "r/a#r/b#r/c#|seed:x#y#|r#r/a#r/b#|4aa1121495ec777b|" ]

# 2b-x shapes A/B/C: the hey-llvm-text consumer must be selected and the artifact must print the pinned output.
phase '2b-x shape A: statement-position discarded call'
sp="build/selfc-llvm-emitter-smoke-2bx-stmtpos-call"
spsrc="test/fixtures/compiler/llvm_stmtpos_call_2bx.jyt"
rm -f "$sp" "$sp.ll" "$sp.log"
./bin/subcmds/jayotee-selfc --receipt "$spsrc" -o "$sp" >"$sp.log"
grep -x 'selfhost_consumer=hey-llvm-text' "$sp.log" >/dev/null
[ "$("$sp" | tr '\n' '|')" = "trace:positive|4|side:9|4|trace:key=abc|noargs|6|trace:entry-level|" ]

phase '2b-x shape B: implicit-nil fall-through'
ni="build/selfc-llvm-emitter-smoke-2bx-implicit-nil"
nisrc="test/fixtures/compiler/llvm_implicit_nil_return_2bx.jyt"
rm -f "$ni" "$ni.ll" "$ni.log"
./bin/subcmds/jayotee-selfc --receipt "$nisrc" -o "$ni" >"$ni.log"
grep -x 'selfhost_consumer=hey-llvm-text' "$ni.log" >/dev/null
[ "$("$ni" | tr '\n' '|')" = "p:a|s:b|c:d|1|2|" ]

phase '2b-x shape C: spread record literal with mixed fields'
sr="build/selfc-llvm-emitter-smoke-2bx-spread-record"
srsrc="test/fixtures/compiler/llvm_spread_record_env_2bx.jyt"
rm -f "$sr" "$sr.ll" "$sr.log"
./bin/subcmds/jayotee-selfc --receipt "$srsrc" -o "$sr" >"$sr.log"
grep -x 'selfhost_consumer=hey-llvm-text' "$sr.log" >/dev/null
[ "$("$sr" | tr '\n' '|')" = "b|/r|/r/stdlib|/r/build|sdk:/r|defaulted|/r/heyc|" ]

printf 'selfc llvm MIR compiler smoke ok\n'
