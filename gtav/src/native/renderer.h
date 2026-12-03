// gtav - native renderer front end (Plume, Vulkan first).
//
// --gtav_native=off|shadow. In shadow mode the D3D hooks keep calling through, so the emulated
// renderer still drives the game window; the native renderer replays each guest frame into a
// second window for side-by-side comparison. Guest threads only record into a frame packet;
// a dedicated render thread owns every Plume object.

#pragma once

#include <cstdint>

namespace gtav::native {

// True when the native renderer is enabled (any mode other than off).
bool Active();

// Widescreen (--gtav_widescreen): the aspect ratio the game was given at start (its 16:9 constant
// patched to the screen's), which the picture then fills; 16/9 when off.
float WidescreenAspect();
void SetWidescreenAspect(float aspect);

// HUD size as set (--gtav_hud_scale; 0: automatic from the screen's physical size).
float HudScaleSetting();

// The game's pause menu is open (pc_controls.cpp, every platform): no HUD scaling.
void SetPauseMenuOpen(bool open);
bool PauseMenuOpen();

// HUD size: the regions of GTA V's HUD by alignment (its component table, read on the game
// thread): each a box in screen fractions, the point it scales about, and how far it moves out
// sideways to the screen's true safe edge (widescreen: the components movie keeps a 16:9 stage).
struct HudRegion {
  float x0, y0, x1, y1;  // where it is drawn
  float ax, ay;          // the corner or centre it grows from
  float dx;              // its shift to the true safe edge
  bool exclusive;        // its pixels are its own (later regions over it leave them)
  float opaque[4];       // a box in it that is HUD throughout (the help text's panel), or all 0
};
void SetHudRegions(const HudRegion* regions, int count);
int HudRegions(HudRegion* out, int max);

struct FramePacket;

// Hands a finished guest frame to the render thread (never blocks; drops frames when behind).
void Submit(FramePacket&& frame);
// Guest Swap of frame_index (before its PM4 swap packet is written): the command processor's
// matching swap waits until the renderer recorded that frame (--gtav_native=on).
void NoteGuestSwap(uint64_t frame_index);

// An emptied packet whose buffers kept their capacity (a fresh one when none was returned yet):
// the capture side reuses packets instead of regrowing a multi-MB arena every frame.
FramePacket TakeSpare();

// Writes the last frames kept by --gtav_native_replay to logs/replay (F8 or `; phones: a four-finger tap).
void RequestReplay();

// Capture bundle (controller L3 + R3, a four-finger tap, ` on a keyboard): logs/capture/<frame>/
// with the frame as shown (the window's whole picture, also without MetalFX upscaling), the
// game's frame, info.txt (position, camera, sizes, settings), the replay of the frames before and
// a frame dump of the next one.
void RequestCapture();
// The player's position, heading (degrees) and input context, from the game thread (pc_controls):
// captures and logs/track.csv.
void SetPlayerPose(float x, float y, float z, float heading, int context);

}  // namespace gtav::native
