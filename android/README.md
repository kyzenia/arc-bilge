# Bilge for Android

Bilge v3 on a phone: one screen where you paste text, enter your seed and
key, and tap Encrypt or Decrypt. It speaks exactly the same format as the PC
version, so text encrypted on the phone decrypts on the PC and the other way
around. Chaining and the revive trick work the same way too.

It runs the same C engine as the PC version (`bilge_core.c` at the top of this
repository), built with the Android NDK, so the two can't drift apart.

## Using it

1. Paste or type your text in the big box (Paste replaces what's there).
2. Enter your seed and key, with the same rules as the PC version.
3. Tap Encrypt or Decrypt. It takes about a second. The result replaces the
   text in the box.
4. Tap Copy.

Like the PC version, it never says whether a seed or key is wrong. Decrypting
with a wrong one gives nonsense, and encrypting that nonsense again with the
same wrong seed and key gives back the encrypted text.

The screen uses Google's Material 3 design in steel gray, with light and dark
modes.

**Privacy:** the app asks for no permissions, so it can't use the internet or
your files. It hides its screen from screenshots and the recent apps view,
asks the keyboard not to learn what you type, and marks copied plain text as
sensitive so Android hides it in the "copied" preview (Android 13 and newer).
The text is never put in Android's saved app state, and the C core wipes the
seed, the key, the text and everything made from them from memory after
every run. It needs about 300 MB of free memory while it works, for Argon2id.

Known limits:

- The text box itself keeps its text until you tap Clear or close the app,
  and Android's text fields and strings can't be wiped reliably.
- A keyboard may ignore the "don't learn" request, and it can always see
  what you type. Use one you trust.
- Copied text stays on the clipboard until something else is copied.
- Test builds are debug builds. For everyday use, build a release version
  signed with your own key.

## Building

The app builds Bilge's engine from the top of this repository
(`../bilge_core.c` and `../argon2/`), so keep the `android` folder where it
is, inside the repository.

- **Android Studio:** open the `android` folder, let it install what it asks
  for (the NDK and CMake), then Build > Generate App Bundles or APKs >
  Generate APKs.
- **Command line**, with the Android SDK installed: `sh gradlew assembleDebug`
  in the `android` folder (Windows: `gradlew.bat assembleDebug`). The APK ends
  up in `app/build/outputs/apk/debug/`.

It needs Android 7.0 or newer, and builds for 64-bit and 32-bit ARM phones and
the x86_64 emulator.

## Tests

The app and the PC version share one engine, so Bilge's own test suite
(`../tests/run_tests.sh`) covers the cipher. To run that suite on the engine
exactly as the app builds it, for each phone chip, without a phone:

```
bash android/tests/run_engine_tests.sh
```

It needs Linux, the Android NDK, `qemu-user-static` and the suite's own needs
(Python 3 with `argon2-cffi`). Add `quick` for a lighter Argon2id, which is
enough to check that every chip gives the same results.

## How it's put together

- `app/src/main/cpp/bilge_jni.c` connects the engine (`../bilge_core.h`) to
  the app.
- `app/src/main/java/.../BilgeNative.kt` is the app's side of that.
- `app/src/main/java/.../MainActivity.kt` is the screen.

## Credits

- Bilge's own credits (Argon2, xoshiro256**, splitmix64): see the main [README](../README.md).
- [Material Components for Android](https://github.com/material-components/material-components-android)
  and AndroidX by Google, under Apache 2.0.
- Button icons from [Material Icons](https://github.com/google/material-design-icons)
  by Google, under Apache 2.0.
- The B in the app icon is drawn from Liberation Serif (SIL Open Font
  License), the free metric twin of Times New Roman.

## License

MIT, like the rest of Bilge. See [LICENSE](../LICENSE). Argon2 keeps its own
license (`../argon2/LICENSE`).
