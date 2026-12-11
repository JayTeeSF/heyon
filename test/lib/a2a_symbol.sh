# A2a — reading the symbol a Hey function is DEFINED AT, from the compilation's own link plan.
#
# WHY EVERY GATE THAT GREPS THE EMITTED IR NEEDS THIS. An ordinary Hey function is no longer defined at
# `hey_fn_` + its mangled source name: it is defined at the symbol its resolver identity is entitled to,
# published as a `link <unit> <function> <symbol> <display>` row. Hard-coding `@hey_fn_<name>` in an
# assertion re-introduces exactly the spelling-as-identity assumption the campaign removed -- and it would
# go quietly green again on a compiler that had regressed to name-keyed symbols. So a gate asks the PLAN.
#
# `display` is diagnostics only. It is used here as a LOOKUP from a human-written test into the plan, never
# as identity: the plan row is the authority for the symbol, and a name that names two rows is refused
# rather than resolved to the first.

# a2a_sidecar_dir <build-log>  -- the driver's own receipt selects the artifacts. Never `ls -t`.
a2a_sidecar_dir() {
  sed -n 's/^selfhost_sidecar_dir=//p' "$1" | head -1
}

# a2a_symbol_for <resolution-file> <source-name>
# Prints the native symbol, or the transitional `hey_fn_<name>` when the plan carries no row for it (an
# untargeted definition). Prints nothing and returns 1 when the name matches MORE THAN ONE row -- a spelling
# that names two functions selects neither, and a gate must say so rather than pick.
a2a_symbol_for() {
  _res="$1"; _name="$2"
  if [ ! -f "$_res" ]; then printf 'hey_fn_%s\n' "$_name"; return 0; fi
  _n=$(awk -F'\t' -v n="$_name" '$1=="link" && $5==n' "$_res" | wc -l | tr -d ' ')
  if [ "$_n" -gt 1 ]; then
    printf 'a2a_symbol_for: `%s` names %s link rows; a spelling cannot choose between identities\n' "$_name" "$_n" >&2
    return 1
  fi
  if [ "$_n" = '0' ]; then printf 'hey_fn_%s\n' "$_name"; return 0; fi
  awk -F'\t' -v n="$_name" '$1=="link" && $5==n{print $4}' "$_res" | head -1
}

# a2a_symbol_from_mir <mir-json> <source-name> -- resolve symbol from structured hey-mir-artifact JSON.
a2a_symbol_from_mir() {
  _mir="$1"; _name="$2"
  ruby -rjson -e '
    doc = JSON.parse(File.read(ARGV[0]))
    name = ARGV[1]
    funcs = doc["functions"] || []
    targets = doc["targets"] || []
    matches = []
    funcs.each do |f|
      fn_name = f["name"] || f["display_name"] || f["label"]
      next unless fn_name == name || (fn_name && fn_name.end_with?(".#{name}"))
      fid = f["id"]
      t = targets.find { | row | row["target"] == fid }
      sym = (t && t["symbol"]) || f["symbol"]
      matches << sym if sym
    end
    if matches.empty?
      targets.each do |t|
        disp = t["name"] || t["export_name"] || t["display"] || t["label"]
        if disp.nil? && t["declaration_source"].is_a?(Hash) && t["declaration_source"]["source"].is_a?(String)
          m = t["declaration_source"]["source"].match(/\A\s*(?:private\s+)?fn\s+([A-Za-z_][A-Za-z0-9_?!]*)/)
          disp = m[1] if m
        end
        matches << t["symbol"] if disp == name && t["symbol"]
      end
    end
    matches.uniq!
    if matches.length > 1
      STDERR.puts "a2a_symbol_from_mir: `#{name}` names #{matches.length} link rows; a spelling cannot choose between identities"
      exit 1
    end
    puts(matches.first || "hey_fn_#{name}")
  ' "$_mir" "$_name"
}

# a2a_symbol_from_log <build-log> <source-name> -- the common case: resolve through the build'\''s own receipt.
a2a_symbol_from_log() {
  _sd=$(a2a_sidecar_dir "$1")
  a2a_symbol_for "$_sd/program.mir.resolution" "$2"
}
