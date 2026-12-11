# Android target foundation

Jayotee now emits real Android ELF object files for the primary phone, tablet,
emulator, Android TV, and Google TV ABI families. This is the Android equivalent
of the first iOS Mach-O object milestone: it proves target selection and object
emission without claiming an APK, device execution, or Play publication.

## Check the host

```sh
cd "$HOME/dev/hey-lang"
./bin/jayotee mobile android doctor
```

The doctor reports two distinct evidence levels:

```text
object_emission_ready=true
native_link_prerequisites=false
```

A general Clang can often emit the structural objects. Native shared-library and
application linking requires an Android NDK selected through `ANDROID_NDK_HOME`.

## Generate the structural SDK

```sh
cd "$HOME/dev/hey-lang"
rm -rf "$HOME/dev/hey-android-sdk"

./bin/jayotee mobile android sdk \
  --out "$HOME/dev/hey-android-sdk"
```

The output contains:

```text
objects/hey-android-arm64-v8a.o
objects/hey-android-x86_64.o
objects/hey-android-armeabi-v7a.o
include/hey_android_probe.h
hey_android_probe.c
manifest.json
STATUS.md
```

Inspect it:

```sh
file "$HOME/dev/hey-android-sdk"/objects/*.o
cat "$HOME/dev/hey-android-sdk/manifest.json"
cat "$HOME/dev/hey-android-sdk/STATUS.md"
```

Target mapping:

| Android ABI | LLVM target | Intended evidence |
|---|---|---|
| `arm64-v8a` | `aarch64-linux-android21` | modern phones, tablets, Android TV, Google TV |
| `x86_64` | `x86_64-linux-android21` | desktop Android emulator |
| `armeabi-v7a` | `armv7a-linux-androideabi21` | compatibility devices |

## Current evidence boundary

```text
ELF object emission       passed
JNI shared library        pending
Gradle application        pending
emulator execution        pending
physical device execution pending
APK/AAB signing           pending
Play publication          false
```

The next native Android slice should use the NDK to link a JNI shared library,
place it in a minimal Gradle application, launch it in an emulator, and preserve
an outside-in receipt. Direct ordinary-Jayotee-source lowering must then replace
the probe-only native implementation, following the same progression as iOS.
Platform Activity/view/lifecycle adapters belong in `jyt_android`/`jyt_mobile`
package candidates once the generic callback and ABI plumbing is proven.
