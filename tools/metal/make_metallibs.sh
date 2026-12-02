#!/bin/bash
# Precompiled shaders for the native renderer on Metal (--gtav_native_api=metal): every game shader
# in a SPIR-V folder translated as the renderer would (gtav_msl, metal_shaders.cpp) and compiled to
# <key>.metallib, which the renderer then loads instead of translating and compiling on the device
# (on an iPhone, minutes for a first launch). Needs Xcode's Metal toolchain
# (xcodebuild -downloadComponent MetalToolchain). Output: copy to metallib/ next to the executable
# (iPhone: next to spirv_metal in the app or its Documents).
#   tools/metal/make_metallibs.sh macos|ios <spirv dir> <out dir> [jobs]
set -euo pipefail
R="$(cd "$(dirname "$0")/../.." && pwd)"
PLATFORM=$1 SPIRV=$2 OUT=$3 JOBS=${4:-8}
BUILD=${GTAV_BUILD:-$R/build/release-mac/gtav-fast}
case $PLATFORM in
  macos) TOOL=$BUILD/gtav_msl; TARGET=air64-apple-macos15.0; SDK=macosx ;;
  ios) TOOL=$BUILD/gtav_msl_ios; TARGET=air64-apple-ios18.0; SDK=iphoneos ;;
  *) echo "platform: macos or ios"; exit 2 ;;
esac
cmake --build "$BUILD" --target "$(basename "$TOOL")" >/dev/null
mkdir -p "$OUT"
WORK=$(mktemp -d); trap 'rm -rf "$WORK"' EXIT
one() {
  spv=$1; n=$(basename "$spv" .spv)
  key=$("$TOOL" "$spv" main "$WORK/$n.metal") || { echo "translate fail $n"; return 0; }
  [ -s "$OUT/$key.metallib" ] && { rm -f "$WORK/$n.metal"; return 0; }
  xcrun -sdk $SDK metal -target $TARGET -std=metal3.0 -c "$WORK/$n.metal" -o "$WORK/$n.air" 2>"$WORK/$n.err" &&
    xcrun -sdk $SDK metallib "$WORK/$n.air" -o "$OUT/$key.metallib" 2>>"$WORK/$n.err" ||
    { echo "compile fail $n: $(head -c 300 "$WORK/$n.err")"; }
  rm -f "$WORK/$n.metal" "$WORK/$n.air" "$WORK/$n.err"
}
export -f one; export TOOL OUT WORK SDK TARGET
find "$SPIRV" -maxdepth 1 -name '*.spv' -print0 | xargs -0 -P "$JOBS" -n 1 bash -c 'one "$1"' _
echo "metallib: $(ls "$OUT" | grep -c '\.metallib$') files in $OUT"
