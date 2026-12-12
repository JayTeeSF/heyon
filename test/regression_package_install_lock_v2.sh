#!/usr/bin/env sh
# PACKAGE-INSTALL-LOCK-V2.
#
# THE INVARIANT THIS GATE PINS:
#
#   install output must verify under the package manager's own verifier.
#
# `hey package install` is the single-package installation path. `hey package ensure --project` is the
# project path. Both write the same lock and the same `.jyt-package-install.json` receipt, and
# `hey package verify --project` reads both. So whatever `install` writes, `verify` must accept --
# otherwise the product's own installation path produces state the product rejects, and the only way
# to ship is expert hand-repair of a lock file.
#
# WHY IT EXISTS. Found while proving the tvOS OpenSSL elimination on the real Apple TV: installing a
# locally packed hey_ios_tv 0.4.16 into sample_app produced a project that
# `hey package verify --project` refused. Every field below had to be repaired BY HAND to get a device
# build. A fix is not reproducible if it takes manual JSON surgery to install.
#
#   lock_version                     2 -> 1   (downgraded a valid v2 lock)
#   lock entry fields dropped        archive, commands, dependencies, direct, registry,
#                                    registry_sha256, release, release_sha256, requirement
#   receipt missing                  archive_sha256, commands
#   hey package verify --project     REFUSED its own installer's output
#
# ROOT CAUSE, AND WHY THE FIX IS A DELETION. `install` was a v1-era hand-rolled duplicate of logic
# that already exists correctly in runtime/hey_package_project.inc as
# hpkg_install_verified_archive() + hpkg_lock_entry() -- the pair the project lane uses. Those two
# already write `commands` into both the entry and the receipt and already write `archive_sha256`
# into the receipt. The duplicate simply never learned lock v2. The repair is to call the shared
# implementation, not to add the missing keys to a second copy.
#
# INVARIANT: THE INSTALLER SATISFIES THE VERIFIER, NEVER THE REVERSE. Do not "fix" a failure here by
# loosening hpkg_verify_installed_entry() to accept a thinner entry or receipt.
set -eu
ROOT="$(CDPATH= cd -- "$(dirname -- "$0")/.." && pwd)"
cd "$ROOT"

WORK="${BUILD_DIR:-$ROOT/build}/package-install-lock-v2"
HEY="$ROOT/bin/jayotee"
say() { printf 'regression_package_install_lock_v2: %s\n' "$*"; }
fail() { printf 'regression_package_install_lock_v2: RED: %s\n' "$*" >&2; exit 1; }

rm -rf "$WORK"
mkdir -p "$WORK/releases" "$WORK/src_a/src" "$WORK/src_a/bin" "$WORK/src_b/src" "$WORK/project/config"

# pkg_a carries a COMMAND on purpose: `commands` is one of the two fields the broken installer
# dropped, and it is the field hpkg_verify_installed_entry compares three ways (lock vs installed
# manifest vs receipt). A fixture without commands would pass even while the defect was present.
cat > "$WORK/src_a/jyt-package.json" <<'JSON'
{"manifest_version":1,"name":"pkg_a","version":"0.1.0","modules":{"main":"src/main.jyt"},"commands":{"pkg-a-tool":"bin/tool.jyt"},"files":["src/main.jyt","bin/tool.jyt"],"dependencies":{}}
JSON
cat > "$WORK/src_a/src/main.jyt" <<'HEY'
module PkgA
  exposes value
  fn value()
    return 1
  end
end
HEY
cat > "$WORK/src_a/bin/tool.jyt" <<'HEY'
fn main()
  say "pkg_a tool"
end
HEY
cat > "$WORK/src_b/jyt-package.json" <<'JSON'
{"manifest_version":1,"name":"pkg_b","version":"0.1.0","modules":{"main":"src/main.jyt"},"files":["src/main.jyt"],"dependencies":{}}
JSON
cat > "$WORK/src_b/src/main.jyt" <<'HEY'
module PkgB
  exposes value
  fn value()
    return 2
  end
end
HEY

say '== cell 0: pack both packages and build a REAL v2 project through the project lane =='
"$HEY" package pack "$WORK/src_a" --out "$WORK/releases" >/dev/null 2>&1 || fail 'cell0: could not pack pkg_a'
"$HEY" package pack "$WORK/src_b" --out "$WORK/releases" >/dev/null 2>&1 || fail 'cell0: could not pack pkg_b'
ruby - "$WORK" <<'RUBY'
require 'json'
require 'digest'
work = ARGV.fetch(0)
rel_dir = File.join(work, 'releases')
registry = {'registry_version' => 1, 'packages' => {}}
%w[pkg_a pkg_b].each do |name|
  release = File.join(rel_dir, "#{name}-0.1.0.release.json")
  archive = File.join(rel_dir, "#{name}-0.1.0.zip")
  row = JSON.parse(File.read(release))
  registry['packages'][name] = {'0.1.0' => {
    'release' => release, 'release_sha256' => Digest::SHA256.file(release).hexdigest,
    'archive' => archive, 'archive_sha256' => row.fetch('archive_sha256'),
    'manifest_sha256' => row.fetch('manifest_sha256'), 'content_sha256' => row.fetch('content_sha256')}}
end
pretty = {indent: ' ', space: ' ', object_nl: "\n", array_nl: "\n", ascii_only: true}
File.write(File.join(work, 'project/config/packages-registry.json'), JSON.pretty_generate(registry, pretty))
manifest = {'manifest_version' => 1, 'name' => 'fixture_project', 'version' => '0.1.0',
            'modules' => {}, 'files' => [], 'dependencies' => {'pkg_a' => '0.1.0', 'pkg_b' => '0.1.0'}}
File.write(File.join(work, 'project/jyt-package.json'), JSON.pretty_generate(manifest, pretty))
RUBY
( cd "$WORK/project" && "$HEY" package ensure --project . --update-lock \
    --registry config/packages-registry.json >/dev/null 2>&1 ) \
  || fail 'cell0: the project lane could not build the baseline v2 lock'
cp "$WORK/project/jyt.lock.json" "$WORK/lock_before.json"
say 'cell0=PASS baseline v2 project built by the project lane'

say '== cell 1: the baseline verifies (so any later refusal is the installer, not the fixture) =='
( cd "$WORK/project" && "$HEY" package verify --project . >/dev/null 2>&1 ) \
  || fail 'cell1: the fixture does not verify before install; the rest of this gate would be meaningless'
ruby -rjson -e 'exit(JSON.parse(File.read(ARGV.fetch(0)))["lock_version"] == 2 ? 0 : 1)' "$WORK/lock_before.json" \
  || fail 'cell1: the baseline lock is not lock_version 2'
say 'cell1=PASS baseline verifies at lock_version 2'

say '== cell 2: install a package that is ALREADY in a multi-package v2 lock =='
# Reinstalling an already-locked package is exactly the operation that broke: it must UPDATE that
# entry in place without downgrading the lock or damaging the sibling.
( cd "$WORK/project" && "$HEY" package install \
    --release "$WORK/releases/pkg_a-0.1.0.release.json" \
    --archive "$WORK/releases/pkg_a-0.1.0.zip" \
    --root .jyt/packages --lock jyt.lock.json >/dev/null 2>&1 ) \
  || fail 'cell2: hey package install failed outright'
say 'cell2=PASS install completed'

say '== cell 3: the lock is still v2, the entry is complete, and the sibling is untouched =='
ruby - "$WORK" <<'RUBY' || exit 1
require 'json'
work = ARGV.fetch(0)
before = JSON.parse(File.read(File.join(work, 'lock_before.json')))
after = JSON.parse(File.read(File.join(work, 'project/jyt.lock.json')))
bad = []
version = after['lock_version']
shown = version.nil? ? 'None' : version == true ? 'True' : version == false ? 'False' : version.to_s
bad << "lock_version was downgraded 2 -> #{shown}" unless version == 2
eb = before.fetch('packages').fetch('pkg_a')
ea = after.fetch('packages').fetch('pkg_a')
lost = (eb.keys - ea.keys).sort
bad << 'lock entry fields dropped: ' + lost.join(' ') unless lost.empty?
commands = ea['commands']
truthy = !commands.nil? && commands != false && commands != 0 && (!commands.respond_to?(:empty?) || !commands.empty?)
bad << 'lock entry has no `commands`' unless truthy
bad << 'the SIBLING pkg_b entry was damaged by installing pkg_a' unless before.fetch('packages').fetch('pkg_b') == after.fetch('packages').fetch('pkg_b')
lost_top = (before.keys - after.keys).sort
bad << 'top-level lock keys dropped: ' + lost_top.join(' ') unless lost_top.empty?
unless bad.empty?
  bad.each { |problem| warn 'regression_package_install_lock_v2: RED: cell3: ' + problem }
  warn 'regression_package_install_lock_v2: RED: cell3: install must PRESERVE the v2 lock it was handed. Reuse hpkg_install_verified_archive()/hpkg_lock_entry(); do not hand-roll a second entry builder.'
  exit 1
end
RUBY
say 'cell3=PASS lock stays v2, entry complete, sibling intact'

say '== cell 4: the install receipt carries archive_sha256 and commands =='
ruby - "$WORK" <<'RUBY' || exit 1
require 'json'
work = ARGV.fetch(0)
receipt = JSON.parse(File.read(File.join(work, 'project/.jyt/packages/pkg_a/0.1.0/.jyt-package-install.json')))
missing = %w[archive_sha256 commands name version manifest_sha256 content_sha256 modules file_sha256].reject { |key| receipt.key?(key) }
unless missing.empty?
  warn 'regression_package_install_lock_v2: RED: cell4: the install receipt is missing ' + missing.join(' ') + ' -- hpkg_verify_installed_entry compares every one of these against the lock and the installed manifest, so an incomplete receipt is a refusal.'
  exit 1
end
RUBY
say 'cell4=PASS receipt complete'

say '== cell 5: THE INVARIANT -- the verifier accepts what the installer produced =='
( cd "$WORK/project" && "$HEY" package verify --project . >"$WORK/verify.out" 2>&1 ) || {
  cat "$WORK/verify.out" >&2
  fail 'cell5: hey package verify --project REFUSED the output of hey package install. The installer must satisfy the verifier -- do NOT loosen the verifier.'
}
say 'cell5=PASS verify --project accepts the installed project'

say '== cell 6: installing with NO pre-existing lock creates a v2 lock, not a v1 one =='
mkdir -p "$WORK/fresh"
( cd "$WORK/fresh" && "$HEY" package install \
    --release "$WORK/releases/pkg_a-0.1.0.release.json" \
    --archive "$WORK/releases/pkg_a-0.1.0.zip" \
    --root .jyt/packages --lock jyt.lock.json >/dev/null 2>&1 ) \
  || fail 'cell6: install into an empty directory failed'
ruby - "$WORK" <<'RUBY' || exit 1
require 'json'
lock = JSON.parse(File.read(File.join(ARGV.fetch(0), 'fresh/jyt.lock.json')))
version = lock['lock_version']
shown = version.nil? ? 'None' : version == true ? 'True' : version == false ? 'False' : version.to_s
unless version == 2
  warn "regression_package_install_lock_v2: RED: cell6: a NEW lock was written at lock_version #{shown}; the current format is 2, and a fresh install must not create a lock the project verifier rejects on sight."
  exit 1
end
entry = lock.fetch('packages').fetch('pkg_a')
missing = %w[name version archive release source archive_sha256 manifest_sha256 content_sha256 modules commands].reject { |key| entry.key?(key) }
unless missing.empty?
  warn 'regression_package_install_lock_v2: RED: cell6: the new lock entry is missing ' + missing.join(' ')
  exit 1
end
if entry.key?('file_sha256')
  warn 'regression_package_install_lock_v2: RED: cell6: jyt.lock.json must not embed bloated per-file file_sha256 maps (.jyt-package-install.json owns local unpacked file hashes)'
  exit 1
end
RUBY
say 'cell6=PASS a fresh lock is written at v2 with a complete entry'

printf 'package install lock v2 ok lock_version=preserved entry=complete receipt=complete verify=pass sibling=intact fresh_lock=v2\n'
