# Version and command-surface maintenance

## Single source of active version truth

`stdlib/Version.jyt` is the only active JAyoTee version source.

```jayotee
import 'stdlib:Version'

says Version.current()
says Version.current_tag()
says Version.next()
says Version.next_tag()
says Version.c_define()
```

The root `Version.jyt` wrapper and `stdlib/hey_versions.jyt` were removed during the alpha cleanup. Do not recreate them.

## Bootstrap consumers

Normal command surfaces delegate to `tools/jyt_version_cli.jyt`, which imports `stdlib:Version`. Before `build/heyc` exists, `bin/lib/jyt-version-lib` performs a deliberately tiny POSIX read of the same file. That fallback is not a second version source.

The Makefile obtains `VERSION` through `bin/subcmds/jayotee-version current`, and compiled binaries receive the corresponding `HEY_VERSION` define. Build dependencies include `stdlib/Version.jyt`, so changing the source invalidates stale host/release binaries.

## Version-slice checklist

1. Change `Version.current()` once in `stdlib/Version.jyt`.
2. Let `Version.next()` compute the next alpha patch.
3. Update release notes, current handoff, todo/version plan, and the `hey-zip-source` continuation status.
4. Keep specs relationship-based where the literal version is not the behavior under test.
5. Run `make version-smoke` and the source-zip prompt assertions.

Version chronology belongs in Git history and maintainer handoffs—not in user tutorials.
