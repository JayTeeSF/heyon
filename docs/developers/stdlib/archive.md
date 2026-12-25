# Archive tutorial (`stdlib:Archive`)

`stdlib:Archive` owns deterministic ZIP packing and safe extraction. Package and source-release tools use the same implementation.

```heyon
import 'stdlib:Archive'
import 'stdlib:Result'
```

## Validate untrusted entry paths

```heyon
if Archive.safe_entry_path('src/main.hey')
  says 'safe'
end

Archive.require_safe_entry_path('docs/guide.md')
```

Unsafe entries include empty names, absolute paths, `.` or `..` segments, duplicate separators, backslashes, and Windows drive prefixes.

## Create a deterministic ZIP

```heyon
let packed = Archive.pack(
  'package-root',
  ['README.md', 'src/main.hey'],
  'dist/package.zip',
)

if Result.error?(packed)
  fail Result.message(packed)
end
```

Entries are sorted before writing. ZIP timestamps, modes, ownership-facing metadata, and compression choice are normalized so identical bytes produce identical archive SHA-256 values.

## Extract safely

```heyon
let extracted = Archive.extract('dist/package.zip', 'build/unpacked')
if Result.error?(extracted)
  fail Result.code(extracted) + ': ' + Result.message(extracted)
end
```

Extraction validates the central directory before publication. It rejects traversal, duplicate names, symlink entries, encrypted entries, unsupported compression methods, malformed bounds, and oversized entries. Callers should still extract into a staging directory and atomically publish only after manifest/content verification; `heyon package install` performs that complete sequence.


## Executable modes

Deterministic ZIP entries preserve the one portable permission distinction needed by source and distribution handoffs: regular files are normalized to `0644`, while executable regular files are normalized to `0755`. Extraction restores that distinction. Symlinks and non-regular source entries are rejected.

This means a freshly extracted Heyon source archive can run `bin/heyon`, subcommands, and executable regression scripts without a repair-time `chmod` sweep.
