# Build and launch a native Jayotee Android application

The Android application command compiles ordinary annotation-free Jayotee through
semantic HIR, ABI MIR, and direct LLVM into real Android ELF objects. It then
generates an Android Studio/Gradle project whose JNI library links those objects
with the Jayotee runtime and calls the Jayotee manifest and action functions. The build
publishes `src/app.exports`, one row per function the host calls
(`export <name> <symbol> <result> <params>`); the JNI glue calls those symbols
with boxed Jayotee values and never builds a symbol from a function name.

The project targets the 64-bit ABIs (`arm64-v8a`, `x86_64`) at Android API 29
or later, and needs the Android NDK (`ANDROID_NDK_HOME`, or an NDK under
`~/Library/Android/sdk/ndk`).

The Java Activity is a platform host. Application policy and observable action
behavior remain ordinary Jayotee source.

## Application source

```jayotee
fn android_app_manifest()
  return %q({"title":"Jayotee Native Android","body":"Compiled through HIR, MIR, and direct LLVM","button":"Call native Jayotee"})
end

fn android_action_code(action_id)
  if action_id == 1
    return 2001
  end
  return action_id + 2000
end
```

The maintained example is `examples/mobile/native_android_app.jyt`.

## Generate the project

```sh
cd "$HOME/dev/hey-lang"
rm -rf "$HOME/dev/hey-android-app"

./bin/jayotee mobile android app \
  --source examples/mobile/native_android_app.jyt \
  --out "$HOME/dev/hey-android-app" \
  --plan-only
```

The portable plan emits and verifies:

```text
src/app.jyt
src/app.ll
src/app-android.ll
src/app.exports
objects/app-arm64-v8a.o
objects/app-x86_64.o
app/src/main/cpp/objects/arm64-v8a/app.o
app/src/main/cpp/objects/arm64-v8a/hey_runtime.o
app/src/main/cpp/objects/arm64-v8a/hey_compiler_nodes.o
app/src/main/cpp/objects/x86_64/app.o
app/src/main/cpp/objects/x86_64/hey_runtime.o
app/src/main/cpp/objects/x86_64/hey_compiler_nodes.o
app/src/main/cpp/native-lib.c
app/src/main/cpp/CMakeLists.txt
app/src/main/java/com/heylang/demo/MainActivity.java
receipt.json
STATUS.md
```

The receipt must report:

```text
ordinary_hey_source=true
semantic_hir=true
abi_mir=true
direct_llvm=true
native_hey_codegen=true
elf_objects=true
jni_callback=true
native_android_views=true
```


## Native view vocabulary

The maintained host renders a package-shaped screen descriptor with:

- list screens and optional headers/subtitles;
- destination-based native navigation and a back stack;
- form screens with text and secure password fields;
- primary and list actions routed to `android_action_code`;
- accessibility content descriptions derived from stable element IDs.

This vocabulary is executable target evidence, not language syntax or a stable
stdlib API. It is an input to future `jyt_mobile`/`jyt_android` package design.

## Build and launch

A configured host needs Gradle, an Android SDK, an Android NDK, and adb:

```sh
export ANDROID_HOME="$HOME/Library/Android/sdk"
export ANDROID_NDK_HOME="$ANDROID_HOME/ndk/NDK_VERSION"

./bin/jayotee mobile android app \
  --source examples/mobile/native_android_app.jyt \
  --out "$HOME/dev/hey-android-app" \
  --build \
  --launch
```

Target a specific device or emulator:

```sh
adb devices

./bin/jayotee mobile android app \
  --out "$HOME/dev/hey-android-app" \
  --build \
  --launch \
  --device DEVICE-SERIAL
```

## Evidence boundary

Project generation proves the ordinary-Jayotee compiler path, native ELF objects,
JNI callbacks, and native Android view host. `--build` proves a debug APK on a
configured Android toolchain. `--launch` proves installation and Activity
execution on a target device or emulator.

These are not Play release receipts. Production lifecycle adapters, Keystore,
BiometricPrompt, WorkManager, notifications, signing, AAB generation, and Play
publication remain package/application work. Reusable UI and lifecycle behavior
belongs in `jyt_mobile` and `jyt_android` package candidates, not new syntax.
