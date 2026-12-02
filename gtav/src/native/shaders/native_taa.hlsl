// gtav - native renderer: inputs of MetalFX's temporal scaler (Backend TemporalAA).
// Uses the backend's texture heap (set 0) with a pipeline layout of its own (larger push constants).

struct TaaPush {
    uint DepthIndex;    // the scene depth target's texture descriptor
    uint StencilIndex;  // the G-buffer's stencil: the scene's first depth resolve (RGBA8, stencil in b), 0: none
    float2 Size;        // the scene's size in pixels
    float4 Reproject[4];  // this frame's clip space to the previous frame's (rows, row vectors as GTA's shaders)
    uint StillBits;     // G-buffer stencil bits of what moves with the camera (the player): no motion on screen
    uint Debug;         // 1: the motion target's x is the stencil value / 255 (frame dumps)
    uint2 Pad;
};

[[vk::push_constant]] ConstantBuffer<TaaPush> g_Taa;
Texture2D<float4> g_Textures[] : register(t0, space0);

struct MotionOut {
    float2 Motion : SV_Target0;  // pixels from this frame's position to the previous frame's
    float Depth : SV_Depth;      // the scene depth, in the Depth32Float target MetalFX reads
};

// Camera motion of every pixel: its depth reprojected with the previous frame's camera. The player
// (and the car they drive) stays where it is on screen as the camera follows it: no motion there.
// Other moving objects get the camera's motion; MetalFX's history rejection handles the rest.
MotionOut PSMotion(float4 position : SV_Position) {
    int2 p = int2(position.xy);
    float d = g_Taa.DepthIndex ? g_Textures[g_Taa.DepthIndex].Load(int3(p, 0)).r : 1.0;
    float2 uv = (float2(p) + 0.5) / g_Taa.Size;
    float4 clip = float4(uv.x * 2.0 - 1.0, 1.0 - uv.y * 2.0, d, 1.0);  // D3D clip space (y up)
    float4 prev = clip.x * g_Taa.Reproject[0] + clip.y * g_Taa.Reproject[1] + clip.z * g_Taa.Reproject[2] +
                  clip.w * g_Taa.Reproject[3];
    float2 prev_uv = prev.w > 1e-6 ? float2(prev.x / prev.w * 0.5 + 0.5, 0.5 - prev.y / prev.w * 0.5) : uv;
    MotionOut o;
    o.Motion = (prev_uv - uv) * g_Taa.Size;
    uint stencil = g_Taa.StencilIndex ? uint(g_Textures[g_Taa.StencilIndex].Load(int3(p, 0)).b * 255.0 + 0.5) : 0;
    if (stencil & g_Taa.StillBits) o.Motion = float2(0.0, 0.0);
    if (g_Taa.Debug) o.Motion = float2(float(stencil) / 255.0, 0.0);
    o.Depth = d;
    return o;
}
