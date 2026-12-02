// gtav - MetalFX on the native renderer's Metal backend (see metalfx.h). Built with ARC.
#include "metalfx.h"

#import <Metal/Metal.h>
#import <MetalFX/MetalFX.h>

#include <mutex>

namespace gtav::native::metalfx {
namespace {

// The scaler of the last sizes and formats (making one costs milliseconds: kept while they hold).
struct SpatialState {
  id<MTLFXSpatialScaler> scaler = nil;
  NSUInteger in_w = 0, in_h = 0, out_w = 0, out_h = 0;
  MTLPixelFormat in_format = MTLPixelFormatInvalid, out_format = MTLPixelFormatInvalid;
  bool unsupported = false;
};
SpatialState g_spatial;

struct TemporalState {
  id<MTLFXTemporalScaler> scaler = nil;
  NSUInteger in_w = 0, in_h = 0, out_w = 0, out_h = 0;
  MTLPixelFormat color = MTLPixelFormatInvalid, depth = MTLPixelFormatInvalid, motion = MTLPixelFormatInvalid,
                 output = MTLPixelFormatInvalid;
  bool auto_exposure = true;
  bool unsupported = false;
};
TemporalState g_temporal;
std::mutex g_mutex;

}  // namespace

bool SpatialUpscale(plume::RenderCommandList* list, plume::RenderTexture* src, uint32_t src_width,
                    uint32_t src_height, plume::RenderTexture* dst) {
  std::lock_guard lock(g_mutex);
  if (g_spatial.unsupported) return false;
  id<MTLTexture> input = (__bridge id<MTLTexture>)src->getNativeHandle();
  id<MTLTexture> output = (__bridge id<MTLTexture>)dst->getNativeHandle();
  if (!input || !output) return false;
  auto& s = g_spatial;
  if (!s.scaler || s.in_w != input.width || s.in_h != input.height || s.out_w != output.width ||
      s.out_h != output.height || s.in_format != input.pixelFormat || s.out_format != output.pixelFormat) {
    if (![MTLFXSpatialScalerDescriptor supportsDevice:input.device]) {
      s.unsupported = true;
      return false;
    }
    MTLFXSpatialScalerDescriptor* desc = [MTLFXSpatialScalerDescriptor new];
    desc.inputWidth = input.width;
    desc.inputHeight = input.height;
    desc.outputWidth = output.width;
    desc.outputHeight = output.height;
    desc.colorTextureFormat = input.pixelFormat;
    desc.outputTextureFormat = output.pixelFormat;
    desc.colorProcessingMode = MTLFXSpatialScalerColorProcessingModePerceptual;  // the presented (LDR) frame
    s.scaler = [desc newSpatialScalerWithDevice:input.device];
    if (!s.scaler) return false;
    s.in_w = input.width, s.in_h = input.height, s.out_w = output.width, s.out_h = output.height;
    s.in_format = input.pixelFormat, s.out_format = output.pixelFormat;
  }
  id<MTLCommandBuffer> cb = (__bridge id<MTLCommandBuffer>)list->beginExternalEncoding();
  if (!cb) return false;
  s.scaler.colorTexture = input;
  s.scaler.outputTexture = output;
  s.scaler.inputContentWidth = std::min<NSUInteger>(src_width, input.width);
  s.scaler.inputContentHeight = std::min<NSUInteger>(src_height, input.height);
  [s.scaler encodeToCommandBuffer:cb];
  return true;
}

bool TemporalScale(plume::RenderCommandList* list, const TemporalInputs& in) {
  std::lock_guard lock(g_mutex);
  auto& t = g_temporal;
  if (t.unsupported) return false;
  id<MTLTexture> color = (__bridge id<MTLTexture>)in.color->getNativeHandle();
  id<MTLTexture> depth = (__bridge id<MTLTexture>)in.depth->getNativeHandle();
  id<MTLTexture> motion = (__bridge id<MTLTexture>)in.motion->getNativeHandle();
  id<MTLTexture> output = (__bridge id<MTLTexture>)in.output->getNativeHandle();
  if (!color || !depth || !motion || !output) return false;
  const NSUInteger in_w = std::min<NSUInteger>(in.color_width, color.width);
  const NSUInteger in_h = std::min<NSUInteger>(in.color_height, color.height);
  bool fresh = false;
  if (!t.scaler || t.in_w != in_w || t.in_h != in_h || t.out_w != output.width || t.out_h != output.height ||
      t.color != color.pixelFormat || t.depth != depth.pixelFormat || t.motion != motion.pixelFormat ||
      t.output != output.pixelFormat || t.auto_exposure != in.auto_exposure) {
    if (![MTLFXTemporalScalerDescriptor supportsDevice:color.device]) {
      t.unsupported = true;
      return false;
    }
    MTLFXTemporalScalerDescriptor* desc = [MTLFXTemporalScalerDescriptor new];
    desc.inputWidth = in_w;
    desc.inputHeight = in_h;
    desc.outputWidth = output.width;
    desc.outputHeight = output.height;
    desc.colorTextureFormat = color.pixelFormat;
    desc.depthTextureFormat = depth.pixelFormat;
    desc.motionTextureFormat = motion.pixelFormat;
    desc.outputTextureFormat = output.pixelFormat;
    desc.autoExposureEnabled = in.auto_exposure;  // the scene is HDR, before the game's tone mapping
    t.scaler = [desc newTemporalScalerWithDevice:color.device];
    if (!t.scaler) {
      t.unsupported = true;
      return false;
    }
    t.in_w = in_w, t.in_h = in_h, t.out_w = output.width, t.out_h = output.height;
    t.color = color.pixelFormat, t.depth = depth.pixelFormat, t.motion = motion.pixelFormat, t.output = output.pixelFormat;
    t.auto_exposure = in.auto_exposure;
    fresh = true;
  }
  id<MTLCommandBuffer> cb = (__bridge id<MTLCommandBuffer>)list->beginExternalEncoding();
  if (!cb) return false;
  id<MTLFXTemporalScaler> s = t.scaler;
  s.colorTexture = color;
  s.depthTexture = depth;
  s.motionTexture = motion;
  s.outputTexture = output;
  s.inputContentWidth = in_w;
  s.inputContentHeight = in_h;
  s.jitterOffsetX = in.jitter_x;
  s.jitterOffsetY = in.jitter_y;
  s.motionVectorScaleX = 1.0f;
  s.motionVectorScaleY = 1.0f;
  s.depthReversed = in.depth_reversed;
  s.reset = in.reset || fresh;
  [s encodeToCommandBuffer:cb];
  return true;
}

}  // namespace gtav::native::metalfx
