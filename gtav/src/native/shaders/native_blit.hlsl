// gtav - native renderer: present blit (guest front buffer -> swapchain). Uses the backend's
// pipeline layout: texture heap in set 0, samplers in set 3, descriptor indices as push constants.

struct PushConstants {
    uint TextureIndex;
    uint SamplerIndex;
    int2 SourceMinusDest;  // resolves: source texel = destination pixel + this
    float Scale;           // color resolves: value conversion between source and destination
    uint Mode;             // color resolves: 1 = re-encode float channels as 7e3 bit patterns,
                           // 3 = 2x nearest upscale (4x MSAA EDRAM read as a 1x surface)
};

[[vk::push_constant]] ConstantBuffer<PushConstants> g_Push;
Texture2D<float4> g_Textures[] : register(t0, space0);
Texture2D<uint4> g_UintTextures[] : register(t0, space0);  // same heap, integer views (stencil)
SamplerState g_Samplers[] : register(s0, space3);

void VSMain(uint id : SV_VertexID, out float4 position : SV_Position, out float2 uv : TEXCOORD0) {
    uv = float2((id << 1) & 2, id & 2);
    position = float4(uv * 2.0 - 1.0, 0.0, 1.0);  // Vulkan: y = -1 is the top of the target
}

// Present (Mode bits; 0 for the other blits):
// 1: Xbox 360 TV look. The Xbox drove TVs (gamma ~2.5, video black level) and GTA V was graded on
//    them; shown on a computer or phone screen as is (gamma 2.2) the picture is washed out: lifted
//    blacks and shadows, pale colours, a little cool. Measured against an Xbox 360 capture (day and
//    night, 12-03): black at 14/255, then gamma 1.16, warmer white balance.
// 2: Auto HDR into an extended linear sRGB swap chain (1.0 = the screen's SDR white). Scale: the
//    brightest value to use (the screen's EDR headroom, capped). Highlights (the sun, lights, neon,
//    reflections) are expanded towards it, mid-tones, shadows and lit surfaces stay as in SDR. SourceMinusDest.x:
//    the frame without its HUD (0: none), whose difference from the frame marks the HUD, which is
//    kept at SDR white.
// The sRGB curve, as the screen decodes an SDR picture: Auto HDR must give dark pixels the same
// light (a plain 2.2 power made near-black up to ~9x darker than in SDR: crushed shadows).
float3 SrgbToLinear(float3 c) {
    c = saturate(c);
    return lerp(pow((c + 0.055) / 1.055, 2.4), c / 12.92, step(c, 0.04045));
}

float3 TvLook(float3 c) {
    c = pow(saturate((c - 0.054) / (1.0 - 0.054)), 1.16);
    return saturate(c * float3(1.033, 0.991, 0.976));
}

// 8: HUD size. SourceMinusDest.x: the frame without its HUD (the scene); SourceMinusDest.y: the
//    HUD region table (Backend::PrepareHudScale, from GTA V's own HUD layout): per region (row 0)
//    the box it is drawn in and (row 1) the larger box it is shown in, about its own corner of the
//    screen; [0, 2].x the region count, .z the descriptor of the frame before MetalFX's upscale, [i, 2].y 1 for an exclusive region (later regions over its
//    box leave its pixels); (row 3) a box in it that is HUD throughout (the minimap). A pixel in a shown box takes the frame from the region's box
//    there (where it differs from the scene: the HUD); one where a region was drawn but is not shown
//    any more, the scene; any other, the frame as it is (the wheels, the reticle, menus).
float HudMask(float3 frame, float3 scene) {
    float3 d = abs(saturate(frame) - saturate(scene));
    // (Against the game's own frame, not the upscale: soft text edges count, the names stay whole.)
    return saturate(max(d.r, max(d.g, d.b)) * 14.0 - 0.2);
}

float4 PSMain(float4 position : SV_Position, float2 uv : TEXCOORD0) : SV_Target {
    SamplerState smp = g_Samplers[g_Push.SamplerIndex];
    float3 c = g_Textures[g_Push.TextureIndex].SampleLevel(smp, uv, 0).rgb;
    float hud = 0.0;
    const bool hudless = g_Push.SourceMinusDest.x != 0;
    if (hudless) {
        Texture2D<float4> scene_tex = g_Textures[g_Push.SourceMinusDest.x];
        float3 scene = scene_tex.SampleLevel(smp, uv, 0).rgb;
        if ((g_Push.Mode & 8) && g_Push.SourceMinusDest.y != 0) {
            Texture2D<float4> table = g_Textures[g_Push.SourceMinusDest.y];
            int count = int(table.Load(int3(0, 2, 0)).x + 0.5);
            Texture2D<float4> game = g_Textures[asuint(table.Load(int3(0, 2, 0)).z)];  // not upscaled
            // Something over the whole picture after the HUD-less copy (a fade, a loading screen):
            // no HUD to tell apart, the frame as it is (else it came apart into scaled patches).
            float over = 0.0;
            for (int gy = 0; gy < 3; gy++)
                for (int gx = 0; gx < 3; gx++) {
                    float2 p = float2(0.35 + 0.15 * gx, 0.35 + 0.15 * gy);
                    float3 dd = abs(game.SampleLevel(smp, p, 0).rgb - scene_tex.SampleLevel(smp, p, 0).rgb);
                    over += max(dd.r, max(dd.g, dd.b)) > 0.03 ? 1.0 : 0.0;
                }
            if (over >= 5.0) count = 0;
            bool shown_here = false, drawn_here = false;
            for (int i = 0; i < count; i++) {
                float4 drawn = table.Load(int3(i, 0, 0));
                drawn_here = drawn_here || (all(uv >= drawn.xy) && all(uv <= drawn.zw));
                float4 shown = table.Load(int3(i, 1, 0));
                if (shown_here || any(uv < shown.xy) || any(uv > shown.zw)) continue;
                float2 from = drawn.xy + (uv - shown.xy) * (drawn.zw - drawn.xy) / max(shown.zw - shown.xy, 1e-5);
                float3 frame = g_Textures[g_Push.TextureIndex].SampleLevel(smp, from, 0).rgb;
                float3 raw = game.SampleLevel(smp, from, 0).rgb;
                hud = HudMask(raw, scene_tex.SampleLevel(smp, from, 0).rgb);
                float4 opaque = table.Load(int3(i, 3, 0));  // a box that is HUD throughout (the minimap)
                if (all(from >= opaque.xy) && all(from <= opaque.zw) && opaque.z > opaque.x) {
                    // HUD wherever the frame is not the scene: a translucent panel darkens what is
                    // behind it even where that is nearly the scene's colour (the help box's fill);
                    // the box may reach past the panel, where the frame is the scene.
                    // (Darker by a panel's share, not any small difference: the frame and its
                    // HUD-less copy differ slightly everywhere on the iPhone, a square patch.)
                    float3 sc = scene_tex.SampleLevel(smp, from, 0).rgb;
                    const float3 kLuma = float3(0.2126, 0.7152, 0.0722);
                    float fl = dot(saturate(raw), kLuma), sl = dot(saturate(sc), kLuma);
                    if ((sl > 0.02 && fl < sl * 0.8) || table.Load(int3(i, 2, 0)).w > 0.5) hud = 1.0;
                }
                for (int k = 0; k < i; k++) {  // an earlier exclusive region's pixels are its own
                    float4 other = table.Load(int3(k, 0, 0));
                    if (table.Load(int3(k, 2, 0)).y > 0.5 && all(from >= other.xy) && all(from <= other.zw)) hud = 0.0;
                }
                c = lerp(scene, frame, hud);
                shown_here = true;
            }
            if (!shown_here && drawn_here) {
                c = scene;
                hud = 0.0;
            } else if (!shown_here) {
                hud = HudMask(game.SampleLevel(smp, uv, 0).rgb, scene);
            }
        } else {
            hud = HudMask(c, scene);
        }
    }
    if (g_Push.Mode & 1) c = TvLook(c);
    if (g_Push.Mode & 2) {
        float3 sdr = SrgbToLinear(c);
        if (!hudless) hud = 0.0;
        // By the brightest channel, not luminance: a yellow sun, red tail lights and neon are as
        // bright as white for this (by luminance, pale pavement went brighter than the sun). Gain 1
        // up to the knee (55% of SDR white, linear: lit walls, pavement and sky stay as in SDR),
        // then steeply up to the peak at full brightness. The colour is scaled as a whole: hue and
        // saturation are kept.
        float m = max(sdr.r, max(sdr.g, sdr.b));
        const float kKnee = 0.55;
        float t = saturate((m - kKnee) / (1.0 - kKnee));
        t *= t;
        float gain = 1.0 + (max(g_Push.Scale, 1.0) - 1.0) * t * t;
        float3 hdr = sdr * gain;
        return float4(lerp(hdr, sdr, hud), 1.0);
    }
    return float4(c, 1.0);
}

// Depth resolve: copy depth texels (depth-aspect view of the depth target) into an R32_FLOAT
// target; the resolve rectangle is the viewport, SourceMinusDest maps it back to the source.
float PSDepth(float4 position : SV_Position) : SV_Target {
    int2 source = int2(position.xy) + g_Push.SourceMinusDest;
    float d = g_Textures[g_Push.TextureIndex].Load(int3(source, 0)).r;
    if (g_Push.Mode == 2) {
        // D24FS8 source: the Xbox stores depth as 20e4 (20-bit mantissa, truncated, as Xenia's
        // default), and GTA's shadow bias is tuned to it; the host keeps 32-bit floats.
        if (d >= 6.103515625e-5)  // 2^-14, smallest normal 20e4
            d = asfloat(asuint(min(d, 1.99999988)) & ~7u);
        else
            d = floor(d * 17179869184.0) / 17179869184.0;  // denormal step 2^-34
    }
    return d;
}

// Color resolve with format conversion: the destination target has the host format of the guest
// destination texture; Scale converts between the source's and destination's value encodings.
// Xenos 7e3 (3-bit exponent, 7-bit mantissa, [0, 31.875]) from float, as Xenia converts it.
uint Float32To7e3(float f) {
    if (!(f > 0.0)) return 0;
    if (f >= 31.875) return 0x3FF;
    uint u = asuint(f);
    if (u < 0x3E800000) {
        u = (0x800000 | (u & 0x7FFFFF)) >> (125 - (u >> 23));
    } else {
        u += 0xC2000000;
    }
    return ((u + 0x7FFF + ((u >> 16) & 1)) >> 16) & 0x3FF;
}

float4 PSResolve(float4 position : SV_Position) : SV_Target {
    int2 source = (g_Push.Mode == 3 ? int2(position.xy) / 2 : int2(position.xy)) + g_Push.SourceMinusDest;
    float4 v = g_Textures[g_Push.TextureIndex].Load(int3(source, 0)) * g_Push.Scale;
    if (g_Push.Mode == 1) {
        // EDRAM holds 2_10_10_10_FLOAT and the guest resolves it as fixed 2_10_10_10: the raw
        // 7e3 bit patterns land in the texture as 10-bit unorm values.
        return float4(Float32To7e3(v.r) / 1023.0, Float32To7e3(v.g) / 1023.0, Float32To7e3(v.b) / 1023.0, saturate(v.a));
    }
    return v;
}

// Xenos 20e4 (k_24_8_FLOAT depth: 4-bit exponent, 20-bit mantissa), as Xenia converts it.
uint Float32To20e4(float f) {
    if (!(f > 0.0)) return 0;
    uint u = asuint(f);
    if (u >= 0x3FFFFFF8) return 0xFFFFFF;
    if (u < 0x38800000) {
        u = (0x800000 | (u & 0x7FFFFF)) >> min(113 - (u >> 23), 24);
    } else {
        u += 0xC8000000;
    }
    u += 3 + ((u >> 3) & 1);
    return (u >> 3) & 0xFFFFFF;
}

// Depth resolve as the raw D24S8 word, for guests that fetch it through an 8888 view: the
// texel components (x = stencil, y..w = depth bits 0-7, 8-15, 16-23) are written already
// swizzled ZYXW, the swizzle GTA V samples it with. Mode 1: float24 depth (k_24_8_FLOAT).
float4 PSDepthPack(float4 position : SV_Position) : SV_Target {
    int2 source = int2(position.xy) + g_Push.SourceMinusDest;
    float depth = g_Textures[g_Push.TextureIndex].Load(int3(source, 0)).r;
    uint stencil = g_UintTextures[g_Push.SamplerIndex].Load(int3(source, 0)).r & 0xFF;
    uint d = g_Push.Mode == 1 ? Float32To20e4(depth) : uint(saturate(depth) * 16777215.0 + 0.5);
    return float4((d >> 8) & 0xFF, d & 0xFF, stencil, (d >> 16) & 0xFF) / 255.0;
}

// FPS counter (--gtav_native_fps): the number in TextureIndex as seven-segment digits over a dark
// box; SamplerIndex is the pixel scale, SourceMinusDest the box's top-left corner.
static const uint kDigitSegments[10] = {0x3F, 0x06, 0x5B, 0x4F, 0x66, 0x6D, 0x7D, 0x07, 0x7F, 0x6F};

bool Segment(float2 p, float4 box) { return all(p >= box.xy) && all(p < box.zw); }

float4 PSDigits(float4 position : SV_Position) : SV_Target {
    float scale = max(float(g_Push.SamplerIndex), 1.0);
    float2 p = (position.xy - float2(g_Push.SourceMinusDest)) / scale - 4.0;  // 4px margin
    uint value = g_Push.TextureIndex;
    const uint kDigits = 4;
    const float kCell = 18.0;  // 14 wide + 4 gap
    int index = int(floor(p.x / kCell));
    if (index < 0 || index >= int(kDigits) || p.y < 0.0 || p.y >= 24.0)
        return float4(0.0, 0.0, 0.0, 0.6);
    uint divisor = 1;
    for (int i = index + 1; i < int(kDigits); i++) divisor *= 10;
    uint digit = (value / divisor) % 10;
    if (value < divisor && index != int(kDigits) - 1)
        return float4(0.0, 0.0, 0.0, 0.6);  // no leading zeros
    float2 c = float2(p.x - index * kCell, p.y);
    uint s = kDigitSegments[digit];
    bool on = ((s & 0x01) && Segment(c, float4(2, 0, 12, 3))) || ((s & 0x02) && Segment(c, float4(11, 2, 14, 12))) ||
              ((s & 0x04) && Segment(c, float4(11, 12, 14, 22))) || ((s & 0x08) && Segment(c, float4(2, 21, 12, 24))) ||
              ((s & 0x10) && Segment(c, float4(0, 12, 3, 22))) || ((s & 0x20) && Segment(c, float4(0, 2, 3, 12))) ||
              ((s & 0x40) && Segment(c, float4(2, 10.5, 12, 13.5)));
    float4 color = on ? float4(0.2, 1.0, 0.3, 1.0) : float4(0.0, 0.0, 0.0, 0.6);
    if (g_Push.Mode & 4) color.rgb = SrgbToLinear(color.rgb);  // linear output (Auto HDR)
    return color;
}

// Tree-orb diagnostic (F11 "flat" modes): replaces a guest pixel shader with magenta in RT0, no
// textures or kill, so the picture shows where the draw rasterizes and passes depth. The shade
// varies per triangle so that per-draw snapshots still show a draw that covers an earlier one.
float4 PSDiagFlat(float4 position : SV_Position, uint primitive : SV_PrimitiveID) : SV_Target0 {
    float shade = 0.55 + 0.45 * float((primitive * 2654435761u) >> 24) / 255.0;
    return float4(shade, 0.0, shade, 1.0);
}

// Frame dumps (GTAV_NATIVE_DUMP_ALPHA=1): per-draw snapshots show the target's alpha as grey.
float4 PSAlpha(float4 position : SV_Position, float2 uv : TEXCOORD0) : SV_Target {
    float a = g_Textures[g_Push.TextureIndex].SampleLevel(g_Samplers[g_Push.SamplerIndex], uv, 0).a;
    return float4(a, a, a, 1.0);
}

// Ambient bars (--gtav_native_ambient_bars): the bars around the 16:9 picture on a screen of another
// shape are filled with a blurred, darkened copy of the frame, as video players do. The frame is first
// shrunk into a tiny target (each texel averages 8x8 taps over its area), which the fill pass then
// stretches over the whole screen: the bilinear upscale of so few texels is the blur.
float4 PSAmbientShrink(float4 position : SV_Position, float2 uv : TEXCOORD0) : SV_Target {
    float2 texel = 1.0 / float2(g_Push.SourceMinusDest);  // the shrunken target's size
    float3 sum = 0.0;
    for (int y = 0; y < 8; y++)
        for (int x = 0; x < 8; x++)
            sum += g_Textures[g_Push.TextureIndex].SampleLevel(g_Samplers[g_Push.SamplerIndex],
                                                               uv + (float2(x, y) - 3.5) / 8.0 * texel, 0).rgb;
    return float4(sum / 64.0, 1.0);
}

// SourceMinusDest: the screen's size; Scale: brightness. The shrunken frame covers the screen with its
// own 16:9 shape kept (cropped along the screen's longer side), whatever the screen's aspect ratio. A
// 3x3 tent over neighbouring texels hides the texel grid of the upscale.
float4 PSAmbientFill(float4 position : SV_Position) : SV_Target {
    float2 screen = float2(g_Push.SourceMinusDest);
    float2 uv = position.xy / screen;
    float k = (screen.x / screen.y) / (16.0 / 9.0);
    if (k > 1.0) uv.y = 0.5 + (uv.y - 0.5) / k;
    else uv.x = 0.5 + (uv.x - 0.5) * k;
    float2 size;
    g_Textures[g_Push.TextureIndex].GetDimensions(size.x, size.y);
    float3 sum = 0.0;
    float weight = 0.0;
    for (int y = -1; y <= 1; y++)
        for (int x = -1; x <= 1; x++) {
            float w = (2.0 - abs(float(x))) * (2.0 - abs(float(y)));
            sum += w * g_Textures[g_Push.TextureIndex].SampleLevel(g_Samplers[g_Push.SamplerIndex],
                                                                   uv + float2(x, y) * 0.5 / size, 0).rgb;
            weight += w;
        }
    float3 c = sum / weight;
    if (g_Push.Mode & 1) c = TvLook(c);
    if (g_Push.Mode & 4) c = SrgbToLinear(c);  // linear output (Auto HDR)
    return float4(c * g_Push.Scale, 1.0);
}
