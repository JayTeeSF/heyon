# The structured compiler route for a gate that builds a fixture and for its source-withdrawal controls.
#
# emit-hir resolves the program and writes <hir>.resolution beside the HIR; lower-mir writes ordered
# typed MIR, annotate-mir the physical MIR with its selected links, emit-llvm the module, and
# `hey link-ll` (the native toolchain owner, build/jyt-toolchain) links it against build/jyt_runtime.o and build/hey_compiler_nodes.o. Every phase runs
# the pipeline INTERPRETED out of <root>/stdlib, so a withdrawal lab (a copy of stdlib/ or compiler/
# beside symlinks to the rest of the checkout) is measured without a compiler rebuild. PIPELINE, when
# set, is a compiled pipeline used for the checkout itself; a lab always runs interpreted.
#
# The caller sets ROOT (the checkout) and OUT (fresh evidence directory) before sourcing this file.

sr_env() { # sr_env <root> <command...>: run with only the selected root's HEY_* selectors
  sr_root="$1"; shift
  env -u HTGZ_ROOT $(env | sed -n 's/^\(HEY_[A-Z0-9_]*\)=.*/-u \1/p') \
    JYT_ROOT="$sr_root" JYT_STDLIB_PATH="$sr_root/stdlib" \
    JYT_COMPILER_BUILD_DIR="$ROOT/build" HEY_SELFC_SEED_COMPILER="$ROOT/build/jyt-toolchain" \
    JYT_CACHE_HOME="$OUT/cache/$(printf %s "$sr_root" | cksum | cut -d' ' -f1)" "$@"
}

sr_pipe() { # sr_pipe <root> <pipeline arguments...>
  sp_root="$1"; shift
  if [ -n "${PIPELINE:-}" ] && [ "$sp_root" = "$ROOT" ]; then
    sr_env "$sp_root" "$PIPELINE" "$@"
  else
    sr_env "$sp_root" "$ROOT/build/jayotee" "$sp_root/tools/jyt_selfc_pipeline.jyt" "$@"
  fi
}

sr_profile() { # writes $OUT/profile.json once
  [ -f "$OUT/profile.json" ] || sr_env "$ROOT" "$ROOT/bin/jayotee" toolchain --target-profile --compiler "${JYT_LLVM_CC:-clang}" > "$OUT/profile.json"
}

# sr_phase <root> <phase> <source> <prefix>: one phase; its log is <prefix>.<phase>.log
sr_phase() {
  ph_root="$1"; ph="$2"; ph_src="$3"; ph_p="$4"
  sr_profile
  case "$ph" in
    admit) sr_pipe "$ph_root" resolve-source "$ph_src" "$ph_p.admitted.json" ;;
    hir)
      [ -f "$ph_p.admitted.json" ] || sr_pipe "$ph_root" resolve-source "$ph_src" "$ph_p.admitted.json"
      sr_pipe "$ph_root" emit-hir "$ph_p.admitted.json" "$ph_p.hir" ;;
    mir) sr_pipe "$ph_root" lower-mir "$ph_p.hir" "$ph_p.ordered.json" ;;
    physical)
      sr_pipe "$ph_root" plan-mir "$ph_p.ordered.json" "$ph_p.planned.json" &&
      sr_pipe "$ph_root" own-mir "$ph_p.planned.json" "$ph_p.owned.json" &&
      sr_pipe "$ph_root" verify-mir "$ph_p.owned.json" "$ph_p.physical.json" ;;
    llvm) sr_pipe "$ph_root" emit-llvm "$ph_p.physical.json" "$ph_p.ll" ;;
    link) sr_env "$ROOT" "$ROOT/bin/jayotee" link-ll "$ph_p.ll" -o "$ph_p.native" ;;
  esac > "$ph_p.$ph.log" 2>&1
}

# sr_build <root> <source> <prefix> [first phase]: every phase from [first phase] (default hir) on;
# prints the phase that failed and returns 1, or returns 0 with <prefix>.native built.
sr_build() {
  b_root="$1"; b_src="$2"; b_p="$3"; b_from="${4:-hir}"; b_on=no
  for b_ph in hir mir physical llvm link; do
    [ "$b_ph" = "$b_from" ] && b_on=yes
    [ "$b_on" = yes ] || continue
    sr_phase "$b_root" "$b_ph" "$b_src" "$b_p" || { printf '%s\n' "$b_ph"; return 1; }
  done
}

# sr_reuse <from prefix> <to prefix>: the checkout's own front-end and ordered-MIR artifacts (HIR, its
# resolution, ordered MIR) under a second prefix, so a lab run can start at lower-mir or annotate-mir.
sr_reuse() {
  for r_path in "$1".hir "$1".hir.* "$1".ordered.json*; do
    [ -f "$r_path" ] && cp "$r_path" "$2${r_path#"$1"}"
  done
  return 0
}

# sr_lab <name> <dir...>: $OUT/<name> mirrors the checkout by symlink, with real copies of each <dir>
# (for example stdlib, compiler); prints the lab root. The caller mutates the copies.
sr_lab() {
  l_root="$OUT/$1"; shift
  mkdir -p "$l_root"
  for l_entry in "$ROOT"/*; do
    l_name="$(basename "$l_entry")"
    l_copy=no
    for l_dir in "$@"; do [ "$l_name" = "$l_dir" ] && l_copy=yes; done
    if [ "$l_copy" = yes ]; then cp -R "$l_entry" "$l_root/$l_name"; else ln -s "$l_entry" "$l_root/$l_name"; fi
  done
  printf '%s\n' "$l_root"
}

# sr_mutate <file> <ruby-old> <ruby-new>: replace the exactly-once text <old> with <new> in <file>;
# fails when the anchor is missing, ambiguous, or the file is unchanged.
sr_mutate() {
  ruby -e 'path, old, new = ARGV
    text = File.read(path)
    count = text.scan(old).length
    abort "withdrawal anchor appears #{count} times in #{path}" unless count == 1
    changed = text.sub(old) { new }
    abort "withdrawal changed nothing in #{path}" if changed == text
    File.write(path, changed)' "$@"
}
