# The resolved compiler route for gates that read HIR or MIR or emit LLVM from a fixture.
#
# hey-selfc resolves a program once (the ProgramResolution artifact) and HIR, MIR and the
# link plan are keyed by that resolution: every definition carries its target. The bare
# `emit-hir <src> <out>` / `lower-mir` pipeline commands skip resolution, so definitions
# carry no target, and the counted String carrier planner refuses a String binding in a
# definition with no target. A gate that needs MIR therefore takes it from this route.

# resolved_build <source.jyt> <workdir>   (run from the repository root, as every gate does)
# Builds <workdir>/app through hey-selfc, keeping the build receipt in <workdir>/build.log and
# copying the driver's own artifacts to <workdir>/program.hir (resolved HIR),
# <workdir>/program.mir (MIR before linking) and <workdir>/program.extern.mir (the linked MIR
# that `emit-llvm` consumes), plus the ProgramResolution artifact to <workdir>/program.resolution,
# which the interpreted pipeline takes as `emit-hir <src> <out> <resolution>` and
# `annotate-mir <src> <in.mir> <out.mir> <resolution>`. The receipt names the sidecar directory;
# it is never guessed.
resolved_build() {
  _rr_src="$1"; _rr_dir="$2"
  _rr_pipe="${RESOLVED_ROUTE_PIPELINE:-./build/jyt-selfc-pipeline-product}"
  mkdir -p "$_rr_dir"
  ./bin/jayotee build "$_rr_src" -o "$_rr_dir/app" >"$_rr_dir/build.log" 2>&1 || return 1
  "$_rr_pipe" resolve-source "$_rr_src" "$_rr_dir/program.resolution" >>"$_rr_dir/build.log" 2>&1 || return 1
  "$_rr_pipe" emit-hir "$_rr_dir/program.resolution" "$_rr_dir/program.hir" >>"$_rr_dir/build.log" 2>&1 || return 1
  "$_rr_pipe" compile-mir "$_rr_dir/program.hir" "$_rr_dir/program.extern.mir" >>"$_rr_dir/build.log" 2>&1 || return 1
  "$_rr_pipe" emit-llvm "$_rr_dir/program.extern.mir" "$_rr_dir/program.ll" >>"$_rr_dir/build.log" 2>&1 || return 1
  cp "$_rr_dir/program.extern.mir" "$_rr_dir/program.mir"
}

# resolved_ir <source.jyt> <prefix>   (run from the repository root)
# The resolved route's HIR and linked MIR as <prefix>.hir and <prefix>.mir, the shapes a gate
# reads and `emit-llvm` consumes; the whole build stays in <prefix>.resolved/.
resolved_ir() {
  resolved_build "$1" "$2.resolved" || return 1
  cp "$2.resolved/program.hir" "$2.hir"
  cp "$2.resolved/program.extern.mir" "$2.mir"
}

# resolve_only <source.jyt> <out.resolution>   (run from the repository root)
# The ProgramResolution alone, from the resolver the driver runs first. For a gate whose subject is
# a swappable pipeline binary (it runs `<pipeline> emit-hir <src> <out> <resolution>` itself), a
# gate that clocks emit-hir, and a library unit, which hey-selfc does not link.
resolve_only() {
  "${RESOLVED_ROUTE_RESOLVE:-./build/jyt-resolve}" "$1" "$2"
}

# native_as_linked <linked.mir> <native.ll>   (prints the rewritten module)
# The native C MIR consumer (`heyc build-mir` / `heyc llvm-ir-from-mir`) still names an in-unit
# definition `jyt_fn_<mangled spelling>` and does not read the link plan; the Hey emitter defines it at
# the link-plan symbol. A gate comparing the two emitters' BODIES maps the native names through the
# MIR's own definition targets and link rows first, so it compares code, not naming.
native_as_linked() {
  ruby -e '
    mir, ll = ARGV
    links = {}
    File.foreach(mir) { |l| f = l.split; links["#{f[1]}.#{f[2]}"] = f[3] if f[0] == "link" && f.length >= 4 }
    map = {}
    File.foreach(mir) do |l|
      next unless l =~ /\Afn ([^(\s]+)\(.*\s@t(\d+\.\d+)\s*\z/
      sym = links[$2] or next
      mangled = $1.gsub(/[^A-Za-z0-9_]/, "__")
      map["jyt_fn_" + mangled] = sym
    end
    text = File.read(ll)
    map.each { |native, linked| text = text.gsub(/@#{Regexp.escape(native)}(?![A-Za-z0-9_])/) { "@" + linked } }
    print text
  ' "$1" "$2"
}
