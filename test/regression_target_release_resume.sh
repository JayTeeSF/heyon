#!/bin/sh
set -eu
ROOT=$(CDPATH= cd -- "$(dirname -- "$0")/.." && pwd)
cd "$ROOT"

case "$(uname -s):$(uname -m)" in
  Linux:x86_64|Linux:amd64) ;;
  *) echo "target release resume regression skipped host=$(uname -s):$(uname -m) native_linux_required=true"; exit 0 ;;
esac

version=$(./bin/subcmds/jayotee-version current)
tmp=$(mktemp -d)
trap 'rm -rf "$tmp"' EXIT HUP INT TERM
work=$tmp/work
sdk=$work/contained-sdk
archive=$tmp/hey-$version-linux-x64.tar.gz
mkdir -p "$sdk/bin" "$sdk/libexec/hey" "$sdk/lib/hey/runtime" "$sdk/lib/hey/toolchain" "$sdk/stdlib"

cat > "$sdk/bin/jayotee" <<EOF_HEY
#!/bin/sh
if [ "\${1:-}" = "--version" ]; then printf '%s\n' '$version'; exit 0; fi
printf '%s fixture\n' hey
EOF_HEY
chmod +x "$sdk/bin/jayotee"

cat > "$sdk/bin/jayotee-package" <<EOF_PACKAGE
#!/bin/sh
if [ "\${1:-}" = "--version" ]; then printf '%s\n' '$version'; exit 0; fi
printf '%s fixture\n' hey-package
EOF_PACKAGE
chmod +x "$sdk/bin/jayotee-package"

cat > "$sdk/bin/jayotee-selfc" <<'EOF_SELFC'
#!/bin/sh
set -eu
if [ "${1:-}" = "--version" ]; then printf '%s\n' '__HEY_VERSION__'; exit 0; fi
out=''
source=''
while [ "$#" -gt 0 ]; do
  case "$1" in
    -o) out=$2; shift 2 ;;
    --compiler-backend|--output-backend) shift 2 ;;
    *) source=$1; shift ;;
  esac
done
[ -n "$out" ]
[ -n "$source" ]
/bin/cat > "$out" <<'EOF_APP'
#!/bin/sh
printf '%s\n' greet 1 reflection_smoke.jyt
EOF_APP
/bin/chmod +x "$out"
printf '{"schema":"hey-reflection-v1","source":"%s"}\n' "$source" > "$out.reflection.json"
EOF_SELFC
sed -i.bak "s/__HEY_VERSION__/$version/g" "$sdk/bin/jayotee-selfc" 2>/dev/null || {
  sed "s/__HEY_VERSION__/$version/g" "$sdk/bin/jayotee-selfc" > "$sdk/bin/jayotee-selfc.tmp"
  mv "$sdk/bin/jayotee-selfc.tmp" "$sdk/bin/jayotee-selfc"
}
rm -f "$sdk/bin/jayotee-selfc.bak"
chmod +x "$sdk/bin/jayotee-selfc"
cat > "$sdk/libexec/hey/hey-toolchain" <<EOF_BOOTSTRAP
#!/bin/sh
printf '%s\n' '$version'
EOF_BOOTSTRAP
chmod +x "$sdk/libexec/hey/hey-toolchain"
# Required-path packaging placeholders only; not working compiler SDK binaries.
cp "$sdk/libexec/hey/hey-toolchain" "$sdk/libexec/hey/hey-full"
cp "$sdk/libexec/hey/hey-toolchain" "$sdk/libexec/hey/hey-resolve"
cp "$sdk/libexec/hey/hey-toolchain" "$sdk/libexec/jyt-target-profile"
printf 'fixture runtime object\n' > "$sdk/lib/hey/runtime/hey_runtime.o"
printf 'fixture stdlib\n' > "$sdk/stdlib/core.jyt"
cat > "$sdk/lib/hey/toolchain/STATUS.md" <<EOF_STATUS
Hey v$version compiler SDK
Target: linux-x64
self_contained_sdk=true
compiler_toolchain_contained=true
self_contained_target_sysroot=true
native_libraries_contained=true
EOF_STATUS

./libexec/jyt-zip-source --out "$tmp/source-identity.zip" >/dev/null
source_sha=$(sha256sum "$tmp/source-identity.zip" | awk '{print $1}')
cat > "$work/PREPARED-RELEASE.json" <<EOF_RECEIPT
{"receipt_version":1,"jyt_version":"$version","target":"linux-x64","host":"linux-x64","source_sha256":"$source_sha","sdk":"contained-sdk","closure_log":"closure.log","self_contained_sdk":true,"native_closure":true}
EOF_RECEIPT
printf 'fixture closure passed\n' > "$work/closure.log"

./bin/jayotee target release finish \
  --target linux-x64 \
  --work-dir "$work" \
  --out "$archive" > "$tmp/finish.out"

grep -x "target release stage=source-identity status=running work_dir=$work" "$tmp/finish.out" >/dev/null
grep -x "target release stage=pack status=running target=linux-x64 work_dir=$work" "$tmp/finish.out" >/dev/null
grep -x 'target release stage=verify status=running target=linux-x64' "$tmp/finish.out" >/dev/null
grep -x "source_sha256=$source_sha prepared_work_dir=$work" "$tmp/finish.out" >/dev/null
test -f "$archive"
test -f "$archive.sha256"
test -f "$archive.release.json"
grep -F '"kind":"hey_native_target_release"' "$archive.release.json" >/dev/null
grep -F '"native_execution":"passed"' "$archive.release.json" >/dev/null
grep -F '"recipient_compiler_required":false' "$archive.release.json" >/dev/null
grep -F '"source_sha256":"'"$source_sha"'"' "$archive.release.json" >/dev/null
test -f "$work/STAGED-ARCHIVE.json"
grep -x "target release stage=archive-staging status=running target=linux-x64 work_dir=$work" "$tmp/finish.out" >/dev/null
grep -x "target release stage=archive-staging status=passed target=linux-x64 work_dir=$work" "$tmp/finish.out" >/dev/null

./bin/jayotee target release finish \
  --target linux-x64 \
  --work-dir "$work" \
  --out "$tmp/reused.tar.gz" > "$tmp/reused.out"
grep -x "target release stage=archive-staging status=reused target=linux-x64 work_dir=$work" "$tmp/reused.out" >/dev/null

cp "$work/PREPARED-RELEASE.json" "$tmp/receipt-good"
sed 's/"source_sha256":"[^"]*"/"source_sha256":"stale"/' "$tmp/receipt-good" > "$work/PREPARED-RELEASE.json"
set +e
./bin/jayotee target release finish --target linux-x64 --work-dir "$work" --out "$tmp/stale.tar.gz" > "$tmp/stale.out" 2>&1
status=$?
set -e
test "$status" -ne 0
grep -F 'work directory identity does not match' "$tmp/stale.out" >/dev/null

printf 'target release resume regression ok prepare_finish=true source_identity=true preserved_sdk=true stage_output=true archive_stage_reused=true native_receipt=true stale_refused=true\n'
