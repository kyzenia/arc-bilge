# Bilge: Custom Text Encryption Tool

A small app that encrypts and decrypts text with a seed and a key, on Linux, Windows, macOS and Android. Written in C. The encrypted text is a single line that you can paste almost anywhere.

> [!WARNING]
> **Bilge is a hobby project.** Its cipher is far stronger than Yabgu's, but no cryptographer has reviewed it. Don't use it to protect anything your safety depends on. See [Security](#security) for details.

## Read this before you use it

- **There is no password recovery.** You need the exact **seed and key** you used. If you forget either one, the text cannot be recovered.
- **A wrong seed or key does not produce an error.** Decryption "succeeds" and gives you garbage. If this happens, you can undo it: encrypt the garbage again using the *same wrong* seed and key, and you get the encrypted text back. This only works if you remember exactly what you typed.
- **The result replaces the text in the box.** Keep a copy of important text until you're used to how it works.
- **Texts are not compatible** with the earlier Python versions of Bilge (v2 and before).

## Download

Everything is on this repository's Releases page.

- **Windows (10 or 11):** `bilge-windows-x86_64.exe`. It's a single file: save it anywhere and run it. Nothing gets installed and it needs no other files. Windows may show a SmartScreen warning because the program is unsigned: choose "More info", then "Run anyway".
- **Linux:** `bilge-linux-x86_64`. It needs GTK 4, which most desktops already have (otherwise: `sudo apt install libgtk-4-1` or `sudo dnf install gtk4`). Make it executable with `chmod +x bilge-linux-x86_64`, then run it. To add Bilge to your app menu (with its icon in the dock), open its menu (☰) and choose **Add to App Menu**, or run `./bilge-linux-x86_64 --install`. That copies it to `~/.local/bin/bilge` and adds a menu entry and icons in `~/.local/share`, for you only; afterwards you can delete the downloaded file. **Remove from App Menu** (or `bilge --uninstall`) takes it all away again. It was built on Ubuntu 24.04, so on older systems, build it from source instead.
- **macOS:** `bilge-macos.zip`. Open it to get `Bilge.app`, and move that to your Applications folder. It runs on macOS 11 (Big Sur) or newer, on Apple silicon and Intel Macs. See [Opening Bilge on a Mac](#opening-bilge-on-a-mac) below: macOS asks you to allow it once.
- **Android:** `bilge-android.apk`. See [android/README.md](android/README.md).

Every file is built from this source by GitHub Actions, with an attestation you can check: `gh attestation verify <file> --repo kyzenia/arc-bilge`.

### Opening Bilge on a Mac

Bilge isn't signed with a paid Apple developer account, so the first time you open it, macOS says it can't check it for malware. To open it anyway, once:

1. Double-click `Bilge.app`. When macOS says it can't verify Bilge, click **Done** (not "Move to Trash").
2. Open **System Settings** > **Privacy & Security**, scroll down to **Security**, and click **Open Anyway** next to the line about Bilge. (The button is there for about an hour after step 1.)
3. Enter your Mac's password and click **Open**.

From then on Bilge opens like any other app. A new version needs the same steps again. If you'd rather check what you're running, build it yourself (below): an app you build on your own Mac opens without these steps.

## Build from source

On Linux you need a C compiler and GTK 4; on Windows, only a C compiler. The Argon2 code Bilge uses is included in `argon2/`.

```sh
# Linux (Debian, Ubuntu)
sudo apt install gcc pkg-config libgtk-4-dev
sh build.sh                     # makes ./bilge

# Linux (Fedora)
sudo dnf install gcc pkgconf gtk4-devel
sh build.sh
```

On Windows, install [MSYS2](https://www.msys2.org) and use its "MSYS2 UCRT64" shell. Or build the Windows version on Linux with MinGW-w64, as the release does:

```sh
# Windows, in the MSYS2 UCRT64 shell
pacman -S mingw-w64-ucrt-x86_64-gcc
sh build.sh                     # makes bilge.exe, a single file that runs on its own

# Linux (Debian, Ubuntu), for Windows
sudo apt install gcc-mingw-w64-x86-64
CC=x86_64-w64-mingw32-gcc sh build.sh
```

On a Mac you only need Apple's command line tools (`xcode-select --install`), not GTK:

```sh
sh build-mac.sh                 # makes build/Bilge.app and dist/bilge-macos.zip
```

## Usage

1. Paste or type your text in the big box. (The Paste button replaces what's there.)
2. Enter your seed and key:
   - **The seed** is a whole number of any length, up to 4000 digits, optionally with a minus sign. Every digit counts, leading zeros too, so `0007` and `7` are different seeds.
   - **The key** is numbers separated by dots, like `987.1.242.43.67`: up to 256 numbers of up to 18 digits each. Each number picks a table, so `2026` is a single table and `2.0.2.6` is four. Here leading zeros don't count, so `07` is the same as `7`.
3. Press **Encrypt** or **Decrypt**. It takes about half a second, and the result replaces the text in the box.
4. Press **Copy**, and paste the result wherever you like.

Use **at least 20 random digits** across the seed and key. Short or predictable ones (birthdays, years, `1234`) can be found by trying them all.

### Example

With the seed `13526743148362` and the key `219.478.420.578`, the two lines

```
Merhaba Dünya!
Nasılsın?
```

encrypt to this single line:

```
Ῥ줮黶뉚鿉풿㖳Ꞥ※ᗊ먦醏恪ꎇ혧烥៚蕿䍚圮ꝝ솫埏ᔏ撋
```

To get the text back, paste the encrypted line into the box, enter the same seed and key, and press Decrypt.

### Text

- Bilge supports 59,250 characters: every living script, symbols, emoji and more. If your text contains a character it doesn't support, it tells you which one, selects it in the box, and changes nothing.
- The encrypted text is safe to paste into chat apps, mail and notes. Spaces and newlines around it are ignored when decrypting, but if anything inside it was changed, Bilge points at it and changes nothing.
- You can encrypt several times in a row, with different seeds and keys, and then decrypt in reverse order.
- Linux, Windows, macOS and Android all give the same encrypted text, so you can encrypt on one and decrypt on another.

### Privacy

- Bilge never uses the internet and never writes your text, seed or key to disk. It has no files and no saved settings.
- The seed and key fields hide what you type (the eye button shows it), and hidden text can't be copied out of them.
- There's no undo history. On Linux there's no emoji picker (GTK's picker saves the emoji you pick), and selecting text in the box doesn't offer it to other apps for middle-click pasting. On a Mac, spell checking, autocorrect, text predictions and Writing Tools are off in Bilge, and its right-click menu has no Share, Services, Look Up or Translate, so your text isn't sent anywhere.
- Plain text you copy from Bilge, and a seed or key you copy after showing it, is removed from the clipboard after 30 seconds, and when you close Bilge, unless you have copied something else since. On Windows it is also kept out of clipboard history (Win+V) and cloud sync. On a Mac it stays on that Mac (no Universal Clipboard) and carries the "concealed" and "transient" marks that many Mac clipboard managers (Maccy, for one) use to skip passwords. On Linux it carries the usual "password" mark, which some clipboard managers honor; KDE's clipboard can't read that mark from GTK apps, so it may keep a copy. Encrypted text stays on the clipboard, since it's meant to be shared.
- Bilge wipes its own copies of the text, seed and key from memory after every run. The copies the text box keeps itself (GTK's on Linux, Windows' own on Windows, AppKit's on a Mac) can't be wiped, so they stay in memory until you close Bilge.

## How it works

1. **Stretching.** Argon2id turns the seed and key into 256 bits. It takes about half a second and 256 MB of memory on purpose, so every guess costs an attacker the same.
2. **Shuffling.** Each character goes through the table of its key number, then through one of 100 second tables, picked by dice rolls drawn from the seed and key. The tables are shuffled by xoshiro256**, seeded through splitmix64.
3. **Diffusion.** 35 rounds of shuffling and of chaining each character to its neighbours in both directions, through scrambled lookup tables. Changing a single character changes the whole result, both when encrypting and when decrypting.
4. **Packing.** Characters that apps tend to change (spaces, accents, right-to-left letters, `*`, `_`, `~` and so on) are written as `※` followed by a safe character.

On purpose, Bilge never checks whether a seed or key is right, because such a check would tell a guesser when they have found it.

## Security

Compared with Yabgu, Bilge has diffusion, memory-hard key stretching and a 256-bit state, and testing found no shortcut faster than guessing the seed and key. It still has real limits:

- **It is only as strong as your seed and key.** Each guess costs about half a second on a normal computer, but short or predictable seeds and keys can still be found.
- **The same text with the same seed and key always gives the same encrypted text,** and the length of the text shows.
- **The Argon2id salt is fixed,** because a random one would break the undo trick above. So an attacker can precompute guesses for common seeds and keys once, for everyone.
- **No authentication.** Nothing detects a wrong key or a modified text (on purpose, see above).
- **Bilge can't protect text that is already elsewhere.** Wherever your plain text came from (a file, a chat, a backup) still has it. And like any app, Bilge can't hide from malware running on your computer.
- **It is a hobby design.** It has been fuzzed and tested, but no cryptographer has reviewed it.

If you need real protection, use a vetted tool such as [age](https://age-encryption.org), GnuPG, or a library like libsodium.

## Tests

`tests/run_tests.sh` builds a small test program around the engine (`tests/driver.c`), runs about 355 checks against it, and compares it with `tests/reference.py`, a separate Python model of the whole format. You need a C compiler, Python 3.13 (for its Unicode 15.1 data) and `pip install argon2-cffi`.

```sh
bash tests/run_tests.sh                       # about 6 minutes
KDF_T=1 KDF_M=1024 bash tests/run_tests.sh    # with a tiny Argon2id setting: about 2 minutes
```

The character lists in `bilge_core.c` were generated by `gen_alphabets.py` and are frozen there. Running it with a Python that has different Unicode data changes them, and with them the format.

## What's where

- `bilge_core.c`, `bilge_core.h`: the engine (everything except the window), shared by every version.
- `bilge_gui.c`: the window on Linux, made with GTK 4.
- `bilge_win.c`, `bilge_win.rc`, `bilge_win.manifest`: the window on Windows, made with Windows' own controls, so Bilge for Windows is a single .exe.
- `bilge_mac.m`: the window on macOS, made with AppKit (Objective-C). `build-mac.sh` builds `Bilge.app`.
- `icons/`: the app icon (the same B as the Android app) and `make_icons.py`, which draws it.
- `android/`: the Android app.
- `argon2/`: the Argon2 reference code.
- `tests/`: the tests. `.github/workflows/macos.yml` also runs them on a Mac, and has the Mac app type the example above and check it gets the same encrypted line.

## Credits

- [Argon2](https://github.com/P-H-C/phc-winner-argon2) reference implementation (in `argon2/`) by Daniel Dinu, Dmitry Khovratovich, Jean-Philippe Aumasson and Samuel Neves, under CC0 1.0 or Apache 2.0. Argon2 was designed by Alex Biryukov, Daniel Dinu and Dmitry Khovratovich.
- [xoshiro256**](https://prng.di.unimi.it/) by David Blackman and Sebastiano Vigna, and splitmix64 by Sebastiano Vigna, both public domain.
- The B in the icon is drawn from [Liberation Serif](https://github.com/liberationfonts/liberation-fonts) (SIL Open Font License).
- The Linux window uses [GTK](https://gtk.org) (LGPL).

## License

Released under the [MIT License](LICENSE). The `argon2/` folder keeps its own license.

Copyright (c) 2026 [kyzenia](https://github.com/kyzenia)
