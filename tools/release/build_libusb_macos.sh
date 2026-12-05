#!/bin/sh
# libusb for macOS 15 / arm64, for SDL's HIDAPI driver: wired Xbox One / Series pads speak GIP, not
# HID, and macOS has no driver for them, so SDL talks to them over libusb (SDL 3.4.12 or newer).
# Homebrew's libusb targets the build Mac's macOS, so it is built here for the release floor.
# usage: build_libusb_macos.sh OUT_DIR   -> OUT_DIR/install/{lib/libusb-1.0.0.dylib,include,COPYING}
# The dylib's install name is @rpath/libusb-1.0.0.dylib: it ships next to librexruntime.dylib.
set -eu
V=1.0.30
OUT=$1
[ -f "$OUT/install/lib/libusb-1.0.0.dylib" ] && exit 0
mkdir -p "$OUT/src"
curl -sfL "https://github.com/libusb/libusb/releases/download/v$V/libusb-$V.tar.bz2" -o "$OUT/libusb-$V.tar.bz2"
tar xjf "$OUT/libusb-$V.tar.bz2" -C "$OUT/src"
(cd "$OUT/src/libusb-$V" &&
  ./configure --prefix="$OUT/install" --disable-static \
    CFLAGS="-mmacosx-version-min=15.0 -arch arm64 -O2" LDFLAGS="-mmacosx-version-min=15.0" >/dev/null &&
  make -j"${JOBS:-3}" >/dev/null && make install >/dev/null)
install_name_tool -id @rpath/libusb-1.0.0.dylib "$OUT/install/lib/libusb-1.0.0.dylib"
cp "$OUT/src/libusb-$V/COPYING" "$OUT/install/COPYING"
