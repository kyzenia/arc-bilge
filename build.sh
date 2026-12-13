#!/bin/sh
# Builds Bilge's window app. You need a C compiler and GTK 4; the Argon2
# reference code in argon2/ is compiled in.
#
#   Linux (Debian, Ubuntu):  sudo apt install gcc pkg-config libgtk-4-dev
#   Linux (Fedora):          sudo dnf install gcc pkgconf gtk4-devel
#   then:                    sh build.sh               -> ./bilge
#
#   Windows: in the "MSYS2 UCRT64" shell (https://www.msys2.org):
#     pacman -S mingw-w64-ucrt-x86_64-gcc mingw-w64-ucrt-x86_64-gtk4 mingw-w64-ucrt-x86_64-pkgconf
#     sh build.sh                                      -> bilge.exe
#     sh package-windows.sh                            -> dist/Bilge, a folder you can share
#
# CC, PKG_CONFIG, GLIB_COMPILE_RESOURCES, WINDRES, OUT and EXTRA (more
# compiler options) can be set if needed.
set -e
cd "$(dirname "$0")"
case "${OS:-}:$(uname -s)" in
    Windows_NT:*|*:MINGW*|*:MSYS*|*:UCRT64*|*:CLANG64*|*:CYGWIN*)
        out=${OUT:-bilge.exe}
        gui=-mwindows ;;       # a window app: no console window next to it
    *)
        out=${OUT:-bilge}
        gui= ;;
esac
pc=${PKG_CONFIG:-pkg-config}

# The app icon goes inside the program: as a GTK resource (the window's
# icon), and on Windows also as the icon of bilge.exe itself.
tmp=$(mktemp -d)
trap 'rm -rf "$tmp"' EXIT
${GLIB_COMPILE_RESOURCES:-glib-compile-resources} --sourcedir=icons --generate-source \
    --target="$tmp/resources.c" icons/bilge.gresource.xml
icon=
if [ -n "$gui" ]; then
    ${WINDRES:-windres} -I icons icons/bilge.rc -O coff -o "$tmp/icon.o"
    icon="$tmp/icon.o"
fi

${CC:-gcc} -O2 -s -Wall -Wextra $EXTRA -DARGON2_NO_THREADS -I. -Iargon2 $($pc --cflags gtk4) $gui \
    -o "$out" bilge_gui.c bilge_core.c "$tmp/resources.c" $icon \
    argon2/argon2.c argon2/core.c argon2/ref.c argon2/thread.c argon2/encoding.c argon2/blake2/blake2b.c \
    $($pc --libs gtk4)
echo "Built $out"
