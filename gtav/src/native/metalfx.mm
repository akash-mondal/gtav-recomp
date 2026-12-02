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

}  // namespace gtav::native::metalfx
