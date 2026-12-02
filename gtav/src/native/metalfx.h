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
#else
inline bool SpatialUpscale(plume::RenderCommandList*, plume::RenderTexture*, uint32_t, uint32_t,
                           plume::RenderTexture*) {
  return false;
}
#endif

}  // namespace gtav::native::metalfx
