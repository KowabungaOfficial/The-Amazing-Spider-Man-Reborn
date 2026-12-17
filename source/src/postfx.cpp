// Post-processing chain run on the final image at Present.
//   [FXAA] -> [bloom: bright pass 1/2 -> blur 1/4 H -> blur 1/4 V] -> final grade pass to the back buffer
#include "common.h"
#include <algorithm>
#include <math.h>
#include <math.h>

std::string g_pfxError;

static IDirect3DVertexShader9* s_vs = nullptr;
static IDirect3DPixelShader9 *s_psFxaa = nullptr, *s_psBright = nullptr, *s_psBlur = nullptr, *s_psFinal = nullptr, *s_psTaa = nullptr, *s_psTaaOld = nullptr;
static IDirect3DTexture9 *s_scene = nullptr, *s_aa = nullptr, *s_half = nullptr, *s_q1 = nullptr, *s_q2 = nullptr;
static IDirect3DTexture9 *s_hist[2] = {nullptr, nullptr};   // TAA history (ping-pong)
static IDirect3DTexture9 *s_prevDepth = nullptr;            // TAA: the scene depth of the frame before (R32F)
static IDirect3DPixelShader9 *s_psCopyDepth = nullptr;
static bool s_prevDepthValid = false;
bool g_taaNoReject = false;                                  // debug (F6 with dbgFxKeys): no depth check
static bool s_taaRan = false;
static IDirect3DTexture9 *s_depth = nullptr;                 // the game's scene depth (INTZ), with a reference of ours
static UINT s_depthW = 0, s_depthH = 0;
static int s_histCur = 0;
static bool s_histValid = false;
static UINT s_w = 0, s_h = 0;
static D3DFORMAT s_fmt = D3DFMT_UNKNOWN;
static bool s_shaderFailed = false;
static IDirect3DDevice9* s_dev = nullptr;
static uint32_t s_frame = 0;

// ------------------------------------------------------------------ HLSL
static const char* kVS = R"(
float4 cHalfPixel : register(c0);
struct VSO { float4 pos : POSITION; float2 uv : TEXCOORD0; };
VSO main(float3 p : POSITION, float2 uv : TEXCOORD0) {
    VSO o; o.pos = float4(p.xy + cHalfPixel.xy, 0.0, 1.0); o.uv = uv; return o;
}
)";

static const char* kCommon = R"(
sampler2D s0 : register(s0);
sampler2D s1 : register(s1);
float4 cPix : register(c0);   // 1/w, 1/h, w, h of the source in s0
float Luma(float3 c) { return dot(c, float3(0.299, 0.587, 0.114)); }
float3 T(float2 uv) { return tex2Dlod(s0, float4(uv, 0, 0)).rgb; }
)";

static const char* kFxaa = R"(
float4 main(float2 uv : TEXCOORD0) : COLOR {
    float2 px = cPix.xy;
    float3 rgbM = T(uv);
    float lM = Luma(rgbM);
    float lN = Luma(T(uv + float2(0, -px.y)));
    float lS = Luma(T(uv + float2(0,  px.y)));
    float lE = Luma(T(uv + float2( px.x, 0)));
    float lW = Luma(T(uv + float2(-px.x, 0)));
    float mx = max(max(max(lN, lS), max(lE, lW)), lM);
    float mn = min(min(min(lN, lS), min(lE, lW)), lM);
    float range = mx - mn;
    if (range < max(0.0312, mx * 0.125)) return float4(rgbM, 1);
    float lNW = Luma(T(uv + float2(-px.x, -px.y)));
    float lNE = Luma(T(uv + float2( px.x, -px.y)));
    float lSW = Luma(T(uv + float2(-px.x,  px.y)));
    float lSE = Luma(T(uv + float2( px.x,  px.y)));
    float edgeH = abs(lNW + lNE - 2 * lN) + 2 * abs(lW + lE - 2 * lM) + abs(lSW + lSE - 2 * lS);
    float edgeV = abs(lNW + lSW - 2 * lW) + 2 * abs(lN + lS - 2 * lM) + abs(lNE + lSE - 2 * lE);
    bool horz = edgeH >= edgeV;
    float l1 = horz ? lN : lW;
    float l2 = horz ? lS : lE;
    float g1 = l1 - lM, g2 = l2 - lM;
    bool steep1 = abs(g1) >= abs(g2);
    float gradScaled = 0.25 * max(abs(g1), abs(g2));
    float stepLen = horz ? px.y : px.x;
    float avg;
    if (steep1) { stepLen = -stepLen; avg = 0.5 * (l1 + lM); } else { avg = 0.5 * (l2 + lM); }
    float2 cur = uv;
    if (horz) cur.y += stepLen * 0.5; else cur.x += stepLen * 0.5;
    float2 off = horz ? float2(px.x, 0) : float2(0, px.y);
    float2 uv1 = cur - off, uv2 = cur + off;
    float e1 = Luma(T(uv1)) - avg, e2 = Luma(T(uv2)) - avg;
    bool r1 = abs(e1) >= gradScaled, r2 = abs(e2) >= gradScaled;
    [loop] for (int i = 0; i < 10; i++) {
        if (r1 && r2) break;
        float q = i < 4 ? 1.0 : (i < 5 ? 1.5 : (i < 8 ? 2.0 : (i < 9 ? 4.0 : 8.0)));
        if (!r1) { uv1 -= off * q; e1 = Luma(T(uv1)) - avg; r1 = abs(e1) >= gradScaled; }
        if (!r2) { uv2 += off * q; e2 = Luma(T(uv2)) - avg; r2 = abs(e2) >= gradScaled; }
    }
    float d1 = horz ? uv.x - uv1.x : uv.y - uv1.y;
    float d2 = horz ? uv2.x - uv.x : uv2.y - uv.y;
    bool dir1 = d1 < d2;
    float dist = min(d1, d2);
    float edgeLen = d1 + d2;
    float pixOff = -dist / edgeLen + 0.5;
    bool mSmaller = lM < avg;
    bool correct = ((dir1 ? e1 : e2) < 0) != mSmaller;
    float finalOff = correct ? pixOff : 0;
    float lAvg = (1.0 / 12.0) * (2 * (lN + lS + lE + lW) + lNW + lNE + lSW + lSE);
    float sub1 = saturate(abs(lAvg - lM) / range);
    float sub2 = (-2 * sub1 + 3) * sub1 * sub1;
    finalOff = max(finalOff, sub2 * sub2 * 0.75);
    float2 fuv = uv;
    if (horz) fuv.y += finalOff * stepLen; else fuv.x += finalOff * stepLen;
    return float4(T(fuv), 1);
}
)";

static const char* kBright = R"(
float4 c1 : register(c1);  // threshold
float4 main(float2 uv : TEXCOORD0) : COLOR {
    float2 o = cPix.xy * 0.5;
    float3 c = (T(uv + float2(-o.x, -o.y)) + T(uv + float2(o.x, -o.y)) + T(uv + float2(-o.x, o.y)) + T(uv + o)) * 0.25;
    float l = max(c.r, max(c.g, c.b));
    float k = saturate((l - c1.x) / max(1.0 - c1.x, 0.001));
    return float4(c * k * k, 1);
}
)";

static const char* kBlur = R"(
float4 c1 : register(c1);  // step (texel * radius) in xy
float4 main(float2 uv : TEXCOORD0) : COLOR {
    float2 d = c1.xy;
    float3 c = T(uv) * 0.2270270;
    c += (T(uv + d * 1.3846154) + T(uv - d * 1.3846154)) * 0.3162162;
    c += (T(uv + d * 3.2307692) + T(uv - d * 3.2307692)) * 0.0702703;
    return float4(c, 1);
}
)";

// Temporal anti-aliasing: the current (jittered) frame blended with the previous result, which is found
// where each pixel was in the last frame (scene depth and the camera's motion: cM maps this frame's
// normalized device coordinates and depth to the last frame's), kept within the colors around the pixel
// now (variance clipping in YCoCg) so moving things do not leave trails.
static const char* kTaa = R"(
sampler2D s2 : register(s2);
row_major float4x4 cM : register(c8);
float4 cT : register(c12);   // history valid, -, -, -
float3 H(float2 uv) { return tex2Dlod(s1, float4(uv, 0, 0)).rgb; }
float D(float2 uv) { return tex2Dlod(s2, float4(uv, 0, 0)).r; }
float3 ToY(float3 c) { return float3(dot(c, float3(0.25, 0.5, 0.25)), dot(c, float3(0.5, 0, -0.5)), dot(c, float3(-0.25, 0.5, -0.25))); }
float3 FromY(float3 c) { return float3(c.x + c.y - c.z, c.x + c.z, c.x - c.y - c.z); }
float3 History(float2 uv) {                      // Catmull-Rom in five bilinear taps: keeps the history sharp
    float2 sz = cPix.zw;
    float2 sp = uv * sz, tc = floor(sp - 0.5) + 0.5, f = sp - tc;
    float2 w0 = f * (-0.5 + f * (1.0 - 0.5 * f)), w1 = 1.0 + f * f * (-2.5 + 1.5 * f);
    float2 w2 = f * (0.5 + f * (2.0 - 1.5 * f)), w3 = f * f * (-0.5 + 0.5 * f);
    float2 w12 = w1 + w2;
    float2 t0 = (tc - 1.0) / sz, t3 = (tc + 2.0) / sz, t12 = (tc + w2 / w12) / sz;
    float3 r = H(float2(t12.x, t0.y)) * (w12.x * w0.y) + H(float2(t0.x, t12.y)) * (w0.x * w12.y) +
               H(t12) * (w12.x * w12.y) + H(float2(t3.x, t12.y)) * (w3.x * w12.y) + H(float2(t12.x, t3.y)) * (w12.x * w3.y);
    float ws = w12.x * w0.y + w0.x * w12.y + w12.x * w12.y + w3.x * w12.y + w12.x * w3.y;
    return max(r / ws, 0.0);
}
float4 main(float2 uv : TEXCOORD0) : COLOR0 {
    float2 p = cPix.xy;
    float3 cur = T(uv);
    float3 m1 = 0, m2 = 0, mn = 1e5, mx = -1e5;
    for (int y = -1; y <= 1; ++y)
        for (int x = -1; x <= 1; ++x) {
            float3 c = ToY(T(uv + float2(x, y) * p));
            m1 += c; m2 += c * c; mn = min(mn, c); mx = max(mx, c);
        }
    // the nearest surface around the pixel decides its motion, so edges move with the object in front
    float2 duv = uv; float d = D(uv), t;
    t = D(uv + float2(-p.x, 0)); if (t < d) { d = t; duv = uv + float2(-p.x, 0); }
    t = D(uv + float2(p.x, 0));  if (t < d) { d = t; duv = uv + float2(p.x, 0); }
    t = D(uv + float2(0, -p.y)); if (t < d) { d = t; duv = uv + float2(0, -p.y); }
    t = D(uv + float2(0, p.y));  if (t < d) { d = t; duv = uv + float2(0, p.y); }
    float4 q = mul(float4(duv.x * 2.0 - 1.0, 1.0 - duv.y * 2.0, d, 1.0), cM);
    float2 pn = q.xy / q.w;
    float2 prev = float2(pn.x * 0.5 + 0.5, 0.5 - pn.y * 0.5) + (uv - duv);
    float3 mean = m1 / 9.0, sig = sqrt(abs(m2 / 9.0 - mean * mean));
    float3 bmn = max(mn, mean - 1.25 * sig), bmx = min(mx, mean + 1.25 * sig);
    float3 h = ToY(History(prev));
    float3 cc = 0.5 * (bmx + bmn), e = 0.5 * (bmx - bmn) + 0.0001, v = h - cc, a = abs(v / e);
    float m = max(a.x, max(a.y, a.z));
    if (m > 1.0) h = cc + v / m;
    float vel = length((prev - uv) * cPix.zw);
    float w = lerp(0.08, 0.25, saturate(vel / 24.0));
    if (cT.x < 0.5 || prev.x < 0.0 || prev.y < 0.0 || prev.x > 1.0 || prev.y > 1.0) w = 1.0;
    return float4(lerp(FromY(h), cur, w), 1.0);
}
)";

// TAA, second version (1.05). The jittered frame is first "un-jittered": the 3x3 pixels around each pixel are
// weighted by how close the surface each of them shows is to the pixel's own centre once the camera's sub-pixel
// offset (cJ, in pixels) is taken away (Blackman-Harris, as a Gaussian). Without it a fine pattern such as wall
// siding lands on slightly different pixels every frame and the result shimmers. The history is clipped to the
// colours around the pixel and blended with weights scaled down by brightness, so one bright pixel cannot flash.
// 1.06: the game gives no motion of its own for moving characters, only the camera's, so a character that moves
// while the camera stands still (a head turning, a struggle) left a dark trail at the edges of its hair and ears
// for several frames. The depth of the frame before is kept: where the surface the pixel shows now was not at
// that depth the frame before (it moved, or was just uncovered), the history is clipped tighter and the
// current frame counts for much more.
static const char* kTaa2 = R"(
sampler2D s2 : register(s2);
sampler2D s3 : register(s3);
float4 cR : register(c14);   // depth check on, relative depth difference that counts as moved, weight and box then
row_major float4x4 cM : register(c8);
float4 cT : register(c12);   // history valid, -, largest blend weight, box size in motion
float4 cJ : register(c13);   // this frame's sub-pixel offset in pixels (x right, y up), weight and box size while still
float3 H(float2 uv) { return tex2Dlod(s1, float4(uv, 0, 0)).rgb; }
float D(float2 uv) { return tex2Dlod(s2, float4(uv, 0, 0)).r; }
float3 ToY(float3 c) { return float3(dot(c, float3(0.25, 0.5, 0.25)), dot(c, float3(0.5, 0, -0.5)), dot(c, float3(-0.25, 0.5, -0.25))); }
float3 FromY(float3 c) { return float3(c.x + c.y - c.z, c.x + c.z, c.x - c.y - c.z); }
float L(float3 c) { return dot(c, float3(0.299, 0.587, 0.114)); }
float3 History(float2 uv) {
    float2 sz = cPix.zw;
    float2 sp = uv * sz, tc = floor(sp - 0.5) + 0.5, f = sp - tc;
    float2 w0 = f * (-0.5 + f * (1.0 - 0.5 * f)), w1 = 1.0 + f * f * (-2.5 + 1.5 * f);
    float2 w2 = f * (0.5 + f * (2.0 - 1.5 * f)), w3 = f * f * (-0.5 + 0.5 * f);
    float2 w12 = w1 + w2;
    float2 t0 = (tc - 1.0) / sz, t3 = (tc + 2.0) / sz, t12 = (tc + w2 / w12) / sz;
    float3 r = H(float2(t12.x, t0.y)) * (w12.x * w0.y) + H(float2(t0.x, t12.y)) * (w0.x * w12.y) +
               H(t12) * (w12.x * w12.y) + H(float2(t3.x, t12.y)) * (w3.x * w12.y) + H(float2(t12.x, t3.y)) * (w12.x * w3.y);
    float ws = w12.x * w0.y + w0.x * w12.y + w12.x * w12.y + w3.x * w12.y + w12.x * w3.y;
    return max(r / ws, 0.0);
}
float4 main(float2 uv : TEXCOORD0) : COLOR0 {
    float2 p = cPix.xy;
    float3 sum = 0, m1 = 0, m2 = 0, mn = 1e5, mx = -1e5;
    float wsum = 0;
    for (int y = -1; y <= 1; ++y)
        for (int x = -1; x <= 1; ++x) {
            float3 c = T(uv + float2(x, y) * p);
            float2 d = float2(x - cJ.x, y + cJ.y);
            float w = exp(-2.29 * dot(d, d));
            sum += c * w; wsum += w;
            float3 yc = ToY(c);
            m1 += yc; m2 += yc * yc; mn = min(mn, yc); mx = max(mx, yc);
        }
    float3 cur = sum / wsum;
    float3 mean = m1 / 9.0, sig = sqrt(abs(m2 / 9.0 - mean * mean));
    float2 duv = uv; float d = D(uv), t;
    t = D(uv + float2(-p.x, 0)); if (t < d) { d = t; duv = uv + float2(-p.x, 0); }
    t = D(uv + float2(p.x, 0));  if (t < d) { d = t; duv = uv + float2(p.x, 0); }
    t = D(uv + float2(0, -p.y)); if (t < d) { d = t; duv = uv + float2(0, -p.y); }
    t = D(uv + float2(0, p.y));  if (t < d) { d = t; duv = uv + float2(0, p.y); }
    float4 q = mul(float4(duv.x * 2.0 - 1.0, 1.0 - duv.y * 2.0, d, 1.0), cM);
    float2 pn = q.xy / q.w;
    float2 prev = float2(pn.x * 0.5 + 0.5, 0.5 - pn.y * 0.5) + (uv - duv);
    float vel = length((prev - uv) * cPix.zw);
    float g = lerp(cJ.w, cT.w, saturate(vel / 8.0));           // a wider box while still, tighter in motion
    float moved = 0.0;
    if (cR.x > 0.5) {
        // moved: neither a pixel around the old position nor the depth in between (which matches any flat
        // surface, however steep) was at the depth this surface would have had the frame before
        // (around where the depth-tested point, the nearest of the pixel and its neighbours, was the frame before)
        float dExp = q.z / q.w, best = 1e5;
        float2 pd = prev - (uv - duv);
        for (int j = -1; j <= 1; ++j)
            for (int i = -1; i <= 1; ++i) {
                float ds = tex2Dlod(s3, float4(pd + float2(i, j) * p, 0, 0)).r;
                best = min(best, abs(ds - dExp) / max(1.0 - ds, 1e-5));
            }
        float2 tp = pd * cPix.zw - 0.5, b0 = floor(tp), fr = tp - b0;
        float2 u0 = (b0 + 0.5) * p, u1 = u0 + p;
        float d00 = tex2Dlod(s3, float4(u0, 0, 0)).r, d10 = tex2Dlod(s3, float4(u1.x, u0.y, 0, 0)).r;
        float d01 = tex2Dlod(s3, float4(u0.x, u1.y, 0, 0)).r, d11 = tex2Dlod(s3, float4(u1, 0, 0)).r;
        float db = lerp(lerp(d00, d10, fr.x), lerp(d01, d11, fr.x), fr.y);
        best = min(best, abs(db - dExp) / max(1.0 - db, 1e-5));
        moved = saturate((best - cR.y) / cR.y);
        g = lerp(g, cR.w, moved);
    }
    float3 bmn = max(mn, mean - g * sig), bmx = min(mx, mean + g * sig);
    float3 h = ToY(History(prev));
    float3 cc = 0.5 * (bmx + bmn), e = 0.5 * (bmx - bmn) + 0.0001, v = h - cc, a = abs(v / e);
    float m = max(a.x, max(a.y, a.z));
    if (m > 1.0) h = cc + v / m;
    float3 hc = FromY(h);
    float w = lerp(cJ.z, cT.z, saturate(vel / 24.0));
    w = lerp(w, cR.z, moved);
    if (cT.x < 0.5 || prev.x < 0.0 || prev.y < 0.0 || prev.x > 1.0 || prev.y > 1.0) return float4(cur, 1.0);
    float wc = w / (1.0 + L(cur)), wh = (1.0 - w) / (1.0 + L(hc));
    float3 o = (cur * wc + hc * wh) / (wc + wh);
    if (cT.y > 0.5) o = lerp(o, float3(1.0, 0.0, 0.0), moved * 0.7);   // debug view
    return float4(o, 1.0);
}
)";

static const char* kCopyDepth = R"(
float4 main(float2 uv : TEXCOORD0) : COLOR0 { return float4(tex2Dlod(s0, float4(uv, 0, 0)).r, 0.0, 0.0, 1.0); }
)";

static const char* kFinal = R"(
float4 cA : register(c1); // sharpen, chroma, bloomAmount, exposure EV
float4 cB : register(c2); // brightness, contrast, saturation, vibrance
float4 cC : register(c3); // gamma, temperature, tint, tonemap
float4 cD : register(c4); // shadows, midtones, highlights, vignette
float4 cE : register(c5); // vignette radius, vignette softness, grain, time
float4 cF : register(c6); // dither, split position, grain size, bloom on
float4 cG : register(c7); // aspect, how much of the sharpened picture is used

float3 Sharpen(float2 uv, float amount) {
    float2 p = cPix.xy;
    float3 a = T(uv + float2(-p.x, -p.y)), b = T(uv + float2(0, -p.y)), c = T(uv + float2(p.x, -p.y));
    float3 d = T(uv + float2(-p.x, 0)),    e = T(uv),                     f = T(uv + float2(p.x, 0));
    float3 g = T(uv + float2(-p.x, p.y)),  h = T(uv + float2(0, p.y)),    i = T(uv + float2(p.x, p.y));
    float3 mn = min(min(min(d, e), min(f, b)), h);
    float3 mn2 = min(mn, min(min(a, c), min(g, i)));
    mn += mn2;
    float3 mx = max(max(max(d, e), max(f, b)), h);
    float3 mx2 = max(mx, max(max(a, c), max(g, i)));
    mx += mx2;
    float3 amp = saturate(min(mn, 2.0 - mx) / max(mx, 0.0001));
    amp = sqrt(amp);
    float peak = -1.0 / lerp(8.0, 5.0, saturate(amount));
    float3 w = amp * peak;
    return saturate((b * w + d * w + f * w + h * w + e) / (1.0 + 4.0 * w));
}

float3 Tonemap(float3 c, float mode) {
    float3 x = c * c;                     // approximate linear light
    if (mode < 1.5) {                     // filmic (ACES fit)
        x *= 0.8;
        x = saturate((x * (2.51 * x + 0.03)) / (x * (2.43 * x + 0.59) + 0.14));
    } else if (mode < 2.5) {              // Reinhard, white point 1.6
        x *= 1.3;
        x = x * (1 + x / 2.56) / (1 + x);
    } else {                              // Hable / Uncharted 2
        float3 y = x * 2.0;
        float A = 0.15, B = 0.50, C = 0.10, D = 0.20, E = 0.02, F = 0.30;
        y = ((y * (A * y + C * B) + D * E) / (y * (A * y + B) + D * F)) - E / F;
        float wv = 11.2;
        float wm = ((wv * (A * wv + C * B) + D * E) / (wv * (A * wv + B) + D * F)) - E / F;
        x = y / wm * 1.6;
    }
    return sqrt(saturate(x));
}

float Hash(float2 p) { return frac(sin(dot(p, float2(12.9898, 78.233))) * 43758.5453); }

float4 main(float2 uv : TEXCOORD0) : COLOR {
    float3 orig = T(uv);
    if (cF.y > 0.0 && uv.x < cF.y) {
        if (uv.x > cF.y - cPix.x * 2.0) return float4(1, 0.15, 0.15, 1);
        return float4(orig, 1);
    }
    float3 col = cG.y > 0.0 ? lerp(orig, Sharpen(uv, cA.x), cG.y) : orig;
    if (cA.y > 0.0) {
        float2 dir = (uv - 0.5) * cA.y * 0.012;
        col.r = T(uv + dir).r;
        col.b = T(uv - dir).b;
    }
    if (cF.w > 0.0) col += tex2Dlod(s1, float4(uv, 0, 0)).rgb * cA.z;
    col *= exp2(cA.w);
    if (cC.w > 0.5) col = Tonemap(col, cC.w);
    col = saturate(col);
    // white balance
    col *= float3(1.0 + cC.y * 0.12, 1.0 + cC.z * 0.08, 1.0 - cC.y * 0.12);
    // lift / gamma / gain
    float lift = cD.x * 0.15, gain = 1.0 + cD.z * 0.25, mid = 1.0 + cD.y * 0.4;
    col = pow(saturate(gain * (col + lift * (1.0 - col))), 1.0 / mid);
    // brightness / contrast
    col = (col - 0.5) * cB.y + 0.5 + cB.x * 0.25;
    // saturation / vibrance
    float l = dot(col, float3(0.2126, 0.7152, 0.0722));
    float sat = max(col.r, max(col.g, col.b)) - min(col.r, min(col.g, col.b));
    col = lerp(l.xxx, col, cB.z * (1.0 + cB.w * (1.0 - sat)));
    col = pow(saturate(col), 1.0 / max(cC.x, 0.1));
    // vignette
    if (cD.w > 0.0) {
        float2 v = (uv - 0.5) * float2(cG.x, 1.0);
        float d = length(v) / length(float2(cG.x, 1.0) * 0.5);
        float f = saturate((d - cE.x) / max(cE.y, 0.01));
        col *= 1.0 - cD.w * f * f * (3.0 - 2.0 * f);
    }
    // film grain
    if (cE.z > 0.0) {
        float2 g = floor(uv * cPix.zw / max(cF.z, 0.5));
        float n = Hash(g + frac(cE.w * 0.0137) * 113.0) - 0.5;
        float lw = 1.0 - abs(dot(col, float3(0.333, 0.333, 0.333)) * 2.0 - 1.0) * 0.6;
        col += n * cE.z * 0.18 * lw;
    }
    if (cF.x > 0.0) col += (Hash(uv * cPix.zw + cE.w) - 0.5) / 255.0;
    return float4(saturate(col), 1);
}
)";

// ------------------------------------------------------------------ shader compiler
struct Blob : IUnknown { virtual void* STDMETHODCALLTYPE Ptr() = 0; virtual SIZE_T STDMETHODCALLTYPE Size() = 0; };
typedef HRESULT (WINAPI* D3DXCompileShader_t)(LPCSTR, UINT, const void*, void*, LPCSTR, LPCSTR, DWORD, Blob**, Blob**, void**);
typedef HRESULT (WINAPI* D3DCompile_t)(LPCVOID, SIZE_T, LPCSTR, const void*, void*, LPCSTR, LPCSTR, UINT, UINT, Blob**, Blob**);

static Blob* Compile(const std::string& src, const char* profile) {
    static D3DXCompileShader_t dx = nullptr;
    static D3DCompile_t dc = nullptr;
    static bool looked = false;
    if (!looked) {
        looked = true;
        HMODULE m = GetModuleHandleW(L"d3dx9_43.dll");
        if (!m) m = LoadLibraryW(L"d3dx9_43.dll");
        if (m) dx = (D3DXCompileShader_t)GetProcAddress(m, "D3DXCompileShader");
        HMODULE c = LoadLibraryW(L"d3dcompiler_47.dll");
        if (c) dc = (D3DCompile_t)GetProcAddress(c, "D3DCompile");
    }
    Blob *code = nullptr, *err = nullptr;
    HRESULT hr = E_FAIL;
    if (dc) hr = dc(src.data(), src.size(), "asmr", nullptr, nullptr, "main", profile, 1 << 15 /*OPTIMIZATION_LEVEL3*/, 0, &code, &err);
    if (FAILED(hr) && dx) {
        if (err) { err->Release(); err = nullptr; }
        hr = dx(src.c_str(), (UINT)src.size(), nullptr, nullptr, "main", profile, 0, &code, &err, nullptr);
    }
    if (FAILED(hr)) {
        g_pfxError = "Shader compile failed";
        if (err) { g_pfxError = std::string((const char*)err->Ptr(), err->Size()); err->Release(); }
        if (!dx && !dc) g_pfxError = "No shader compiler found (d3dx9_43.dll / d3dcompiler_47.dll)";
        Log("PostFX %s: %s", profile, g_pfxError.c_str());
        return nullptr;
    }
    if (err) err->Release();
    return code;
}

// A replacement for one of the game's own pixel shaders (shaders.cpp): compiled here, where the compiler is.
IDirect3DPixelShader9* PostFxCompileGamePS(IDirect3DDevice9* dev, const std::string& src) {
    Blob* b = Compile(src, "ps_3_0");
    if (!b) return nullptr;
    IDirect3DPixelShader9* ps = nullptr;
    if (FAILED(dev->CreatePixelShader((DWORD*)b->Ptr(), &ps))) ps = nullptr;
    b->Release();
    return ps;
}

// Debug (light dump, F3): a picture of one light's part of the shadow map. Each pixel holds the depth stored there
// (found by halving the range 24 times with the shadow map's own depth compare), 24 bits in red (high), green, blue.
void LdSaveSurfNoCrop(IDirect3DDevice9* d, IDirect3DSurface9* s, const char* name);
void PostFxShadowView(IDirect3DDevice9* dev, IDirect3DBaseTexture9* atlas, const float box[4], const char* name) {
    static IDirect3DPixelShader9* ps = nullptr; static IDirect3DVertexShader9* vs = nullptr; static bool tried = false;
    if (!tried) {
        tried = true;
        Blob* b = Compile(R"(
struct VSO { float4 pos : POSITION; float2 uv : TEXCOORD0; };
VSO main(float3 p : POSITION, float2 uv : TEXCOORD0) { VSO o; o.pos = float4(p.xy, 0.0, 1.0); o.uv = uv; return o; }
)", "vs_3_0");
        if (b) { dev->CreateVertexShader((DWORD*)b->Ptr(), &vs); b->Release(); }
        b = Compile(R"(
sampler2D sm : register(s0);
float4 box : register(c0);
float4 main(float2 t : TEXCOORD0) : COLOR0 {
    float2 uv = box.xy + t * (box.zw - box.xy);
    float lo = 0, hi = 1;
    [unroll] for (int i = 0; i < 24; i++) {
        float mid = 0.5 * (lo + hi);
        float s = tex2Dproj(sm, float4(uv, mid, 1)).r;   // 1 when mid is nearer than the stored depth
        if (s > 0.5) lo = mid; else hi = mid;
    }
    float d = lo * 16777215.0;                            // 24 bits: red high, green, blue low
    float h = floor(d / 65536.0); d -= h * 65536.0;
    float m = floor(d / 256.0); d -= m * 256.0;
    return float4(h / 255.0, m / 255.0, d / 255.0, 1);
}
)", "ps_3_0");
        if (b) { dev->CreatePixelShader((DWORD*)b->Ptr(), &ps); b->Release(); }
    }
    if (!ps || !vs || !atlas) return;
    IDirect3DStateBlock9* sb = nullptr;
    if (FAILED(dev->CreateStateBlock(D3DSBT_ALL, &sb))) return;
    IDirect3DSurface9 *rt0 = nullptr, *ds = nullptr, *out = nullptr;
    dev->GetRenderTarget(0, &rt0); dev->GetDepthStencilSurface(&ds);
    const UINT N = 2048;
    if (SUCCEEDED(dev->CreateRenderTarget(N, N, D3DFMT_A8R8G8B8, D3DMULTISAMPLE_NONE, 0, FALSE, &out, nullptr))) {
        dev->SetRenderTarget(0, out); dev->SetDepthStencilSurface(nullptr);
        D3DVIEWPORT9 vp = {0, 0, N, N, 0.f, 1.f}; dev->SetViewport(&vp);
        dev->SetRenderState(D3DRS_ZENABLE, FALSE); dev->SetRenderState(D3DRS_STENCILENABLE, FALSE);
        dev->SetRenderState(D3DRS_ALPHABLENDENABLE, FALSE); dev->SetRenderState(D3DRS_COLORWRITEENABLE, 0xF);
        dev->SetRenderState(D3DRS_CULLMODE, D3DCULL_NONE); dev->SetRenderState(D3DRS_SCISSORTESTENABLE, FALSE);
        dev->SetRenderState(D3DRS_ALPHATESTENABLE, FALSE); dev->SetRenderState(D3DRS_CLIPPLANEENABLE, 0);
        dev->SetVertexShader(vs); dev->SetPixelShader(ps);
        dev->SetTexture(0, atlas);
        dev->SetSamplerState(0, D3DSAMP_MINFILTER, D3DTEXF_POINT); dev->SetSamplerState(0, D3DSAMP_MAGFILTER, D3DTEXF_POINT);
        dev->SetSamplerState(0, D3DSAMP_MIPFILTER, D3DTEXF_NONE);
        dev->SetPixelShaderConstantF(0, box, 1);
        dev->SetFVF(D3DFVF_XYZ | D3DFVF_TEX1);
        struct V { float x, y, z, u, v; };
        const float h = 1.f / N;   // D3D9 half-pixel
        V q[4] = {{-1 - h, 1 + h, 0, 0, 0}, {1 - h, 1 + h, 0, 1, 0}, {-1 - h, -1 + h, 0, 0, 1}, {1 - h, -1 + h, 0, 1, 1}};
        dev->DrawPrimitiveUP(D3DPT_TRIANGLESTRIP, 2, q, sizeof(V));
        LdSaveSurfNoCrop(dev, out, name);
        out->Release();
    }
    sb->Apply(); sb->Release();
    dev->SetRenderTarget(0, rt0); dev->SetDepthStencilSurface(ds);
    if (rt0) rt0->Release();
    if (ds) ds->Release();
}

static bool CreateShaders(IDirect3DDevice9* dev) {
    if (s_psFinal) return true;
    if (s_shaderFailed) return false;
    Blob* b;
    if (!(b = Compile(kVS, "vs_3_0"))) { s_shaderFailed = true; return false; }
    dev->CreateVertexShader((DWORD*)b->Ptr(), &s_vs); b->Release();
    std::string c = kCommon;
    struct { const char* src; IDirect3DPixelShader9** out; } ps[] = {
        {kFxaa, &s_psFxaa}, {kBright, &s_psBright}, {kBlur, &s_psBlur}, {kTaa2, &s_psTaa}, {kTaa, &s_psTaaOld}, {kCopyDepth, &s_psCopyDepth}, {kFinal, &s_psFinal}};
    for (auto& p : ps) {
        if (!(b = Compile(c + p.src, "ps_3_0"))) { s_shaderFailed = true; return false; }
        dev->CreatePixelShader((DWORD*)b->Ptr(), p.out); b->Release();
    }
    Log("PostFX shaders ready");
    return s_psFinal != nullptr;
}

static void ReleaseTargets() {
    IDirect3DTexture9** t[] = {&s_scene, &s_aa, &s_half, &s_q1, &s_q2, &s_hist[0], &s_hist[1], &s_prevDepth};
    s_histValid = false; s_prevDepthValid = false;
    for (auto p : t) if (*p) { (*p)->Release(); *p = nullptr; }
    s_w = s_h = 0;
}

// Shaders survive a Reset (they are not in the default pool); only the render targets go.
// Debug (dbgTaaKeys, F8): the next 16 frames' centre, 1024x576 at full size, go to ASMReborn\cap_<set>_<n>.raw
// (12-byte header: width, height, TAA test mode; then BGRA rows), to measure flicker frame by frame.
static IDirect3DSurface9 *s_capRt = nullptr, *s_capSys = nullptr;
static int s_capLeft = 0, s_capSet = 0, s_capN = 0;
static uint32_t s_capSel = 0, s_capNew = 0; static float s_capSelJx = 0, s_capSelJy = 0, s_capNewJx = 0;   // debug: frame pairing
int FxSweepCount();
const char* FxSweepSet(int i);
static bool s_sweep = false;
void PostFxCaptureStart(bool plain) {
    if (s_capLeft) return;
    ++s_capSet; s_capN = 0;
    s_sweep = g_cfg.dbgFxKeys != 0 && !plain;   // Shift+F8: plain frames (shown, before TAA, TAA result)
    // with dbgFxKeys: a sweep, one frame for each lighting variant (FxSweepSet), the first starting now
    s_capLeft = s_sweep ? FxSweepCount() + 1 : (g_cfg.dbgFxKeys ? 6 : 12);
    if (!s_sweep) Log("Capture %d: plain frames", s_capSet);
    if (s_sweep) Log("Sweep %d: frame 0 %s", s_capSet, FxSweepSet(0));
}
static void CaptureSurface(IDirect3DDevice9* dev, IDirect3DSurface9* from, int k) {
    D3DSURFACE_DESC d; from->GetDesc(&d);
    const UINT cw = (g_cfg.dbgFxKeys && d.Width >= 1920 && d.Height >= 1080) ? 1920 : 1024, ch = cw == 1920 ? 1080 : 576;
    if (d.Width < cw || d.Height < ch) return;
    static UINT made = 0;
    if (made != cw) {                                    // the size changed: make the capture surfaces again
        if (s_capRt) { s_capRt->Release(); s_capRt = nullptr; }
        if (s_capSys) { s_capSys->Release(); s_capSys = nullptr; }
        made = cw;
    }
    if (!s_capRt) dev->CreateRenderTarget(cw, ch, D3DFMT_X8R8G8B8, D3DMULTISAMPLE_NONE, 0, FALSE, &s_capRt, nullptr);
    if (!s_capSys) dev->CreateOffscreenPlainSurface(cw, ch, D3DFMT_X8R8G8B8, D3DPOOL_SYSTEMMEM, &s_capSys, nullptr);
    if (!s_capRt || !s_capSys) return;
    LONG x0 = (LONG)(d.Width / 2 - cw / 2), y0 = cw == 1920 ? (LONG)(d.Height / 2 - ch / 2) : (LONG)(d.Height * 3 / 10 - ch / 2);
    if (y0 < 0) y0 = 0;
    RECT src = {x0, y0, x0 + (LONG)cw, y0 + (LONG)ch};
    // a sweep takes the whole frame (scaled down) so lines anywhere on screen can be compared
    if (FAILED(dev->StretchRect(from, s_sweep ? nullptr : &src, s_capRt, nullptr, s_sweep ? D3DTEXF_LINEAR : D3DTEXF_NONE))) return;
    if (FAILED(dev->GetRenderTargetData(s_capRt, s_capSys))) return;
    D3DLOCKED_RECT lr;
    if (FAILED(s_capSys->LockRect(&lr, nullptr, D3DLOCK_READONLY))) return;
    wchar_t name[64]; swprintf(name, 64, L"cap_%d_%02d_%d.raw", s_capSet, s_capN, k);
    FILE* f = _wfopen((g_modDir + name).c_str(), L"wb");
    if (f) {
        uint32_t h[3] = {cw, ch, (uint32_t)k};
        fwrite(h, 4, 3, f);
        for (UINT y = 0; y < ch; ++y) fwrite((uint8_t*)lr.pBits + y * lr.Pitch, 4, cw, f);
        fclose(f);
    }
    s_capSys->UnlockRect();
}
// Debug: the whole frame before TAA (else what is shown), at 960x540, to ASMReborn\<name> (header: width, height, 0).
static IDirect3DSurface9 *s_smRt = nullptr, *s_smSys = nullptr;
void PostFxCaptureSmall(IDirect3DDevice9* dev, const wchar_t* name) {
    const UINT cw = 960, ch = 540;
    if (!s_smRt) dev->CreateRenderTarget(cw, ch, D3DFMT_X8R8G8B8, D3DMULTISAMPLE_NONE, 0, FALSE, &s_smRt, nullptr);
    if (!s_smSys) dev->CreateOffscreenPlainSurface(cw, ch, D3DFMT_X8R8G8B8, D3DPOOL_SYSTEMMEM, &s_smSys, nullptr);
    if (!s_smRt || !s_smSys) return;
    IDirect3DSurface9* from = nullptr;
    if (s_taaRan && s_scene) s_scene->GetSurfaceLevel(0, &from);
    else dev->GetBackBuffer(0, 0, D3DBACKBUFFER_TYPE_MONO, &from);
    if (!from) return;
    HRESULT hr = dev->StretchRect(from, nullptr, s_smRt, nullptr, D3DTEXF_LINEAR);
    from->Release();
    if (FAILED(hr) || FAILED(dev->GetRenderTargetData(s_smRt, s_smSys))) return;
    D3DLOCKED_RECT lr;
    if (FAILED(s_smSys->LockRect(&lr, nullptr, D3DLOCK_READONLY))) return;
    FILE* f = _wfopen((g_modDir + name).c_str(), L"wb");
    if (f) {
        uint32_t h[3] = {cw, ch, 0};
        fwrite(h, 4, 3, f);
        for (UINT y = 0; y < ch; ++y) fwrite((uint8_t*)lr.pBits + y * lr.Pitch, 4, cw, f);
        fclose(f);
    }
    s_smSys->UnlockRect();
}
// k: 0 what is shown (after sharpening), 1 the frame before TAA, 2 the TAA result
void FlareSweepCapture(IDirect3DDevice9* dev);
void PostFxCapture(IDirect3DDevice9* dev) {
    FlareSweepCapture(dev);
    if (!s_capLeft) return;
    if (s_sweep && s_capN == 0 && s_capLeft == FxSweepCount() + 1) {
        // the variant chosen at F8 applies from the next frame drawn: skip this one
        --s_capLeft;
        return;
    }
    IDirect3DSurface9* bb = nullptr;
    if (SUCCEEDED(dev->GetBackBuffer(0, 0, D3DBACKBUFFER_TYPE_MONO, &bb)) && bb) { CaptureSurface(dev, bb, 0); bb->Release(); }
    IDirect3DTexture9* tex[2] = {s_taaRan ? s_scene : nullptr, s_taaRan && !s_sweep ? s_hist[s_histCur] : nullptr};
    for (int k = 0; k < 2; ++k) {
        if (!tex[k]) continue;
        IDirect3DSurface9* sf = nullptr;
        if (SUCCEEDED(tex[k]->GetSurfaceLevel(0, &sf)) && sf) { CaptureSurface(dev, sf, k + 1); sf->Release(); }
    }
    Log("Capture %d frame %d: camera of frame %u (offset %+.2f %+.2f), newest %u (%+.2f)", s_capSet, s_capN, s_capSel, s_capSelJx, s_capSelJy, s_capNew, s_capNewJx);
    ++s_capN;
    if (s_sweep) { const char* nm = FxSweepSet(s_capN); if (s_capLeft > 1) Log("Sweep %d: frame %d %s", s_capSet, s_capN, nm); }
    if (--s_capLeft == 0) { Log("Captured set %d (TAA test mode %d)", s_capSet, g_taaTest); if (s_sweep) FxSweepSet(-1); }
}

void PostFxLost() {
    ReleaseTargets();
    if (s_capRt) { s_capRt->Release(); s_capRt = nullptr; }
    if (s_capSys) { s_capSys->Release(); s_capSys = nullptr; }
    if (s_smRt) { s_smRt->Release(); s_smRt = nullptr; }
    if (s_smSys) { s_smSys->Release(); s_smSys = nullptr; }
}

static bool EnsureTargets(IDirect3DDevice9* dev, UINT w, UINT h, D3DFORMAT fmt) {
    if (s_scene && s_w == w && s_h == h && s_fmt == fmt) return true;
    ReleaseTargets();
    D3DFORMAT f = (fmt == D3DFMT_X8R8G8B8 || fmt == D3DFMT_A8R8G8B8 || fmt == D3DFMT_A2R10G10B10) ? fmt : D3DFMT_A8R8G8B8;
    HRESULT hr = dev->CreateTexture(w, h, 1, D3DUSAGE_RENDERTARGET, f, D3DPOOL_DEFAULT, &s_scene, nullptr);
    hr |= dev->CreateTexture(w, h, 1, D3DUSAGE_RENDERTARGET, f, D3DPOOL_DEFAULT, &s_aa, nullptr);
    hr |= dev->CreateTexture(w / 2, h / 2, 1, D3DUSAGE_RENDERTARGET, f, D3DPOOL_DEFAULT, &s_half, nullptr);
    hr |= dev->CreateTexture(w / 4, h / 4, 1, D3DUSAGE_RENDERTARGET, f, D3DPOOL_DEFAULT, &s_q1, nullptr);
    hr |= dev->CreateTexture(w / 4, h / 4, 1, D3DUSAGE_RENDERTARGET, f, D3DPOOL_DEFAULT, &s_q2, nullptr);
    hr |= dev->CreateTexture(w, h, 1, D3DUSAGE_RENDERTARGET, f, D3DPOOL_DEFAULT, &s_hist[0], nullptr);
    hr |= dev->CreateTexture(w, h, 1, D3DUSAGE_RENDERTARGET, f, D3DPOOL_DEFAULT, &s_hist[1], nullptr);
    if (FAILED(hr) || !s_scene || !s_aa || !s_half || !s_q1 || !s_q2 || !s_hist[0] || !s_hist[1]) {
        ReleaseTargets();
        g_pfxError = "Could not create post-processing render targets";
        return false;
    }
    if (FAILED(dev->CreateTexture(w, h, 1, D3DUSAGE_RENDERTARGET, D3DFMT_R32F, D3DPOOL_DEFAULT, &s_prevDepth, nullptr))) {
        s_prevDepth = nullptr;
        Log("PostFX: no depth history (R32F target not available); TAA works without the moving-object check");
    }
    s_w = w; s_h = h; s_fmt = fmt;
    Log("PostFX targets %ux%u format %d", w, h, f);
    return true;
}

struct QuadV { float x, y, z, u, v; };

static void Pass(IDirect3DDevice9* dev, IDirect3DPixelShader9* ps, IDirect3DSurface9* target,
                 IDirect3DTexture9* src, IDirect3DTexture9* src1, UINT srcW, UINT srcH) {
    D3DSURFACE_DESC td; target->GetDesc(&td);
    dev->SetRenderTarget(0, target);
    D3DVIEWPORT9 vp = {0, 0, td.Width, td.Height, 0.f, 1.f};
    dev->SetViewport(&vp);
    float hp[4] = {-1.f / td.Width, 1.f / td.Height, 0, 0};
    dev->SetVertexShaderConstantF(0, hp, 1);
    float pix[4] = {1.f / srcW, 1.f / srcH, (float)srcW, (float)srcH};
    dev->SetPixelShaderConstantF(0, pix, 1);
    dev->SetPixelShader(ps);
    dev->SetTexture(0, src);
    dev->SetTexture(1, src1);
    static const QuadV q[4] = {{-1, 1, 0, 0, 0}, {1, 1, 0, 1, 0}, {-1, -1, 0, 0, 1}, {1, -1, 0, 1, 1}};
    dev->DrawPrimitiveUP(D3DPT_TRIANGLESTRIP, 2, q, sizeof(QuadV));
}

// ------------------------------------------------------------------ TAA
// Held with a reference of its own (so it cannot go away while TAA reads it) and let go before a Reset.
void TaaCaptureDepth(IDirect3DTexture9* t, UINT w, UINT h) {
    if (w * h < s_depthW * s_depthH) return;
    t->AddRef();
    if (s_depth) s_depth->Release();
    s_depth = t; s_depthW = w; s_depthH = h;
    Log("TAA: scene depth %ux%u", w, h);
}
void TaaDeviceLost() { if (s_depth) s_depth->Release(); s_depth = nullptr; s_depthW = s_depthH = 0; s_histValid = false; }

static void Mul(const double* a, const double* b, double* o) {
    for (int r = 0; r < 4; ++r) for (int c = 0; c < 4; ++c) { double v = 0; for (int k = 0; k < 4; ++k) v += a[r * 4 + k] * b[k * 4 + c]; o[r * 4 + c] = v; }
}
static bool Inverse(const double* m, double* o) {
    double a[4][8];
    for (int r = 0; r < 4; ++r) for (int c = 0; c < 8; ++c) a[r][c] = c < 4 ? m[r * 4 + c] : (c - 4 == r ? 1 : 0);
    for (int c = 0; c < 4; ++c) {
        int piv = c;
        for (int r = c + 1; r < 4; ++r) if (fabs(a[r][c]) > fabs(a[piv][c])) piv = r;
        if (fabs(a[piv][c]) < 1e-12) return false;
        if (piv != c) for (int k = 0; k < 8; ++k) std::swap(a[c][k], a[piv][k]);
        double d = a[c][c];
        for (int k = 0; k < 8; ++k) a[c][k] /= d;
        for (int r = 0; r < 4; ++r) if (r != c) { double f = a[r][c]; for (int k = 0; k < 8; ++k) a[r][k] -= f * a[c][k]; }
    }
    for (int r = 0; r < 4; ++r) for (int c = 0; c < 4; ++c) o[r * 4 + c] = a[r][c + 4];
    return true;
}

// The camera of this frame and of the last: cM = inverse(view*proj now) * (view*proj before), view being
// the inverse of the camera's world matrix.
static TaaFrame s_prevCam;
static uint32_t s_lastSeq = 0;
int g_taaStrengthDbg = -1;   // debug (F12): -1 the setting, else 0..2
static bool TaaPass(IDirect3DDevice9* dev, IDirect3DTexture9** src) {
    if (!s_psTaa || !s_depth || s_depthW != s_w || s_depthH != s_h) return false;
    TaaFrame cur, newest;
    if (!TaaFrameForPresent(&cur, &newest)) return false;
    s_capSel = cur.seq; s_capSelJx = cur.jx; s_capSelJy = cur.jy; s_capNew = newest.seq; s_capNewJx = newest.jx;
    bool fresh = cur.seq != s_lastSeq;
    s_lastSeq = cur.seq;
    // A present without a new camera (the same game frame shown again) keeps TAA going with the last camera.
    // TAA used to switch off for such a frame and start over, which showed an un-smoothed frame now and then
    // (the flicker on walls and siding). Only when no camera comes for several frames (menus, loading) does
    // it stop.
    static int s_repeats = 0, s_repeatLog = 0;
    static DWORD s_repeatT = 0;
    if (!fresh) {
        if (!s_histValid || ++s_repeats > 3) { s_histValid = false; return false; }
        cur = s_prevCam;
        ++s_repeatLog;
    } else s_repeats = 0;
    if (g_cfg.dbgTaaKeys && GetTickCount() - s_repeatT > 10000) {
        if (s_repeatT) Log("TAA: %d presents without a new camera in 10 s", s_repeatLog);
        s_repeatLog = 0; s_repeatT = GetTickCount();
    }
    double vc[16], vp[16], vpc[16], vpp[16], ivpc[16], m[16];
    bool ok = Inverse(cur.V, vc) && Inverse(s_prevCam.V, vp);
    if (ok) { Mul(vc, cur.P, vpc); Mul(vp, s_prevCam.P, vpp); ok = Inverse(vpc, ivpc); }
    if (ok) Mul(ivpc, vpp, m);
    // a cut (teleport, cutscene camera change): start over
    double dx = cur.V[12] - s_prevCam.V[12], dy = cur.V[13] - s_prevCam.V[13], dz = cur.V[14] - s_prevCam.V[14];
    double dot = cur.V[8] * s_prevCam.V[8] + cur.V[9] * s_prevCam.V[9] + cur.V[10] * s_prevCam.V[10];
    bool valid = ok && s_histValid && dx * dx + dy * dy + dz * dz < 25.0 && dot > 0.85;
    s_prevCam = cur;
    int prev = s_histCur, next = s_histCur ^ 1;
    IDirect3DSurface9* out = nullptr;
    s_hist[next]->GetSurfaceLevel(0, &out);
    float mf[16]; for (int i = 0; i < 16; ++i) mf[i] = ok ? (float)m[i] : (i % 5 == 0 ? 1.f : 0.f);
    dev->SetPixelShaderConstantF(8, mf, 4);
    // The offset moves the picture the opposite way to the sign it is added with (measured with large test
    // offsets: +x moves the picture left, +y moves it down), so the shader gets it negated.
    // TAA strength: the current frame's weight and the colour box (in standard deviations) while the picture is
    // still. Normal is 1.06's; stronger keeps more of the past frames and clips them less, which calms the grain
    // of alpha-cut hair and fences (each frame's offset shows a different few strands) at the cost of a little
    // more smearing of fine moving detail.
    // A moving character (the moving-object check) gets a weight and box of its own: 1.06's 0.35 and 1.0 kept
    // trails off punches but let cut-out hair fall back to the raw, grainy strands while a head turns or talks.
    static const float kStillW[3] = {0.06f, 0.04f, 0.03f}, kStillBox[3] = {1.5f, 2.0f, 2.5f};
    static const float kMovedW[3] = {0.35f, 0.22f, 0.15f}, kMovedBox[3] = {1.0f, 1.25f, 1.5f};
    int st = g_taaStrengthDbg >= 0 ? g_taaStrengthDbg : g_cfg.taaStrength;
    if (st < 0 || st > 2) st = 1;
    float t[8] = {valid ? 1.f : 0.f, g_taaTest == 6 ? 1.f : 0.f, 0.25f, 1.0f, -cur.jx, -cur.jy, kStillW[st], kStillBox[st]};
    dev->SetPixelShaderConstantF(12, t, 2);
    dev->SetTexture(2, s_depth);
    dev->SetSamplerState(2, D3DSAMP_MINFILTER, D3DTEXF_POINT);
    dev->SetSamplerState(2, D3DSAMP_MAGFILTER, D3DTEXF_POINT);
    dev->SetSamplerState(2, D3DSAMP_MIPFILTER, D3DTEXF_NONE);
    dev->SetSamplerState(2, D3DSAMP_ADDRESSU, D3DTADDRESS_CLAMP);
    dev->SetSamplerState(2, D3DSAMP_ADDRESSV, D3DTADDRESS_CLAMP);
    dev->SetSamplerState(2, D3DSAMP_SRGBTEXTURE, FALSE);
    bool reject = s_prevDepth && s_prevDepthValid && valid && !g_taaNoReject;
    float r[4] = {reject ? 1.f : 0.f, 0.03f, kMovedW[st], kMovedBox[st]};
    dev->SetPixelShaderConstantF(14, r, 1);
    if (reject) {
        dev->SetTexture(3, s_prevDepth);
        for (DWORD st : {D3DSAMP_MINFILTER, D3DSAMP_MAGFILTER}) dev->SetSamplerState(3, (D3DSAMPLERSTATETYPE)st, D3DTEXF_POINT);
        dev->SetSamplerState(3, D3DSAMP_MIPFILTER, D3DTEXF_NONE);
        dev->SetSamplerState(3, D3DSAMP_ADDRESSU, D3DTADDRESS_CLAMP);
        dev->SetSamplerState(3, D3DSAMP_ADDRESSV, D3DTADDRESS_CLAMP);
        dev->SetSamplerState(3, D3DSAMP_SRGBTEXTURE, FALSE);
    }
    Pass(dev, g_taaTest == 1 && s_psTaaOld ? s_psTaaOld : s_psTaa, out, s_scene, s_hist[prev], s_w, s_h);
    dev->SetTexture(2, nullptr);
    dev->SetTexture(3, nullptr);
    // this frame's depth becomes the depth of the frame before
    if (s_prevDepth && s_psCopyDepth) {
        IDirect3DSurface9* pd = nullptr;
        if (SUCCEEDED(s_prevDepth->GetSurfaceLevel(0, &pd)) && pd) {
            dev->SetSamplerState(0, D3DSAMP_MINFILTER, D3DTEXF_POINT);
            dev->SetSamplerState(0, D3DSAMP_MAGFILTER, D3DTEXF_POINT);
            Pass(dev, s_psCopyDepth, pd, s_depth, nullptr, s_w, s_h);
            dev->SetSamplerState(0, D3DSAMP_MINFILTER, D3DTEXF_LINEAR);
            dev->SetSamplerState(0, D3DSAMP_MAGFILTER, D3DTEXF_LINEAR);
            dev->SetTexture(0, nullptr);
            pd->Release();
            s_prevDepthValid = true;
            extern bool g_ldWantDepth; void LdSaveTex(IDirect3DDevice9*, IDirect3DBaseTexture9*, const char*);
            if (g_ldWantDepth) { g_ldWantDepth = false; LdSaveTex(dev, s_prevDepth, "depth"); }
        }
    }
    out->Release();
    s_histCur = next;
    s_histValid = true;
    *src = s_hist[next];
    static bool logged = false;
    if (!logged) { logged = true; Log("TAA running (%ux%u)", s_w, s_h); }
    return true;
}

bool PostFxRender(IDirect3DDevice9* dev) {
    if (s_dev && s_dev != dev) {
        // a new device: the old objects belonged to the old one, drop them
        s_vs = nullptr; s_psFxaa = s_psBright = s_psBlur = s_psFinal = s_psTaa = s_psTaaOld = s_psCopyDepth = nullptr;
        s_scene = s_aa = s_half = s_q1 = s_q2 = nullptr; s_hist[0] = s_hist[1] = nullptr; s_depth = nullptr; s_prevDepth = nullptr; s_prevDepthValid = false;
        s_w = s_h = 0; s_shaderFailed = false; s_histValid = false;
    }
    s_dev = dev;
    ++s_frame;
    if (!CreateShaders(dev)) return false;
    IDirect3DSurface9* bb = nullptr;
    if (FAILED(dev->GetBackBuffer(0, 0, D3DBACKBUFFER_TYPE_MONO, &bb)) || !bb) return false;
    D3DSURFACE_DESC bd; bb->GetDesc(&bd);
    if (bd.MultiSampleType != D3DMULTISAMPLE_NONE || !EnsureTargets(dev, bd.Width, bd.Height, bd.Format)) { bb->Release(); return false; }

    IDirect3DSurface9 *sScene, *sAa, *sHalf, *sQ1, *sQ2;
    s_scene->GetSurfaceLevel(0, &sScene); s_aa->GetSurfaceLevel(0, &sAa); s_half->GetSurfaceLevel(0, &sHalf);
    s_q1->GetSurfaceLevel(0, &sQ1); s_q2->GetSurfaceLevel(0, &sQ2);
    dev->StretchRect(bb, nullptr, sScene, nullptr, D3DTEXF_NONE);

    // fixed pipeline state for full screen passes
    dev->SetRenderState(D3DRS_ZENABLE, FALSE);
    dev->SetRenderState(D3DRS_ZWRITEENABLE, FALSE);
    dev->SetRenderState(D3DRS_ALPHABLENDENABLE, FALSE);
    dev->SetRenderState(D3DRS_ALPHATESTENABLE, FALSE);
    dev->SetRenderState(D3DRS_CULLMODE, D3DCULL_NONE);
    dev->SetRenderState(D3DRS_STENCILENABLE, FALSE);
    dev->SetRenderState(D3DRS_SCISSORTESTENABLE, FALSE);
    dev->SetRenderState(D3DRS_SRGBWRITEENABLE, FALSE);
    dev->SetRenderState(D3DRS_FOGENABLE, FALSE);
    dev->SetRenderState(D3DRS_COLORWRITEENABLE, 0xF);
    dev->SetRenderState(D3DRS_FILLMODE, D3DFILL_SOLID);
    dev->SetRenderState(D3DRS_CLIPPLANEENABLE, 0);
    for (int s = 0; s < 2; ++s) {
        dev->SetSamplerState(s, D3DSAMP_MINFILTER, D3DTEXF_LINEAR);
        dev->SetSamplerState(s, D3DSAMP_MAGFILTER, D3DTEXF_LINEAR);
        dev->SetSamplerState(s, D3DSAMP_MIPFILTER, D3DTEXF_NONE);
        dev->SetSamplerState(s, D3DSAMP_ADDRESSU, D3DTADDRESS_CLAMP);
        dev->SetSamplerState(s, D3DSAMP_ADDRESSV, D3DTADDRESS_CLAMP);
        dev->SetSamplerState(s, D3DSAMP_SRGBTEXTURE, FALSE);
        dev->SetSamplerState(s, D3DSAMP_MAXANISOTROPY, 1);
    }
    dev->SetVertexShader(s_vs);
    dev->SetFVF(D3DFVF_XYZ | D3DFVF_TEX1);
    dev->SetDepthStencilSurface(nullptr);

    Settings n = g_cfg;
    if (!n.pfxEnabled) {                        // TAA on its own: every other effect neutral
        n.fxaa = 0; n.sharpen = 0; n.chroma = 0; n.bloomFx = 0; n.exposure = 0; n.brightness = 0; n.contrast = 1; n.saturation = 1;
        n.vibrance = 0; n.gamma = 1; n.temperature = 0; n.tint = 0; n.tonemap = 0; n.shadows = n.midtones = n.highlights = 0;
        n.vignette = 0; n.grain = 0; n.dither = 0;
    }
    const Settings& c = n;
    IDirect3DTexture9* src = s_scene;
    bool taa = c.taa && g_taaTest != 2 && TaaPass(dev, &src);
    s_taaRan = taa;
    if (c.fxaa && !taa) { Pass(dev, s_psFxaa, sAa, s_scene, nullptr, s_w, s_h); src = s_aa; }

    bool bloom = c.bloomFx && c.bloomAmount > 0.f;
    if (bloom) {
        float th[4] = {c.bloomThreshold, 0, 0, 0};
        dev->SetPixelShaderConstantF(1, th, 1);
        Pass(dev, s_psBright, sHalf, src, nullptr, s_w, s_h);
        UINT qw = s_w / 4, qh = s_h / 4;
        // half -> quarter happens through bilinear filtering in the first blur
        float r = c.bloomRadius < 0.25f ? 0.25f : c.bloomRadius;
        float h1[4] = {r / qw, 0, 0, 0};
        dev->SetPixelShaderConstantF(1, h1, 1);
        Pass(dev, s_psBlur, sQ1, s_half, nullptr, qw, qh);
        float v1[4] = {0, r / qh, 0, 0};
        dev->SetPixelShaderConstantF(1, v1, 1);
        Pass(dev, s_psBlur, sQ2, s_q1, nullptr, qw, qh);
        float h2[4] = {r * 2.f / qw, 0, 0, 0};
        dev->SetPixelShaderConstantF(1, h2, 1);
        Pass(dev, s_psBlur, sQ1, s_q2, nullptr, qw, qh);
        float v2[4] = {0, r * 2.f / qh, 0, 0};
        dev->SetPixelShaderConstantF(1, v2, 1);
        Pass(dev, s_psBlur, sQ2, s_q1, nullptr, qw, qh);
    }

    // Sharpening: only with TAA, at the TAA sharpness setting, as a blend between the TAA picture and its
    // sharpened copy (contrast-adaptive, at the mildest strength). Measured on captured frames, full sharpening on
    // top of TAA brought the shimmer on walls back up to the level of no anti-aliasing at all; the blend restores
    // detail with far less of it. (1.09: the separate image sharpening setting is gone; without TAA nothing is
    // sharpened, as in the game.)
    float sharpAmt = 0.f;
    float sharpMix = taa ? std::min(1.f, std::max(0.f, c.taaSharp)) : 0.f;
    float k[7][4] = {
        {sharpAmt, c.chromaOn ? c.chroma : 0.f, c.bloomAmount, c.exposure},
        {c.brightness, c.contrast, c.saturation, c.vibrance},
        {c.gamma, c.temperature, c.tint, (float)c.tonemap},
        {c.shadows, c.midtones, c.highlights, c.vignetteOn ? c.vignette : 0.f},
        {c.vignetteRadius, c.vignetteSoft, c.grain, (float)(s_frame % 10000)},
        {(float)c.dither, 0.f, c.grainSize, bloom ? 1.f : 0.f},
        {(float)s_w / (float)s_h, sharpMix, 0, 0}};
    extern float g_pfxSplit;
    k[5][1] = g_pfxSplit;
    dev->SetPixelShaderConstantF(1, &k[0][0], 7);
    Pass(dev, s_psFinal, bb, src, bloom ? s_q2 : nullptr, s_w, s_h);

    dev->SetTexture(0, nullptr);
    dev->SetTexture(1, nullptr);
    dev->SetPixelShader(nullptr);
    dev->SetVertexShader(nullptr);
    sScene->Release(); sAa->Release(); sHalf->Release(); sQ1->Release(); sQ2->Release();
    bb->Release();
    return true;
}

float g_pfxSplit = 0.f;

// ------------------------------------------------------------------ presets
void PostFxApplyPreset(int p) {
    Settings& c = g_cfg;
    c.pfxPreset = p;
    // neutral base
    c.sharpen = 0; c.chroma = 0; c.bloomFx = 0; c.bloomAmount = 0.25f; c.bloomThreshold = 0.7f; c.bloomRadius = 1.f;
    c.exposure = 0; c.brightness = 0; c.contrast = 1; c.saturation = 1; c.vibrance = 0; c.gamma = 1;
    c.temperature = 0; c.tint = 0; c.shadows = 0; c.midtones = 0; c.highlights = 0; c.tonemap = 0;
    c.vignette = 0; c.vignetteRadius = 0.75f; c.vignetteSoft = 0.45f; c.grain = 0; c.grainSize = 1; c.dither = 1;
    switch (p) {
    case 0: break;                                                      // Off (neutral, dither only)
    case 1: c.sharpen = 0.35f; c.vibrance = 0.15f; break;              // Clean: crisp image, faithful color
    case 2: c.sharpen = 0.4f; c.vibrance = 0.35f; c.saturation = 1.1f; c.contrast = 1.08f;          // Vivid
            c.bloomFx = 1; c.bloomAmount = 0.15f; break;
    case 3: c.sharpen = 0.3f; c.tonemap = 1; c.contrast = 1.05f; c.saturation = 0.95f;              // Cinematic
            c.temperature = 0.15f; c.shadows = -0.15f; c.vignette = 0.35f; c.grain = 0.15f;
            c.bloomFx = 1; c.bloomAmount = 0.2f; c.chroma = 0.25f; break;
    case 4: c.sharpen = 0.6f; c.saturation = 1.35f; c.contrast = 1.2f; c.vibrance = 0.2f;           // Comic book
            c.highlights = 0.1f; c.shadows = -0.25f; break;
    case 5: c.sharpen = 0.4f; c.saturation = 0.0f; c.contrast = 1.35f; c.vignette = 0.55f;          // Noir
            c.grain = 0.3f; c.grainSize = 1.5f; c.shadows = -0.2f; c.bloomFx = 1; c.bloomAmount = 0.2f; break;
    case 6: c.sharpen = 0.3f; c.temperature = 0.45f; c.tint = 0.05f; c.vibrance = 0.25f;            // Golden hour
            c.bloomFx = 1; c.bloomAmount = 0.3f; c.bloomThreshold = 0.6f; c.highlights = 0.1f; c.vignette = 0.2f; break;
    case 7: c.sharpen = 0.3f; c.temperature = -0.35f; c.contrast = 1.1f; c.saturation = 0.9f;      // Night city
            c.midtones = -0.1f; c.bloomFx = 1; c.bloomAmount = 0.35f; c.bloomThreshold = 0.55f; c.vignette = 0.3f; break;
    }
}
