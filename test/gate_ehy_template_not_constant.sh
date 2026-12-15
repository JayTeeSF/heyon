#!/bin/sh
# A template the compiler cannot see is refused when the program is BUILT, not when a request arrives: a path computed
# at run time (hey_web examples/app.hey's `root + '/examples/views/index.ehey'`) reaching Ehy, here through a
# wrapper function, fails the build with ehy_template_not_constant at the argument's line and column, and the message
# says how to fix it: a literal, or list the templates with import. The same program with the template listed
# builds and renders (the control: the refusal is the template rule, not some other error). A literal template with an
# unclosed tag is a build error too ("ehy: unclosed tag at byte N", today's text), not a run-time one.
# Every refusal is read from the resolver's diagnostic records (<out>.resolution.errors: code, path, line, column,
# message), never from compiler stderr.
set -eu
ROOT=$(CDPATH= cd -- "$(dirname -- "$0")/.." && pwd)
WORK=$(mktemp -d "${TMPDIR:-/tmp}/gate-ehy-constant.XXXXXX")
trap 'rm -rf "$WORK"' EXIT
. "$ROOT/test/lib_ehy_build_time.sh"
fail() { echo "gate_ehy_template_not_constant: FAIL: $*" >&2; exit 1; }

mkdir -p "$WORK/app/views"
printf '<p><%%= title %%></p>\n' > "$WORK/app/views/index.ehey"
write_program() { # write_program FILE LISTING
  cat > "$1" <<HEY
import 'stdlib:Ehy'
import 'stdlib:Env'
$2
module Pages
  fn show(path, bindings)
    return Ehy.render_file_with(path, bindings)
  end
end

program
  let root = Env.default('APP_ROOT', '.')
  print Pages.show(root + '/views/index.ehey', {title: 'computed'})
end
HEY
}
# refused PATH CODE: the build fails, leaves no binary, and the resolver's diagnostic records hold exactly one CODE
# record; prints it (path, line, column, message). Nothing here reads compiler stderr.
refused() {
  name=$(basename -- "$1" .hey)
  if ehy_build "$1" "$WORK/$name" "$WORK/$name.log"; then fail "$name.hey was compiled"; fi
  [ ! -e "$WORK/$name" ] || fail "the refused build of $name.hey left a binary"
  if ehy_resolve "$1" "$WORK/$name.resolution" "$WORK/$name.resolve.log"; then fail "the resolver admitted $name.hey"; fi
  [ -s "$WORK/$name.resolution.errors" ] || fail "the resolver refused $name.hey without diagnostic records"
  ehy_error_record "$WORK/$name.resolution.errors" "$2" || fail "$name.hey: no single $2 record"
}
field() { printf '%s\n' "$1" | cut -f"$2"; }

write_program "$WORK/app/computed.hey" ''
record=$(refused "$WORK/app/computed.hey" ehy_template_not_constant)
case "$(field "$record" 1)" in *computed.hey) ;; *) fail "the record names $(field "$record" 1), not computed.hey" ;; esac
[ "$(field "$record" 2)" = 12 ] || fail "the record is at line $(field "$record" 2), not the argument's line 12"
case "$(field "$record" 4)" in *literal*"import 'views/index.ehey'"*) ;; *) fail "the record does not name both fixes: $(field "$record" 4)" ;; esac
echo "ok   computed path refused at build time: ehy_template_not_constant at computed.hey:$(field "$record" 2):$(field "$record" 3)"

write_program "$WORK/app/listed.hey" "import 'views/index.ehey'"
ehy_build "$WORK/app/listed.hey" "$WORK/listed" "$WORK/listed.log" || { cat "$WORK/listed.log" >&2; fail 'the listed program did not build'; }
status=$(ehy_run_production "$WORK/listed" "$WORK/listed.out" "$WORK/listed.err")
[ "$status" = 0 ] && [ "$(cat "$WORK/listed.out")" = '<p>computed</p>' ] && [ ! -s "$WORK/listed.err" ] \
  || { cat "$WORK/listed.err" >&2; fail "the listed program printed '$(cat "$WORK/listed.out")' (exit $status)"; }
ehy_no_compiler_ran || fail 'a compiler front ran'
echo "ok   control: the same program with import 'views/index.ehey' builds and renders <p>computed</p>"

printf "import 'stdlib:Ehy'\n\nprogram\n  says Ehy.result('before <%%= name after')\nend\n" > "$WORK/app/unclosed.hey"
record=$(refused "$WORK/app/unclosed.hey" ehy_unclosed_tag)
case "$(field "$record" 4)" in *'ehy: unclosed tag at byte 7') ;; *) fail "the unclosed tag record is: $record" ;; esac
[ "$(field "$record" 2):$(field "$record" 3)" = 1:8 ] || fail "the unclosed tag record is at $(field "$record" 2):$(field "$record" 3), not the tag's 1:8"
echo "ok   unclosed tag refused at build time: ehy_unclosed_tag at the tag (1:8), byte 7"

printf "import 'stdlib:Ehy'\n\nprogram\n  says Ehy.result('a <%%= %%> b')\nend\n" > "$WORK/app/empty.hey"
record=$(refused "$WORK/app/empty.hey" ehy_empty_interpolation)
echo "ok   empty output tag refused at build time: ehy_empty_interpolation at $(field "$record" 2):$(field "$record" 3)"

# A template that uses Ehy would close the import cycle template -> Ehy -> ehy:program -> template: refused at build
# time, naming the template, its line:column and the cycle (Maintainer-approved rule: pass the value in as a local).
printf 'encoding <%%= Ehy.encoding() %%>\n' > "$WORK/app/views/uses_ehy.ehey"
printf "import 'stdlib:Ehy'\n\nprogram\n  print Ehy.render_file_with('views/uses_ehy.ehey', {})\nend\n" > "$WORK/app/cycle.hey"
record=$(refused "$WORK/app/cycle.hey" ehy_template_import_cycle)
case "$(field "$record" 1)" in *views/uses_ehy.ehey) ;; *) fail "the cycle record names $(field "$record" 1), not the template" ;; esac
[ "$(field "$record" 2):$(field "$record" 3)" = 1:14 ] || fail "the cycle record is at $(field "$record" 2):$(field "$record" 3), not Ehy's 1:14"
case "$(field "$record" 4)" in *'views/uses_ehy.ehey -> Ehy -> ehy:program -> views/uses_ehy.ehey'*) ;; *) fail "the cycle record does not name the cycle: $(field "$record" 4)" ;; esac
echo "ok   a template using Ehy refused at build time: ehy_template_import_cycle at views/uses_ehy.ehey:1:14" # NOT-A-CITATION: expected diagnostic text.
echo "gate_ehy_template_not_constant: PASS"
