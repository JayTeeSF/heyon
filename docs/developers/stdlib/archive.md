# Archive tutorial (`stdlib:Archive`)

`stdlib:Archive` owns deterministic ZIP packing and safe extraction. Package and source-release tools use the same implementation.

```jayotee
import 'stdlib:Archive'
import 'stdlib:Result'
```

## Validate untrusted entry paths

```jayotee
if Archive.safe_entry_path('src/main.jyt')
  says 'safe'
end

Archive.require_safe_entry_path('docs/guide.md')
```

Unsafe entries include empty names, absolute paths, `.` or `..` segments, duplicate separators, backslashes, and Windows drive prefixes.

## Create a deterministic ZIP

```jayotee
let packed = Archive.pack(
  'package-root',
  ['README.md', 'src/main.jyt'],
  'dist/package.zip',
)

if Result.error?(packed)
  fail Result.message(packed)
end
```

Entries are sorted before writing. ZIP timestamps, modes, ownership-facing metadata, and compression choice are normalized so identical bytes produce identical archive SHA-256 values.

## Extract safely

```jayotee
let extracted = Archive.extract('dist/package.zip', 'build/unpacked')
if Result.error?(extracted)
  fail Result.code(extracted) + ': ' + Result.message(extracted)
end
```

Extraction validates the central directory before publication. It rejects traversal, duplicate names, symlink entries, encrypted entries, unsupported compression methods, malformed bounds, and oversized entries. Callers should still extract into a staging directory and atomically publish only after manifest/content verification; `jayotee package install` performs that complete sequence.


## Executable modes

Deterministic ZIP entries preserve the one portable permission distinction needed by source and distribution handoffs: regular files are normalized to `0644`, while executable regular files are normalized to `0755`. Extraction restores that distinction. Symlinks and non-regular source entries are rejected.

This means a freshly extracted JAyoTee source archive can run `bin/jayotee`, subcommands, and executable regression scripts without a repair-time `chmod` sweep.
