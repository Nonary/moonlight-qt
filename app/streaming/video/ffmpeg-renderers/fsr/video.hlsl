// Both inputs are real, pre-HUD pictures in display coordinates. Estimate
// half of the displacement between the previous and current images.
Texture2D<float4> previous : register(t0);
Texture2D<float4> following : register(t1);
Texture2D<float4> field : register(t2);
SamplerState linearClamp : register(s0);
cbuffer RepairPhase : register(b7) { float phase; };

int tileSize() {
    uint w, h;
    previous.GetDimensions(w, h);
    return w > 1920 || h > 1080 ? 32 : 16;
}

int2 DisplaySize() {
    uint w, h;
    previous.GetDimensions(w, h);
    return int2(w, h);
}

float errorAt(int2 center, int2 d, int2 limit) {
    float sum = 0;
    // A compact patch keeps neighboring probes in the texture cache.
    [unroll] for (int y = -1; y <= 0; ++y)
    [unroll] for (int x = -1; x <= 0; ++x) {
        int2 p = center + int2(x, y);
        float3 a = previous.Load(int3(clamp(p + d, 0, limit), 0)).rgb;
        float3 c = following.Load(int3(clamp(p - d, 0, limit), 0)).rgb;
        sum += dot(abs(a - c), float3(.25, .5, .25));
    }
    return sum / 4 + .0005 * dot(abs(float2(d)), float2(1,1));
}

// One vector per tile. Prefer zero motion on static areas and ties.
float4 motion(float4 position : SV_Position) : SV_Target {
    int2 limit = DisplaySize() - 1;
    int2 center = int2(position.xy) * tileSize() + tileSize() / 2;
    int2 best = 0;
    float base = errorAt(center, best, limit);
    if (base < .01 || base > .22) return float4(0, 0, base, base);
    float cost = base;
    [loop] for (int stepSize = 4; stepSize > 0 && cost > .003; stepSize /= 2) {
        int radius = 1;
        int2 origin = best;
        [loop] for (int j = -radius; j <= radius; ++j)
        [loop] for (int i = -radius; i <= radius; ++i) {
            if (!i && !j) continue;
            int2 d = origin + stepSize * int2(i, j);
            float score = errorAt(center, d, limit);
            if (score < cost) { best = d; cost = score; }
        }
    }
    return float4(best, cost, base);
}

// Adapter for the original AMD FSR 3 interpolation pass. Decoded video
// has one motion field. Reuse it for both hypotheses to avoid a second
// reprojection and keep the confidence check aligned with the samples.
#define FfxFloat32 float
#define FfxFloat32x2 float2
#define FfxFloat32x3 float3
#define FfxFloat32x4 float4
#define FfxInt32 int
#define FfxInt32x2 int2
#define FfxUInt32x2 uint2
#define FfxBoolean bool
#define ffxMax max
#define ffxMin min
#define ffxLerp lerp
#define ffxSaturate saturate
#define ffxPow pow
#define FFX_EQUAL(a,b) ((a)==(b))
#define FFX_FRAMEINTERPOLATION_EPSILON 1e-6
int2 ColorRectBase() { return int2(0,0); }
#define ColorRectSize DisplaySize
#define InterpolationRectBase ColorRectBase
#define InterpolationRectSize DisplaySize
#define RenderSize DisplaySize
#define GetMaxRenderSize DisplaySize
#define LoadPreviousBackbuffer(p) previous.Load(int3(p,0)).rgb
#define LoadCurrentBackbuffer(p) following.Load(int3(p,0)).rgb
#define RawRGBToLinear(c) ((c)*(c))
#define SampleDisocclusionMask(uv) float2(1,1)
// Each dispatch has two complete references. No temporal warm-up or
// shared game vector history is required for these spatial fields.
int FrameIndexSinceLastReset() { return 10; }

struct VectorFieldEntry { float2 fMotionVector; bool bPosOutside, bNegOutside; };
void setField(float2 uv, float2 pixels, out VectorFieldEntry mv) {
    float2 d = pixels / DisplaySize();
    mv.fMotionVector = d;
    mv.bPosOutside = any(abs(uv + d * (2*phase) - .5) > .5);
    mv.bNegOutside = any(abs(uv - d * (2-2*phase) - .5) > .5);
}
static float2 flow;
void LoadInpaintedGameFieldMv(float2 uv, out VectorFieldEntry mv) {
    setField(uv, flow, mv);
}
void SampleOpticalFlowMotionVectorField(float2 uv, out VectorFieldEntry mv) {
    setField(uv, flow, mv);
}
bool IsInRect(int2 p, int2 origin, int2 extent) {
    return all(p >= origin) && all(p < origin + extent);
}
float NormalizedDot3(float3 a, float3 b) {
    float len = max(length(a), length(b));
    return len > 0 ? dot(a / len, b / len) : 1;
}
static float4 outputColor;
void StoreFrameinterpolationOutput(int2 p, float4 value) { outputColor = value; }

#include "ffx_frameinterpolation.h"

float4 reconstruct(float4 position : SV_Position) : SV_Target {
    int2 p = int2(position.xy);
    float4 v = field.Load(int3(p / tileSize(), 0));
    // Leave B in place at static tiles, cuts, uncertain matches, occlusions
    // and borders. Neither a failed match nor a missing pixel is a crossfade.
    [branch] if (v.z > .065 || v.z + .008 >= v.w * .8 || all(v.xy == 0)) discard;
    flow = v.xy;
    int2 d = int2(v.xy);
    // Ahead of the latest input, use the current image with projected
    // coordinates only. Avoid negative blend weights and clamp at edges.
    int2 border = (phase > 1 ? 3 : 2)*abs(d);
    if (any(p < border) || any(p + border >= DisplaySize())) discard;
    if (any(abs(LoadPreviousBackbuffer(p+d) - LoadCurrentBackbuffer(p-d)) > .14)) discard;
    if (phase > 1) {
        float2 uv = (position.xy + (2*phase-2)*v.xy) / DisplaySize();
        return float4(following.SampleLevel(linearClamp, uv, 0).rgb, 1);
    }
    computeFrameinterpolation(p);
    if (outputColor.a > 0) discard;
    return float4(outputColor.rgb, 1);
}

// Full-screen triangle covering the pre-overlay render target.
float4 vertex(uint id : SV_VertexID) : SV_Position {
    float2 uv = float2((id << 1) & 2, id & 2);
    return float4(uv * float2(2,-2) + float2(-1,1), 0, 1);
}
