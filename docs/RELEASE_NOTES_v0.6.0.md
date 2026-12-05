**GTA V on Linux from your own Xbox 360 copy: 0.6.0, Linux first.**

0.6.0 starts on Linux, with an Android APK (`GTAV.apk`, also in the package's `android/`
folder). Windows, Mac and the iPhone stay on [0.5.0](https://github.com/andrewnakas/gtav-recomp/releases/tag/v0.5.0)
until their 0.6.0 packages are built and tested there (the fixes below are in shared code and
come with them).

| your device | download (below, under *Assets*) |
|---|---|
| Linux x64 (glibc 2.35 and GLIBCXX 3.4.32, e.g. Ubuntu 24.04) | `gtav-recomp-linux-x64.tar.gz` |
| Android phone | `GTAV.apk` |

> **No game is included.** No Rockstar Games or Microsoft code, data or shaders are in these
> downloads. You bring your own Xbox 360 discs and title update, and everything made from them is
> made on your own computer or phone.

> [!WARNING]
> **What you build is for your devices only. Never share it.** Everything made from your discs is
> Rockstar Games' copyrighted work. The GPL covers only this project's code; follow the
> [rules for forks and downstream releases](https://github.com/andrewnakas/gtav-recomp#keeping-it-clean-rules-for-forks-and-downstream-releases).

---

## Install and update

Same as 0.5.0 (see its [release notes](https://github.com/andrewnakas/gtav-recomp/releases/tag/v0.5.0)
for the full steps and requirements).

- **Linux, new:** `tar xf gtav-recomp-linux-x64.tar.gz`, open `gtav_launcher`, choose Disc 1,
  Disc 2 and the title update, **Install**, then **Play**.
- **Linux, from 0.5.0:** set up 0.6.0 in a new folder and copy your old `data/user` folder into it
  (your saves). Or unpack 0.6.0 over the 0.5.0 folder: your installed game is kept, and the first
  start translates the game's shaders again (a few minutes, once), because 0.6.0 translates them
  differently.
- **Android:** install `GTAV.apk` over the old app. Shaders are translated again on the first
  start (the first minutes are slower).

## Fixed

- **Sunlight and sun shadows (#62):** outdoors had only ambient light and nothing cast a shadow.
  Two shader translation bugs: pixel shader constants stopped at c224 (Xenos has 256; the sun's
  direction and colour sit at c224-c226), and the lighting tiles were read with their halves
  swapped. Falling rain was missing for the same byte-order reason. (#75, #80, thanks
  @akash-mondal and @sgt-sahil1967)
- **Blue band between the sea and the sky at the horizon (#26):** the vector and scalar halves of
  a Xenos instruction read their inputs before either writes; the translation let one read the
  other's result. This changes 2,182 of 3,617 shaders, toward the console's output. (#76, thanks
  @akash-mondal)
- **Mission Failed stuck above 30 fps:** the game clocks dropped the fraction of a millisecond
  every frame, so they ran slow above 30 fps and stopped in slow motion. The game timer now keeps
  real time at any frame rate. (#85, thanks @pm-rxtech)
- **Map exploration lost after restarting the game (#52):** the explored-area mask is written back
  to the game, so it is saved again. (#54, thanks @Magg27)
- **Garbled character portraits** in the pause menu and phone (#23, #24): the game draws them as
  compressed blocks into a colour target; they are now read that way. (#53, thanks @Magg27)
- **Android, phones with a Mali GPU (#59):** the app refused GPUs without
  `vertexPipelineStoresAndAtomics` (Mali-G52, G615, ...) though the game's renderer does not use
  it. Not tested on a Mali phone yet: please report.
- **iPhone / Android: the FPS counter** sat under the camera cutout and rounded corner in
  landscape (#41); it is now inside the safe area and larger.
- **Windows launcher on high-DPI screens (#40):** the layout scales with the display (comes with
  the Windows 0.6.0 package).
- macOS: Control+Command releases the mouse (#86); wired Xbox One / Series pads over USB (#87).
  Phones: anti-aliasing (supersampling) setting (#78), fewer pipeline stutters on Apple (#77).
  Thanks @pm-rxtech and @akash-mondal.
- The pictures on macOS no longer pulse between two exposures (in-pass resolves off by default).

## Performance

No slower than 0.5.0. Every change was measured against 0.5.0 on the same machine (RTX 4050
laptop, Linux, uncapped, same save): the renderer's CPU time per draw is the same (2.5 µs), GPU
time per frame within 3 % (4.7 / 4.8 ms; the sun's light and shadows are now drawn), 118-145 fps
in Vespucci and Strawberry with both.

## Known issues

- Steam Deck: random freezes / crashes in the prologue (#84), more often uncapped; not reproduced
  yet. A 30 or 60 fps limit (settings menu) makes it rarer.
- Above 30 fps vehicles handle faster than on the Xbox (#12); *30 fps in vehicles* restores it.
- Galaxy S22 / Android 14: the on-phone link fails ("Pointer tag was truncated", #48).
- The open issues on GitHub list the rest. Logs are in `data/logs`; please attach them to an issue.

## Source and checks

- Built from branch `max-perf` at the tag `v0.6.0-linux` in the Ubuntu 22.04 container (GLIBC 2.35
  / GLIBCXX 3.4.32). Complete corresponding source: `gtav-recomp-src-v0.6.0.tar.xz` (this project,
  the ReXGlue SDK with every submodule, XenosRecomp and plume at the commits the binaries were built
  from; our changes are the `*.patch` files).
- The package's `ios/` folder is still 0.5.0's iPhone app shell (the Mac builds the 0.6.0 one).
- Checked on Linux (RTX 4050): unattended install from the tarball (generated code matches the
  reference build, 811 files), new game and an old save on the new runtime, the update from
  0.5.0's shaders, A/B performance against 0.5.0, taint scans of the package and the unpacked APK
  (0 failing). Not run on a phone here.

| file | SHA-256 |
|---|---|
| `gtav-recomp-linux-x64.tar.gz` | `4a39edc429d96e6bf7fb452fbe0283313eea6c72e9b1b7921ce3b9a2a154f89f` |
| `GTAV.apk` | `4ad1217592f56ce0c75e181c0c40d241c7fc82fafead2568c014f53c04fdd5f2` |
| `gtav-recomp-src-v0.6.0.tar.xz` | `4cd607bec5a17b9d67b1b2d22174e4abf847536af761c318c30af37499555062` |
