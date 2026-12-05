# v0.6.0 build sheet (Linux first: `v0.6.0-linux`)

Owner, 2026-12-04 night: "fix issues and push this Linux build to spearhead a new .6 release",
and "make sure these changes and PRs don't affect perf". Built on the 4050 laptop (Linux).
Windows, Mac and iPhone stay on v0.5.0 (Latest) until their packages are built there.

## What is in it (branch `max-perf` at the tag)

- Community PRs merged: #85 (game clock carry, Mission Failed above 30 fps), #86 (Ctrl+Cmd/Super
  releases the mouse), #87 (macOS wired Xbox pads, Mac packager), #76 (XenosRecomp co-issued
  scalar/vector reads, horizon band #26), #80 (resolve-copy endian for half4 vertex fetches: sun
  tiles, rain; constant-array widening), #77 (Apple pipeline warm-up), #78 (phone AA setting).
- By hand: #75's XenosRecomp hunk (pixel float constants to c255) + `gtav_native_fetch_resolves`
  off by default (its endian half is #80's); #54's map R8 writeback (010bd3b only: its other two
  commits are 0.5.0's sampler fix and buffer budget); #53's BC1 portrait path (8714d7b), now on
  every desktop build.
- Ours: SPIR-V folder stamp (`spirv_stamp.h`, `data/spirv/translation.txt`: installs translate
  their shaders again after a translation change; bump `kSpirvStamp` with every
  xenosrecomp-gtav.patch / constant_array_fix.h change); Mali (#59: SDK cvar
  `vulkan_require_vertex_pipeline_stores_and_atomics`, off on Android;
  `REX_VULKAN_HIDE_VERTEX_STORES=1` hides the feature for tests); phone FPS counter in the safe
  area (#41); Windows launcher DPI scaling (#40, cross-compiled with clang-cl only).
- Not merged: #79 (asked to split: one squashed commit, re-adds Tracy (#18), bundles a compiled
  game script); #51 closed (in since 6fef3f8).
- Pins unchanged: SDK f5337cd, XenosRecomp 990d03b, plume 0ce184b (+ the patches here).
  `tools/release/expected.txt` unchanged: the game code generation is the same as 0.5.0's.

## Performance (A/B against v0.5.0)

Rig `~/gtav-ab`: A = the v0.5.0 test install's runtime (gtav_fast, librexruntime, librexgpu-xenos,
XenosRecomp), B = this release's (compat container); same `gtav_game.so`, game data and save
(Vespucci), hidden, muted, uncapped, RTX 4050. Alternating runs of 5-6 min, 5 per side.

| | v0.5.0 | v0.6.0 |
|---|---|---|
| render thread per draw (record ms / draws) | 2.30-2.61 us, mean 2.48 | 2.41-2.78 us, mean 2.53 (2.47 without the 2,100-draw run) |
| GPU frame | mean 4.67 ms | mean 4.79 ms (sun light and shadows now shaded) |
| fps (median per run) | 118-141 | 130-145 |

No measurable cost. The views differed per run (the idle camera wanders), so fps alone is not a
clean comparison; per-draw CPU and GPU time are. Same street from both (runs ab2_A2 / ab2_B3):
v0.5.0 flat ambient, v0.6.0 direct sun with pole shadows.

## Checks

- `[clock]` lines (#85): game timer +16,951 ms in 16,912 ms real at ~175 fps (1.4 s carried per
  3,000 frames); before, the clocks lost ~8 %.
- Runtime log over the warm-up and A/B runs: only the known stub / long-wait / gamecache lines.
- First start with an empty `data/spirv`: 3,329 shaders translated by the new XenosRecomp within
  the first minute, no failures.
- Pause menu (#23), same save and input: v0.5.0 scrambled blocks, v0.6.0 Franklin's face (3 of 3
  runs); an earlier save with no headshot yet is an empty box in both. #23 closed.
- Windows launcher cross-compiled (clang-cl, ~/winsdk); Android `renderer.cpp` compiled with the
  phone FPS-counter code.

## Linux package

`gtav-recomp-linux-x64.tar.gz`: 212,871,391 bytes, SHA-256
`4a39edc429d96e6bf7fb452fbe0283313eea6c72e9b1b7921ce3b9a2a154f89f`; 811 files, 623 MB unpacked.
Compat container (`tools/release/compat/build.sh`, build id `v0.6.0-linux`), packaged with
`--compat --llvm build/llvm-19.1.5-rel --licenses dist/v0.5.0/licenses --ios dist/v0.5.0/ios
--android dist/v0.6.0/android`. Floors GLIBC 2.35 / GLIBCXX 3.4.32. The `ios/` folder is the
0.5.0 iPhone shell (the Mac builds the 0.6.0 one); an iPhone build from this package pairs that
shell with 0.6.0's shader translation.

## APK

`GTAV.apk` 180,622,681 bytes, SHA-256
`4ad1217592f56ce0c75e181c0c40d241c7fc82fafead2568c014f53c04fdd5f2`, versionCode 6 / 0.6.0
(`build_sdk.sh`, `build_xr.sh`, `build/android-dll`, `make_shell.sh`). Not run on a phone here:
no phone connected; the Mali change is untested on a Mali GPU.

## Taint scans

`scan_release.sh` of the unpacked package folder and of the unpacked APK (kit.zip unpacked too,
740 files), with the A/B runs' `spirv` and `shader_cache` as extra sources: **PASS, 0 failing**
both. Short runs only, as 0.5.0: rexglue 112 B (codegen templates), libgtav_fast / gtav_fast
32 B (SPIR-V preamble), librexruntime 72 B, clang++ 24 B, gprlr_inline.h 16 B.

## Install from the tarball (Toshiba `gtav-install-0600`)

- Unattended `./gtav_launcher --cli --setup DISC1 DISC2 TU` (`GTAV_JOBS=4`, 23:36-00:01): copy
  and check ("All files match the known good dump"), codegen, "Generated code matches the
  reference build (811 files)", 407 files compiled in 202 s, `gtav_game.so` linked, "Done".
- **Found there and fixed before publishing:** the first package's SPIR-V stamp check ran in the
  backend's init, after the game had already translated its first shaders: it deleted them while
  they were listed as present, and every later frame was shown with draws missing (a fresh
  install sat on a ~41-draw frame; the A/B runs had not seen it because B's folder was already
  stamped). Fixed in f536bad (check once at the start of the shader intake), tag moved, the
  runtime, APK and tarball rebuilt (checksums above are the rebuilt ones), the install updated by
  unpacking the new tarball over it.
- Boot through the launcher, hidden and muted, A every 3 s (no save: new game), two ways:
  empty `data/spirv` (fresh install): prologue bank rendered, 0 frames with missing draws,
  3,667 shaders translated, stamp written, ~180 fps; v0.5.0's `data/spirv` (3,666 files, no
  stamp, the update case): "shaders from an older translation removed" 30 ms before the first
  new shader, 1 frame with a missing draw at start, ~177 fps.
- Taint scans repeated on the rebuilt package and APK (with the install's new `data/spirv` and
  `shader_cache` as sources): **PASS, 0 failing** both, the same short runs.
- Source archive `gtav-recomp-src-v0.6.0.tar.xz` at the moved tag, SHA-256
  `4cd607bec5a17b9d67b1b2d22174e4abf847536af761c318c30af37499555062`.
