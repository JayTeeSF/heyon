# Version and command-surface maintenance

## Single source of active version truth

`stdlib/Version.hey` is the only active Jayotee version source.

```jayotee
import 'stdlib:Version'

says Version.current()
says Version.current_tag()
says Version.next()
says Version.next_tag()
says Version.c_define()
```

The root `Version.hey` wrapper and `stdlib/hey_versions.hey` were removed during the alpha cleanup. Do not recreate them.

## Bootstrap consumers

Normal command surfaces delegate to `tools/hey_version_cli.hey`, which imports `stdlib:Version`. Before `build/heyc` exists, `bin/lib/hey-version-lib` performs a deliberately tiny POSIX read of the same file. That fallback is not a second version source.

The Makefile obtains `VERSION` through `bin/subcmds/hey-version current`, and compiled binaries receive the corresponding `HEY_VERSION` define. Build dependencies include `stdlib/Version.hey`, so changing the source invalidates stale host/release binaries.

## Version-slice checklist

1. Change `Version.current()` once in `stdlib/Version.hey`.
2. Let `Version.next()` compute the next alpha patch.
3. Update release notes, current handoff, todo/version plan, and the `hey-zip-source` continuation status.
4. Keep specs relationship-based where the literal version is not the behavior under test.
5. Run `make version-smoke` and the source-zip prompt assertions.

Version chronology belongs in Git history and maintainer handoffs—not in user tutorials.
