#!/usr/bin/env sh
# REPL cells, eval and `hey -e` reach the compiler as the user's own parsed source: imports keep their full form,
# declarations keep their structure, eval capabilities follow resolved bindings and diagnostics name the user's
# own line and column. Every case drives a public command (`hey -i`, `hey -e`) and reads only what a user sees.
set -u
for v in $(env | sed -n 's/^\(HEY_[A-Z0-9_]*\)=.*/\1/p'); do unset "$v"; done
ROOT="$(CDPATH= cd -- "$(dirname -- "$0")/.." && pwd)"
WORK="$(mktemp -d "${TMPDIR:-/tmp}/hey-repl-eval-structured.XXXXXX")"
trap 'rm -rf "$WORK"' EXIT
failures=0
pass() { echo "ok   $1"; }
fail() { echo "FAIL $1: $2"; failures=$((failures + 1)); }

# repl_case NAME INPUT: one interactive hey session over INPUT; stdout+stderr land in $WORK/NAME.out.
hirb_case() {
  ( cd "$WORK" && printf '%s' "$2" | "$ROOT/bin/jayotee" -i --quiet --session-dir "$WORK/$1.session" ) > "$WORK/$1.out" 2>&1
}
has() { grep -F -- "$2" "$WORK/$1.out" >/dev/null; }
show() { tr '\n' '|' < "$WORK/$1.out" | cut -c1-400; }

# 1. Repeated cells: a later definition replaces an earlier one, and prompt variables carry over.
hirb_case repeated 'fn greet(n)
  return "hi " + n
end
greet("Ada")
let count = 1
count = count + 1
fn greet(n)
  return "yo " + n
end
greet("Ada")
count
quit
'
if has repeated 'hi Ada' && has repeated 'yo Ada' && grep -x '2' "$WORK/repeated.out" >/dev/null; then pass 'repeated cells'; else fail 'repeated cells' "$(show repeated)"; fi

# 2. Aliased imports of one unit: each alias is its own binding, in the cell that adds the second and afterwards.
printf '%s\n' "import 'stdlib:Json' as Two" 'says One.encode([1])' 'says Two.encode([2])' > "$WORK/alias_cell.jyt"
hirb_case alias "import 'stdlib:Json' as One
:load alias_cell.jyt
says One.encode([3]) + Two.encode([4])
quit
"
if has alias '[1]' && has alias '[2]' && has alias '[3][4]' && ! has alias 'error'; then pass 'aliased imports'; else fail 'aliased imports' "$(show alias)"; fi

# 3. Selective imports of one unit: each exposing clause adopts its own names.
printf '%s\n' "import 'stdlib:Text' exposing: [lower]" 'says upper("a") + lower("B")' > "$WORK/selective_cell.jyt"
hirb_case selective "import 'stdlib:Text' exposing: [upper]
:load selective_cell.jyt
says lower(upper(\"c\"))
quit
"
if has selective 'Ab' && grep -x 'c' "$WORK/selective.out" >/dev/null && ! has selective 'error'; then pass 'selective imports'; else fail 'selective imports' "$(show selective)"; fi

# 4. A private declaration is private by its structure, however it is spaced; later cells still call it.
hirb_case private "private	fn secret()
  return 7
end
secret() + 1
quit
"
if grep -x '8' "$WORK/private.out" >/dev/null && ! has private 'error'; then pass 'private declaration (tab)'; else fail 'private declaration (tab)' "$(show private)"; fi

# 5. Binding shadows: names an eval source binds itself are ordinary values, whatever they are called.
hirb_case shadow "import 'std:Eval'
let files = {count: 3}
files.count
let total = eval(\"fn total(files)\\n  return files.count\\nend\")
total({count: 4})
let named = eval(\"fn named(Files)\\n  return Files.count\\nend\")
named({count: 5})
quit
"
if grep -x '3' "$WORK/shadow.out" >/dev/null && grep -x '4' "$WORK/shadow.out" >/dev/null && grep -x '5' "$WORK/shadow.out" >/dev/null && ! has shadow 'denied'; then pass 'binding shadows in eval'; else fail 'binding shadows in eval' "$(show shadow)"; fi

# 6. Capability errors: a reference that resolves to a capability is refused at its own line and column.
hirb_case capability "import 'std:Eval'
import 'stdlib:Files' exposing: [write_text]
let dangerous = eval(\"fn dangerous(path)\\n  return Files.read_text(path)\\nend\")
says dangerous(\"README.md\")
let shell = Eval.expression(\"Process.shell('true').ok\")
let piped = Eval.expression(\"pipe('true')\")
let sel = eval(\"fn grab()\\n  let f = write_text\\n  return f\\nend\")
let imp = eval(\"import 'stdlib:Files'\\nfn g()\\n  return 1\\nend\")
quit
"
if has capability ':2:10: error: eval capability denied: Files.read_text' && has capability ':1:1: error: eval capability denied: Process.shell' && has capability ':1:1: error: eval capability denied: pipe' && has capability ':2:11: error: eval capability denied: Files.write_text' && has capability ':1:1: error: eval source cannot import' && ! has capability '# Hey'; then pass 'eval capability errors'; else fail 'eval capability errors' "$(show capability)"; fi

# 7. Eval diagnostics carry the eval source's own span.
hirb_case evaldiag "import 'std:Eval'
let broken = eval(\"fn broken(x)\n  return nope(x)\nend\")
Eval.expression(\"20 + 22\")
quit
"
if has evaldiag ':2:10: error: unknown function' && grep -x '42' "$WORK/evaldiag.out" >/dev/null; then pass 'eval diagnostics with spans'; else fail 'eval diagnostics with spans' "$(show evaldiag)"; fi

# 8. Eval.into_session declarations join the session for later cells.
hirb_case into "import 'std:Eval'
Eval.into_session(\"fn tripled(x)\\n  return x * 3\\nend\")
tripled(2)
quit
"
if grep -x '6' "$WORK/into.out" >/dev/null && ! has into 'error'; then pass 'eval into_session'; else fail 'eval into_session' "$(show into)"; fi

# 9. Committed module, function, worker, and actor declarations stay visible across cells.
hirb_case defs "module M
  fn two()
    return 2
  end
end
fn three()
  return 3
end
worker W(x)
  return x + 10
end
actor Ping
  receive msg
  exit
end
says M.two() + three()
let p = spawn Ping()
says type(p)
quit
"
if grep -x '5' "$WORK/defs.out" >/dev/null && grep -x 'actor' "$WORK/defs.out" >/dev/null && ! has defs 'error'; then pass 'committed module/fn/worker/actor'; else fail 'committed module/fn/worker/actor' "$(show defs)"; fi

# hey -e: the fragments are one program; declarations and statements keep their order and spans.
mkdir -p "$WORK/cwd"
printf '%s\n' 'fn helper()' '  return "from lib"' 'end' > "$WORK/cwd/lib.jyt"
( cd "$WORK/cwd" && "$ROOT/bin/jayotee" -e "import './lib.jyt'" -e 'says helper()' ) > "$WORK/e_import.out" 2>&1
if has e_import 'from lib'; then pass 'hey -e relative import'; else fail 'hey -e relative import' "$(show e_import)"; fi

"$ROOT/bin/jayotee" -e 'says twice(2)' -e 'fn twice(x)' -e '  return x * 2' -e 'end' > "$WORK/e_decl.out" 2>&1
if grep -x '4' "$WORK/e_decl.out" >/dev/null; then pass 'hey -e declaration after statement'; else fail 'hey -e declaration after statement' "$(show e_decl)"; fi


"$ROOT/bin/jayotee" -e "says 'a#b'" -e "says \"x\" + 'y'" > "$WORK/e_text.out" 2>&1
if grep -x 'a#b' "$WORK/e_text.out" >/dev/null && grep -x 'xy' "$WORK/e_text.out" >/dev/null; then pass 'hey -e source text kept'; else fail 'hey -e source text kept' "$(show e_text)"; fi

"$ROOT/bin/jayotee" --eval "import 'stdlib:Cli'" --eval=says\ to_json\(Cli.args\(\)\) -- alpha -e > "$WORK/e_flags.out" 2>&1
if grep -x '\["alpha","-e"\]' "$WORK/e_flags.out" >/dev/null; then pass 'hey --eval/--eval= and args'; else fail 'hey --eval/--eval= and args' "$(show e_flags)"; fi

mkdir -p "$WORK/a\\b"
printf '%s\n' 'fn helper()' '  return "ok"' 'end' > "$WORK/a\\b/lib.jyt"
( cd "$WORK/a\\b" && "$ROOT/bin/jayotee" -e "import './lib.jyt'" -e 'let s = """head
program
fn fake()
end"""' -e 'fn wrap(x)' -e '  return helper() + ":" + x' -e 'end' -e 'says wrap(s)' ) > "$WORK/e_multiline.out" 2>&1
if has e_multiline 'ok:head' && has e_multiline 'fn fake()' && ! has e_multiline 'error'; then pass 'hey -e multiline keywords and raw cwd import'; else fail 'hey -e multiline keywords and raw cwd import' "$(show e_multiline)"; fi

( cd "$WORK/cwd" && "$ROOT/bin/jayotee" -e "import './lib.jyt'" -e 'says missing_fn()' -e 'fn after()' -e '  return 1' -e 'end' ) > "$WORK/e_span.out" 2>&1
if has e_span ":2:6: error: unknown function 'missing_fn'"; then pass 'hey -e diagnostic span preserved'; else fail 'hey -e diagnostic span preserved' "$(show e_span)"; fi

JYT_CACHE_HOME="$WORK/prof_cache" JYT_PHASE_PROFILE="$WORK/e_prof.log" "$ROOT/bin/jayotee" -e 'says 40 + 2' > "$WORK/e_once.out" 2>&1
e_lex_eval="$(awk '/hey_phase=resolver_unit_lex / && /event=done / && /unit=.*\/eval\// { c += 1 } END { print c + 0 }' "$WORK/e_prof.log" 2>/dev/null)"
e_parse_eval="$(awk '/hey_phase=resolver_unit_parse / && /event=done / && /unit=.*\/eval\// { c += 1 } END { print c + 0 }' "$WORK/e_prof.log" 2>/dev/null)"
e_dup_units="$(awk '($1 == "hey_phase=resolver_unit_lex" || $1 == "hey_phase=resolver_unit_parse") && $2 == "event=done" { seen[$1 " " $6] += 1 } END { d = 0; for (k in seen) if (seen[k] > 1) d += 1; print d }' "$WORK/e_prof.log" 2>/dev/null)"
if grep -x '42' "$WORK/e_once.out" >/dev/null && [ "$e_lex_eval" = "1" ] && [ "$e_parse_eval" = "1" ] && [ "$e_dup_units" = "0" ]; then
  pass 'hey -e single admission lex/parse'
else
  fail 'hey -e single admission lex/parse' "out=$(show e_once) lex_eval=$e_lex_eval parse_eval=$e_parse_eval dup_units=$e_dup_units"
fi

if [ "$failures" -ne 0 ]; then
  echo "gate_repl_eval_structured_inputs: FAIL ($failures)"
  exit 1
fi
echo 'gate_repl_eval_structured_inputs: PASS'
