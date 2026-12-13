#!/bin/sh
# Builds Bilge for macOS: Bilge.app, a native Mac window around the same
# engine (bilge_core.c) as the other versions. It runs on macOS 11 (Big Sur)
# and later, on Apple silicon and Intel Macs (one "universal" app).
#
# You need Apple's command line tools (xcode-select --install), nothing else:
#   sh build-mac.sh          -> build/Bilge.app and dist/bilge-macos.zip
#   sh build-mac.sh test     -> build/test/Bilge.app, a build that drives its
#                               own window once and quits (used by the tests
#                               on GitHub; see .github/workflows/macos.yml)
#
# The app is signed "ad hoc" (no Apple developer account), so macOS asks you
# to allow it once: see the README.
#
# CC, ARCHS (default "arm64 x86_64") and EXTRA (more compiler options) can be
# set if needed.
set -e
cd "$(dirname "$0")"

version=$(sed -n 's/^#define BILGE_VERSION "\([^"]*\)".*/\1/p' bilge_core.h)
[ -n "$version" ] || { echo "Couldn't find BILGE_VERSION in bilge_core.h" >&2; exit 1; }

if [ "${1:-}" = test ]; then
    app=build/test/Bilge.app
    flags=-DBILGE_UI_TEST
else
    app=build/Bilge.app
    flags=
fi
arch_flags=
for a in ${ARCHS:-arm64 x86_64}; do arch_flags="$arch_flags -arch $a"; done

rm -rf "$app"
mkdir -p "$app/Contents/MacOS" "$app/Contents/Resources"

${CC:-clang} -O2 -Wall -Wextra -fobjc-arc -mmacosx-version-min=11.0 $arch_flags $flags $EXTRA \
    -DARGON2_NO_THREADS -I. -Iargon2 \
    -o "$app/Contents/MacOS/Bilge" bilge_mac.m bilge_core.c \
    argon2/argon2.c argon2/core.c argon2/ref.c argon2/thread.c argon2/encoding.c argon2/blake2/blake2b.c \
    -framework Cocoa
strip -x "$app/Contents/MacOS/Bilge" 2>/dev/null || true

cp icons/bilge.icns "$app/Contents/Resources/Bilge.icns"
cat > "$app/Contents/Info.plist" <<EOF
<?xml version="1.0" encoding="UTF-8"?>
<!DOCTYPE plist PUBLIC "-//Apple//DTD PLIST 1.0//EN" "http://www.apple.com/DTDs/PropertyList-1.0.dtd">
<plist version="1.0">
<dict>
    <key>CFBundleDevelopmentRegion</key>     <string>en</string>
    <key>CFBundleExecutable</key>            <string>Bilge</string>
    <key>CFBundleIconFile</key>              <string>Bilge</string>
    <key>CFBundleIdentifier</key>            <string>io.github.kyzenia.Bilge</string>
    <key>CFBundleInfoDictionaryVersion</key> <string>6.0</string>
    <key>CFBundleName</key>                  <string>Bilge</string>
    <key>CFBundleDisplayName</key>           <string>Bilge</string>
    <key>CFBundlePackageType</key>           <string>APPL</string>
    <key>CFBundleShortVersionString</key>    <string>$version</string>
    <key>CFBundleVersion</key>               <string>$version</string>
    <key>LSMinimumSystemVersion</key>        <string>11.0</string>
    <key>LSApplicationCategoryType</key>     <string>public.app-category.utilities</string>
    <key>NSHighResolutionCapable</key>       <true/>
    <key>NSSupportsAutomaticTermination</key><false/>
    <key>NSSupportsSuddenTermination</key>   <false/>
    <key>NSHumanReadableCopyright</key>      <string>© 2026 kyzenia. MIT License.</string>
</dict>
</plist>
EOF
plutil -lint "$app/Contents/Info.plist" > /dev/null

# "Ad hoc" signature: no developer account needed. Apple silicon Macs only
# run signed programs, and this also seals the app's files.
codesign --force --sign - "$app"
echo "Built $app (version $version)"

if [ -z "$flags" ]; then
    mkdir -p dist
    rm -f dist/bilge-macos.zip
    ditto -c -k --sequesterRsrc --keepParent "$app" dist/bilge-macos.zip
    echo "Made dist/bilge-macos.zip"
fi
