// Native PyroWave planes, before scaling, color management and HUD composition.
// The tile search samples only luma. Test the full color match at each pixel.
ivec2 MotionSize() { return textureSize(curY, 0); }
int tileSize() {
    ivec2 s = MotionSize();
    return s.x > 1920 || s.y > 1080 ? 32 : 16;
}

#ifdef MOTION
float errorAt(ivec2 center, ivec2 d) {
    float sum = 0;
    ivec2 limit = MotionSize()-1;
    for (int y=-1; y<=0; ++y)
    for (int x=-1; x<=0; ++x) {
        ivec2 p = center + ivec2(x,y);
        // Use the native luma plane for the search. The full-color
        // confidence check below still rejects unreliable vectors.
        float a = texelFetch(prevY,clamp(p+d,ivec2(0),limit),0).r;
        float b = texelFetch(curY,clamp(p-d,ivec2(0),limit),0).r;
        sum += abs(a-b)*(255./219.);
    }
    return sum/4 + .0005 * dot(abs(vec2(d)),vec2(1));
}
vec4 estimateMotion() {
    ivec2 center = ivec2(gl_FragCoord.xy)*tileSize()+tileSize()/2;
    ivec2 best = ivec2(0);
    float base = errorAt(center,best);
    float cost = base;
    if (base >= .01 && base <= .22) {
        for (int stepSize=4; stepSize>0 && cost>.003; stepSize/=2) {
            ivec2 origin = best;
            for (int j=-1; j<=1; ++j)
            for (int i=-1; i<=1; ++i) {
                if (i==0 && j==0) continue;
                ivec2 d = origin + stepSize*ivec2(i,j);
                float score = errorAt(center,d);
                if (score < cost) { best=d; cost=score; }
            }
        }
    }
    // The temporary texture may be UNORM or float.
    return vec4(vec2(best)/16.+.5,cost,base);
}
#else

ivec2 DisplaySize() { return MotionSize(); }
vec3 sampleRgb(sampler2D y, sampler2D u, sampler2D v, vec2 coords) {
    vec3 raw = vec3(textureLod(y,coords,0).r, textureLod(u,coords,0).r,
                    textureLod(v,coords,0).r);
    return vec3(dot(rowR,raw),dot(rowG,raw),dot(rowB,raw))+biasRGB;
}
vec3 original(ivec2 p, vec2 uv) {
    // Keep single-pixel 4:4:4 chroma exact even when interpolated vertex
    // coordinates land slightly off a texel center at UHD resolution.
    if (textureSize(curU,0) == MotionSize()) {
        vec3 raw = vec3(texelFetch(curY,p,0).r, texelFetch(curU,p,0).r, texelFetch(curV,p,0).r);
        return vec3(dot(rowR,raw),dot(rowG,raw),dot(rowB,raw))+biasRGB;
    }
    return sampleRgb(curY,curU,curV,uv);
}
bool videoMatch(vec3 a, vec3 b) {
    return all(lessThanEqual(abs(a-b),vec3(.14)));
}
vec4 repaired;
#define LoadCurrentBackbuffer(p) sampleRgb(curY,curU,curV,(vec2(p)+.5)/MotionSize())
#define FFX_SAMPLE_VIDEO(current,coords) ((current) ? sampleRgb(curY,curU,curV,coords) : sampleRgb(prevY,prevU,prevV,coords))
#define FfxFloat32 float
#define FfxFloat32x2 vec2
#define FfxFloat32x3 vec3
#define FfxFloat32x4 vec4
#define FfxInt32x2 ivec2
#define FfxUInt32x2 ivec2
#define FfxBoolean bool
#define ffxMax max
#define ffxMin min
#define ffxLerp mix
#define ffxSaturate(x) clamp(x,0.,1.)
#define ffxPow pow
#define FFX_EQUAL equal
#define FFX_FRAMEINTERPOLATION_EPSILON 1e-6
#define ColorRectBase() ivec2(0)
#define ColorRectSize DisplaySize
#define InterpolationRectBase ColorRectBase
#define InterpolationRectSize DisplaySize
#define RenderSize DisplaySize
#define GetMaxRenderSize DisplaySize
#define RawRGBToLinear(c) ((c)*(c))
#define SampleDisocclusionMask(uv) vec2(1)
#define FrameIndexSinceLastReset() 10
#define StoreFrameinterpolationOutput(p,v) repaired=v
#define SampleOpticalFlowMotionVectorField LoadInpaintedGameFieldMv
struct VectorFieldEntry { vec2 fMotionVector; bool bPosOutside, bNegOutside; };
vec2 flow;
void LoadInpaintedGameFieldMv(vec2 uv, out VectorFieldEntry mv) {
    vec2 d = flow/MotionSize();
    mv.fMotionVector = d;
    mv.bPosOutside = any(greaterThan(abs(uv+d*(2*phase)-.5),vec2(.5)));
    mv.bNegOutside = any(greaterThan(abs(uv-d*(2-2*phase)-.5),vec2(.5)));
}
bool IsInRect(ivec2 p, ivec2 origin, ivec2 extent) {
    return all(greaterThanEqual(p,origin)) && all(lessThan(p,origin+extent));
}
float NormalizedDot3(vec3 a, vec3 b) {
    float len = max(length(a),length(b));
    return len>0 ? dot(a/len,b/len) : 1.;
}
#include "ffx_frameinterpolation.h"

bool reconstruct(ivec2 p, vec2 coords) {
    vec4 v = texelFetch(field,p/tileSize(),0);
    v.xy = round((v.xy-.5)*16.);
    if (v.z>.065 || v.z+.008>=v.w*.8 || v.xy==vec2(0)) return false;
    flow = v.xy;
    ivec2 d = ivec2(flow);
    ivec2 border = (phase>1 ? 3 : 2)*abs(d);
    if (any(lessThan(p,border)) || any(greaterThanEqual(p+border,MotionSize()))) return false;
    if (phase>1) {
        vec2 pos = coords+(2*phase-2)*flow/MotionSize();
        repaired = vec4(sampleRgb(curY,curU,curV,pos),1);
        return videoMatch(repaired.rgb,sampleRgb(prevY,prevU,prevV,coords+2*phase*flow/MotionSize()));
    }
    computeFrameinterpolation(p);
    if (repaired.a>0) return false;
    repaired.a=1;
    return true;
}
#endif
