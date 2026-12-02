// gtav - MetalFX on the native renderer's Metal backend (--gtav_native_api=metal; metalfx.mm).
//
// Encoded into the plume command list's own MTLCommandBuffer (RenderCommandList::
// beginExternalEncoding) with the SDK's current MetalFX scalers.
#pragma once

#include <cstdint>

#include <plume_render_interface.h>

namespace gtav::native::metalfx {

#ifdef __APPLE__
// src's top-left src_width x src_height upscaled into the whole of dst (a render target with
// UNORDERED_ACCESS) by MetalFX's spatial scaler. False: MetalFX cannot (the caller stretches).
bool SpatialUpscale(plume::RenderCommandList* list, plume::RenderTexture* src, uint32_t src_width,
                    uint32_t src_height, plume::RenderTexture* dst);

// Temporal anti-aliasing (and upscaling when output is larger than color_width x color_height):
// the jittered scene colour, its depth (Depth32Float), camera motion in pixels (RG16Float, this
// frame's position to the previous frame's) and the jitter of this frame's draws, in pixels.
struct TemporalInputs {
  plume::RenderTexture* color = nullptr;
  uint32_t color_width = 0, color_height = 0;
  plume::RenderTexture* depth = nullptr;
  plume::RenderTexture* motion = nullptr;
  plume::RenderTexture* output = nullptr;  // RENDER_TARGET | UNORDERED_ACCESS
  float jitter_x = 0, jitter_y = 0;
  bool reset = false;           // a camera cut: no history
  bool depth_reversed = false;  // 1 is near
  bool auto_exposure = true;
};
bool TemporalScale(plume::RenderCommandList* list, const TemporalInputs& in);
#else
struct TemporalInputs {};
inline bool TemporalScale(plume::RenderCommandList*, const TemporalInputs&) { return false; }
inline bool SpatialUpscale(plume::RenderCommandList*, plume::RenderTexture*, uint32_t, uint32_t,
                           plume::RenderTexture*) {
  return false;
}
#endif

}  // namespace gtav::native::metalfx
