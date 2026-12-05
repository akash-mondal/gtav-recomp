# v0.5.0 build sheet

v0.5.0 replaces the unpublished v0.4.0 (everything staged for 0.4.0 is in it). Same shape as
v0.3.0/v0.4.0 (`docs/RELEASE_v0.3.0.md`, `docs/RELEASE_v0.4.0.md`); the differences are below.
Branch `perf-linux` (it contains all of `issue-fixes`). Version strings set in 05d6176: Mac app
0.5.0 / 5, iPhone 0.5.0, Android 0.5.0 / versionCode 5.

**Nothing is published until the owner says Mac and Windows passed and says to ship** (no tag, no
push to `main`, no public release). The draft and its helper uploads are fine once the owner says go.

## Android alone first: `v0.5.0-android` (owner, 2026-11-23)

The owner asked on 11-23 to publish the standalone APK (no game code) as the 0.5 release without
waiting for Mac and Windows. That release is the tag `v0.5.0-android` on branch `max-perf`
(perf-linux + the multithreaded renderer + the Android CPU pass + the max-performance line), with
`GTAV.apk` and `gtav-recomp-src-v0.5.0-android.tar.xz`. `main` does not move and `Latest` stays on
v0.3.0 until the desktop packages ship; text: `docs/RELEASE_NOTES_v0.5.0-android.md`.

Checked for it on Linux and the S23 FE (results at the end of this file): the release APK
installed over the test build, the game built on the phone by the app, world reached, sound, the
phone settings menu, taint scan of the unpacked APK.

**The desktop and iPhone packages still wait for Mac and Windows**, and `max-perf` was never
compiled there. What it changes for them, on top of the list below:

1. Re-apply all patches: `rexglue-sdk-gtav-linux.patch` grew ~640 lines since a27ae72 (waits,
   thread names, the name lock, codegen for non-argument locals, the pch template),
   `plume-gtav.patch` ~300, `ffmpeg-gtav.patch` ~320 (XMA tables computed once). Rebuild the codegen
   tool and the runtime.
2. **All generated code changed again.** The manifest now also has `non_volatile_as_local`,
   `non_argument_as_local` and `skip_lr` with 66 `share_registers` functions, and
   `tools/release/expected.txt` has the gen lines for it (4548a94). Linux x86-64 and Android arm64
   build and run it; Windows x86-64 and Apple arm64 have not compiled it. Check 811/811, a boot and
   a long run-around before anything else.
3. Off on Windows, macOS and iOS by build or by default, until tested there (each is a switch):
   `REX_FP_SINGLE_MODE` (compile flag of the game code), `gtav_guest_irq_lock` (1 there),
   `gtav_fence_block_after_us` (-1 there), `guest_poll_patience_us` (Android only),
   `gtav_native_copy_resolves` and `gtav_android_record_cores` (Android only); the D3D call-count
   probes stay compiled in there (`GTAV_D3D_PROBES`).
4. On for everyone, so test it: several record threads and the single draw path
   (`docs/HANDOFF_MT_RENDERER_2026-11-22.md`), the SDK's wait changes (`posix_alertable_sleep`,
   `posix_wake_one`, `posix_wake_unlocked`: macOS and iOS use that file too),
   `xma_kick_wakes_worker` and the shared XMA tables (listen to cutscene speech and radio),
   game threads named by role, the thread-name lock.
5. iPhone: the settings menu has a new phone layout (`GTAV_MENU_PHONE` in `menu.cpp`, uses
   `touch::MenuButtonBottom`), checked on Android only. Build the shell and look at it.

## What changed for every platform

1. **Generated code changed.** `gtav/gtav_manifest.toml` now has `ctr_as_local`, `xer_as_local`,
   `cr_as_local` in `[entrypoint]`, and the SDK codegen (`rexglue-sdk-gtav-linux.patch`, as always the
   only SDK patch for all platforms) has the matching code. `tools/release/expected.txt` gen lines
   were regenerated (811 files, 405 changed). **Windows and Mac must rebuild `rexglue`/`rexgluerd`
   from the current patch**, or the install stops at "Checking the generated code". Determinism was
   checked: Linux x86-64 and Android arm64 codegen give the same 811 files byte for byte.
2. **Release compile inlines `__savegprlr/__restgprlr`** (`gtav/fs/gprlr_inline.h`, force-included
   into generated sources by `install.cpp Compile()` and `build_game_dll.py`) for Windows, Linux and
   Android targets; not Apple targets (Mach-O has no overridable alias). All three packagers copy
   `tools/game_dll/fs/gprlr_inline.h`. Windows: check a full install compiles (COFF uses the same
   `__attribute__((alias))` path the release pch already uses) and the game boots.
3. **Defaults uncapped:** `gtav_fps_limit` 0 and `gtav_native_vsync` false in code (the launchers
   already passed these). Vehicles uncapped too (`gtav_vehicle_30fps` false; menu option).
4. **Android builds the game on the phone.** The APK carries rexglue, clang, lld (LLVM 19.1.5),
   XenosRecomp and dxc (416fab6b) for arm64 Android plus `assets/kit.zip`
   (`tools/android/build_llvm.sh`, `build_dxc.sh`, `build_xr.sh`, `make_kit.sh`, `build_apk.sh`
   RELEASE=1). The desktop packages' `android/` folder is now just `GTAV.apk` + `LICENSES/`
   (`make_shell.sh`); the launchers' "Build for Android" / `--android` only says to install the APK.
   No code change needed on Windows/Mac for this: copy `android-v0.5.0.tar` from the draft.

## Order on the owner's go

1. **Linux** uploads `android-v0.5.0.tar` (dist/v0.5.0/android) to the draft and the source archive.
2. **Mac** reapplies the patch, rebuilds the SDK (codegen tool!), the Mac app and the iPhone shell,
   uploads `ios-shell-v0.5.0.tar`, builds `gtav-recomp-macos-arm64.zip` with both folders.
3. **Windows** reapplies the patch, rebuilds the SDK (rexgluerd!), `gtav_fast.exe`, the launcher,
   builds `gtav-recomp-windows-x64.zip` with both folders.
4. **Linux** finishes `gtav-recomp-linux-x64.tar.gz` with the iOS shell.
5. Each desktop: unattended install from the unpacked package (811/811 gen match, world reached),
   taint scan PASS. Android: the APK's on-phone install on the S23 FE.
6. Final assembly and publishing as in v0.4.0 step 5-6 (`RELEASE_NOTES_v0.5.0.md`).

## Linux status (this machine, 2026-11-22)

- Compat container build at 05d6176: runtime, rexglue, XenosRecomp, gtav_fast, launcher. Floors
  GLIBC 2.35 / GLIBCXX 3.4.32 (unchanged).
- Release-path check: release codegen (seeded partition) -> `build_game_dll.py` with the official
  LLVM 19.1.5 (407 files, 690 s on 6 jobs) -> `gtav_game.so` in a `make_release_linux.py --compat`
  folder: boots hidden, 3,600 shaders translated by the packaged XenosRecomp + dxc in ~2.5 min,
  7 min in the world, 0 failed shaders, no errors.
- Android tools on arm64 Android (Quest 3 used for the tool checks): clang/lld run; codegen
  811/811 identical to the PC (1,036 s as an adb process); one average generated file compiles in
  10 s / 133 MB; XenosRecomp + dxc output identical to the desktop's (HLSL and SPIR-V hashes).
  APK 173 MB (`dist/v0.5.0/android`).
- Left: full on-phone install + build + play on the S23 FE; package tarball after the iOS shell;
  unattended install from the unpacked tarball; `scan_release.sh` (include the APK's new tools).

## `v0.5.0-android`: what was checked (2026-11-23, Linux + S23 FE)

- **APK** `dist/v0.5.0/android/GTAV.apk` (`tools/android/make_shell.sh`, built at 51d0fea):
  180,475,225 bytes, SHA-256 0856e2fc8cfebc610b1af0ed52d3f3f9fe7ce3180ee8184de58cb6b7adfbe615,
  versionCode 5 / 0.5.0, not debuggable, shell `libgtav_fast.so` 0e816729..., signed with the same
  certificate as the 0.3.0 APK (SHA-256 3b070344...b33231b1), so it installs over it.
- **Game built on the phone by the app.** Release APK installed over the test build with the
  game stamp (`files/game.txt`) removed, which is what an update from 0.3.0 looks like to the
  app ("The game is not built yet. Press Install."). Codegen 4.5 minutes, "Generated code
  matches the reference build (811 files)", 406 files compiled 6 at a time and linked: 14 min
  48 s from the tap to the game's first log line, battery 40-42 C. The app started the game;
  open world reached. Log: the one known `gamecache:\data\gta5_cache_x.dat` line per boot,
  nothing else; the audio lines show the mix with no late frames.
- **Settings menu and touch buttons** checked on the phone with a test APK holding the same
  shell (same hash): screenshots, Advanced opened by a tap, the scroll bar dragged.
- **Not run again with this APK:** the copy and check of the disc images (`install.cpp` changed
  only in the compile flags since the on-phone install of 11-22), and no other phone model.
- **Taint scan** of the unpacked APK (kit.zip unpacked too, 744 files): against the standard
  sources (`scan_release.sh`, generated code of this manifest in `build/mp/gen_and`) plus a
  cross-built `libgtav_game.so`. Everything is short boilerplate runs except two findings, both
  against that library only: `libgtav_setup.so` 376 bytes and `libxenosrecomp_exe.so` 1,464 bytes,
  each inside the file's `.plt` section (arm64 jump stubs, `adrp x16 / ldr x17 / add x16 / br x17`
  per import; equal wherever two libraries' import tables sit at the same page offsets). No game
  content. Unpack the APK before scanning it: the scanner does not look into zip files.
- The standard scan alone (`scan_release.sh` on the unpacked APK, without the extra library):
  **PASS, 0 failing**.
- **Published** 2026-11-23 21:16 local: https://github.com/andrewnakas/gtav-recomp/releases/tag/v0.5.0-android,
  tag at 0b08506 (51d0fea + documentation), `Latest` left on v0.3.0 (the desktop packages are
  there), `main` not moved. Assets, both downloaded again and compared byte for byte:
  `GTAV.apk` 0856e2fc8cfebc610b1af0ed52d3f3f9fe7ce3180ee8184de58cb6b7adfbe615,
  `gtav-recomp-src-v0.5.0-android.tar.xz` f0b17693a2d4e19db1f0dad0f5e18281e8c4ad0fd9aa95cfe44aaedf9ce1cc9e
  (`TMPDIR` on a disk for `make_source_archive.sh`: `/tmp` is RAM here).
- The **draft `v0.5.0`** (not public, target `max-perf`) exists as the exchange point between the
  machines and holds `android-v0.5.0.tar` (`dist/v0.5.0/android`: that APK + `LICENSES/`). The
  Mac uploads `ios-shell-v0.5.0.tar` there (`docs/HANDOFF_MAC_2026-11-23.md`); then Linux can
  finish `gtav-recomp-linux-x64.tar.gz` (compat build at the release commit, package with the
  iOS shell, unattended install, scan).

## `v0.5.0-macos` (Mac, 2026-11-27)

The owner asked on 11-27 to ship the Mac package on its own (with the iPhone shell and the
Android app in it), as `v0.5.0-macos` like `v0.5.0-android`: `Latest` stays on v0.3.0 and `main`
does not move until Windows and Linux are ready. Text: `docs/RELEASE_NOTES_v0.5.0-macos.md`.

- **Built from `max-perf` at 5c433f3** (the iPhone speed work of 11-27 included; the tag adds
  documentation only) with `~/gtav05/rebuild_pkg5.sh` on the Mac: SDKs (mac-rel, ios-rel) as of
  the patch, the release trees of `tools/release/build_release_macos.sh`, the iPhone shell
  configured with `-DGTAV_D3D_PROBES=OFF` (its `interface/gtav_hooks.h` is 59 lines; the game
  library `--iphone` builds must match it), MoltenVK iOS taken from the 11-26 shell (the WD drive
  that held the xcframework failed).
- **`ios-shell-v0.5.0.tar` on the draft is the one for every package** (SHA-256 in the draft's
  text). Windows and Linux: download it and package with it; the iPhone builds of all three
  must use the identical `ios/` folder. It replaces nothing published.
- Checked: game started from the unzipped package, open world from a save, 45-57 fps hidden;
  taint scan PASS (0 failing; the same short boilerplate runs as the 11-26 package);
  `GTAV --iphone` from the package: 811 of 811 generated files match, 3,617 shaders, 0 failed,
  ipa built. The unattended disc install was not run again (the disc images were on the failed
  drive); the installer's Mac path has not changed since the 11-26 package, whose disc install
  passed.
- The taint scan needs about 3.5 GB of memory with its 64 MB chunks; on an 8 GB Mac under load
  it was run with `CHUNK = 16 << 20` in a copy of `taint_scan.py` (chunks overlap by one window,
  so the result does not depend on the chunk size).

### `v0.5.0-macos` files replaced (2026-11-27 evening)

The owner chose to replace the published files instead of a 0.5.1 (5 downloads by then): the
zip and the source archive were rebuilt from **`max-perf` at 483ffbe** (8771bee: waits on several
handles wake through `os_sync_wait_on_address` on Apple; 483ffbe: Mac defaults
`gtav_fence_block_after_us=200`, `gtav_guest_irq_lock=0`), and the tag moved to the commit that
adds this entry. The first zip was SHA-256 `04e2be3e…cb9a3` (tag then at c7c64ac).

- Same 1,392 files as the first zip; changed: `gtav_fast`, `librexruntime.dylib`, the iPhone
  shell's `gtav` and `librexruntime.dylib`, the iPhone `Info.plist` (build time), signatures.
  `android/GTAV.apk` unchanged.
- **New `ios-shell-v0.5.0.tar`** (draft, replaces the first one): Windows and Linux package with
  this one.
- Checked: game from the unzipped package, open world from a save, 52-55 fps hidden; taint scan
  PASS (same findings as the first zip); `GTAV --iphone` from the package: 811 of 811, 3,617
  shaders, 0 failed. That ipa's `gtav_game.dylib` and shaders are byte-identical to the first
  zip's; its runtime, GPU plugin and MoltenVK are identical (signatures and symbols removed) to
  `GTAV_mw_1127.ipa`, the test build run on the 13 mini, and its `gtav` differs from that one only
  by the version string (`v0.5.0-macos-2-g483ffbe` against `-dirty`).

## Linux package (2026-11-27 evening, on the draft)

`gtav-recomp-linux-x64.tar.gz`, built on the 4050 from **`max-perf` at 16c88af** (483ffbe's code:
the multi-wait refactor and the Apple wake-up of 8771bee; plus the packager without
`libTracyClient.so`, issue #18). 212,766,448 bytes, SHA-256
`1a404cee0db7f3886cea4f25e7cd4c29c7c6cf0bbcd1230eac97b105814765fb`; 811 files, 623 MB unpacked.

- Compat container build (`tools/release/compat/build.sh`). The first try failed to link `rexglue`:
  the SDK's static libraries in `out/linux-amd64/Release` (SDL3, glslang) had been built natively
  on 11-17 against glibc 2.39 (`__isoc23_strtol` and friends) and the container's ninja took them
  as current. Moved aside (`~/gtav-logs/native_a_1127`) and rebuilt in the container. Floors after:
  GLIBC 2.35 / GLIBCXX 3.4.32 for every shipped binary (XenosRecomp unchanged since 11-11).
- Packaged with `--compat --llvm build/llvm-19.1.5-rel` (official LLVM 19.1.5), `--ios
  dist/v0.5.0/ios` (the draft's `ios-shell-v0.5.0.tar`, `5c8eb910…`; the package's `ios/` is
  identical to it) and `--android dist/v0.5.0/android` (`GTAV.apk` 0856e2fc…, unchanged).
  `--licenses` needs a folder with `LLVM.txt`, `DirectXShaderCompiler.txt` and
  `third_party/GPL-3.0.txt` (`dist/v0.5.0/licenses`, made from the android LICENSES + the repo's
  LICENSE).
- Unattended install from the unpacked tarball (Toshiba, `gtav-install-0500`, disc images and TU27
  from `gtav-rex/game`, `GTAV_JOBS=4` on a busy machine): copy and check, codegen, "Generated code
  matches the reference build (811 files)", 407 files compiled, `gtav_game.so` linked, exit 0
  (42 minutes, 18:21-19:03).
- Boot from that install through the launcher, hidden and muted, A pressed for the first 4
  minutes (no save on a fresh install): the new game's prologue reached, picture checked on
  screenshots, 60-100 fps in the prologue on the RTX 4050 laptop while other work ran
  on it. Log: only the known stub and long-wait lines.
- Taint scan (`scan_release.sh`) of the tarball unpacked again, against the TU27 image,
  `default.xexp`, `update.rpf`, the generated code of this manifest (811/811 against
  `expected.txt`, copied from the Mac to `~/gtav-e2e-linux-cg/generated/default`), the repo's
  shader and census outputs, and the test install's `data/spirv` and `data/shader_cache`: **PASS,
  0 failing**. Short runs only: `rexglue` 112 B (codegen templates), `librexruntime.so` 72 B (a
  table of 16-bit counting numbers in `.lrodata`), `gtav_fast` 32 B (SPIR-V preamble),
  `clang++` 24 B, `gprlr_inline.h` 16 B. The APK inside is the one scanned unpacked on 11-23.
- Uploaded to the draft `v0.5.0` from the 4050, downloaded again on the Mac: byte-identical.
- **Repackaged the same evening with the player README of a17e4f4** (its Android section still
  described the PC-built pack; all three READMEs fixed). Same binaries, only `README.txt` differs
  (`diff -rq` against the first folder). New tarball 212,766,975 bytes, SHA-256
  `ee5c82779917a92f069dadfbdc888f7466170f978b3c853f19ec4218c77d9ed4`; scanned again unpacked:
  PASS, same findings. Replaced on the draft (`--clobber`), downloaded again: byte-identical. The
  first tarball (`1a404cee…`) is kept on the 4050 as `dist/v0.5.0/gtav-recomp-linux-x64.16c88af*`.
  The published Mac zip still has the old Android text in its README (its release notes are right).

Left for 0.5.0: the Windows package (the 4050 rebooted into Windows: patch at 16c88af, SDK with
`rexgluerd`, `gtav_fast.exe`, launcher, `make_release.py` with the draft's `ios-shell` and
`android` tars, unattended install, `scan_release.cmd`), then the source archive and the final
notes (`RELEASE_NOTES_v0.5.0.md`).

## One release: `v0.5.0` (owner, 2026-11-27 night; Linux session on the 4050)

The owner asked on 11-27 (after the Mac shipped `v0.5.0-macos` and the iPhone shell) to get Linux
onto 0.5 with the iPhone shell and to squash the 0.5 releases into one. The Linux tarball was
already on the draft (section above). Added here:

- **Tarball checked again:** the draft's `gtav-recomp-linux-x64.tar.gz` (GitHub digest
  `ee5c8277…`) is the local file; unpacked it equals `dist/v0.5.0/gtav-recomp-linux-x64`
  (811 files), its `ios/` equals the draft's `ios-shell-v0.5.0.tar` (`5c8eb910…`) and its
  `android/GTAV.apk` is `0856e2fc…`. The test install on the Toshiba differs from it only in
  `README.txt` (and what the install made).
- **Build for iPhone from the Linux package with the new shell** (`GTAV_JOBS=4 ./gtav_launcher
  --iphone` in the test install, 23:14-23:38, 24 minutes on a loaded machine): codegen, "Generated
  code matches the reference build (811 files)", 406 files compiled in 525 s, `gtav_game.dylib`
  linked (84 MB, arm64 Mach-O), 3,617 shaders translated, 0 failed, `iphone/GTAV.ipa` 162 MB
  (3,678 files). The app's `gtav`, `librexruntime.dylib`, `librexgpu-xenos.dylib`,
  `libMoltenVK.dylib` and `Info.plist` are the shell's files byte for byte. Of the game library's
  366 imports (llvm-nm), 362 are exported by those three shell binaries; the other four are
  libSystem's (`bzero`, `memcpy`, `log2f`, `dyld_stub_binder`). Not run on a phone here: the Mac
  ran its own build of the same shell.
- **Open world from an old save** (the "copy your old `data/user`" update path): the dev
  install's save folder copied into the test install's `data/user`, the game started through the
  launcher, hidden and muted. Save loaded, open world at Vespucci Beach, picture checked on
  screenshots, 8.5 minutes, log: only the known `gamecache:\data\gta5_cache_x.dat` line.
  Frame rate: 500+ fps in the loading screens, then stretches of about 90 fps (86 of 145 reports,
  about 2,100 draws a frame) and stretches of about 25 fps. The slow stretches are the machine:
  load average 24-37 from other sessions with the game at nice 10 (`memgate`); the dev build of
  51d0fea run the same way right after gave a median of 25 fps with the same signs (20-30
  thousand fence-copied draws and 1-2 s of guest waiting per 300 frames). No clean frame-rate
  number for Linux from this night.
- **Android issues filed against the published APK**, listed as known issues in the notes and
  not fixed: #48 (Galaxy S22, Android 14: the on-phone link stops with "Pointer tag was
  truncated") and #59 (Mali-G615: no `vertexPipelineStoresAndAtomics`, the renderer refuses the
  device).

### What `v0.5.0` holds

Tag `v0.5.0` on `max-perf` (documentation only after a17e4f4). Assets:

- `gtav-recomp-linux-x64.tar.gz` (`ee5c8277…`, built at 16c88af, README of a17e4f4)
- `gtav-recomp-macos-arm64.zip` (`1af843a4…`, built at 483ffbe; the file of `v0.5.0-macos`)
- `GTAV.apk` (`0856e2fc…`, built at 51d0fea; the file of `v0.5.0-android`)
- `gtav-recomp-src-v0.5.0.tar.xz`: source at the tag. Since the Mac's tag (6eb66e7 = 483ffbe's
  code) only the Linux packager, the player READMEs and documentation changed, so it is the
  source of the Linux tarball and the Mac zip.
- `gtav-recomp-src-v0.5.0-android.tar.xz` (`f0b17693…`, unchanged): the source of the APK, whose
  code is older (51d0fea).

The exchange files `android-v0.5.0.tar` and `ios-shell-v0.5.0.tar` are not in the published
release. Copies for the Windows build: `gtav-0.5.0-windows-inputs/` on the Toshiba drive (exFAT,
readable from Windows; SHA-256 `736d3ff3…` and `5c8eb910…`), and the same two folders are
`android/` and `ios/` inside the Linux tarball.

The separate releases `v0.5.0-android` and `v0.5.0-macos` are removed (their git tags stay: the
build sheet and the source archives name them). Text: `docs/RELEASE_NOTES_v0.5.0.md`; the two
older notes files are kept with a line on top. `Latest` stays on v0.3.0 and `main` does not move
while there is no Windows package of 0.5.0 (the owner can move both).

**Windows, still to do** (the 4050 in Windows, on the owner's go): patch at 16c88af or later, SDK
with `rexgluerd`, `gtav_fast.exe`, launcher, `make_release.py` with the `ios` and `android`
folders above, unattended install, `scan_release.cmd`; then upload
`gtav-recomp-windows-x64.zip` to the published `v0.5.0`, add it to the notes (table, checks,
checksum, the Windows lines of the earlier draft of the notes at 7c881e2), and move `Latest`.

### Published (2026-11-28 00:04 local)

https://github.com/andrewnakas/gtav-recomp/releases/tag/v0.5.0, title "v0.5.0: Linux, Mac, iPhone
and Android", tag `v0.5.0` at 24a19cc, not marked `Latest` (v0.3.0 keeps it), `main` not moved.
The draft that served as the exchange point became this release. Assets as GitHub reports them
(size, SHA-256), each download link answering:

```
212766975  ee5c82779917a92f069dadfbdc888f7466170f978b3c853f19ec4218c77d9ed4  gtav-recomp-linux-x64.tar.gz
195470178  1af843a4f5ac5cab9d50181ba98414534d9b9c5548bfb63fd8e26468476f2cd6  gtav-recomp-macos-arm64.zip
180475225  0856e2fc8cfebc610b1af0ed52d3f3f9fe7ce3180ee8184de58cb6b7adfbe615  GTAV.apk
134023140  5148dfbfbfdef2740dd7723980e056309f332d74dac5ab20b6f60c96fe1d15e0  gtav-recomp-src-v0.5.0.tar.xz
133980288  f0b17693a2d4e19db1f0dad0f5e18281e8c4ad0fd9aa95cfe44aaedf9ce1cc9e  gtav-recomp-src-v0.5.0-android.tar.xz
```

- `gtav-recomp-src-v0.5.0.tar.xz` (`make_source_archive.sh` at the tag, SDK f5337cd,
  XenosRecomp 990d03b, plume 0ce184b): the same file list as the Android archive plus one notes
  file. Compared file by file with the Mac release's `gtav-recomp-src-v0.5.0-macos.tar.xz`
  (`fdaa8ed8…`, downloaded before that release was removed): the same 22,831 files (the Mac's
  archive also holds one `._` metadata entry per file), 9 of them different: `SOURCE.txt`, four
  documentation files, the three player READMEs and `make_release_linux.py`. So it is the source
  of the Mac zip too.
- Removed after `v0.5.0` was checked: the releases `v0.5.0-android` (APK 1,511 downloads, source
  377) and `v0.5.0-macos` (zip 32, source 12). Their tags stay, so the old page links show a bare
  tag page; the old direct download links (`…/download/v0.5.0-android/GTAV.apk`) no longer work.
  Their published texts are `docs/RELEASE_NOTES_v0.5.0-android.md` and `-macos.md`.
- The test install on the Toshiba (`gtav-install-0500`) now also holds `iphone/` (the ipa built
  here) and the dev save in `data/user/B13EBABEBABEBABE`.


## Windows package (2026-12-04, the 4050 in Windows)

Built from **`max-perf` at 578783a** = b19aee5 (483ffbe's code + documentation) plus two
Windows-only fixes the branch needed on its first Windows compile:

- 723a599 `byteswap_simd.h`: `__builtin_cpu_supports("avx2")` needs compiler-rt's `__cpu_model`,
  which clang-cl/lld-link do not link (`gtav.exe`: undefined symbol `__cpu_model`). Windows asks
  CPUID/XGETBV directly; other platforms keep the builtin.
- 578783a `gtav/fs/fs_crt.cpp`: the register-to-local codegen gives some functions frames over a
  page, so clang emits `__chkstk` calls and the freestanding `gtav_game.dll` failed to link at the
  end of the player's install (`lld-link: undefined symbol: __chkstk`). Defined there, the same
  page-probe routine as compiler-rt's x86_64 `chkstk.S`.

Steps and traps on this machine:

- Patches re-applied on clean trees (SDK f5337cd, XenosRecomp 990d03b, plume 0ce184b). The SDK's
  `thirdparty/sdl3` and `thirdparty/FFmpeg` were checked out with CRLF, so `sdl3-gtav.patch` and
  `ffmpeg-gtav.patch` did not apply: the files they touch were converted to LF first. Old diffs
  saved in `backups/pre-v050-win`.
- The SDK build tree had `REXGLUE_ENABLE_TRACY=ON` (the packager refuses Tracy, #18): reconfigured
  OFF, then `build_sdk.cmd`. The install step still leaves the Nov 1 `rexgluerd.exe` in
  `out/install/win-amd64/bin`: copied from `out/win-amd64/RelWithDebInfo` by hand (old one kept as
  `.bak_1101`), and the fresh `rexruntimerd.dll` / `rexgpu-xenosrd.dll` copied into `build-dll`.
- Codegen in the repo with the new tool: 811/811 against `tools/release/expected.txt`.
- `make_release.py` from vcvars64 with `--llvm backups/relinputs/llvm --licenses
  backups/relinputs/licenses --ios dist/v0.5.0/ios/ios --android dist/v0.5.0/android/android`
  (both unpacked from `gtav-0.5.0-windows-inputs`: `5c8eb910…` and `736d3ff3…`, APK `0856e2fc…`).
  824 files; VC++ runtime app-local; no `TracyClient*.dll`.
- Unattended install from the unzipped package (`E:\gtav-install-0500-win`, `GTAV_JOBS=6`): copy and
  check, "Generated code matches the reference build (811 files)", 407 files compiled,
  `gtav_game.dll` linked (first try stopped there on `__chkstk`; the second, with the fix in the
  package's `fs_crt.cpp`, passed). The final zip's 824 files are byte-identical to that install's.
- Boot from that install (the launcher's arguments plus hidden, muted, A tapped every 2 s): new
  game, prologue reached, frame dump of frame 40000 checked (bank interior, lit, HUD), median
  ~165 fps, about 1,000 draws a frame, 10 minutes in two runs, no crash. Log: only the known stubs
  and long-wait lines.
- `gtav_launcher.exe --iphone` from that install: 811/811, 406 files in 219 s, `gtav_game.dylib`
  linked, 3,617 shaders translated, 0 failed, `iphone/GTAV.ipa` 161,711,470 bytes. Not run on a
  phone.
- Taint scan (`taint_scan.py` with `scan_release.cmd`'s sources and controls, plus the install's
  `data/spirv` and the 3,617 shader microcode `.bin` files from its `shader_cache`): **PASS, 0
  failing**; short runs only (rexgluerd 112 B codegen templates, rexruntimerd 72 B counting table,
  gtav_fast 32 B SPIR-V preamble, clang++ 40 B, vcruntime 16 B). Adding the `shader_cache` `.hlsl`
  files as a source fails it falsely: every translated `.hlsl` begins with `tools/shader_common.h`
  verbatim and carries XenosRecomp's own template lines.
- Source archive `gtav-recomp-src-v0.5.0-windows.tar.xz`: `make_source_archive.sh` cannot run on
  Windows (MoltenVK's symlinks do not extract on exFAT), so it is the published
  `gtav-recomp-src-v0.5.0.tar.xz` streamed through Python with `gtav-recomp/` replaced by
  `git archive 578783a` and `SOURCE.txt` naming that commit (same SDK, XenosRecomp, plume).

```
156271169  fa01ec56916615bfc1ce860fd344928592c47a95cea5e4bad1cb9ff2d8d4613b  gtav-recomp-windows-x64.zip
131203132  7bc234ae0b5f64b3b6862ecc9c32fa3797c3e127d7ce4a1e63a057939bf90f66  gtav-recomp-src-v0.5.0-windows.tar.xz
```
