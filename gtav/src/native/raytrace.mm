// gtav - hardware ray-traced sun shadows on Metal (see raytrace.h). Built with ARC.
#include "raytrace.h"

#import <Metal/Metal.h>

#include <unistd.h>

#include <rex/cvar.h>
#include <rex/logging.h>

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <cmath>
#include <cstring>
#include <mutex>
#include <unordered_map>
#include <unordered_set>
#include <vector>

REXCVAR_DEFINE_BOOL(gtav_rt_shadows, true, "GTAV",
                    "Ray-traced sun shadows (Metal, devices with hardware ray tracing): soft shadows that sharpen "
                    "towards the contact, from the world's geometry in place of the shadow cascades. Live");
REXCVAR_DEFINE_INT32(gtav_rt_shadow_rays, 6, "GTAV", "Ray-traced sun shadows: rays per pixel and frame (1-16)");
REXCVAR_DEFINE_DOUBLE(gtav_rt_sun_radius, 0.9, "GTAV",
                      "Ray-traced sun shadows: the sun disc's angular radius in degrees (the real sun: 0.27); larger "
                      "makes the shadows softer away from the contact");
REXCVAR_DEFINE_BOOL(gtav_rt_hybrid, true, "GTAV",
                    "Ray-traced sun shadows: keep the game's shadow cascades for what the ray tracing does not hold "
                    "(peds, vehicles, foliage). Live");
REXCVAR_DEFINE_BOOL(gtav_rt_light_shadows, true, "GTAV",
                    "Ray-traced shadows from local lights (street lights, lamps, neon, headlights): soft, from the "
                    "size of the lamp. Live");
REXCVAR_DEFINE_INT32(gtav_rt_light_rays, 8, "GTAV", "Ray-traced local light shadows: rays per pixel (1-32)");
REXCVAR_DEFINE_INT32(gtav_rt_max_lights, 32, "GTAV",
                     "Ray-traced local light shadows: at most this many lights a frame get them (first come)");
REXCVAR_DEFINE_DOUBLE(gtav_rt_lamp_size, 0.2, "GTAV",
                      "Ray-traced local light shadows: the lamp's radius in metres (at least; larger lights larger), "
                      "bigger is softer");
REXCVAR_DEFINE_INT32(gtav_rt_debug, 0, "GTAV",
                     "Ray-traced sun shadows (diagnostic): 2 all shadowed, 3 a world-space checker, 4 the cascades "
                     "alone, 5 the ray-traced visibility alone (hybrid), 6 the distance to the sun's occluder, "
                     "8 the ray-traced local lights off");

namespace gtav::native::raytrace {
namespace {

constexpr uint32_t kSlots = 3;               // frames in flight (instance buffers, scene structures)
constexpr uint32_t kBuildsPerFrame = 160;    // new meshes' structures a frame (the rest wait)
constexpr uint64_t kBuildTrisPerFrame = 600000;
constexpr uint32_t kMaxInstances = 8192;

const char* kShaderSource = R"(
#include <metal_stdlib>
#include <metal_raytracing>
using namespace metal;
using namespace raytracing;

struct Params {
  float4x4 inv_vp;      // clip -> world (row vectors: world = clip * inv_vp)
  float4x4 prev_vp;     // world -> previous clip
  float4 sun;           // xyz towards the sun, w: tan of the disc's angular radius
  float4 eye;           // xyz the camera
  uint2 size;
  uint frame;
  uint rays;
  uint history;
  uint debug;
};

float3 WorldAt(depth2d<float> depth, constant Params& p, int2 q) {
  q = clamp(q, int2(0), int2(p.size) - 1);
  float d = depth.read(uint2(q));
  float2 uv = (float2(q) + 0.5) / float2(p.size);
  float4 clip = float4(uv.x * 2.0 - 1.0, 1.0 - uv.y * 2.0, d, 1.0);
  float4 w = clip * p.inv_vp;
  return w.xyz / w.w;
}

// Interleaved gradient noise (Jimenez): cheap, well spread per pixel; R2 offsets per sample/frame.
float Ign(float2 px) { return fract(52.9829189 * fract(dot(px, float2(0.06711056, 0.00583715)))); }

kernel void SunVisibility(depth2d<float> depth [[texture(0)]],
                          texture2d<float, access::read> history [[texture(1)]],
                          texture2d<float, access::write> out [[texture(2)]],
                          instance_acceleration_structure scene [[buffer(0)]],
                          constant Params& p [[buffer(1)]],
                          uint2 gid [[thread_position_in_grid]]) {
  if (gid.x >= p.size.x || gid.y >= p.size.y) return;
  float d = depth.read(gid);
  if (d <= 0.0) {  // the sky (reversed depth: 0 is far)
    out.write(float4(1.0, 1e6, 0.0, 1.0), gid);
    return;
  }
  int2 q = int2(gid);
  float3 P = WorldAt(depth, p, q);
  float dist = length(P - p.eye.xyz);
  // The surface's normal from its neighbours, each axis from the side nearer in depth (edges).
  float3 px1 = WorldAt(depth, p, q + int2(1, 0)), px0 = WorldAt(depth, p, q - int2(1, 0));
  float3 py1 = WorldAt(depth, p, q + int2(0, 1)), py0 = WorldAt(depth, p, q - int2(0, 1));
  float3 dx = length(px1 - P) < length(P - px0) ? px1 - P : P - px0;
  float3 dy = length(py1 - P) < length(P - py0) ? py1 - P : P - py0;
  float3 N = normalize(cross(dy, dx));
  float footprint = max(length(dx), 1e-4);  // world size of a pixel here
  float3 V = normalize(p.eye.xyz - P);
  if (dot(N, V) < 0.0) N = -N;
  float3 L = normalize(p.sun.xyz);
  float vis = 0.0;
  if (dot(N, L) > 0.0) {
    float3 t = normalize(abs(L.z) < 0.99 ? cross(L, float3(0, 0, 1)) : cross(L, float3(1, 0, 0)));
    float3 b = cross(L, t);
    // Off the surface by its own scale (depth precision grows with distance).
    float3 origin = P + N * (0.015 + 0.0015 * dist) + L * (0.01 + 0.0005 * dist);
    intersector<triangle_data, instancing> isect;
    isect.accept_any_intersection(true);
    isect.assume_geometry_type(geometry_type::triangle);
    isect.force_opacity(forced_opacity::opaque);
    float noise = Ign(float2(gid) + float(p.frame % 64) * 5.588238);
    uint hit = 0;
    for (uint i = 0; i < p.rays; i++) {
      // A point on the sun's disc (R2 sequence rotated per pixel): the area light that makes
      // penumbras grow with the distance to the occluder.
      float2 u = fract(float2(0.7548777, 0.5698403) * float(i + (p.frame % 64) * p.rays) + noise);
      float r = sqrt(u.x) * p.sun.w, a = 6.2831853 * u.y;
      float3 dir = normalize(L + t * (r * cos(a)) + b * (r * sin(a)));
      ray rr(origin, dir, 0.0, 4000.0);
      intersection_result<triangle_data, instancing> res = isect.intersect(rr, scene, 0xFF);
      hit += res.type != intersection_type::none ? 1u : 0u;
    }
    vis = 1.0 - float(hit) / float(p.rays);
  }
  if (p.debug == 6) {  // the distance to what the ray straight to the sun hits (/ 40 m), unaccumulated
    float3 origin = P + N * (0.015 + 0.0015 * dist) + L * (0.01 + 0.0005 * dist);
    intersector<triangle_data, instancing> isect;
    isect.force_opacity(forced_opacity::opaque);
    intersection_result<triangle_data, instancing> res = isect.intersect(ray(origin, L, 0.0, 4000.0), scene, 0xFF);
    float v = res.type != intersection_type::none ? res.distance / 40.0 : 1.0;
    out.write(float4(v, dist, 1.0, footprint), gid);
    return;
  }
  if (p.debug == 2) vis = 0.0;
  if (p.debug == 3) vis = (int(floor(P.x)) + int(floor(P.y))) & 1 ? 0.2 : 1.0;
  // Accumulated over frames where this point was seen at the same distance (reprojected).
  float result = vis, weight = 1.0;
  if (p.history != 0) {
    float4 pc = float4(P, 1.0) * p.prev_vp;
    if (pc.w > 1e-4) {
      float2 puv = float2(pc.x / pc.w * 0.5 + 0.5, 0.5 - pc.y / pc.w * 0.5);
      int2 pq = int2(puv * float2(p.size));
      if (all(pq >= int2(0)) && all(pq < int2(p.size))) {
        float4 h = history.read(uint2(pq));
        float prev_dist = h.y;
        if (abs(prev_dist - dist) < 0.03 * dist + 0.05) {
          float count = min(h.z + 1.0, 24.0);
          result = mix(h.x, vis, 1.0 / count);
          weight = count;
        }
      }
    }
  }
  // (w < 0: facing away from the sun, dark without a shadow: not a shadow around for the hybrid)
  out.write(float4(result, dist, weight, dot(N, L) > 0.0 ? footprint : -footprint), gid);
}

// Edge-aware spatial filter: neighbours at a similar distance (and not across a normal break),
// weighted less where the history is long already.
kernel void SunFilter(texture2d<float, access::read> in [[texture(0)]],
                      texture2d<float, access::write> out [[texture(1)]],
                      constant Params& p [[buffer(1)]],
                      uint2 gid [[thread_position_in_grid]]) {
  if (gid.x >= p.size.x || gid.y >= p.size.y) return;
  float4 c = in.read(gid);
  if (c.y > 1e5) { out.write(float4(1.0), gid); return; }
  // The darkest accumulated visibility around on the same surface (about half a metre): where the
  // world's own shadow is, the cascades' (blurrier) one gives way to it.
  float around = c.w > 0.0 ? c.x : 1.0;
  float reach = clamp(0.5 / abs(c.w), 2.0, 16.0);
  for (int k = 0; k < 16; k++) {
    float a = float(k) * 0.3926991 + (k & 1 ? 0.0 : 0.19);
    float rr = reach * (k & 1 ? 1.0 : 0.5);
    int2 q = clamp(int2(gid) + int2(round(float2(cos(a), sin(a)) * rr)), int2(0), int2(p.size) - 1);
    float4 s = in.read(uint2(q));
    if (s.w > 0.0 && abs(s.y - c.y) < 0.1 * c.y + 0.3) around = min(around, s.x);
  }
  float radius = c.z >= 16.0 ? 1.0 : c.z >= 6.0 ? 2.0 : 3.0;
  float sum = 0.0, wsum = 0.0;
  for (int y = -3; y <= 3; y++)
    for (int x = -3; x <= 3; x++) {
      if (abs(float(x)) > radius || abs(float(y)) > radius) continue;
      int2 q = clamp(int2(gid) + int2(x, y), int2(0), int2(p.size) - 1);
      float4 s = in.read(uint2(q));
      float wd = exp(-abs(s.y - c.y) / (0.02 * c.y + 0.05));
      float ws = exp(-float(x * x + y * y) / (2.0 * radius * radius));
      float w = wd * ws;
      sum += s.x * w;
      wsum += w;
    }
  out.write(float4(sum / max(wsum, 1e-5), around, 0.0, 1.0), gid);
}

// Local lights (point and spot): soft visibility towards a sphere around the light, the size of
// the lamp, over the light's screen rectangle.
struct LightParams {
  float4x4 inv_vp;
  float4 light;   // xyz the light, w its range
  float4 eye;     // xyz the camera, w the lamp's radius
  uint2 size, origin, extent;
  uint rays, pad;
};

float3 LightWorldAt(depth2d<float> depth, constant LightParams& p, int2 q) {
  q = clamp(q, int2(0), int2(p.size) - 1);
  float2 uv = (float2(q) + 0.5) / float2(p.size);
  float4 w = float4(uv.x * 2.0 - 1.0, 1.0 - uv.y * 2.0, depth.read(uint2(q)), 1.0) * p.inv_vp;
  return w.xyz / w.w;
}

kernel void LightVisibility(depth2d<float> depth [[texture(0)]],
                            texture2d<float, access::write> out [[texture(1)]],
                            instance_acceleration_structure scene [[buffer(0)]],
                            constant LightParams& p [[buffer(1)]],
                            uint2 tid [[thread_position_in_grid]]) {
  if (any(tid >= p.extent)) return;
  uint2 gid = tid + p.origin;
  float d = depth.read(gid);
  if (d <= 0.0) { out.write(float4(1.0, 1e6, 0.0, 0.0), gid); return; }
  int2 q = int2(gid);
  float3 P = LightWorldAt(depth, p, q);
  float dist = length(P - p.eye.xyz);
  float3 to = p.light.xyz - P;
  float len = length(to);
  if (len > p.light.w || len < 1e-3) { out.write(float4(1.0, dist, 0.0, 0.0), gid); return; }
  float3 px1 = LightWorldAt(depth, p, q + int2(1, 0)), px0 = LightWorldAt(depth, p, q - int2(1, 0));
  float3 py1 = LightWorldAt(depth, p, q + int2(0, 1)), py0 = LightWorldAt(depth, p, q - int2(0, 1));
  float3 dx = length(px1 - P) < length(P - px0) ? px1 - P : P - px0;
  float3 dy = length(py1 - P) < length(P - py0) ? py1 - P : P - py0;
  float3 N = normalize(cross(dy, dx));
  if (dot(N, p.eye.xyz - P) < 0.0) N = -N;
  float3 L = to / len;
  if (dot(N, L) <= 0.0) { out.write(float4(1.0, dist, 0.0, 0.0), gid); return; }  // (unlit by it anyway)
  float3 origin = P + N * (0.01 + 0.0015 * dist) + L * 0.01;
  intersector<triangle_data, instancing> isect;
  isect.accept_any_intersection(true);
  isect.assume_geometry_type(geometry_type::triangle);
  isect.force_opacity(forced_opacity::opaque);
  // (stable per pixel: no frame-to-frame shimmer)
  float noise = fract(52.9829189 * fract(dot(float2(gid), float2(0.06711056, 0.00583715))));
  float lamp = p.eye.w;
  uint hit = 0;
  for (uint i = 0; i < p.rays; i++) {
    float3 u = fract(float3(0.8191725, 0.6710436, 0.5497005) * float(i + 1) + noise);
    float z = u.x * 2.0 - 1.0, a = 6.2831853 * u.y, r = sqrt(max(1.0 - z * z, 0.0));
    float3 target = p.light.xyz + float3(r * cos(a), r * sin(a), z) * lamp * sqrt(u.z);
    float3 v = target - origin;
    float l = length(v);
    // (stops short of the lamp: its own fitting, or the ground an uplight is set in, holds it)
    float tmax = l - max(max(lamp * 1.5, 0.3), 0.08 * p.light.w);
    if (tmax <= 0.0) continue;
    intersection_result<triangle_data, instancing> res = isect.intersect(ray(origin, v / l, 0.0, tmax), scene, 0xFF);
    hit += res.type != intersection_type::none ? 1u : 0u;
  }
  out.write(float4(1.0 - float(hit) / float(p.rays), dist, 0.0, 0.0), gid);
}

struct VOut { float4 pos [[position]]; float2 uv; };
vertex VOut FullscreenVS(uint id [[vertex_id]]) {
  VOut o;
  float2 uv = float2((id << 1) & 2, id & 2);
  o.pos = float4(uv * float2(2.0, -2.0) + float2(-1.0, 1.0), 0.0, 1.0);
  o.uv = uv;
  return o;
}
fragment float4 MultiplyPS(VOut i [[stage_in]], texture2d<float> vis [[texture(0)]], constant Params& p [[buffer(1)]]) {
  constexpr sampler s(filter::linear, address::clamp_to_edge);
  float v = vis.sample(s, i.uv).x;
  return float4(v, v, v, v);
}
// A light's visibility (bilateral 5x5 on the view distance) into the target's alpha, which the
// light's own draw then multiplies its contribution by (blend: src * dst alpha + dst).
fragment float4 LightAlphaPS(VOut i [[stage_in]], texture2d<float> vis [[texture(0)]],
                             constant uint& debug [[buffer(1)]]) {
  if (debug == 8 || debug == 9) return float4(0.0);  // (diagnostic: the shadowed lights off)
  int2 q = int2(i.pos.xy);
  int2 size = int2(vis.get_width(), vis.get_height());
  float2 c = vis.read(uint2(clamp(q, int2(0), size - 1))).xy;
  float sum = 0.0, wsum = 0.0;
  for (int y = -2; y <= 2; y++)
    for (int x = -2; x <= 2; x++) {
      float2 s = vis.read(uint2(clamp(q + int2(x, y), int2(0), size - 1))).xy;
      float w = exp(-abs(s.y - c.y) / (0.02 * c.y + 0.05)) * exp(-float(x * x + y * y) / 4.5);
      sum += s.x * w;
      wsum += w;
    }
  return float4(0.0, 0.0, 0.0, sum / max(wsum, 1e-5));
}
// The target's alpha as it was before the lights (restored after them).
fragment float4 RestoreAlphaPS(VOut i [[stage_in]], texture2d<float> saved [[texture(0)]]) {
  return saved.read(uint2(i.pos.xy));
}

// The target's channels before (x) and after (y) the game's cascade pass multiplied its factor in.
fragment float4 CombinePS(VOut i [[stage_in]], texture2d<float> vis [[texture(0)]],
                          texture2d<float> before [[texture(1)]], texture2d<float> after [[texture(2)]],
                          constant Params& p [[buffer(1)]]) {
  constexpr sampler s(filter::linear, address::clamp_to_edge);
  float2 v = vis.sample(s, i.uv).xy;
  uint2 q = uint2(i.pos.xy);
  float4 x = before.read(q), y = after.read(q);
  float4 cascades = select(float4(1.0), saturate(y / max(x, 1e-4)), x > 1.0 / 255.0);
  // The cascades count where no ray-traced shadow is around (what the structures lack: peds,
  // vehicles, foliage), the ray-traced visibility everywhere.
  float4 f = min(float4(v.x), mix(float4(1.0), cascades, smoothstep(0.55, 0.95, v.y)));
  if (p.debug == 4) f = cascades;
  if (p.debug == 5) f = float4(v.x);
  return x * f;
}
)";

struct Mesh {
  id<MTLBuffer> vertices = nil, indices = nil;
  uint32_t vertex_count = 0, index_count = 0;
  id<MTLAccelerationStructure> blas = nil;
  uint64_t last_frame = 0;
  bool failed = false;
};

struct Instance {
  Mesh* mesh;
  float m[12];  // MTLPackedFloat4x3: 4 columns of xyz
};

struct State {
  std::once_flag init;
  bool ok = false;
  id<MTLDevice> device = nil;
  id<MTLComputePipelineState> visibility = nil, filter = nil;
  id<MTLLibrary> library = nil;
  std::unordered_map<uint64_t, id<MTLRenderPipelineState>> pipelines;  // by function, pixel format, mask
  std::unordered_map<uint64_t, Mesh> meshes;
  std::vector<uint64_t> pending;
  std::unordered_set<uint64_t> pending_set;
  std::vector<Instance> instances;
  std::unordered_set<uint64_t> instance_keys;
  id<MTLBuffer> instance_buffers[kSlots] = {};
  id<MTLAccelerationStructure> scenes[kSlots] = {};
  uint64_t scene_sizes[kSlots] = {};
  id<MTLBuffer> scratch = nil;
  id<MTLTexture> raw = nil, history[2] = {}, filtered = nil;
  id<MTLTexture> before = nil, after = nil;  // the target's copies around the game's pass (hybrid)
  id<MTLTexture> pending_target = nil;       // BeginSunShadows ran: FinishSunShadows combines
  uint32_t pending_mask = 0xF;
  std::vector<uint8_t> pending_params;
  uint32_t tex_w = 0, tex_h = 0, history_index = 0;
  uint64_t frame = 0, built = 0, built_tris = 0, stat_frames = 0;
  std::vector<std::pair<uint64_t, id<MTLAccelerationStructure>>> graveyard;  // (frame, structure): GPU may still read
  std::mutex mutex;
  // Local lights: their visibility, the target's alpha before them, lights shadowed this frame.
  id<MTLComputePipelineState> light_visibility = nil;
  id<MTLTexture> light_vis = nil, light_saved = nil;
  id<MTLTexture> light_saved_from = nil;  // ShadowLight saved this target's alpha: EndLights restores it
  uint32_t lights_frame = 0, lights_total = 0, lights_shadowed = 0;
  std::vector<float> light_coverage;  // this frame's lights' screen areas (the next frame's threshold)
  float light_threshold = 0;
  uint64_t light_skips[6] = {};  // (diagnostic) cap, range, off screen, small, under the threshold; whole screen
  // This frame's scene (BuildScene).
  uint64_t scene_frame = ~0ull;
  bool scene_ok = false;
  uint32_t scene_slot = 0, scene_count = 0;
  NSArray<id<MTLAccelerationStructure>>* scene_structures = nil;
  // GPU timestamps per slot (start/end: mesh builds, scene build, rays + filter), summed per log.
  id<MTLCounterSampleBuffer> timers[kSlots] = {};
  std::mutex timing_mutex;
  double gpu_ns[4] = {}, tick_ns = 1.0;  // + the lights' rays
  uint32_t gpu_frames = 0, light_gpu_frames = 0;
  id<MTLCounterSampleBuffer> light_timers[kSlots] = {};  // start/end of each light's rays (64 a frame)
  uint32_t light_timed[kSlots] = {};
} g;

void Init() {
  g.device = MTLCreateSystemDefaultDevice();
  if (!g.device || !g.device.supportsRaytracing) {
    REXLOG_INFO("[rt] no hardware ray tracing on this device: ray-traced shadows off");
    return;
  }
  NSError* error = nil;
  MTLCompileOptions* options = [MTLCompileOptions new];
  options.languageVersion = MTLLanguageVersion3_1;
  g.library = [g.device newLibraryWithSource:[NSString stringWithUTF8String:kShaderSource] options:options error:&error];
  if (!g.library) {
    REXLOG_ERROR("[rt] shaders failed to compile: {}", error ? error.localizedDescription.UTF8String : "?");
    return;
  }
  g.visibility = [g.device newComputePipelineStateWithFunction:[g.library newFunctionWithName:@"SunVisibility"] error:&error];
  g.filter = [g.device newComputePipelineStateWithFunction:[g.library newFunctionWithName:@"SunFilter"] error:&error];
  g.light_visibility = [g.device newComputePipelineStateWithFunction:[g.library newFunctionWithName:@"LightVisibility"]
                                                               error:&error];
  if (!g.visibility || !g.filter || !g.light_visibility) {
    REXLOG_ERROR("[rt] compute pipelines failed: {}", error ? error.localizedDescription.UTF8String : "?");
    return;
  }
  g.ok = true;
  REXLOG_INFO("[rt] ray-traced sun shadows ready on {}", g.device.name.UTF8String);
  // Timing (the log's GPU ms): timestamps at encoder boundaries, where the device samples them.
  if ([g.device supportsCounterSampling:MTLCounterSamplingPointAtStageBoundary]) {
    for (id<MTLCounterSet> set in g.device.counterSets) {
      if (![set.name isEqualToString:MTLCommonCounterSetTimestamp]) continue;
      MTLCounterSampleBufferDescriptor* d = [MTLCounterSampleBufferDescriptor new];
      d.counterSet = set;
      d.sampleCount = 6;
      d.storageMode = MTLStorageModeShared;
      for (uint32_t i = 0; i < kSlots; i++) g.timers[i] = [g.device newCounterSampleBufferWithDescriptor:d error:nil];
      d.sampleCount = 128;
      for (uint32_t i = 0; i < kSlots; i++)
        g.light_timers[i] = [g.device newCounterSampleBufferWithDescriptor:d error:nil];
    }
    MTLTimestamp c0, g0, c1, g1;
    [g.device sampleTimestamps:&c0 gpuTimestamp:&g0];
    usleep(20000);
    [g.device sampleTimestamps:&c1 gpuTimestamp:&g1];
    if (g1 > g0) g.tick_ns = double(c1 - c0) / double(g1 - g0);  // (the CPU's in nanoseconds)
  }
}

// Full-screen pass into the target: MultiplyPS blended dst * src (as the game's shadow pass,
// 06000400), or CombinePS written as is; only the game pass's channels (plume mask bits).
enum class Pass : uint32_t { kMultiply, kCombine, kLightAlpha, kRestoreAlpha };
id<MTLRenderPipelineState> TargetPipeline(Pass pass, MTLPixelFormat format, uint32_t mask) {
  const bool combine = pass != Pass::kMultiply;  // (written as is, no blending)
  auto& p = g.pipelines[uint64_t(pass) << 40 | uint64_t(mask) << 32 | uint32_t(format)];
  if (p) return p;
  MTLRenderPipelineDescriptor* d = [MTLRenderPipelineDescriptor new];
  d.vertexFunction = [g.library newFunctionWithName:@"FullscreenVS"];
  NSString* fragment = pass == Pass::kMultiply ? @"MultiplyPS" : pass == Pass::kCombine ? @"CombinePS"
                       : pass == Pass::kLightAlpha ? @"LightAlphaPS" : @"RestoreAlphaPS";
  d.fragmentFunction = [g.library newFunctionWithName:fragment];
  d.colorAttachments[0].pixelFormat = format;
  d.colorAttachments[0].writeMask = (mask & 1 ? MTLColorWriteMaskRed : 0) | (mask & 2 ? MTLColorWriteMaskGreen : 0) |
                                    (mask & 4 ? MTLColorWriteMaskBlue : 0) | (mask & 8 ? MTLColorWriteMaskAlpha : 0);
  if (!combine) {
    d.colorAttachments[0].blendingEnabled = YES;
    d.colorAttachments[0].sourceRGBBlendFactor = MTLBlendFactorZero;
    d.colorAttachments[0].destinationRGBBlendFactor = MTLBlendFactorSourceColor;
    d.colorAttachments[0].sourceAlphaBlendFactor = MTLBlendFactorZero;
    d.colorAttachments[0].destinationAlphaBlendFactor = MTLBlendFactorSourceAlpha;
  }
  NSError* error = nil;
  p = [g.device newRenderPipelineStateWithDescriptor:d error:&error];
  if (!p) REXLOG_ERROR("[rt] target pipeline failed: {}", error ? error.localizedDescription.UTF8String : "?");
  return p;
}

void DrawToTarget(id<MTLCommandBuffer> cb, id<MTLTexture> target, id<MTLRenderPipelineState> pipeline, uint32_t width,
                  uint32_t height, const void* params, size_t params_size, bool combine) {
  MTLRenderPassDescriptor* rp = [MTLRenderPassDescriptor renderPassDescriptor];
  rp.colorAttachments[0].texture = target;
  rp.colorAttachments[0].loadAction = MTLLoadActionLoad;
  rp.colorAttachments[0].storeAction = MTLStoreActionStore;
  id<MTLRenderCommandEncoder> re = [cb renderCommandEncoderWithDescriptor:rp];
  [re setRenderPipelineState:pipeline];
  MTLViewport vp = {0, 0, double(width), double(height), 0, 1};
  [re setViewport:vp];
  [re setFragmentTexture:g.filtered atIndex:0];
  if (combine) {
    [re setFragmentTexture:g.before atIndex:1];
    [re setFragmentTexture:g.after atIndex:2];
  }
  [re setFragmentBytes:params length:params_size atIndex:1];
  [re drawPrimitives:MTLPrimitiveTypeTriangle vertexStart:0 vertexCount:3];
  [re endEncoding];
}

void CopyTexture(id<MTLCommandBuffer> cb, id<MTLTexture> from, id<MTLTexture> to) {
  id<MTLBlitCommandEncoder> b = [cb blitCommandEncoder];
  [b copyFromTexture:from toTexture:to];
  [b endEncoding];
}

MTLAccelerationStructurePassDescriptor* TimedPass(uint32_t slot, uint32_t first) {
  MTLAccelerationStructurePassDescriptor* d = [MTLAccelerationStructurePassDescriptor accelerationStructurePassDescriptor];
  if (g.timers[slot]) {
    d.sampleBufferAttachments[0].sampleBuffer = g.timers[slot];
    d.sampleBufferAttachments[0].startOfEncoderSampleIndex = first;
    d.sampleBufferAttachments[0].endOfEncoderSampleIndex = first + 1;
  }
  return d;
}

id<MTLTexture> MakeTexture(MTLPixelFormat format, uint32_t w, uint32_t h) {
  MTLTextureDescriptor* d = [MTLTextureDescriptor texture2DDescriptorWithPixelFormat:format width:w height:h mipmapped:NO];
  d.usage = MTLTextureUsageShaderRead | MTLTextureUsageShaderWrite;
  d.storageMode = MTLStorageModePrivate;
  return [g.device newTextureWithDescriptor:d];
}

}  // namespace

bool Available() {
  std::call_once(g.init, Init);
  return g.ok && REXCVAR_GET(gtav_rt_shadows);
}

bool Hybrid() { return REXCVAR_GET(gtav_rt_hybrid); }

void AddInstance(uint64_t key, const float w[16], const FillFn& fill) {
  if (!Available()) return;
  std::lock_guard lock(g.mutex);
  // Once per mesh and placement (the G-buffer and the shadow cascades draw the same things).
  uint64_t h = key;
  for (int i : {12, 13, 14, 0, 5, 10}) {
    int32_t q = int32_t(std::lround(w[i] * 64.0f));
    h = (h ^ uint32_t(q)) * 0x100000001B3ull;
  }
  if (g.instances.size() >= kMaxInstances || !g.instance_keys.insert(h).second) return;
  auto [it, fresh] = g.meshes.try_emplace(key);
  Mesh& m = it->second;
  if (fresh) {
    std::vector<float> positions;
    std::vector<uint32_t> indices;
    if (!fill(positions, indices) || positions.size() < 9 || indices.size() < 3) {
      m.failed = true;
    } else {
      m.vertex_count = uint32_t(positions.size() / 3), m.index_count = uint32_t(indices.size() / 3 * 3);
      for (uint32_t& i : indices)  // (out-of-range indices would read past the buffer)
        if (i >= m.vertex_count) i = 0;
      m.vertices = [g.device newBufferWithBytes:positions.data() length:positions.size() * 4
                                        options:MTLResourceStorageModeShared];
      m.indices = [g.device newBufferWithBytes:indices.data() length:size_t(m.index_count) * 4
                                       options:MTLResourceStorageModeShared];
      if (!m.vertices || !m.indices) m.failed = true;
    }
  }
  if (m.failed) return;
  m.last_frame = g.frame;
  if (!m.blas) {
    if (g.pending_set.insert(key).second) g.pending.push_back(key);
    return;
  }
  Instance inst{&m, {}};
  for (int c = 0; c < 4; c++)  // column c: row c of the row-vector matrix
    for (int r = 0; r < 3; r++) inst.m[c * 3 + r] = w[c * 4 + r];
  g.instances.push_back(inst);
}

namespace {

struct Params {  // as the shaders'
  float inv_vp[16], prev_vp[16];
  float sun[4], eye[4];
  uint32_t size[2], frame, rays, history, debug;
};

// The frame's structures, then the visibility (accumulated, filtered) into g.filtered. Nil: nothing
// done.
// New meshes' structures (within the frame's budget), then the scene of this frame's instances,
// once a frame (the sun's and the lights' shadows share it). False: nothing to trace against.
bool BuildScene(id<MTLCommandBuffer> cb, uint64_t frame) {
  if (g.scene_frame == frame) return g.scene_ok;
  g.scene_frame = frame;
  g.scene_ok = false;
  const uint32_t slot = uint32_t(frame % kSlots);
  g.scene_slot = slot;

  // New meshes' structures, within the frame's budget.
  if (!g.pending.empty()) {
    std::vector<std::pair<Mesh*, MTLPrimitiveAccelerationStructureDescriptor*>> builds;
    uint64_t tris = 0, scratch_size = 0;
    std::vector<uint64_t> offsets;
    size_t taken = 0;
    for (; taken < g.pending.size() && builds.size() < kBuildsPerFrame && tris < kBuildTrisPerFrame; taken++) {
      auto it = g.meshes.find(g.pending[taken]);
      g.pending_set.erase(g.pending[taken]);
      if (it == g.meshes.end() || it->second.blas || it->second.failed) continue;
      Mesh& m = it->second;
      MTLAccelerationStructureTriangleGeometryDescriptor* geo = [MTLAccelerationStructureTriangleGeometryDescriptor descriptor];
      geo.vertexBuffer = m.vertices;
      geo.vertexStride = 12;
      geo.vertexFormat = MTLAttributeFormatFloat3;
      geo.indexBuffer = m.indices;
      geo.indexType = MTLIndexTypeUInt32;
      geo.triangleCount = m.index_count / 3;
      geo.opaque = YES;
      MTLPrimitiveAccelerationStructureDescriptor* desc = [MTLPrimitiveAccelerationStructureDescriptor descriptor];
      desc.geometryDescriptors = @[ geo ];
      MTLAccelerationStructureSizes sizes = [g.device accelerationStructureSizesWithDescriptor:desc];
      m.blas = [g.device newAccelerationStructureWithSize:sizes.accelerationStructureSize];
      if (!m.blas) { m.failed = true; continue; }
      offsets.push_back(scratch_size);
      scratch_size += (sizes.buildScratchBufferSize + 255) & ~uint64_t(255);
      builds.push_back({&m, desc});
      tris += m.index_count / 3;
    }
    g.pending.erase(g.pending.begin(), g.pending.begin() + taken);
    if (!builds.empty()) {
      if (!g.scratch || g.scratch.length < scratch_size)
        g.scratch = [g.device newBufferWithLength:std::max<uint64_t>(scratch_size, 64ull << 20) options:MTLResourceStorageModePrivate];
      id<MTLAccelerationStructureCommandEncoder> enc = [cb accelerationStructureCommandEncoderWithDescriptor:TimedPass(slot, 0)];
      for (size_t i = 0; i < builds.size(); i++)
        [enc buildAccelerationStructure:builds[i].first->blas descriptor:builds[i].second scratchBuffer:g.scratch
                    scratchBufferOffset:offsets[i]];
      [enc endEncoding];
      g.built += builds.size(), g.built_tris += tris;
    }
  }

  // The scene: this frame's instances of built meshes.
  NSMutableArray<id<MTLAccelerationStructure>>* structures = [NSMutableArray array];
  std::unordered_map<Mesh*, uint32_t> index_of;
  auto& ib = g.instance_buffers[slot];
  if (!ib) ib = [g.device newBufferWithLength:kMaxInstances * sizeof(MTLAccelerationStructureInstanceDescriptor)
                                     options:MTLResourceStorageModeShared];
  auto* descs = static_cast<MTLAccelerationStructureInstanceDescriptor*>(ib.contents);
  uint32_t count = 0;
  for (const Instance& inst : g.instances) {
    if (!inst.mesh->blas) continue;
    auto [it, fresh] = index_of.try_emplace(inst.mesh, uint32_t(structures.count));
    if (fresh) [structures addObject:inst.mesh->blas];
    MTLAccelerationStructureInstanceDescriptor& d = descs[count++];
    std::memset(&d, 0, sizeof(d));
    std::memcpy(&d.transformationMatrix, inst.m, sizeof(inst.m));
    d.options = MTLAccelerationStructureInstanceOptionOpaque;
    d.mask = 0xFF;
    d.accelerationStructureIndex = it->second;
  }
  if (!count) return false;
  MTLInstanceAccelerationStructureDescriptor* sd = [MTLInstanceAccelerationStructureDescriptor descriptor];
  sd.instancedAccelerationStructures = structures;
  sd.instanceCount = count;
  sd.instanceDescriptorBuffer = ib;
  MTLAccelerationStructureSizes ss = [g.device accelerationStructureSizesWithDescriptor:sd];
  if (!g.scenes[slot] || g.scene_sizes[slot] < ss.accelerationStructureSize) {
    g.scene_sizes[slot] = ss.accelerationStructureSize + (ss.accelerationStructureSize >> 2);
    g.scenes[slot] = [g.device newAccelerationStructureWithSize:g.scene_sizes[slot]];
  }
  if (!g.scratch || g.scratch.length < ss.buildScratchBufferSize)
    g.scratch = [g.device newBufferWithLength:std::max<uint64_t>(ss.buildScratchBufferSize, 64ull << 20)
                                      options:MTLResourceStorageModePrivate];
  {
    id<MTLAccelerationStructureCommandEncoder> enc = [cb accelerationStructureCommandEncoderWithDescriptor:TimedPass(slot, 2)];
    [enc buildAccelerationStructure:g.scenes[slot] descriptor:sd scratchBuffer:g.scratch scratchBufferOffset:0];
    [enc endEncoding];
  }

  g.scene_structures = structures;
  g.scene_count = count;
  g.scene_ok = true;
  return true;
}

id<MTLCommandBuffer> Trace(plume::RenderCommandList* list, const ShadowInputs& in, Params& p) {
  if (!in.target || !in.depth || !in.width || !in.height) return nil;
  id<MTLTexture> depth = (__bridge id<MTLTexture>)in.depth->getNativeHandle();
  if (!depth) return nil;
  id<MTLCommandBuffer> cb = (__bridge id<MTLCommandBuffer>)list->beginExternalEncoding();
  if (!cb) return nil;
  const uint32_t slot = uint32_t(in.frame % kSlots);
  if (!BuildScene(cb, in.frame)) return nil;
  NSArray<id<MTLAccelerationStructure>>* structures = g.scene_structures;
  const uint32_t count = g.scene_count;

  // Visibility, accumulated and filtered, at the target's size.
  if (g.tex_w != in.width || g.tex_h != in.height) {
    g.raw = MakeTexture(MTLPixelFormatRGBA32Float, in.width, in.height);
    g.history[0] = MakeTexture(MTLPixelFormatRGBA32Float, in.width, in.height);
    g.history[1] = MakeTexture(MTLPixelFormatRGBA32Float, in.width, in.height);
    g.filtered = MakeTexture(MTLPixelFormatRG16Float, in.width, in.height);
    g.tex_w = in.width, g.tex_h = in.height;
  }
  p = {};
  // Inverse of the view-projection (row vectors), by cofactors.
  {
    const float* m = in.view_proj;
    float inv[16];
    inv[0] = m[5] * m[10] * m[15] - m[5] * m[11] * m[14] - m[9] * m[6] * m[15] + m[9] * m[7] * m[14] + m[13] * m[6] * m[11] - m[13] * m[7] * m[10];
    inv[4] = -m[4] * m[10] * m[15] + m[4] * m[11] * m[14] + m[8] * m[6] * m[15] - m[8] * m[7] * m[14] - m[12] * m[6] * m[11] + m[12] * m[7] * m[10];
    inv[8] = m[4] * m[9] * m[15] - m[4] * m[11] * m[13] - m[8] * m[5] * m[15] + m[8] * m[7] * m[13] + m[12] * m[5] * m[11] - m[12] * m[7] * m[9];
    inv[12] = -m[4] * m[9] * m[14] + m[4] * m[10] * m[13] + m[8] * m[5] * m[14] - m[8] * m[6] * m[13] - m[12] * m[5] * m[10] + m[12] * m[6] * m[9];
    inv[1] = -m[1] * m[10] * m[15] + m[1] * m[11] * m[14] + m[9] * m[2] * m[15] - m[9] * m[3] * m[14] - m[13] * m[2] * m[11] + m[13] * m[3] * m[10];
    inv[5] = m[0] * m[10] * m[15] - m[0] * m[11] * m[14] - m[8] * m[2] * m[15] + m[8] * m[3] * m[14] + m[12] * m[2] * m[11] - m[12] * m[3] * m[10];
    inv[9] = -m[0] * m[9] * m[15] + m[0] * m[11] * m[13] + m[8] * m[1] * m[15] - m[8] * m[3] * m[13] - m[12] * m[1] * m[11] + m[12] * m[3] * m[9];
    inv[13] = m[0] * m[9] * m[14] - m[0] * m[10] * m[13] - m[8] * m[1] * m[14] + m[8] * m[2] * m[13] + m[12] * m[1] * m[10] - m[12] * m[2] * m[9];
    inv[2] = m[1] * m[6] * m[15] - m[1] * m[7] * m[14] - m[5] * m[2] * m[15] + m[5] * m[3] * m[14] + m[13] * m[2] * m[7] - m[13] * m[3] * m[6];
    inv[6] = -m[0] * m[6] * m[15] + m[0] * m[7] * m[14] + m[4] * m[2] * m[15] - m[4] * m[3] * m[14] - m[12] * m[2] * m[7] + m[12] * m[3] * m[6];
    inv[10] = m[0] * m[5] * m[15] - m[0] * m[7] * m[13] - m[4] * m[1] * m[15] + m[4] * m[3] * m[13] + m[12] * m[1] * m[7] - m[12] * m[3] * m[5];
    inv[14] = -m[0] * m[5] * m[14] + m[0] * m[6] * m[13] + m[4] * m[1] * m[14] - m[4] * m[2] * m[13] - m[12] * m[1] * m[6] + m[12] * m[2] * m[5];
    inv[3] = -m[1] * m[6] * m[11] + m[1] * m[7] * m[10] + m[5] * m[2] * m[11] - m[5] * m[3] * m[10] - m[9] * m[2] * m[7] + m[9] * m[3] * m[6];
    inv[7] = m[0] * m[6] * m[11] - m[0] * m[7] * m[10] - m[4] * m[2] * m[11] + m[4] * m[3] * m[10] + m[8] * m[2] * m[7] - m[8] * m[3] * m[6];
    inv[11] = -m[0] * m[5] * m[11] + m[0] * m[7] * m[9] + m[4] * m[1] * m[11] - m[4] * m[3] * m[9] - m[8] * m[1] * m[7] + m[8] * m[3] * m[5];
    inv[15] = m[0] * m[5] * m[10] - m[0] * m[6] * m[9] - m[4] * m[1] * m[10] + m[4] * m[2] * m[9] + m[8] * m[1] * m[6] - m[8] * m[2] * m[5];
    const float det = m[0] * inv[0] + m[1] * inv[4] + m[2] * inv[8] + m[3] * inv[12];
    if (!(std::fabs(det) > 1e-20f)) return nil;
    // Metal's float4x4 is column-major and `v * M` multiplies by columns: the row-vector matrix
    // goes in transposed (its rows become the columns).
    for (int r = 0; r < 4; r++)
      for (int c = 0; c < 4; c++) p.inv_vp[c * 4 + r] = inv[r * 4 + c] / det;
    for (int r = 0; r < 4; r++)
      for (int c = 0; c < 4; c++) p.prev_vp[c * 4 + r] = in.prev_view_proj[r * 4 + c];
    // The camera: what clip space's (0, 0, 1, 0) comes from (perspective: the eye).
    if (std::fabs(inv[11]) > 1e-12f) {
      p.eye[0] = inv[8] / inv[11], p.eye[1] = inv[9] / inv[11], p.eye[2] = inv[10] / inv[11];
    } else {
      p.eye[0] = in.eye[0], p.eye[1] = in.eye[1], p.eye[2] = in.eye[2];
    }
  }
  const float len = std::sqrt(in.sun_dir[0] * in.sun_dir[0] + in.sun_dir[1] * in.sun_dir[1] + in.sun_dir[2] * in.sun_dir[2]);
  if (!(len > 1e-6f)) return nil;
  p.sun[0] = in.sun_dir[0] / len, p.sun[1] = in.sun_dir[1] / len, p.sun[2] = in.sun_dir[2] / len;
  p.sun[3] = float(std::tan(REXCVAR_GET(gtav_rt_sun_radius) * M_PI / 180.0));
  p.size[0] = in.width, p.size[1] = in.height;
  p.frame = uint32_t(in.frame);
  p.rays = uint32_t(std::clamp(REXCVAR_GET(gtav_rt_shadow_rays), 1, 16));
  p.history = in.history ? 1 : 0;
  p.debug = uint32_t(REXCVAR_GET(gtav_rt_debug));

  id<MTLTexture> prev = g.history[g.history_index], next = g.history[g.history_index ^ 1];
  g.history_index ^= 1;
  {
    MTLComputePassDescriptor* cd = [MTLComputePassDescriptor computePassDescriptor];
    if (g.timers[slot]) {
      cd.sampleBufferAttachments[0].sampleBuffer = g.timers[slot];
      cd.sampleBufferAttachments[0].startOfEncoderSampleIndex = 4;
      cd.sampleBufferAttachments[0].endOfEncoderSampleIndex = 5;
    }
    id<MTLComputeCommandEncoder> enc = [cb computeCommandEncoderWithDescriptor:cd];
    [enc setComputePipelineState:g.visibility];
    [enc setTexture:depth atIndex:0];
    [enc setTexture:prev atIndex:1];
    [enc setTexture:next atIndex:2];
    [enc setAccelerationStructure:g.scenes[slot] atBufferIndex:0];
    [enc setBytes:&p length:sizeof(p) atIndex:1];
    for (id<MTLAccelerationStructure> s in structures) [enc useResource:s usage:MTLResourceUsageRead];
    MTLSize tg = MTLSizeMake(8, 8, 1), grid = MTLSizeMake(in.width, in.height, 1);
    [enc dispatchThreads:grid threadsPerThreadgroup:tg];
    [enc setComputePipelineState:g.filter];
    [enc setTexture:next atIndex:0];
    [enc setTexture:g.filtered atIndex:1];
    [enc dispatchThreads:grid threadsPerThreadgroup:tg];
    [enc endEncoding];
  }
  if (id<MTLCounterSampleBuffer> timer = g.timers[slot]) {
    [cb addCompletedHandler:^(id<MTLCommandBuffer>) {
      NSData* data = [timer resolveCounterRange:NSMakeRange(0, 6)];
      if (!data || data.length < 6 * sizeof(MTLCounterResultTimestamp)) return;
      const auto* t = static_cast<const MTLCounterResultTimestamp*>(data.bytes);
      auto span = [&](int i) {
        const uint64_t a = t[i].timestamp, b = t[i + 1].timestamp;
        return a && b && b > a && a != MTLCounterErrorValue && b != MTLCounterErrorValue ? double(b - a) : 0.0;
      };
      std::lock_guard tl(g.timing_mutex);
      g.gpu_ns[0] += span(0), g.gpu_ns[1] += span(2), g.gpu_ns[2] += span(4);
      g.gpu_frames++;
    }];
  }
  return cb;
}

}  // namespace

namespace {
// The target's alpha back as it was before the lights (they wrote their visibility into it).
void EndLightsLocked(id<MTLCommandBuffer> cb) {
  id<MTLTexture> target = g.light_saved_from;
  g.light_saved_from = nil;
  if (!target) return;
  id<MTLRenderPipelineState> restore = TargetPipeline(Pass::kRestoreAlpha, target.pixelFormat, 8);
  if (!restore) return;
  MTLRenderPassDescriptor* rp = [MTLRenderPassDescriptor renderPassDescriptor];
  rp.colorAttachments[0].texture = target;
  rp.colorAttachments[0].loadAction = MTLLoadActionLoad;
  rp.colorAttachments[0].storeAction = MTLStoreActionStore;
  id<MTLRenderCommandEncoder> re = [cb renderCommandEncoderWithDescriptor:rp];
  [re setRenderPipelineState:restore];
  MTLViewport vp = {0, 0, double(target.width), double(target.height), 0, 1};
  [re setViewport:vp];
  [re setFragmentTexture:g.light_saved atIndex:0];
  [re drawPrimitives:MTLPrimitiveTypeTriangle vertexStart:0 vertexCount:3];
  [re endEncoding];
}

// Inverse of a row-vector view-projection, transposed into Metal's column-major float4x4, and the
// camera (what clip space's (0, 0, 1, 0) comes from). False: singular.
bool InverseViewProj(const float* m, float out[16], float eye[3]) {
  float inv[16];
  inv[0] = m[5] * m[10] * m[15] - m[5] * m[11] * m[14] - m[9] * m[6] * m[15] + m[9] * m[7] * m[14] + m[13] * m[6] * m[11] - m[13] * m[7] * m[10];
  inv[4] = -m[4] * m[10] * m[15] + m[4] * m[11] * m[14] + m[8] * m[6] * m[15] - m[8] * m[7] * m[14] - m[12] * m[6] * m[11] + m[12] * m[7] * m[10];
  inv[8] = m[4] * m[9] * m[15] - m[4] * m[11] * m[13] - m[8] * m[5] * m[15] + m[8] * m[7] * m[13] + m[12] * m[5] * m[11] - m[12] * m[7] * m[9];
  inv[12] = -m[4] * m[9] * m[14] + m[4] * m[10] * m[13] + m[8] * m[5] * m[14] - m[8] * m[6] * m[13] - m[12] * m[5] * m[10] + m[12] * m[6] * m[9];
  inv[1] = -m[1] * m[10] * m[15] + m[1] * m[11] * m[14] + m[9] * m[2] * m[15] - m[9] * m[3] * m[14] - m[13] * m[2] * m[11] + m[13] * m[3] * m[10];
  inv[5] = m[0] * m[10] * m[15] - m[0] * m[11] * m[14] - m[8] * m[2] * m[15] + m[8] * m[3] * m[14] + m[12] * m[2] * m[11] - m[12] * m[3] * m[10];
  inv[9] = -m[0] * m[9] * m[15] + m[0] * m[11] * m[13] + m[8] * m[1] * m[15] - m[8] * m[3] * m[13] - m[12] * m[1] * m[11] + m[12] * m[3] * m[9];
  inv[13] = m[0] * m[9] * m[14] - m[0] * m[10] * m[13] - m[8] * m[1] * m[14] + m[8] * m[2] * m[13] + m[12] * m[1] * m[10] - m[12] * m[2] * m[9];
  inv[2] = m[1] * m[6] * m[15] - m[1] * m[7] * m[14] - m[5] * m[2] * m[15] + m[5] * m[3] * m[14] + m[13] * m[2] * m[7] - m[13] * m[3] * m[6];
  inv[6] = -m[0] * m[6] * m[15] + m[0] * m[7] * m[14] + m[4] * m[2] * m[15] - m[4] * m[3] * m[14] - m[12] * m[2] * m[7] + m[12] * m[3] * m[6];
  inv[10] = m[0] * m[5] * m[15] - m[0] * m[7] * m[13] - m[4] * m[1] * m[15] + m[4] * m[3] * m[13] + m[12] * m[1] * m[7] - m[12] * m[3] * m[5];
  inv[14] = -m[0] * m[5] * m[14] + m[0] * m[6] * m[13] + m[4] * m[1] * m[14] - m[4] * m[2] * m[13] - m[12] * m[1] * m[6] + m[12] * m[2] * m[5];
  inv[3] = -m[1] * m[6] * m[11] + m[1] * m[7] * m[10] + m[5] * m[2] * m[11] - m[5] * m[3] * m[10] - m[9] * m[2] * m[7] + m[9] * m[3] * m[6];
  inv[7] = m[0] * m[6] * m[11] - m[0] * m[7] * m[10] - m[4] * m[2] * m[11] + m[4] * m[3] * m[10] + m[8] * m[2] * m[7] - m[8] * m[3] * m[6];
  inv[11] = -m[0] * m[5] * m[11] + m[0] * m[7] * m[9] + m[4] * m[1] * m[11] - m[4] * m[3] * m[9] - m[8] * m[1] * m[7] + m[8] * m[3] * m[5];
  inv[15] = m[0] * m[5] * m[10] - m[0] * m[6] * m[9] - m[4] * m[1] * m[10] + m[4] * m[2] * m[9] + m[8] * m[1] * m[6] - m[8] * m[2] * m[5];
  const float det = m[0] * inv[0] + m[1] * inv[4] + m[2] * inv[8] + m[3] * inv[12];
  if (!(std::fabs(det) > 1e-20f) || !(std::fabs(inv[11]) > 1e-12f)) return false;
  for (int r = 0; r < 4; r++)
    for (int c = 0; c < 4; c++) out[c * 4 + r] = inv[r * 4 + c] / det;
  eye[0] = inv[8] / inv[11], eye[1] = inv[9] / inv[11], eye[2] = inv[10] / inv[11];
  return true;
}
}  // namespace

bool ApplySunShadows(plume::RenderCommandList* list, const ShadowInputs& in) {
  if (!Available()) return false;
  std::lock_guard lock(g.mutex);
  id<MTLTexture> target = in.target ? (__bridge id<MTLTexture>)in.target->getNativeHandle() : nil;
  Params p;
  id<MTLCommandBuffer> cb = target ? Trace(list, in, p) : nil;
  if (!cb) return false;
  id<MTLRenderPipelineState> pipeline = TargetPipeline(Pass::kMultiply, target.pixelFormat, in.write_mask);
  if (!pipeline) return false;
  DrawToTarget(cb, target, pipeline, in.width, in.height, &p, sizeof(p), false);
  return true;
}

bool BeginSunShadows(plume::RenderCommandList* list, const ShadowInputs& in) {
  if (!Available()) return false;
  std::lock_guard lock(g.mutex);
  g.pending_target = nil;
  id<MTLTexture> target = in.target ? (__bridge id<MTLTexture>)in.target->getNativeHandle() : nil;
  if (!target || target.sampleCount != 1 || !TargetPipeline(Pass::kCombine, target.pixelFormat, in.write_mask)) return false;
  Params p;
  id<MTLCommandBuffer> cb = Trace(list, in, p);
  if (!cb) return false;
  if (!g.before || g.before.width != target.width || g.before.height != target.height ||
      g.before.pixelFormat != target.pixelFormat) {
    MTLTextureDescriptor* d = [MTLTextureDescriptor texture2DDescriptorWithPixelFormat:target.pixelFormat
                                                                                 width:target.width
                                                                                height:target.height
                                                                             mipmapped:NO];
    d.usage = MTLTextureUsageShaderRead;
    d.storageMode = MTLStorageModePrivate;
    g.before = [g.device newTextureWithDescriptor:d];
    g.after = [g.device newTextureWithDescriptor:d];
    if (!g.before || !g.after) return false;
  }
  CopyTexture(cb, target, g.before);
  g.pending_target = target;
  g.pending_mask = in.write_mask;
  g.pending_params.assign(reinterpret_cast<const uint8_t*>(&p), reinterpret_cast<const uint8_t*>(&p) + sizeof(p));
  return true;
}

void FinishSunShadows(plume::RenderCommandList* list) {
  std::lock_guard lock(g.mutex);
  id<MTLTexture> target = g.pending_target;
  g.pending_target = nil;
  if (!target) return;
  id<MTLCommandBuffer> cb = (__bridge id<MTLCommandBuffer>)list->beginExternalEncoding();
  if (!cb) return;
  CopyTexture(cb, target, g.after);
  const auto* p = reinterpret_cast<const Params*>(g.pending_params.data());
  // GTAV_RT_DUMP=<dir> (diagnostic): <dir>/rt_dump_request -> this frame's ray-traced visibility,
  // its surroundings' darkest and the cascades' factor (alpha after / before) as PGM images.
  static const char* dump_dir = std::getenv("GTAV_RT_DUMP");
  if (dump_dir && std::filesystem::exists(std::string(dump_dir) + "/rt_dump_request")) {
    std::filesystem::remove(std::string(dump_dir) + "/rt_dump_request");
    const uint32_t w = p->size[0], h = p->size[1];
    const NSUInteger bpp = target.pixelFormat == MTLPixelFormatRGBA8Unorm || target.pixelFormat == MTLPixelFormatBGRA8Unorm ? 4 : 0;
    REXLOG_INFO("[rt] dump {}x{} target format {} sun ({:.3f},{:.3f},{:.3f}) eye ({:.1f},{:.1f},{:.1f})", w, h,
                uint32_t(target.pixelFormat), p->sun[0], p->sun[1], p->sun[2], p->eye[0], p->eye[1], p->eye[2]);
    id<MTLBuffer> vis = [g.device newBufferWithLength:size_t(w) * h * 4 options:MTLResourceStorageModeShared];
    id<MTLBuffer> bb = bpp ? [g.device newBufferWithLength:size_t(w) * h * 4 options:MTLResourceStorageModeShared] : nil;
    id<MTLBuffer> ab = bpp ? [g.device newBufferWithLength:size_t(w) * h * 4 options:MTLResourceStorageModeShared] : nil;
    id<MTLBlitCommandEncoder> b = [cb blitCommandEncoder];
    [b copyFromTexture:g.filtered sourceSlice:0 sourceLevel:0 sourceOrigin:MTLOriginMake(0, 0, 0) sourceSize:MTLSizeMake(w, h, 1)
              toBuffer:vis destinationOffset:0 destinationBytesPerRow:w * 4 destinationBytesPerImage:size_t(w) * h * 4];
    if (bpp) {
      [b copyFromTexture:g.before sourceSlice:0 sourceLevel:0 sourceOrigin:MTLOriginMake(0, 0, 0) sourceSize:MTLSizeMake(w, h, 1)
                toBuffer:bb destinationOffset:0 destinationBytesPerRow:w * 4 destinationBytesPerImage:size_t(w) * h * 4];
      [b copyFromTexture:g.after sourceSlice:0 sourceLevel:0 sourceOrigin:MTLOriginMake(0, 0, 0) sourceSize:MTLSizeMake(w, h, 1)
                toBuffer:ab destinationOffset:0 destinationBytesPerRow:w * 4 destinationBytesPerImage:size_t(w) * h * 4];
    }
    [b endEncoding];
    std::string dir = dump_dir;
    [cb addCompletedHandler:^(id<MTLCommandBuffer>) {
      auto write = [&](const char* name, auto value) {
        FILE* f = std::fopen((dir + "/" + name).c_str(), "wb");
        if (!f) return;
        std::fprintf(f, "P5\n%u %u\n255\n", w, h);
        std::vector<uint8_t> row(w);
        for (uint32_t y = 0; y < h; y++) {
          for (uint32_t x = 0; x < w; x++) row[x] = uint8_t(std::clamp(value(size_t(y) * w + x), 0.0f, 1.0f) * 255.0f + 0.5f);
          std::fwrite(row.data(), 1, w, f);
        }
        std::fclose(f);
      };
      const auto* v = static_cast<const __fp16*>(vis.contents);
      write("rt_vis.pgm", [&](size_t i) { return float(v[i * 2]); });
      write("rt_near.pgm", [&](size_t i) { return float(v[i * 2 + 1]); });
      if (bb) {
        const auto* x = static_cast<const uint8_t*>(bb.contents);
        const auto* y = static_cast<const uint8_t*>(ab.contents);
        write("rt_cascades.pgm", [&](size_t i) { return x[i * 4 + 3] ? float(y[i * 4 + 3]) / float(x[i * 4 + 3]) : 1.0f; });
        write("rt_before.pgm", [&](size_t i) { return float(x[i * 4 + 3]) / 255.0f; });
      }
    }];
  }
  DrawToTarget(cb, target, TargetPipeline(Pass::kCombine, target.pixelFormat, g.pending_mask), p->size[0], p->size[1],
               p, sizeof(Params), true);
}

bool ShadowLight(plume::RenderCommandList* list, const LightInputs& in) {
  if (!Available() || !REXCVAR_GET(gtav_rt_light_shadows) || !in.target || !in.depth || !in.width || !in.height)
    return false;
  std::lock_guard lock(g.mutex);
  g.lights_total++;
  const uint32_t max_lights = uint32_t(std::max(REXCVAR_GET(gtav_rt_max_lights), 0));
  const float range = in.light[3];
  if (!(range > 0.1f && range < 200.0f)) return g.light_skips[1]++, false;
  // The light's sphere on screen (its box's corners; one behind the camera: the whole screen).
  const float* m = in.view_proj;
  float x0 = 1, y0 = 1, x1 = -1, y1 = -1;
  bool whole = false;
  for (int c = 0; c < 8; c++) {
    const float v[3] = {in.light[0] + (c & 1 ? range : -range), in.light[1] + (c & 2 ? range : -range),
                        in.light[2] + (c & 4 ? range : -range)};
    float clip[4];
    for (int k = 0; k < 4; k++) clip[k] = v[0] * m[k] + v[1] * m[4 + k] + v[2] * m[8 + k] + m[12 + k];
    if (clip[3] < 0.05f) {
      whole = true;
      break;
    }
    const float nx = clip[0] / clip[3], ny = clip[1] / clip[3];
    x0 = std::min(x0, nx), x1 = std::max(x1, nx), y0 = std::min(y0, ny), y1 = std::max(y1, ny);
  }
  uint32_t ox = 0, oy = 0, ex = in.width, ey = in.height;
  if (!whole) {
    x0 = std::max(x0, -1.0f), x1 = std::min(x1, 1.0f), y0 = std::max(y0, -1.0f), y1 = std::min(y1, 1.0f);
    if (x0 >= x1 || y0 >= y1) return g.light_skips[2]++, false;  // off screen
    const int px0 = std::max(0, int((x0 * 0.5f + 0.5f) * in.width) - 3);
    const int px1 = std::min(int(in.width), int((x1 * 0.5f + 0.5f) * in.width) + 3);
    const int py0 = std::max(0, int((0.5f - y1 * 0.5f) * in.height) - 3);
    const int py1 = std::min(int(in.height), int((0.5f - y0 * 0.5f) * in.height) + 3);
    if (px1 - px0 < 16 || py1 - py0 < 16) return g.light_skips[3]++, false;
    ox = uint32_t(px0), oy = uint32_t(py0), ex = uint32_t(px1 - px0), ey = uint32_t(py1 - py0);
  }
  // The lights covering the most of the screen get them: this frame's at least as large as the
  // previous frame's max_lights-th largest (the draws come in no useful order).
  const float coverage = float(ex) * float(ey);
  g.light_coverage.push_back(coverage);
  if (coverage < g.light_threshold) return g.light_skips[4]++, false;
  if (g.lights_frame >= max_lights) return g.light_skips[0]++, false;
  if (whole) g.light_skips[5]++;
  id<MTLTexture> target = (__bridge id<MTLTexture>)in.target->getNativeHandle();
  id<MTLTexture> depth = (__bridge id<MTLTexture>)in.depth->getNativeHandle();
  if (!target || !depth || target.sampleCount != 1) return false;
  id<MTLRenderPipelineState> alpha =
      TargetPipeline(Pass::kLightAlpha, target.pixelFormat, REXCVAR_GET(gtav_rt_debug) == 9 ? 0xF : 8);
  if (!alpha || !TargetPipeline(Pass::kRestoreAlpha, target.pixelFormat, 8)) return false;
  struct {
    float inv_vp[16];
    float light[4], eye[4];
    uint32_t size[2], origin[2], extent[2];
    uint32_t rays, pad;
  } p{};
  if (!InverseViewProj(in.view_proj, p.inv_vp, p.eye)) return false;
  id<MTLCommandBuffer> cb = (__bridge id<MTLCommandBuffer>)list->beginExternalEncoding();
  if (!cb || !BuildScene(cb, in.frame)) return false;
  if (!g.light_vis || g.light_vis.width != in.width || g.light_vis.height != in.height)
    g.light_vis = MakeTexture(MTLPixelFormatRG16Float, in.width, in.height);
  // The target's alpha before the first light, for EndLights.
  if (g.light_saved_from != target) {
    if (g.light_saved_from) EndLightsLocked(cb);
    if (!g.light_saved || g.light_saved.width != target.width || g.light_saved.height != target.height ||
        g.light_saved.pixelFormat != target.pixelFormat) {
      MTLTextureDescriptor* d = [MTLTextureDescriptor texture2DDescriptorWithPixelFormat:target.pixelFormat
                                                                                   width:target.width
                                                                                  height:target.height
                                                                               mipmapped:NO];
      d.usage = MTLTextureUsageShaderRead;
      d.storageMode = MTLStorageModePrivate;
      g.light_saved = [g.device newTextureWithDescriptor:d];
      if (!g.light_saved) return false;
    }
    CopyTexture(cb, target, g.light_saved);
    g.light_saved_from = target;
    static bool logged = false;
    if (!logged) {
      logged = true;
      REXLOG_INFO("[rt] local light shadows: light target {}x{} format {}", target.width, target.height,
                  uint32_t(target.pixelFormat));
    }
  }
  std::memcpy(p.light, in.light, sizeof(p.light));
  p.eye[3] = float(std::max(REXCVAR_GET(gtav_rt_lamp_size), 0.0) + 0.01 * range);
  p.size[0] = in.width, p.size[1] = in.height;
  p.origin[0] = ox, p.origin[1] = oy, p.extent[0] = ex, p.extent[1] = ey;
  p.rays = uint32_t(std::clamp(REXCVAR_GET(gtav_rt_light_rays), 1, 32));
  {
    const uint32_t slot = uint32_t(in.frame % kSlots);
    id<MTLCounterSampleBuffer> timer = g.light_timers[slot];
    if (g.lights_frame == 0) {
      g.light_timed[slot] = 0;
      if (timer)
        [cb addCompletedHandler:^(id<MTLCommandBuffer>) {
          const uint32_t n = std::min<uint32_t>(g.light_timed[slot], 64);
          if (!n) return;
          NSData* data = [timer resolveCounterRange:NSMakeRange(0, 2 * n)];
          if (!data || data.length < 2 * n * sizeof(MTLCounterResultTimestamp)) return;
          const auto* t = static_cast<const MTLCounterResultTimestamp*>(data.bytes);
          double ns = 0;
          for (uint32_t i = 0; i < n; i++) {
            const uint64_t a = t[2 * i].timestamp, b = t[2 * i + 1].timestamp;
            if (a && b > a && b != MTLCounterErrorValue) ns += double(b - a);
          }
          std::lock_guard tl(g.timing_mutex);
          g.gpu_ns[3] += ns;
          g.light_gpu_frames++;
        }];
    }
    MTLComputePassDescriptor* cd = [MTLComputePassDescriptor computePassDescriptor];
    if (timer && g.light_timed[slot] < 64) {
      cd.sampleBufferAttachments[0].sampleBuffer = timer;
      cd.sampleBufferAttachments[0].startOfEncoderSampleIndex = 2 * g.light_timed[slot];
      cd.sampleBufferAttachments[0].endOfEncoderSampleIndex = 2 * g.light_timed[slot] + 1;
      g.light_timed[slot]++;
    }
    id<MTLComputeCommandEncoder> enc = [cb computeCommandEncoderWithDescriptor:cd];
    [enc setComputePipelineState:g.light_visibility];
    [enc setTexture:depth atIndex:0];
    [enc setTexture:g.light_vis atIndex:1];
    [enc setAccelerationStructure:g.scenes[g.scene_slot] atBufferIndex:0];
    [enc setBytes:&p length:sizeof(p) atIndex:1];
    for (id<MTLAccelerationStructure> s in g.scene_structures) [enc useResource:s usage:MTLResourceUsageRead];
    [enc dispatchThreads:MTLSizeMake(ex, ey, 1) threadsPerThreadgroup:MTLSizeMake(8, 8, 1)];
    [enc endEncoding];
  }
  // Its visibility into the target's alpha over the rectangle.
  MTLRenderPassDescriptor* rp = [MTLRenderPassDescriptor renderPassDescriptor];
  rp.colorAttachments[0].texture = target;
  rp.colorAttachments[0].loadAction = MTLLoadActionLoad;
  rp.colorAttachments[0].storeAction = MTLStoreActionStore;
  id<MTLRenderCommandEncoder> re = [cb renderCommandEncoderWithDescriptor:rp];
  [re setRenderPipelineState:alpha];
  MTLViewport vp = {0, 0, double(in.width), double(in.height), 0, 1};
  [re setViewport:vp];
  MTLScissorRect sc = {ox, oy, ex, ey};
  [re setScissorRect:sc];
  [re setFragmentTexture:g.light_vis atIndex:0];
  const uint32_t debug = uint32_t(REXCVAR_GET(gtav_rt_debug));
  [re setFragmentBytes:&debug length:sizeof(debug) atIndex:1];
  [re drawPrimitives:MTLPrimitiveTypeTriangle vertexStart:0 vertexCount:3];
  [re endEncoding];
  if (g.stat_frames % 300 == 299 && g.lights_frame < 6)
    REXLOG_INFO("[rt] light ({:.1f},{:.1f},{:.1f}) range {:.1f} rect {},{} {}x{} of {}x{}, target {}x{}", in.light[0],
                in.light[1], in.light[2], range, ox, oy, ex, ey, in.width, in.height, target.width, target.height);
  g.lights_frame++;
  g.lights_shadowed++;
  return true;
}

void EndLights(plume::RenderCommandList* list) {
  std::lock_guard lock(g.mutex);
  if (!g.light_saved_from) return;
  id<MTLCommandBuffer> cb = (__bridge id<MTLCommandBuffer>)list->beginExternalEncoding();
  if (cb) EndLightsLocked(cb);
  g.light_saved_from = nil;
}

void EndFrame() {
  if (!g.ok) return;
  std::lock_guard lock(g.mutex);
  g.instances.clear();
  g.instance_keys.clear();
  g.pending_target = nil;
  g.light_saved_from = nil;
  g.lights_frame = 0;
  {
    const size_t k = size_t(std::max(REXCVAR_GET(gtav_rt_max_lights), 1));
    auto& c = g.light_coverage;
    if (c.size() > k) {
      std::nth_element(c.begin(), c.begin() + (k - 1), c.end(), std::greater<float>());
      g.light_threshold = c[k - 1] * 0.95f;  // (a little under: the frame's own lights move)
    } else {
      g.light_threshold = 0;
    }
    c.clear();
  }
  if (++g.stat_frames % 300 == 0) {
    double ms[4] = {};
    {
      std::lock_guard tl(g.timing_mutex);
      const double n = std::max<double>(g.gpu_frames, 1), nl = std::max<double>(g.light_gpu_frames, 1);
      for (int i = 0; i < 4; i++) ms[i] = g.gpu_ns[i] * g.tick_ns / (i == 3 ? nl : n) / 1e6, g.gpu_ns[i] = 0;
      g.gpu_frames = g.light_gpu_frames = 0;
    }
    REXLOG_INFO("[rt] {} instances of {} structures, {} meshes cached, {} built ({}k triangles) in 300 frames, {} "
                "waiting; lights {:.1f} a frame, {:.1f} shadowed; GPU ms a frame: mesh builds {:.2f}, scene {:.2f}, "
                "sun rays + filter {:.2f}, light rays {:.2f}",
                g.scene_count, g.scene_structures ? g.scene_structures.count : 0, g.meshes.size(), g.built,
                g.built_tris / 1000, g.pending.size(), g.lights_total / 300.0, g.lights_shadowed / 300.0, ms[0], ms[1],
                ms[2], ms[3]);
    g.built = g.built_tris = 0;
    g.lights_total = g.lights_shadowed = 0;
    REXLOG_INFO("[rt] lights skipped in 300 frames: cap {}, range {}, off screen {}, small {}, threshold {} "
                "(threshold {:.0f} px); whole-screen shadowed {}",
                g.light_skips[0], g.light_skips[1], g.light_skips[2], g.light_skips[3], g.light_skips[4],
                g.light_threshold, g.light_skips[5]);
    std::memset(g.light_skips, 0, sizeof(g.light_skips));
  }
  g.frame++;
  std::erase_if(g.graveyard, [](const auto& e) { return g.frame - e.first > kSlots + 2; });
  // Meshes unused for 20 seconds go (streamed out).
  if (g.frame % 300 == 0)
    for (auto it = g.meshes.begin(); it != g.meshes.end();)
      if (g.frame - it->second.last_frame > 600) {
        g.pending_set.erase(it->first);
        if (it->second.blas) g.graveyard.push_back({g.frame, it->second.blas});
        it = g.meshes.erase(it);
      } else {
        ++it;
      }
}

}  // namespace gtav::native::raytrace
