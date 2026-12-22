// Post-processing chain run on the final image at Present:
//   [bloom: bright pass 1/2 -> blur 1/4 H -> blur 1/4 V] -> final grade pass to the back buffer
// and the anti-aliasing (SMAA), which runs earlier, in the game's own FXAA pass (PostFxGameAa, below).
#include "common.h"
#include <algorithm>
#include <vector>
#include <math.h>
#include <math.h>

std::string g_pfxError;

static IDirect3DVertexShader9* s_vs = nullptr;
static IDirect3DPixelShader9 *s_psBright = nullptr, *s_psBlur = nullptr, *s_psFinal = nullptr;
static IDirect3DTexture9 *s_scene = nullptr, *s_half = nullptr, *s_q1 = nullptr, *s_q2 = nullptr;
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
        {kBright, &s_psBright}, {kBlur, &s_psBlur}, {kFinal, &s_psFinal}};
    for (auto& p : ps) {
        if (!(b = Compile(c + p.src, "ps_3_0"))) { s_shaderFailed = true; return false; }
        dev->CreatePixelShader((DWORD*)b->Ptr(), p.out); b->Release();
    }
    Log("PostFX shaders ready");
    return s_psFinal != nullptr;
}

static void ReleaseTargets() {
    IDirect3DTexture9** t[] = {&s_scene, &s_half, &s_q1, &s_q2};
    for (auto p : t) if (*p) { (*p)->Release(); *p = nullptr; }
    s_w = s_h = 0;
}

// Shaders survive a Reset (they are not in the default pool); only the render targets go.
// Debug (dbgTaaKeys, F8): the next 16 frames' centre, 1024x576 at full size, go to ASMReborn\cap_<set>_<n>.raw
// (12-byte header: width, height, TAA test mode; then BGRA rows), to measure flicker frame by frame.
static IDirect3DSurface9 *s_capRt = nullptr, *s_capSys = nullptr;
static int s_capLeft = 0, s_capSet = 0, s_capN = 0;
int FxSweepCount();
const char* FxSweepSet(int i);
static bool s_sweep = false;
void PostFxCaptureStart(bool plain) {
    if (s_capLeft) return;
    ++s_capSet; s_capN = 0;
    s_sweep = g_cfg.dbgFxKeys != 0 && !plain;   // Shift+F8: plain frames (what is shown)
    // with dbgFxKeys: a sweep, one frame for each lighting variant (FxSweepSet), the first starting now
    s_capLeft = s_sweep ? FxSweepCount() + 1 : (g_cfg.dbgFxKeys ? 6 : 12);
    if (plain && g_cfg.dbgTaaKeys && !s_sweep) { extern int s_taaRefWant; s_taaRefWant = 1; s_capLeft = 66; Log("Capture %d: supersampled reference", s_capSet); }
    if (!s_sweep) Log("Capture %d: plain frames", s_capSet);
    if (s_sweep) Log("Sweep %d: frame 0 %s", s_capSet, FxSweepSet(0));
}
static void CaptureSurface(IDirect3DDevice9* dev, IDirect3DSurface9* from, int k) {
    D3DSURFACE_DESC d; from->GetDesc(&d);
    // with a render scale, the same part of the view (more pixels: a supersampled reference to compare with)
    const UINT rs = (UINT)std::min(std::max(g_cfg.renderScale, 50), 400);
    const UINT cw = (g_cfg.dbgFxKeys && d.Width >= 1920 && d.Height >= 1080) ? 1920 : 1024 * rs / 100, ch = cw == 1920 ? 1080 : 576 * rs / 100;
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
// Debug: the whole frame as shown, at 960x540, to ASMReborn\<name> (header: width, height, 0).
static IDirect3DSurface9 *s_smRt = nullptr, *s_smSys = nullptr;
void PostFxCaptureSmall(IDirect3DDevice9* dev, const wchar_t* name) {
    const UINT cw = 960, ch = 540;
    if (!s_smRt) dev->CreateRenderTarget(cw, ch, D3DFMT_X8R8G8B8, D3DMULTISAMPLE_NONE, 0, FALSE, &s_smRt, nullptr);
    if (!s_smSys) dev->CreateOffscreenPlainSurface(cw, ch, D3DFMT_X8R8G8B8, D3DPOOL_SYSTEMMEM, &s_smSys, nullptr);
    if (!s_smRt || !s_smSys) return;
    IDirect3DSurface9* from = nullptr;
    dev->GetBackBuffer(0, 0, D3DBACKBUFFER_TYPE_MONO, &from);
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
void FlareSweepCapture(IDirect3DDevice9* dev);
void PostFxCapture(IDirect3DDevice9* dev) {
    FlareSweepCapture(dev);
    if (!s_capLeft) return;
    if (s_sweep && s_capN == 0 && s_capLeft == FxSweepCount() + 1) {
        // the variant chosen at F8 applies from the next frame drawn: skip this one
        --s_capLeft;
        return;
    }
    extern int s_taaRefWant; extern void TaaRefSet(int);
    if (s_taaRefWant) TaaRefSet(1);
    IDirect3DSurface9* bb = nullptr;
    if (SUCCEEDED(dev->GetBackBuffer(0, 0, D3DBACKBUFFER_TYPE_MONO, &bb)) && bb) { CaptureSurface(dev, bb, 0); bb->Release(); }
    Log("Capture %d frame %d", s_capSet, s_capN);
    ++s_capN;
    if (s_sweep) { const char* nm = FxSweepSet(s_capN); if (s_capLeft > 1) Log("Sweep %d: frame %d %s", s_capSet, s_capN, nm); }
    if (--s_capLeft == 0) { s_taaRefWant = 0; TaaRefSet(0); Log("Captured set %d (anti-aliasing %d)", s_capSet, g_cfg.aaMode); if (s_sweep) FxSweepSet(-1); }
}

static void SmaaDrop(bool all);
void PostFxLost() {
    ReleaseTargets();
    SmaaDrop(false);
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
    hr |= dev->CreateTexture(w / 2, h / 2, 1, D3DUSAGE_RENDERTARGET, f, D3DPOOL_DEFAULT, &s_half, nullptr);
    hr |= dev->CreateTexture(w / 4, h / 4, 1, D3DUSAGE_RENDERTARGET, f, D3DPOOL_DEFAULT, &s_q1, nullptr);
    hr |= dev->CreateTexture(w / 4, h / 4, 1, D3DUSAGE_RENDERTARGET, f, D3DPOOL_DEFAULT, &s_q2, nullptr);
    if (FAILED(hr) || !s_scene || !s_half || !s_q1 || !s_q2) {
        ReleaseTargets();
        g_pfxError = "Could not create post-processing render targets";
        return false;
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

// ------------------------------------------------------------------ anti-aliasing (SMAA or FXAA), before the HUD
// The game has a full-screen FXAA pass of its own (PostFXFXAA.hlsl), after its other effects and before the HUD,
// but on PC it does not draw it (its render views never ask for it). The mod smooths edges at that point itself:
// just before the first draw of the frame that uses a HUD or menu camera (near plane under 0.05; the world's is
// 0.1) on the back buffer, or at Present when a frame has no such draw (a scene with no HUD). Should the game draw
// its FXAA pass, the mod draws there instead. The HUD and menus are drawn afterwards, so their text and icons are
// not touched. What is drawn: SMAA (Subpixel Morphological Anti-Aliasing, Jimenez et al., the reference shaders
// in smaa/) in three passes (edges, blending weights, neighbourhood blending), at one of SMAA's four presets; or
// FXAA (the mod's version of FXAA 3.11 quality); or nothing. SMAA follows the shape of each edge, so textures keep
// their detail and the look of the game is what it was, without stair-steps.
static const char* kSmaaHlsl =
#include "smaa/SMAA.hlsl.inc"
;
#include "smaa/AreaTex.h"
#include "smaa/SearchTex.h"

struct SmaaPreset { float threshold, steps, diag, corner; int full; const char* name; };
static const SmaaPreset kSmaa[4] = {   // SMAA's own presets
    {0.15f, 4.f, 0.f, 0.f, 0, "SMAA Low"}, {0.10f, 8.f, 0.f, 0.f, 0, "SMAA Medium"},
    {0.10f, 16.f, 8.f, 25.f, 1, "SMAA High"}, {0.05f, 32.f, 16.f, 25.f, 1, "SMAA Ultra"}};
static IDirect3DDevice9* s_smDev = nullptr;
static IDirect3DVertexShader9 *s_smVsEdge = nullptr, *s_smVsWeight = nullptr, *s_smVsBlend = nullptr, *s_smVsCopy = nullptr;
static IDirect3DPixelShader9 *s_smPsEdge = nullptr, *s_smPsWeight[2] = {nullptr, nullptr}, *s_smPsBlend = nullptr, *s_smPsCopy = nullptr;
static IDirect3DTexture9 *s_smEdges = nullptr, *s_smWeights = nullptr, *s_areaTex = nullptr, *s_searchTex = nullptr;
static IDirect3DStateBlock9* s_smState = nullptr;
static UINT s_smW = 0, s_smH = 0;
static bool s_smFailed = false;

// Shared by every SMAA shader: the target's size and the preset as constants (vertex c1 c2, pixel c0 c1), and
// for the vertex shaders the half-pixel shift of Direct3D 9 (c0), as in the mod's other passes.
static std::string SmaaPrefix(bool vs, bool full) {
    std::string s = vs ? "float4 cHalf : register(c0);\nfloat4 cRt : register(c1);\nfloat4 cPre : register(c2);\n"
                       : "float4 cRt : register(c0);\nfloat4 cPre : register(c1);\n";
    s += "#define SMAA_HLSL_3\n#define SMAA_RT_METRICS cRt\n#define SMAA_THRESHOLD cPre.x\n#define SMAA_MAX_SEARCH_STEPS cPre.y\n"
         "#define SMAA_MAX_SEARCH_STEPS_DIAG cPre.z\n#define SMAA_CORNER_ROUNDING cPre.w\n";
    if (!full) s += "#define SMAA_DISABLE_DIAG_DETECTION\n#define SMAA_DISABLE_CORNER_DETECTION\n";
    s += vs ? "#define SMAA_INCLUDE_PS 0\n" : "#define SMAA_INCLUDE_VS 0\n";
    s += kSmaaHlsl;
    s += "\n";
    return s;
}
static const char* kSmaaVsEdge = R"(
void main(float3 p : POSITION, float2 uv : TEXCOORD0, out float4 pos : POSITION, out float2 tc : TEXCOORD0, out float4 off[3] : TEXCOORD1) {
    pos = float4(p.xy + cHalf.xy, 0.0, 1.0); tc = uv; SMAAEdgeDetectionVS(uv, off);
}
)";
static const char* kSmaaVsWeight = R"(
void main(float3 p : POSITION, float2 uv : TEXCOORD0, out float4 pos : POSITION, out float2 tc : TEXCOORD0, out float2 pix : TEXCOORD1,
          out float4 off[3] : TEXCOORD2) {
    pos = float4(p.xy + cHalf.xy, 0.0, 1.0); tc = uv; SMAABlendingWeightCalculationVS(uv, pix, off);
}
)";
static const char* kSmaaVsBlend = R"(
void main(float3 p : POSITION, float2 uv : TEXCOORD0, out float4 pos : POSITION, out float2 tc : TEXCOORD0, out float4 off : TEXCOORD1) {
    pos = float4(p.xy + cHalf.xy, 0.0, 1.0); tc = uv; SMAANeighborhoodBlendingVS(uv, off);
}
)";
static const char* kSmaaPsEdge = R"(
sampler2D sColor : register(s0);
float4 main(float2 uv : TEXCOORD0, float4 off[3] : TEXCOORD1) : COLOR { return float4(SMAALumaEdgeDetectionPS(uv, off, sColor), 0.0, 0.0); }
)";
static const char* kSmaaPsWeight = R"(
sampler2D sEdges : register(s0);
sampler2D sArea : register(s1);
sampler2D sSearch : register(s2);
float4 cSub : register(c2);   // subsample indices: 0 for SMAA 1x, Temporal SMAA's per frame (1 1 1 0 / 2 2 2 0)
float4 main(float2 uv : TEXCOORD0, float2 pix : TEXCOORD1, float4 off[3] : TEXCOORD2) : COLOR {
    return SMAABlendingWeightCalculationPS(uv, pix, off, sEdges, sArea, sSearch, cSub);
}
)";
static const char* kSmaaPsBlend = R"(
sampler2D sColor : register(s0);
sampler2D sBlend : register(s1);
float4 main(float2 uv : TEXCOORD0, float4 off : TEXCOORD1) : COLOR { return SMAANeighborhoodBlendingPS(uv, off, sColor, sBlend); }
)";
static const char* kSmaaVsCopy = R"(
float4 cHalf : register(c0);
void main(float3 p : POSITION, float2 uv : TEXCOORD0, out float4 pos : POSITION, out float2 tc : TEXCOORD0) {
    pos = float4(p.xy + cHalf.xy, 0.0, 1.0); tc = uv;
}
)";
static const char* kSmaaPsCopy = R"(
sampler2D s0 : register(s0);
float4 main(float2 uv : TEXCOORD0) : COLOR { return tex2Dlod(s0, float4(uv, 0.0, 0.0)); }
)";

static const char* kFxaaPs = R"(
sampler2D s0 : register(s0);
float4 cPix : register(c0);   // 1/w, 1/h, w, h of the source in s0
float Luma(float3 c) { return dot(c, float3(0.299, 0.587, 0.114)); }
float3 T(float2 uv) { return tex2Dlod(s0, float4(uv, 0, 0)).rgb; }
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
// FXAA Ultra (1.10): the FXAA above stays as it was; this is a second, stronger one, in two passes.
// 1. FXAA 3.11's quality algorithm with its "overkill" settings and more: an edge is smoothed when its contrast
//    is a sixteenth of the local brightness (FXAA's default is a sixth, the mod's FXAA an eighth) and above a
//    floor lower than FXAA's visible limit, so faint edges in dark rooms are caught too; along the edge it
//    searches 16 steps (1 x5, 1.5, 2 x6, 4 x2, 8 x2: up to 43 pixels each way) where FXAA's best preset takes 12
//    (26 pixels), so long, nearly flat edges (a window's bottom, a rooftop, a railing) get their full gradient
//    instead of steps. It writes in alpha whether it blended the pixel along an edge (1) or not (0).
// 2. Contrast-adaptive sharpening (after AMD FidelityFX CAS, MIT) everywhere but on and next to the pixels FXAA
//    blended along an edge, so the edges stay smooth while textures get back the crispness FXAA's blending takes
//    from them (measured on a captured frame: texture detail about as crisp as with the plain FXAA).
static const char* kFxaaUltraPs = R"(
sampler2D s0 : register(s0);
float4 cPix : register(c0);   // 1/w, 1/h, w, h
float4 cQ : register(c1);     // edge threshold (share of the local maximum), its floor, sub-pixel amount
float L(float2 uv) { return dot(tex2Dlod(s0, float4(uv, 0, 0)).rgb, float3(0.299, 0.587, 0.114)); }
float4 main(float2 uv : TEXCOORD0) : COLOR {
    float2 rp = cPix.xy;
    float3 rgbM = tex2Dlod(s0, float4(uv, 0, 0)).rgb;
    float lumaM = dot(rgbM, float3(0.299, 0.587, 0.114));
    float lumaS = L(uv + float2(0, rp.y)), lumaE = L(uv + float2(rp.x, 0));
    float lumaN = L(uv + float2(0, -rp.y)), lumaW = L(uv + float2(-rp.x, 0));
    float rangeMax = max(max(max(lumaS, lumaE), max(lumaN, lumaW)), lumaM);
    float rangeMin = min(min(min(lumaS, lumaE), min(lumaN, lumaW)), lumaM);
    float range = rangeMax - rangeMin;
    if (range < max(cQ.y, rangeMax * cQ.x)) return float4(rgbM, 0.0);
    float lumaNW = L(uv - rp), lumaSE = L(uv + rp);
    float lumaNE = L(uv + float2(rp.x, -rp.y)), lumaSW = L(uv + float2(-rp.x, rp.y));
    float lumaNS = lumaN + lumaS, lumaWE = lumaW + lumaE;
    float edgeHorz = abs(lumaNW + lumaSW - 2.0 * lumaW) + 2.0 * abs(lumaNS - 2.0 * lumaM) + abs(lumaNE + lumaSE - 2.0 * lumaE);
    float edgeVert = abs(lumaSW + lumaSE - 2.0 * lumaS) + 2.0 * abs(lumaWE - 2.0 * lumaM) + abs(lumaNW + lumaNE - 2.0 * lumaN);
    bool horzSpan = edgeHorz >= edgeVert;
    float subpixB = ((lumaNS + lumaWE) * 2.0 + (lumaNW + lumaSW + lumaNE + lumaSE)) * (1.0 / 12.0) - lumaM;
    float lengthSign = horzSpan ? rp.y : rp.x;
    float luma1 = horzSpan ? lumaN : lumaW, luma2 = horzSpan ? lumaS : lumaE;
    float gradient1 = luma1 - lumaM, gradient2 = luma2 - lumaM;
    bool pair1 = abs(gradient1) >= abs(gradient2);
    float gradientScaled = max(abs(gradient1), abs(gradient2)) * 0.25;
    if (pair1) lengthSign = -lengthSign;
    float subpixC = saturate(abs(subpixB) / range);
    float2 posB = uv;
    float2 offNP = horzSpan ? float2(rp.x, 0) : float2(0, rp.y);
    if (horzSpan) posB.y += lengthSign * 0.5; else posB.x += lengthSign * 0.5;
    float lumaHalf = ((pair1 ? luma1 : luma2) + lumaM) * 0.5;   // the average across the edge
    bool lumaMLTZero = lumaM - lumaHalf < 0.0;
    float2 posN = posB - offNP, posP = posB + offNP;
    float lumaEndN = L(posN) - lumaHalf, lumaEndP = L(posP) - lumaHalf;
    bool doneN = abs(lumaEndN) >= gradientScaled, doneP = abs(lumaEndP) >= gradientScaled;
    [loop] for (int i = 0; i < 15; ++i) {
        if (doneN && doneP) break;
        float q = i < 4 ? 1.0 : (i < 5 ? 1.5 : (i < 11 ? 2.0 : (i < 13 ? 4.0 : 8.0)));
        if (!doneN) { posN -= offNP * q; lumaEndN = L(posN) - lumaHalf; doneN = abs(lumaEndN) >= gradientScaled; }
        if (!doneP) { posP += offNP * q; lumaEndP = L(posP) - lumaHalf; doneP = abs(lumaEndP) >= gradientScaled; }
    }
    float dstN = horzSpan ? uv.x - posN.x : uv.y - posN.y;
    float dstP = horzSpan ? posP.x - uv.x : posP.y - uv.y;
    bool goodSpanN = (lumaEndN < 0.0) != lumaMLTZero, goodSpanP = (lumaEndP < 0.0) != lumaMLTZero;
    bool directionN = dstN < dstP;
    float dst = min(dstN, dstP);
    bool goodSpan = directionN ? goodSpanN : goodSpanP;
    float pixelOffsetGood = goodSpan ? 0.5 - dst / (dstN + dstP) : 0.0;
    float subpixF = (-2.0 * subpixC + 3.0) * subpixC * subpixC;
    float subpixH = subpixF * subpixF * cQ.z;
    float pixOff = max(pixelOffsetGood, subpixH);
    float2 posM = uv;
    if (horzSpan) posM.y += pixOff * lengthSign; else posM.x += pixOff * lengthSign;
    float3 rgb = tex2Dlod(s0, float4(posM, 0, 0)).rgb;
    return float4(rgb, pixOff >= 0.01 && pixelOffsetGood >= subpixH ? 1.0 : 0.0);
}
)";
static const char* kCasPs = R"(
sampler2D s0 : register(s0);
float4 cPix : register(c0);   // 1/w, 1/h, w, h
float4 cS : register(c1);     // CAS contrast (0..1), amount (0..1), 1: no edge mask in alpha (TAA)
#ifdef GRAIN
// The game's film grain, as its PostFXMain draws it (GrainT, f4GrainParams, f4GrainModulation, fGrainModFactor).
sampler2D s1 : register(s1);
float4 gP : register(c2);     // where in the grain texture: offset, scale
float4 gM : register(c3);     // brightness weights, strength
float4 gF : register(c4);     // share of the darkening kind, 1: the game's pass worked on linear colours
float3 Grain(float3 c, float2 uv) {
    if (gF.y > 0.5) c = c <= 0.04045 ? c / 12.92 : pow(abs(c + 0.055) / 1.055, 2.4);
    float a = (1.0 - dot(c, gM.xyz)) * gF.x, b = (1.0 - dot(1.0 - c, gM.xyz)) * (1.0 - gF.x);
    float3 t = tex2Dlod(s1, float4(uv * gP.zw + gP.xy, 0, 0)).rgb;
    c = saturate(c * (1.0 + (t - 0.5) * a * gM.w) + t * b * gM.w);
    if (gF.y > 0.5) c = c <= 0.0031308 ? c * 12.92 : 1.055 * pow(abs(c), 1.0 / 2.4) - 0.055;
    return c;
}
#endif
float4 P(float2 uv) { return tex2Dlod(s0, float4(uv, 0, 0)); }
float4 main(float2 uv : TEXCOORD0) : COLOR {
    float2 p = cPix.xy;
    float4 eA = P(uv), bA = P(uv + float2(0, -p.y)), dA = P(uv + float2(-p.x, 0)), fA = P(uv + float2(p.x, 0)), hA = P(uv + float2(0, p.y));
    float3 a = P(uv - p).rgb, c = P(uv + float2(p.x, -p.y)).rgb, g = P(uv + float2(-p.x, p.y)).rgb, i = P(uv + p).rgb;
    float3 b = bA.rgb, d = dA.rgb, e = eA.rgb, f = fA.rgb, h = hA.rgb;
    float edge = max(max(max(bA.a, dA.a), max(fA.a, hA.a)), eA.a) * (1.0 - cS.z);   // an edge FXAA blended, here or next door
    float3 mn = min(min(min(d, e), min(f, b)), h);
    float3 mx = max(max(max(d, e), max(f, b)), h);
    mn += min(mn, min(min(a, c), min(g, i)));
    mx += max(mx, max(max(a, c), max(g, i)));
    float3 amp = saturate(min(mn, 2.0 - mx) / max(mx, 0.0001));
    float3 w = -sqrt(amp) / (8.0 - 3.0 * cS.x);
    float3 o = saturate(((b + d + f + h) * w + e) / (4.0 * w + 1.0));
    o = lerp(e, o, cS.y * (1.0 - edge));
#ifdef GRAIN
    o = Grain(o, uv);
#endif
    return float4(o, 1.0);
}
)";
// Film grain and the temporal anti-aliasings: the game adds its grain (new every frame) before the anti-aliasing. To
// Temporal SMAA every pixel then looked changed, so it never used the previous frame, and TAA averaged the grain
// away. With either of them the game's pass now draws without it (shaders.cpp, LookOff) and the same grain is drawn
// after the anti-aliasing, where it belongs.
struct GrainTaken { bool on = false, linear = false; IDirect3DBaseTexture9* tex = nullptr; float p[4], m[4], f = 0.f; DWORD ss[5] = {}; };
static GrainTaken s_grain;
static const D3DSAMPLERSTATETYPE kGrainSS[5] = {D3DSAMP_MINFILTER, D3DSAMP_MAGFILTER, D3DSAMP_ADDRESSU, D3DSAMP_ADDRESSV, D3DSAMP_SRGBTEXTURE};
static int s_temporalRan = 0;                           // frames in a row a temporal anti-aliasing has run
static void GrainDrop() { s_grain.on = false; if (s_grain.tex) { s_grain.tex->Release(); s_grain.tex = nullptr; } }
// At the game's draw with bGrain on (params: f4GrainParams, f4GrainModulation, fGrainModFactor from c147): true when
// the mod draws the grain later this frame.
bool PostFxTakeGrain(IDirect3DDevice9* d, const float (*c)[4]) {
    if ((g_cfg.aaMode != 7 && g_cfg.aaMode != 8) || s_temporalRan < 2) return false;
    GrainDrop();
    if (FAILED(d->GetTexture(9, &s_grain.tex)) || !s_grain.tex) { s_grain.tex = nullptr; return false; }
    memcpy(s_grain.p, c[0], 16); memcpy(s_grain.m, c[1], 16); s_grain.f = c[2][0];
    for (int i = 0; i < 5; ++i) d->GetSamplerState(9, kGrainSS[i], &s_grain.ss[i]);
    DWORD sw = 0; d->GetRenderState(D3DRS_SRGBWRITEENABLE, &sw); s_grain.linear = sw != 0;
    s_grain.on = true;
    static int n = 0;
    if (n < 2) { ++n; Log("Film grain: drawn after the anti-aliasing (strength %.3g, weights %.3g %.3g %.3g, share %.3g, scale %.4g %.4g, %s colours)", s_grain.m[3],
                          s_grain.m[0], s_grain.m[1], s_grain.m[2], s_grain.f, s_grain.p[2], s_grain.p[3], sw ? "linear" : "stored"); }
    return true;
}
static IDirect3DPixelShader9* s_smPsCasGrain = nullptr;
// FILM GRAIN off: the game's grain also darkens the picture a little (by about six levels), so its pass keeps it with
// an even texture of the grain's average colour in place of the grain. false: not possible, the pass goes without.
static IDirect3DBaseTexture9* s_flatSrc = nullptr; static IDirect3DTexture9* s_flat = nullptr; static IDirect3DDevice9* s_flatDev = nullptr;
bool PostFxFlatGrain(IDirect3DDevice9* d) {
    IDirect3DBaseTexture9* bt = nullptr;
    if (FAILED(d->GetTexture(9, &bt)) || !bt) return false;
    bt->Release();                                        // the game keeps it
    if (s_flatDev != d) { s_flatDev = d; s_flat = nullptr; s_flatSrc = nullptr; }
    if (bt != s_flatSrc) {
        s_flatSrc = bt;
        if (s_flat) { s_flat->Release(); s_flat = nullptr; }
        IDirect3DTexture9* t = nullptr; D3DSURFACE_DESC sd = {}; D3DLOCKED_RECT r;
        DWORD srgb = 0; d->GetSamplerState(9, D3DSAMP_SRGBTEXTURE, &srgb);
        if (SUCCEEDED(bt->QueryInterface(__uuidof(IDirect3DTexture9), (void**)&t)) && t && SUCCEEDED(t->GetLevelDesc(0, &sd))) {
            const bool four = sd.Format == D3DFMT_A8R8G8B8 || sd.Format == D3DFMT_X8R8G8B8, one = sd.Format == D3DFMT_L8;
            const bool dxt = sd.Format == D3DFMT_DXT5 || sd.Format == D3DFMT_DXT1 || sd.Format == D3DFMT_DXT3;
            HRESULT hr = four || one || dxt ? t->LockRect(0, &r, nullptr, D3DLOCK_READONLY) : E_FAIL;
            if (SUCCEEDED(hr)) {
                double sum[3] = {}; auto lin = [&](int v) { return srgb ? pow(v / 255.0, 2.2) : v / 255.0; };
                if (dxt) for (UINT y = 0; y + 3 < sd.Height; y += 4) for (UINT x = 0; x + 3 < sd.Width; x += 4) {
                    // 4x4 texels: two 16-bit colours and two bits a texel choosing them or a mix (DXT1's fourth colour is not black here)
                    const uint8_t* p = (const uint8_t*)r.pBits + (y / 4) * r.Pitch + (x / 4) * (sd.Format == D3DFMT_DXT1 ? 8 : 16) + (sd.Format == D3DFMT_DXT1 ? 0 : 8);
                    int e[4][3];
                    for (int k = 0; k < 2; ++k) { int v = p[k * 2] | p[k * 2 + 1] << 8; e[k][2] = (v >> 11) * 255 / 31; e[k][1] = (v >> 5 & 63) * 255 / 63; e[k][0] = (v & 31) * 255 / 31; }
                    for (int k = 0; k < 3; ++k) { e[2][k] = (2 * e[0][k] + e[1][k]) / 3; e[3][k] = (e[0][k] + 2 * e[1][k]) / 3; }
                    for (int i = 0; i < 16; ++i) { const int* c = e[p[4 + i / 4] >> (i % 4) * 2 & 3]; for (int k = 0; k < 3; ++k) sum[k] += lin(c[k]); }
                }
                else for (UINT y = 0; y < sd.Height; ++y) for (UINT x = 0; x < sd.Width; ++x) {
                    const uint8_t* p = (const uint8_t*)r.pBits + y * r.Pitch + x * (four ? 4 : 1);
                    for (int k = 0; k < 3; ++k) sum[k] += lin(p[four ? k : 0]);
                }
                t->UnlockRect(0);
                uint8_t c[4] = {0, 0, 0, 255};
                for (int k = 0; k < 3; ++k) { double v = sum[k] / ((double)sd.Width * sd.Height); c[k] = (uint8_t)lround((srgb ? pow(v, 1.0 / 2.2) : v) * 255.0); }
                g_modDraw = true;
                if (SUCCEEDED(d->CreateTexture(1, 1, 1, 0, D3DFMT_A8R8G8B8, D3DPOOL_MANAGED, &s_flat, nullptr)) && SUCCEEDED(s_flat->LockRect(0, &r, nullptr, 0))) {
                    memcpy(r.pBits, c, 4); s_flat->UnlockRect(0);
                } else s_flat = nullptr;
                g_modDraw = false;
                Log("Film grain off: an even %d %d %d in its place", c[2], c[1], c[0]);
            } else Log("Film grain off: its texture (%ux%u, format %d, pool %d) cannot be read, the pass goes without it", sd.Width, sd.Height, (int)sd.Format, (int)sd.Pool);
        }
        if (t) t->Release();
    }
    if (!s_flat) return false;
    g_modDraw = true; d->SetTexture(9, s_flat); g_modDraw = false;
    return true;
}
void PostFxFlatGrainEnd(IDirect3DDevice9* d) { g_modDraw = true; d->SetTexture(9, s_flatSrc); g_modDraw = false; }
static IDirect3DPixelShader9 *s_smPsFxaaUltra = nullptr, *s_smPsCas = nullptr;

// Temporal SMAA (1.10, aaMode 7): SMAA T2x with the game's depth for reprojection.
// Every world draw is moved by a quarter pixel diagonally, one way on even frames and the other way on odd ones
// (shaders.cpp, the vertex shader's view-projection rows c0/c1, as SMAA's own demo does with its projection), so
// two frames in a row see each pixel at two different places. Each frame gets SMAA Ultra with the area texture for
// its offset (SMAA's subsample indices). One resolve pass (three targets at once) then:
//  - sharpens this frame's SMAA picture off its edges (FidelityFX CAS's formula, 0.4, not on or next to a pixel
//    SMAA blended) and keeps it, with the scene depth, for the next frames: what the two samples average away in
//    textures comes back, and both samples are sharpened alike;
//  - blends it half and half with the previous frame's, fetched where that point of the world was a frame ago:
//    the scene depth (the game's INTZ texture) and the world camera's view-projection of both frames (without the
//    offset) give each pixel's place in the previous frame, the nearest depth in a cross around the pixel deciding
//    (so edges move with what is in front). While nothing moves that is exactly two samples per pixel, averaged,
//    the same every frame: no trail of older frames to smear or flicker;
//  - holds the previous frame's value inside the four pixels around where its sample lies in this frame (half a
//    pixel away diagonally), widening to the 3x3 colour range as the picture moves, read with a Catmull-Rom filter
//    in motion;
//  - leaves the previous frame out where the picture two frames ago (which had this frame's offset, so matches it
//    pixel for pixel where nothing moved) differs: a character breathing or walking, an animated texture. Those
//    pixels are this frame's SMAA alone, sharp and with no ghost. Also left out: where the depth that point had a
//    frame ago is not there (something uncovered), very fast motion, and a cut.
// Measured at 7680x4320 in the Oscorp corridor: about 2.5 ms per frame more than SMAA Ultra (25.3 against 22.8).
static const char* kTsResolvePs = R"(
sampler2D s0 : register(s0);   // this frame's SMAA picture (point)
sampler2D s1 : register(s1);   // the previous frame's picture, as kept (linear)
sampler2D s2 : register(s2);   // the scene depth now (point)
sampler2D s3 : register(s3);   // the scene depth a frame ago (point)
sampler2D s4 : register(s4);   // the picture kept two frames ago, which had this frame's offset (linear)
sampler2D s5 : register(s5);   // SMAA's blending weights this frame (point): where it smoothed an edge
float4 cPix : register(c0);    // 1/w, 1/h, w, h
float4 cR0 : register(c1);     // clip now -> clip a frame ago, rows
float4 cR1 : register(c2);
float4 cR2 : register(c3);
float4 cR3 : register(c4);
float4 cT : register(c5);      // previous frame usable, depth check on, its weight, debug view
float4 cK : register(c6);      // box (std devs) while still, box in motion, depth difference that counts as moved, speed (px) where the history fades out
float4 cJ : register(c7);      // where the previous frame's sample lies in this frame's picture: the 2x2 block towards (+-1, +-1); tolerance; sharpening
float4 cS0 : register(c8);     // clip now -> clip two frames ago, rows
float4 cS1 : register(c9);
float4 cS2 : register(c10);
float4 cS3 : register(c11);
float4 cM2 : register(c12);    // two frames ago usable, difference that counts as change, share of the local contrast added per pixel of motion
float3 C(float2 uv) { return tex2Dlod(s0, float4(uv, 0, 0)).rgb; }
float3 H(float2 uv) { return tex2Dlod(s1, float4(uv, 0, 0)).rgb; }
float D(float2 uv) { return tex2Dlod(s2, float4(uv, 0, 0)).r; }
float P(float2 uv) { return tex2Dlod(s3, float4(uv, 0, 0)).r; }
float W(float2 uv) { float4 w = tex2Dlod(s5, float4(uv, 0, 0)); return max(max(w.x, w.y), max(w.z, w.w)); }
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
    return saturate(r / ws);
}
struct Out { float4 c0 : COLOR0; float4 c1 : COLOR1; float4 c2 : COLOR2; };
Out main(float2 uv : TEXCOORD0) {
    float2 p = cPix.xy;
    // this frame's 3x3: a b c / d e f / g h i
    float3 a = C(uv - p), b = C(uv + float2(0, -p.y)), c = C(uv + float2(p.x, -p.y));
    float3 d = C(uv + float2(-p.x, 0)), e = C(uv), f = C(uv + float2(p.x, 0));
    float3 g = C(uv + float2(-p.x, p.y)), h = C(uv + float2(0, p.y)), i = C(uv + p);
    // sharpening (FidelityFX CAS's formula) everywhere but on and next to the edges SMAA smoothed; what is kept
    // for the next frames is this sharpened picture, so both samples are sharpened alike
    float edge = max(max(W(uv), max(W(uv - float2(p.x, 0)), W(uv + float2(p.x, 0)))), max(W(uv - float2(0, p.y)), W(uv + float2(0, p.y))));
    float3 smn = min(min(min(d, e), min(f, b)), h), smx = max(max(max(d, e), max(f, b)), h);
    smn += min(smn, min(min(a, c), min(g, i))); smx += max(smx, max(max(a, c), max(g, i)));
    float3 amp = saturate(min(smn, 2.0 - smx) / max(smx, 0.0001));
    float3 sw = -sqrt(amp) / 8.0;
    float3 cur = lerp(e, saturate(((b + d + f + h) * sw + e) / (4.0 * sw + 1.0)), cJ.w * (1.0 - saturate(edge * 8.0)));
    Out o;
    o.c1 = float4(cur, 1.0);
    float dc = D(uv);
    o.c2 = float4(dc, 0.0, 0.0, 1.0);
    // colour range of the neighbourhood (YCoCg)
    float3 ya = ToY(a), yb = ToY(b), yc = ToY(c), yd = ToY(d), ye = ToY(e), yf = ToY(f), yg = ToY(g), yh = ToY(h), yi = ToY(i);
    float3 mn = min(min(min(min(ya, yb), min(yc, yd)), min(min(ye, yf), min(yg, yh))), yi);
    float3 mx = max(max(max(max(ya, yb), max(yc, yd)), max(max(ye, yf), max(yg, yh))), yi);
    float3 m1 = ya + yb + yc + yd + ye + yf + yg + yh + yi;
    float3 m2 = ya * ya + yb * yb + yc * yc + yd * yd + ye * ye + yf * yf + yg * yg + yh * yh + yi * yi;
    // the nearest surface around the pixel (a cross) decides its motion, so edges move with what is in front
    float dn = dc; float2 dOff = 0, o1;
    float t;
    t = D(uv - float2(p.x, 0)); if (t < dn) { dn = t; dOff = float2(-p.x, 0); }
    t = D(uv + float2(p.x, 0)); if (t < dn) { dn = t; dOff = float2(p.x, 0); }
    t = D(uv - float2(0, p.y)); if (t < dn) { dn = t; dOff = float2(0, -p.y); }
    t = D(uv + float2(0, p.y)); if (t < dn) { dn = t; dOff = float2(0, p.y); }
    float2 duv = uv + dOff;
    float4 cl = float4(duv.x * 2.0 - 1.0, 1.0 - duv.y * 2.0, dn, 1.0);
    float4 q = float4(dot(cR0, cl), dot(cR1, cl), dot(cR2, cl), dot(cR3, cl));
    o.c0 = float4(cur, 1.0);
    if (cT.x < 0.5 || q.w <= 1e-6) return o;
    float2 pn = q.xy / q.w;
    float2 pd = float2(pn.x * 0.5 + 0.5, 0.5 - pn.y * 0.5);   // where the nearest point was a frame ago
    float2 prev = pd - dOff;
    if (prev.x < 0.0 || prev.y < 0.0 || prev.x > 1.0 || prev.y > 1.0) return o;
    float vel = length((prev - uv) * cPix.zw);
    // moved: the depth that point should have had a frame ago is not around where it was (something uncovered)
    float moved = 0.0;
    if (cT.y > 0.5) {
        float dExp = q.z / q.w;
        float2 b0 = (floor(pd * cPix.zw - 0.5) + 0.5) * p;
        float d00 = P(b0), d10 = P(b0 + float2(p.x, 0)), d01 = P(b0 + float2(0, p.y)), d11 = P(b0 + p);
        float best = min(min(abs(d00 - dExp) / max(1.0 - d00, 1e-5), abs(d10 - dExp) / max(1.0 - d10, 1e-5)),
                         min(abs(d01 - dExp) / max(1.0 - d01, 1e-5), abs(d11 - dExp) / max(1.0 - d11, 1e-5)));
        moved = saturate((best - cK.z) / cK.z);
    }
    float3 mean = m1 / 9.0, sig = sqrt(abs(m2 / 9.0 - mean * mean));
    float gb = lerp(cK.x, cK.y, saturate(vel / 2.0));
    float3 bmn = max(mn, mean - gb * sig), bmx = min(mx, mean + gb * sig);
    // The previous frame saw this pixel half a pixel away diagonally (the other offset), so a right history value
    // lies within the four pixels around that spot in this frame's picture (towards +x+y or -x-y); in motion the
    // block widens to the 3x3 box, as the reprojection is only that exact.
    float3 pmn = min(min(ye, yf), min(yh, yi)), pmx = max(max(ye, yf), max(yh, yi));
    float3 nmn = min(min(ye, yd), min(yb, ya)), nmx = max(max(ye, yd), max(yb, ya));
    float sp = step(0.0, cJ.x);
    float3 jmn = lerp(nmn, pmn, sp) - cJ.z, jmx = lerp(nmx, pmx, sp) + cJ.z;
    float k = saturate(vel / 3.0);
    bmn = lerp(max(bmn, jmn), bmn, k); bmx = lerp(min(bmx, jmx), bmx, k);
    float3 hy;
    [branch] if (vel < 0.1) hy = ToY(H(prev));          // (nearly) still: one tap is as sharp
    else hy = ToY(History(prev));
    float3 cc = 0.5 * (bmx + bmn), ex = 0.5 * (bmx - bmn) + 0.0001, v = hy - cc, av = abs(v / ex);
    float m = max(av.x, max(av.y, av.z));
    if (m > 1.0 && cM2.w < 0.5) hy = cc + v / m;
    // Two frames ago the world had this frame's offset, so where nothing moved that picture matches this one
    // pixel for pixel (bar the camera's motion, which is reprojected). Where it does not, something moved that
    // the camera's motion does not explain (a character breathing, walking, talking; an animated texture):
    // there the previous frame is left out and the pixel is this frame's SMAA alone, sharp and with no trail.
    float still = 1.0;
    if (cM2.x > 0.5) {
        float4 q2 = float4(dot(cS0, cl), dot(cS1, cl), dot(cS2, cl), dot(cS3, cl));
        if (q2.w > 1e-6) {
            float2 pn2 = q2.xy / q2.w;
            float2 p2 = float2(pn2.x * 0.5 + 0.5, 0.5 - pn2.y * 0.5) - dOff;
            if (p2.x >= 0.0 && p2.y >= 0.0 && p2.x <= 1.0 && p2.y <= 1.0) {
                float vel2 = length((p2 - uv) * cPix.zw);
                float3 h2 = ToY(tex2Dlod(s4, float4(p2, 0, 0)).rgb), c0 = ToY(cur);
                float dy = abs(h2.x - c0.x) + 0.5 * (abs(h2.y - c0.y) + abs(h2.z - c0.z));
                float tau = cM2.y + cM2.z * (mx.x - mn.x) * saturate(vel2);
                still = 1.0 - saturate((dy - tau) / tau);
            }
        }
    }
    float w = cT.z * (1.0 - moved) * saturate(1.0 - vel / cK.w) * still;
    float3 r = lerp(cur, FromY(hy), w);
    if (cT.w > 0.5) r = lerp(r, float3(moved, 1.0 - still, 0.0), 0.7 * max(moved, 1.0 - still));   // debug: red moved (depth), green changed
    o.c0 = float4(r, 1.0);
    return o;
}
)";
static IDirect3DPixelShader9* s_smPsTsResolve = nullptr;
static IDirect3DTexture9* s_tsDepth = nullptr;          // the game's scene depth (INTZ), with a reference of ours
static UINT s_tsDepthW = 0, s_tsDepthH = 0;
static IDirect3DTexture9* s_tsHist[3] = {};             // the SMAA pictures of this frame and the two before it
static int s_tsSlot = 0;                                // which of them is this frame's
static IDirect3DTexture9* s_tsDepthCopy[2] = {};        // the scene depth of this and the previous frame (R32F)
static UINT s_tsW = 0, s_tsH = 0; static D3DFORMAT s_tsFmt = D3DFMT_UNKNOWN;
static int s_tsIdx = 0;                                 // which of the two offsets this frame uses
static bool s_tsHistOk = false;                         // the previous frame's picture, depth and camera are there
static bool s_tsHist2Ok = false;                        // and the frame's before that
static double s_tsPrevM[16], s_tsPrev2M[16];           // their view-projections (rows, no offset)
static bool s_tsFailed = false;
static bool s_tsRun = false;                            // this AaRun is Temporal SMAA with everything it needs
static float s_tsR[16], s_tsR2[16];                    // for the resolve: clip now -> clip a frame / two frames ago (rows)
static bool s_tsUse = false, s_tsUse2 = false;          // for the resolve: those frames can be used
static int s_taaRef = 0;                                // debug: frames left of a reference capture (64 places in the pixel, no history)
int g_tsDbg = 0;                                        // debug (dbgTaaKeys, F12): 1 show "moved", 2 no history, 3 no offset, 4 no sharpening, 5 no 2x2 block, 6 history not held in
// TAA (1.10, aaMode 8): temporal anti-aliasing, rebuilt. The world's draws are moved through sixteen sub-pixel
// places in turn (Halton 2,3, as 1.09's TAA, but at the D3D level like Temporal SMAA: no change to Game.exe), and
// each frame is blended into a history picture that is reprojected with the scene depth and the camera's motion:
//  - this frame's pixel is rebuilt from its 3x3 neighbours weighted by how near each one's sample was to the
//    pixel's middle (a Gaussian), so the offsets add detail instead of wobble (measured frozen in the Oscorp
//    corridor: the floor's detail 93 against 111 with no anti-aliasing, where 1.09's TAA had 22; weighting only
//    the pixel's own sample was tried too: 74, and less steady). Its width, the number of places, the weights and the
//    colour box were tuned in 1.15 on 64 captured frames against their average (a picture with 64 samples a pixel);
//  - the history is read with a Catmull-Rom filter (sharp) and clipped to the colour range of this frame's
//    neighbours in YCoCg (mean +- a number of standard deviations: wider while still, tighter in motion);
//  - characters (every draw with bones, drawn a second time into a mask: shaders.cpp) take half of each new
//    frame and a tight colour box, where they are now and where they were a frame ago, so they keep their detail
//    and leave no trail, which 1.09's TAA smeared;
//  - where the depth a point had a frame ago is not there (something uncovered), the history is left out;
//  - bright pixels count less (luma weighting), which keeps highlights from flickering;
//  - since 1.15 each pixel also knows how many frames its history holds (its alpha), so what was uncovered a moment
//    ago settles in a few frames, and the history is kept in 16-bit floats: in 8 bits a difference of up to six
//    levels never got blended in, which left faint remains of what was there before;
//  - since 1.15, where there is no history to use, or little of it (uncovered, at the screen's edge, after a cut,
//    on characters, in very fast motion), edges come from SMAA 1x of this frame instead of staying jagged;
// then TAA SHARPNESS (FidelityFX CAS's formula, 0 to 1) is drawn from the history to the screen; the history
// itself stays unsharpened.
static const char* kTaaPs = R"(
sampler2D s0 : register(s0);   // this frame's picture (point)
sampler2D s1 : register(s1);   // the history (linear)
sampler2D s2 : register(s2);   // the scene depth now (point)
sampler2D s3 : register(s3);   // the scene depth a frame ago (point)
sampler2D s4 : register(s4);   // characters now (point)
sampler2D s5 : register(s5);   // characters a frame ago (point)
sampler2D s6 : register(s6);   // SMAA 1x's blending weights for this frame (point)
float4 cPix : register(c0);    // 1/w, 1/h, w, h
float4 cR0 : register(c1);     // clip now -> clip a frame ago, rows
float4 cR1 : register(c2);
float4 cR2 : register(c3);
float4 cR3 : register(c4);
float4 cT : register(c5);      // history usable, depth check on, character mask now / a frame ago usable (x1 + x2 in z), debug view
float4 cJ : register(c6);      // this frame's offset (pixels, x right, y down), new frame's weight still, in motion
float4 cK : register(c7);      // colour box (std devs) still, in motion, characters; depth difference that counts as moved
float4 cC : register(c8);      // new frame's weight on characters, SMAA's weights there (0 / 1), a number that changes every frame
float3 C(float2 uv) { return tex2Dlod(s0, float4(uv, 0, 0)).rgb; }
float3 H(float2 uv) { return tex2Dlod(s1, float4(uv, 0, 0)).rgb; }
float D(float2 uv) { return tex2Dlod(s2, float4(uv, 0, 0)).r; }
float P(float2 uv) { return tex2Dlod(s3, float4(uv, 0, 0)).r; }
float M0(float2 uv) { return tex2Dlod(s4, float4(uv, 0, 0)).r; }
float M1(float2 uv) { return tex2Dlod(s5, float4(uv, 0, 0)).r; }
float4 W(float2 uv) { return tex2Dlod(s6, float4(uv, 0, 0)); }
// This frame's pixel through SMAA's last pass (its neighbourhood blending); a.w of the result: 1 on an edge.
float4 Smaa(float2 uv) {
    float2 p = cPix.xy;
    float4 w0 = W(uv);
    float r = W(uv + float2(p.x, 0)).a, d = W(uv + float2(0, p.y)).g, l = w0.z, u = w0.x;
    float3 c = C(uv);
    float s = r + d + l + u;
    float3 o;
    if (max(r, l) > max(d, u)) o = (lerp(c, C(uv + float2(p.x, 0)), r) * r + lerp(c, C(uv - float2(p.x, 0)), l) * l) / max(r + l, 1e-5);
    else o = (lerp(c, C(uv + float2(0, p.y)), d) * d + lerp(c, C(uv - float2(0, p.y)), u) * u) / max(d + u, 1e-5);
    return float4(o, saturate(s * 8.0));
}
float L(float3 c) { return dot(c, float3(0.299, 0.587, 0.114)); }
float3 ToY(float3 c) { return float3(dot(c, float3(0.25, 0.5, 0.25)), dot(c, float3(0.5, 0, -0.5)), dot(c, float3(-0.25, 0.5, -0.25))); }
float3 FromY(float3 c) { return float3(c.x + c.y - c.z, c.x + c.z, c.x - c.y - c.z); }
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
    return saturate(r / ws);
}
struct Out { float4 c0 : COLOR0; float4 c1 : COLOR1; };
Out main(float2 uv : TEXCOORD0) {
    float2 p = cPix.xy;
    float3 sum = 0, m1 = 0, m2 = 0, mn = 1e5, mx = -1e5;
    float wsum = 0;
    [unroll] for (int y = -1; y <= 1; ++y)
        [unroll] for (int x = -1; x <= 1; ++x) {
            float3 c = C(uv + float2(x, y) * p);
            float2 d = float2(x, y) - cJ.xy;              // how far that pixel's sample was from this pixel's middle
            float w = exp(-3.2 * dot(d, d));
            sum += c * w; wsum += w;
            float3 yc = ToY(c);
            m1 += yc; m2 += yc * yc; mn = min(mn, yc); mx = max(mx, yc);
        }
    float3 cur = sum / wsum;
    Out o;
    float dc = D(uv);
    o.c1 = float4(dc, 0.0, 0.0, 1.0);
    float3 one = cur;                                      // what is shown without a history: SMAA 1x on edges
    if (cC.y > 0.5) { float4 sm = Smaa(uv); one = lerp(cur, sm.rgb, sm.a); }
    o.c0 = float4(one, 1.0 / 32.0);
    float dn = dc; float2 dOff = 0;
    float t;
    t = D(uv - float2(p.x, 0)); if (t < dn) { dn = t; dOff = float2(-p.x, 0); }
    t = D(uv + float2(p.x, 0)); if (t < dn) { dn = t; dOff = float2(p.x, 0); }
    t = D(uv - float2(0, p.y)); if (t < dn) { dn = t; dOff = float2(0, -p.y); }
    t = D(uv + float2(0, p.y)); if (t < dn) { dn = t; dOff = float2(0, p.y); }
    float2 duv = uv + dOff;
    float4 cl = float4(duv.x * 2.0 - 1.0, 1.0 - duv.y * 2.0, dn, 1.0);
    float4 q = float4(dot(cR0, cl), dot(cR1, cl), dot(cR2, cl), dot(cR3, cl));
    if (cT.x < 0.5 || q.w <= 1e-6) return o;
    float2 pn = q.xy / q.w;
    float2 pd = float2(pn.x * 0.5 + 0.5, 0.5 - pn.y * 0.5);
    float2 prev = pd - dOff;
    if (prev.x < 0.0 || prev.y < 0.0 || prev.x > 1.0 || prev.y > 1.0) return o;
    float vel = length((prev - uv) * cPix.zw);
    float moved = 0.0;
    if (cT.y > 0.5) {
        float dExp = q.z / q.w;
        float2 b0 = (floor(pd * cPix.zw - 0.5) + 0.5) * p;
        float d00 = P(b0), d10 = P(b0 + float2(p.x, 0)), d01 = P(b0 + float2(0, p.y)), d11 = P(b0 + p);
        float best = min(min(abs(d00 - dExp) / max(1.0 - d00, 1e-5), abs(d10 - dExp) / max(1.0 - d10, 1e-5)),
                         min(abs(d01 - dExp) / max(1.0 - d01, 1e-5), abs(d11 - dExp) / max(1.0 - d11, 1e-5)));
        moved = saturate((best - cK.w) / cK.w);
    }
    // a character here now or a frame ago
    float ch = 0.0;
    if (cT.z > 0.5) ch = max(max(M0(uv), max(M0(uv - float2(p.x, 0)), M0(uv + float2(p.x, 0)))), max(M0(uv - float2(0, p.y)), M0(uv + float2(0, p.y))));
    if (cT.z > 1.5) ch = max(ch, M1(prev));
    ch = saturate(ch);
    float3 mean = m1 / 9.0, sig = sqrt(abs(m2 / 9.0 - mean * mean));
    float g = lerp(lerp(cK.x, cK.y, saturate(vel / 2.0)), cK.z, ch);
    float3 bmn = max(mn, mean - g * sig), bmx = min(mx, mean + g * sig);
    float3 hy = ToY(History(prev));
    float3 cc = 0.5 * (bmx + bmn), ex = 0.5 * (bmx - bmn) + 0.0001, v = hy - cc, av = abs(v / ex);
    float m = max(av.x, max(av.y, av.z));
    if (m > 1.0) hy = cc + v / m;
    float3 h = FromY(hy);
    // how many frames the history holds here: one uncovered a moment ago takes 1/2, 1/3, 1/4 ... of each new frame
    float n = min(tex2Dlod(s1, float4(prev, 0, 0)).a * 32.0, 31.0) * (1.0 - moved);
    float a = max(lerp(cJ.z, cJ.w, saturate(vel / 12.0)), 1.0 / (n + 1.0));
    a = lerp(a, max(a, cC.x), ch);
    a = lerp(a, 1.0, moved);
    cur = lerp(cur, one, saturate((a - 0.1) / 0.4));       // the more this frame counts for, the more of SMAA
    float wc = a / (1.0 + L(cur)), wh = (1.0 - a) / (1.0 + L(h));
    float3 r = (cur * wc + h * wh) / (wc + wh);
    if (cT.w > 0.5) r = lerp(r, float3(moved, ch, 0.0), 0.6 * max(moved, ch));   // debug: red moved (depth), green characters
    // The card cuts a 16-bit float off instead of rounding it, and the history is written again every frame: that
    // made the picture 0.6 levels darker. Rounded here to what fits, up or down at random by how near each is.
    float2 px = floor(uv * cPix.zw) + cC.z;
    float noise = frac(52.9829189 * frac(dot(px, float2(0.06711056, 0.00583715))));
    float3 unit = exp2(floor(log2(max(r, 1e-5))) - 10.0);
    r = floor(r / unit + noise) * unit;
    o.c0 = float4(r, (n + 1.0) / 32.0);
    return o;
}
)";
// Characters' mask: what the second drawing of each character's draws writes.
static const char* kTaaMaskPs2 = R"(
float4 main() : COLOR { return float4(1.0, 1.0, 1.0, 1.0); }
)";
static IDirect3DPixelShader9 *s_smPsTaa = nullptr, *s_psTaaMask[2] = {};
static IDirect3DTexture9* s_taaHist[2] = {};            // the history, the one written this frame and the other
static IDirect3DTexture9* s_taaMask[2] = {};            // characters in this frame and the one before
static bool s_taaMaskOn[2] = {};                        // that mask was drawn in that frame
static UINT s_taaW = 0, s_taaH = 0; static D3DFORMAT s_taaFmt = D3DFMT_UNKNOWN;
static uint32_t s_taaSeq = 0;                           // frames since TAA started: which offset, which texture
static bool s_taaHistOk = false, s_taaUse = false, s_taaFailed = false, s_taaRun = false;
static double s_taaPrevM[16];
static float s_taaR[16];
static float s_taaJx = 0, s_taaJy = 0;                  // this frame's offset in pixels (x right, y down)
static double Halton(int i, int b) { double f = 1, r = 0; while (i > 0) { f /= b; r += f * (i % b); i /= b; } return r; }
int s_taaRefWant = 0;
void TaaRefSet(int on) { if (s_taaRef && !on) s_taaHistOk = false; s_taaRef = on; }
static void TaaOffset(uint32_t seq, float* x, float* y) {
    int k = (int)(seq % (s_taaRef ? 64 : 16)) + 1;
    *x = (float)Halton(k, 2) - 0.5f; *y = (float)Halton(k, 3) - 0.5f;
}
// For shaders.cpp: the mask to draw this frame's characters into (cleared on the frame's first use), and the
// pixel shader that marks them (ps_2_0 or ps_3_0, to go with the vertex shader's version). null: no mask.
bool g_taaMaskClear = false;
IDirect3DSurface9* AaTaaMask(IDirect3DDevice9* dev, bool ps3, IDirect3DPixelShader9** ps) {
    if (g_cfg.aaMode != 8 || s_taaFailed || g_bbW <= 0 || g_bbH <= 0) return nullptr;
    int i = s_taaSeq & 1;
    if (!s_taaMask[0] || s_taaW != (UINT)g_bbW || s_taaH != (UINT)g_bbH) return nullptr;   // made by TaaPrepare
    IDirect3DPixelShader9*& sh = s_psTaaMask[ps3 ? 1 : 0];
    if (!sh) {
        Blob* b = Compile(kTaaMaskPs2, ps3 ? "ps_3_0" : "ps_2_0");
        if (!b || FAILED(dev->CreatePixelShader((DWORD*)b->Ptr(), &sh))) { sh = nullptr; if (b) b->Release(); return nullptr; }
        b->Release();
    }
    *ps = sh;
    g_taaMaskClear = !s_taaMaskOn[i];
    s_taaMaskOn[i] = true;
    IDirect3DSurface9* sf = nullptr;
    s_taaMask[i]->GetSurfaceLevel(0, &sf);
    if (sf) sf->Release();          // the texture keeps it
    return sf;
}

// The scene depth: the game makes it as a readable INTZ texture; the largest one it makes is the scene's.
void AaCaptureDepth(IDirect3DTexture9* t, UINT w, UINT h) {
    if (w * h < s_tsDepthW * s_tsDepthH) return;
    t->AddRef();
    if (s_tsDepth) s_tsDepth->Release();
    s_tsDepth = t; s_tsDepthW = w; s_tsDepthH = h;
    Log("Anti-aliasing: scene depth %ux%u", w, h);
}
// The offset for the world's draws this frame, in clip space (x right, y up), when Temporal SMAA is on.
bool AaJitter(float* jx, float* jy) {
    if (g_cfg.aaMode == 8) {
        if (s_taaFailed || !s_smPsTaa || !s_tsDepth || g_bbW <= 0 || g_bbH <= 0 || g_tsDbg == 3) return false;
        float x, y; TaaOffset(s_taaSeq, &x, &y);
        *jx = 2.f * x / (float)g_bbW; *jy = -2.f * y / (float)g_bbH;
        return true;
    }
    if (g_cfg.aaMode != 7 || s_tsFailed || s_smFailed || !s_smPsTsResolve || !s_tsDepth || g_bbW <= 0 || g_bbH <= 0 || g_tsDbg == 3) return false;
    // SMAA T2x's offsets in pixels, y up: (0.25, -0.25) with subsample indices 1, (-0.25, 0.25) with 2
    float s = s_tsIdx ? -0.25f : 0.25f;
    *jx = 2.f * s / (float)g_bbW; *jy = -2.f * s / (float)g_bbH;
    return true;
}
static IDirect3DPixelShader9* s_smPsFxaa = nullptr;
static IDirect3DTexture9* s_smColor = nullptr;   // a copy of the picture, when the pass draws onto the picture itself
bool g_aaDone = false;                            // this frame's picture has been smoothed

static void SmaaDrop(bool all) {
    IDirect3DTexture9** t[] = {&s_smEdges, &s_smWeights, &s_smColor, &s_tsHist[0], &s_tsHist[1], &s_tsHist[2], &s_tsDepthCopy[0], &s_tsDepthCopy[1], &s_tsDepth,
                               &s_taaHist[0], &s_taaHist[1], &s_taaMask[0], &s_taaMask[1]};
    s_tsDepthW = s_tsDepthH = 0; s_tsW = s_tsH = 0; s_tsHistOk = s_tsHist2Ok = false;
    s_taaW = s_taaH = 0; s_taaHistOk = false; s_taaMaskOn[0] = s_taaMaskOn[1] = false;
    for (auto p : t) if (*p) { (*p)->Release(); *p = nullptr; }
    if (s_smState) { s_smState->Release(); s_smState = nullptr; }
    s_smW = s_smH = 0;
    if (!all) return;
    IDirect3DTexture9** m[] = {&s_areaTex, &s_searchTex};
    for (auto p : m) if (*p) { (*p)->Release(); *p = nullptr; }
    IDirect3DVertexShader9** v[] = {&s_smVsEdge, &s_smVsWeight, &s_smVsBlend, &s_smVsCopy};
    for (auto p : v) if (*p) { (*p)->Release(); *p = nullptr; }
    IDirect3DPixelShader9** q[] = {&s_smPsEdge, &s_smPsWeight[0], &s_smPsWeight[1], &s_smPsBlend, &s_smPsCopy, &s_smPsFxaa, &s_smPsFxaaUltra, &s_smPsCas, &s_smPsTsResolve, &s_smPsTaa, &s_psTaaMask[0], &s_psTaaMask[1]};
    for (auto p : q) if (*p) { (*p)->Release(); *p = nullptr; }
}
// Compiled shaders are kept in ASMReborn\cache (one file per shader, named by a hash of its source), so each is
// compiled once. Temporal SMAA's resolve and TAA's take d3dcompiler_47 about 20 seconds with full optimisation:
// they are compiled on a thread of their own (below normal priority) and, until they are ready, those modes show
// SMAA Ultra and FXAA Ultra, so the game never waits.
static uint64_t ShaderKey(const std::string& src, const char* profile) {
    uint64_t h = 1469598103934665603ull;
    auto add = [&](const char* p, size_t n) { for (size_t i = 0; i < n; ++i) { h ^= (uint8_t)p[i]; h *= 1099511628211ull; } };
    add(profile, strlen(profile)); add("|O3|", 4); add(src.data(), src.size());
    return h;
}
static std::wstring CachePath(uint64_t key) {
    wchar_t n[40]; swprintf(n, 40, L"%016llx.cso", (unsigned long long)key);
    return g_modDir + L"cache\\" + n;
}
static bool CacheRead(uint64_t key, std::vector<uint8_t>& out) {
    HANDLE f = CreateFileW(CachePath(key).c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING, 0, nullptr);
    if (f == INVALID_HANDLE_VALUE) return false;
    DWORD n = GetFileSize(f, nullptr), got = 0;
    bool ok = n >= 8 && n < (4u << 20);
    if (ok) { out.resize(n); ok = ReadFile(f, out.data(), n, &got, nullptr) && got == n; }
    CloseHandle(f);
    // a shader starts with its version token (vs_3_0 0xFFFE0300, ps_3_0 0xFFFF0300) and ends with 0x0000FFFF
    ok = ok && (n % 4) == 0 && (*(const uint32_t*)out.data() & 0xFFFE0000u) == 0xFFFE0000u && *(const uint32_t*)(out.data() + n - 4) == 0x0000FFFFu;
    if (!ok) out.clear();
    return ok;
}
static void CacheWrite(uint64_t key, const void* p, size_t n) {
    CreateDirectoryW((g_modDir + L"cache").c_str(), nullptr);
    std::wstring path = CachePath(key), tmp = path + L".tmp";
    HANDLE f = CreateFileW(tmp.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (f == INVALID_HANDLE_VALUE) return;
    DWORD put = 0;
    bool ok = WriteFile(f, p, (DWORD)n, &put, nullptr) && put == n;
    CloseHandle(f);
    if (!ok || !MoveFileExW(tmp.c_str(), path.c_str(), MOVEFILE_REPLACE_EXISTING)) DeleteFileW(tmp.c_str());
}
// the bytecode for a shader: from the cache, or compiled now (and kept)
static bool ShaderCode(const std::string& src, const char* profile, std::vector<uint8_t>& out) {
    uint64_t key = ShaderKey(src, profile);
    if (CacheRead(key, out)) return true;
    DWORD t0 = GetTickCount();
    Blob* b = Compile(src, profile);
    if (!b) return false;
    out.assign((const uint8_t*)b->Ptr(), (const uint8_t*)b->Ptr() + b->Size());
    b->Release();
    DWORD ms = GetTickCount() - t0;
    if (ms > 100) Log("Shader compiled in %lu ms (kept in ASMReborn\\cache)", ms);
    CacheWrite(key, out.data(), out.size());
    return true;
}
// compiling on a thread of its own: one job per shader
struct ShaderJob { std::string src; const char* profile; volatile LONG state = 0; std::vector<uint8_t> code; DWORD ms = 0; };   // state 1 running, 2 done, 3 failed
static DWORD WINAPI ShaderJobRun(void* p) {
    ShaderJob* j = (ShaderJob*)p;
    DWORD t0 = GetTickCount();
    bool ok = ShaderCode(j->src, j->profile, j->code);
    j->ms = GetTickCount() - t0;
    InterlockedExchange(&j->state, ok ? 2 : 3);
    return 0;
}
// the pixel shader when it is ready; starts its compile the first time it is asked for
static bool ShaderLater(IDirect3DDevice9* dev, ShaderJob& j, const std::string& src, const char* what, IDirect3DPixelShader9** out) {
    if (*out) return true;
    if (j.state == 0) {
        std::vector<uint8_t> code;
        if (CacheRead(ShaderKey(src, "ps_3_0"), code)) {
            if (FAILED(dev->CreatePixelShader((const DWORD*)code.data(), out))) *out = nullptr;
            return *out != nullptr;
        }
        Blob* warm = Compile(kSmaaPsCopy, "ps_3_0");          // the compiler is found and loaded here, not on the thread
        if (warm) warm->Release();
        j.src = src; j.profile = "ps_3_0"; j.state = 1;
        HANDLE t = CreateThread(nullptr, 0, ShaderJobRun, &j, 0, nullptr);
        if (!t) { j.state = 3; Log("%s: could not start its compile", what); return false; }
        SetThreadPriority(t, THREAD_PRIORITY_BELOW_NORMAL);
        CloseHandle(t);
        Log("%s: compiling its shader in the background (once; it is kept in ASMReborn\\cache)", what);
        return false;
    }
    if (j.state != 2) return false;
    if (FAILED(dev->CreatePixelShader((const DWORD*)j.code.data(), out))) { *out = nullptr; j.state = 3; return false; }
    Log("%s: shader ready (compiled in %lu ms)", what, j.ms);
    return true;
}
static ShaderJob s_jobTs, s_jobTaa;
static bool TsShaderReady(IDirect3DDevice9* dev) { return ShaderLater(dev, s_jobTs, kTsResolvePs, "Temporal SMAA", &s_smPsTsResolve); }
static bool TaaShaderReady(IDirect3DDevice9* dev) { return ShaderLater(dev, s_jobTaa, kTaaPs, "TAA", &s_smPsTaa); }

static bool SmaaVS(IDirect3DDevice9* dev, const std::string& src, IDirect3DVertexShader9** out) {
    if (*out) return true;
    std::vector<uint8_t> code;
    if (!ShaderCode(src, "vs_3_0", code)) return false;
    return SUCCEEDED(dev->CreateVertexShader((const DWORD*)code.data(), out));
}
static bool SmaaPS(IDirect3DDevice9* dev, const std::string& src, IDirect3DPixelShader9** out) {
    if (*out) return true;
    std::vector<uint8_t> code;
    if (!ShaderCode(src, "ps_3_0", code)) return false;
    return SUCCEEDED(dev->CreatePixelShader((const DWORD*)code.data(), out));
}
// SMAA's shaders for TAA's fallback: made on a thread of their own the first time (into the cache), TAA runs without
// them until then.
static volatile LONG s_smaaWarm = 0;                    // 1 running, 2 done, 3 failed
static DWORD WINAPI SmaaWarmRun(void*) {
    std::vector<uint8_t> c;
    bool ok = ShaderCode(SmaaPrefix(true, true) + kSmaaVsEdge, "vs_3_0", c) && ShaderCode(SmaaPrefix(true, true) + kSmaaVsWeight, "vs_3_0", c) &&
              ShaderCode(SmaaPrefix(true, true) + kSmaaVsBlend, "vs_3_0", c) && ShaderCode(SmaaPrefix(false, true) + kSmaaPsEdge, "ps_3_0", c) &&
              ShaderCode(SmaaPrefix(false, true) + kSmaaPsWeight, "ps_3_0", c) && ShaderCode(SmaaPrefix(false, true) + kSmaaPsBlend, "ps_3_0", c);
    InterlockedExchange(&s_smaaWarm, ok ? 2 : 3);
    return 0;
}
// The shaders a mode needs, compiled the first time it is used (the copy for off; SMAA's three passes, with the
// blending-weight pass in the version with or without diagonal and corner detection).
static bool SmaaShaders(IDirect3DDevice9* dev, int mode) {
    if (mode == 0) return SmaaVS(dev, kSmaaVsCopy, &s_smVsCopy) && SmaaPS(dev, kSmaaPsCopy, &s_smPsCopy);
    if (mode == 1) return SmaaVS(dev, kSmaaVsCopy, &s_smVsCopy) && SmaaPS(dev, kFxaaPs, &s_smPsFxaa);
    if (mode == 6) return SmaaVS(dev, kSmaaVsCopy, &s_smVsCopy) && SmaaPS(dev, kFxaaUltraPs, &s_smPsFxaaUltra) && SmaaPS(dev, kCasPs, &s_smPsCas);
    if (mode == 7 && !SmaaVS(dev, kSmaaVsCopy, &s_smVsCopy)) return false;     // the resolve: TsShaderReady
    if (mode == 8) return SmaaVS(dev, kSmaaVsCopy, &s_smVsCopy) && SmaaPS(dev, kSmaaPsCopy, &s_smPsCopy) && SmaaPS(dev, kCasPs, &s_smPsCas);   // and TaaShaderReady
    int full = kSmaa[mode == 7 ? 3 : mode - 2].full;
    if (s_smVsEdge && s_smPsWeight[full]) return true;
    DWORD t0 = GetTickCount();
    bool ok = SmaaVS(dev, SmaaPrefix(true, true) + kSmaaVsEdge, &s_smVsEdge) && SmaaVS(dev, SmaaPrefix(true, true) + kSmaaVsWeight, &s_smVsWeight) &&
              SmaaVS(dev, SmaaPrefix(true, true) + kSmaaVsBlend, &s_smVsBlend) && SmaaPS(dev, SmaaPrefix(false, true) + kSmaaPsEdge, &s_smPsEdge) &&
              SmaaPS(dev, SmaaPrefix(false, full != 0) + kSmaaPsWeight, &s_smPsWeight[full]) && SmaaPS(dev, SmaaPrefix(false, true) + kSmaaPsBlend, &s_smPsBlend);
    if (ok) Log("SMAA shaders ready (%s detection, %lu ms)", full ? "with diagonal and corner" : "basic", GetTickCount() - t0);
    return ok;
}
// SMAA's two look-up textures, made from its own data (managed: they survive a device reset).
static bool SmaaLookups(IDirect3DDevice9* dev) {
    if (s_areaTex && s_searchTex) return true;
    D3DLOCKED_RECT r;
    if (!s_areaTex) {
        if (FAILED(dev->CreateTexture(AREATEX_WIDTH, AREATEX_HEIGHT, 1, 0, D3DFMT_A8L8, D3DPOOL_MANAGED, &s_areaTex, nullptr))) { s_areaTex = nullptr; return false; }
        if (FAILED(s_areaTex->LockRect(0, &r, nullptr, 0))) return false;
        for (int y = 0; y < AREATEX_HEIGHT; ++y) memcpy((uint8_t*)r.pBits + y * r.Pitch, areaTexBytes + y * AREATEX_PITCH, AREATEX_PITCH);
        s_areaTex->UnlockRect(0);
    }
    if (!s_searchTex) {
        if (FAILED(dev->CreateTexture(SEARCHTEX_WIDTH, SEARCHTEX_HEIGHT, 1, 0, D3DFMT_L8, D3DPOOL_MANAGED, &s_searchTex, nullptr))) { s_searchTex = nullptr; return false; }
        if (FAILED(s_searchTex->LockRect(0, &r, nullptr, 0))) return false;
        for (int y = 0; y < SEARCHTEX_HEIGHT; ++y) memcpy((uint8_t*)r.pBits + y * r.Pitch, searchTexBytes + y * SEARCHTEX_PITCH, SEARCHTEX_PITCH);
        s_searchTex->UnlockRect(0);
    }
    return true;
}
static bool SmaaTargets(IDirect3DDevice9* dev, UINT w, UINT h) {
    if (s_smEdges && s_smW == w && s_smH == h) return true;
    if (s_smEdges) { s_smEdges->Release(); s_smEdges = nullptr; }
    if (s_smWeights) { s_smWeights->Release(); s_smWeights = nullptr; }
    HRESULT hr = dev->CreateTexture(w, h, 1, D3DUSAGE_RENDERTARGET, D3DFMT_A8R8G8B8, D3DPOOL_DEFAULT, &s_smEdges, nullptr);
    hr |= dev->CreateTexture(w, h, 1, D3DUSAGE_RENDERTARGET, D3DFMT_A8R8G8B8, D3DPOOL_DEFAULT, &s_smWeights, nullptr);
    if (FAILED(hr) || !s_smEdges || !s_smWeights) {
        if (s_smEdges) { s_smEdges->Release(); s_smEdges = nullptr; }
        if (s_smWeights) { s_smWeights->Release(); s_smWeights = nullptr; }
        return false;
    }
    s_smW = w; s_smH = h;
    Log("SMAA targets %ux%u", w, h);
    return true;
}
static void SmaaSampler(IDirect3DDevice9* dev, DWORD s, bool linear, DWORD srgb) {
    D3DTEXTUREFILTERTYPE f = linear ? D3DTEXF_LINEAR : D3DTEXF_POINT;
    dev->SetSamplerState(s, D3DSAMP_MINFILTER, f);
    dev->SetSamplerState(s, D3DSAMP_MAGFILTER, f);
    dev->SetSamplerState(s, D3DSAMP_MIPFILTER, D3DTEXF_NONE);
    dev->SetSamplerState(s, D3DSAMP_ADDRESSU, D3DTADDRESS_CLAMP);
    dev->SetSamplerState(s, D3DSAMP_ADDRESSV, D3DTADDRESS_CLAMP);
    dev->SetSamplerState(s, D3DSAMP_SRGBTEXTURE, srgb);
    dev->SetSamplerState(s, D3DSAMP_MAXANISOTROPY, 1);
    dev->SetSamplerState(s, D3DSAMP_MIPMAPLODBIAS, 0);
}
static void SmaaQuad(IDirect3DDevice9* dev) {
    static const QuadV q[4] = {{-1, 1, 0, 0, 0}, {1, 1, 0, 1, 0}, {-1, -1, 0, 0, 1}, {1, -1, 0, 1, 1}};
    dev->DrawPrimitiveUP(D3DPT_TRIANGLESTRIP, 2, q, sizeof(QuadV));
}
static const GUID kIID_Texture9 = {0x85c31227, 0x3de5, 0x4f00, {0x9b, 0x3a, 0xf1, 0x1a, 0xc3, 0x8c, 0x18, 0xb5}};

// Draws the chosen anti-aliasing from src into rt (both the same size; src is not rt). srgbRead / srgbWrite: how the
// picture is read and written at the end (the game's own way in its FXAA pass, plain on the back buffer).
// SMAA's first two passes: the picture's edges, and how much each pixel takes from its neighbours.
static void SmaaWeights(IDirect3DDevice9* dev, IDirect3DTexture9* src, const SmaaPreset& p, float sub, const float* half, const float* rtm) {
    float pre[4] = {p.threshold, p.steps, p.diag, p.corner}, su[4] = {sub, sub, sub, 0};
    float vc[12] = {half[0], half[1], 0, 0, rtm[0], rtm[1], rtm[2], rtm[3], pre[0], pre[1], pre[2], pre[3]};
    dev->SetVertexShaderConstantF(0, vc, 3);
    dev->SetPixelShaderConstantF(0, rtm, 1);
    dev->SetPixelShaderConstantF(1, pre, 1);
    dev->SetPixelShaderConstantF(2, su, 1);
    IDirect3DSurface9 *se = nullptr, *sw = nullptr;
    s_smEdges->GetSurfaceLevel(0, &se); s_smWeights->GetSurfaceLevel(0, &sw);
    dev->SetRenderState(D3DRS_SRGBWRITEENABLE, FALSE);
    // 1: edges, from the picture's brightness as stored (SMAA finds edges in gamma space)
    dev->SetRenderTarget(0, se);
    dev->Clear(0, nullptr, D3DCLEAR_TARGET, 0, 1.f, 0);
    dev->SetVertexShader(s_smVsEdge); dev->SetPixelShader(s_smPsEdge);
    dev->SetTexture(0, src); SmaaSampler(dev, 0, true, FALSE);
    SmaaQuad(dev);
    // 2: how much each pixel takes from its neighbours, from the shape of the edges
    dev->SetRenderTarget(0, sw);
    dev->Clear(0, nullptr, D3DCLEAR_TARGET, 0, 1.f, 0);
    dev->SetVertexShader(s_smVsWeight); dev->SetPixelShader(s_smPsWeight[p.full]);
    dev->SetTexture(0, s_smEdges); SmaaSampler(dev, 0, true, FALSE);
    dev->SetTexture(1, s_areaTex); SmaaSampler(dev, 1, true, FALSE);
    dev->SetTexture(2, s_searchTex); SmaaSampler(dev, 2, false, FALSE);
    SmaaQuad(dev);
    dev->SetTexture(1, nullptr); dev->SetTexture(2, nullptr);
    se->Release(); sw->Release();
}
// TAA's fallback for pixels without a history: ready to run?
static bool TaaSmaaReady(IDirect3DDevice9* dev, UINT w, UINT h) {
    if (!g_cfg.taaFallback || s_smaaWarm == 3) return false;
    if (s_smaaWarm == 0) {
        s_smaaWarm = 1;
        HANDLE t = CreateThread(nullptr, 0, SmaaWarmRun, nullptr, 0, nullptr);
        if (!t) { s_smaaWarm = 3; return false; }
        SetThreadPriority(t, THREAD_PRIORITY_BELOW_NORMAL); CloseHandle(t);
    }
    if (s_smaaWarm != 2) return false;
    if (SmaaShaders(dev, 4) && SmaaLookups(dev) && SmaaTargets(dev, w, h)) return true;
    s_smaaWarm = 3; Log("TAA: SMAA is not available for its fallback");
    return false;
}
// The last pass of a temporal anti-aliasing: sharpening (cs) and the game's film grain, to the target set.
static void OutPass(IDirect3DDevice9* dev, IDirect3DTexture9* from, DWORD srgbRead, const float* cs, const float* half, const float* rtm) {
    bool grain = s_grain.on && !s_taaRef && SmaaPS(dev, std::string("#define GRAIN\n") + kCasPs, &s_smPsCasGrain);
    dev->SetVertexShader(s_smVsCopy); dev->SetPixelShader(grain ? s_smPsCasGrain : s_smPsCas);
    dev->SetVertexShaderConstantF(0, half, 1);
    dev->SetPixelShaderConstantF(0, rtm, 1);
    dev->SetPixelShaderConstantF(1, cs, 1);
    dev->SetTexture(0, from); SmaaSampler(dev, 0, false, srgbRead);
    if (grain) {
        float c[12]; memcpy(c, s_grain.p, 16); memcpy(c + 4, s_grain.m, 16); c[8] = s_grain.f; c[9] = s_grain.linear ? 1.f : 0.f; c[10] = c[11] = 0.f;
        dev->SetPixelShaderConstantF(2, c, 3);
        dev->SetTexture(1, s_grain.tex); SmaaSampler(dev, 1, false, FALSE);
        for (int i = 0; i < 5; ++i) dev->SetSamplerState(1, kGrainSS[i], s_grain.ss[i]);
    }
    SmaaQuad(dev);
    dev->SetTexture(0, nullptr); dev->SetTexture(1, nullptr);
    GrainDrop();
}
static bool AaRun(IDirect3DDevice9* dev, IDirect3DTexture9* src, IDirect3DSurface9* rt, int mode, DWORD srgbRead, DWORD srgbWrite) {
    D3DSURFACE_DESC rd;
    if (FAILED(rt->GetDesc(&rd)) || rd.MultiSampleType != D3DMULTISAMPLE_NONE) return false;
    UINT w = rd.Width, h = rd.Height;
    if (!SmaaShaders(dev, mode)) { s_smFailed = true; Log("Anti-aliasing: shaders failed (%s)", g_pfxError.c_str()); return false; }
    if (mode >= 2 && mode != 8 && ((mode != 6 && !SmaaLookups(dev)) || !SmaaTargets(dev, w, h))) {
        static int n = 0; if (n < 5) { ++n; Log("Anti-aliasing: no room for SMAA's textures at %ux%u", w, h); }
        return false;
    }
    bool taaSmaa = mode == 8 && s_taaRun && TaaSmaaReady(dev, w, h);
    if (!s_smState && FAILED(dev->CreateStateBlock(D3DSBT_ALL, &s_smState))) { s_smState = nullptr; return false; }
    g_modDraw = true;
    s_smState->Capture();
    IDirect3DSurface9* ds = nullptr;
    dev->GetDepthStencilSurface(&ds);
    dev->SetDepthStencilSurface(nullptr);
    static const D3DRENDERSTATETYPE kOff[] = {D3DRS_ZENABLE, D3DRS_ZWRITEENABLE, D3DRS_ALPHABLENDENABLE, D3DRS_ALPHATESTENABLE, D3DRS_STENCILENABLE,
                                              D3DRS_SCISSORTESTENABLE, D3DRS_FOGENABLE, D3DRS_CLIPPLANEENABLE, D3DRS_SEPARATEALPHABLENDENABLE};
    for (auto r : kOff) dev->SetRenderState(r, FALSE);
    dev->SetRenderState(D3DRS_CULLMODE, D3DCULL_NONE);
    dev->SetRenderState(D3DRS_FILLMODE, D3DFILL_SOLID);
    dev->SetRenderState(D3DRS_COLORWRITEENABLE, 0xF);
    dev->SetFVF(D3DFVF_XYZ | D3DFVF_TEX1);
    for (DWORD st = 0; st < 4; ++st) dev->SetTexture(st, nullptr);
    float half[4] = {-1.f / w, 1.f / h, 0, 0}, rtm[4] = {1.f / w, 1.f / h, (float)w, (float)h};
    if (mode == 6) {                                     // FXAA Ultra: FXAA into the spare target, then sharpening
        float q[4] = {1.f / 16.f, 1.f / 48.f, 0.75f, 0.f}, cs[4] = {0.f, 0.8f, 0.f, 0.f};   // (cs.z 0: FXAA's edges in alpha)
        IDirect3DSurface9* se = nullptr;
        s_smEdges->GetSurfaceLevel(0, &se);
        dev->SetVertexShader(s_smVsCopy);
        dev->SetVertexShaderConstantF(0, half, 1);
        dev->SetPixelShaderConstantF(0, rtm, 1);
        dev->SetRenderTarget(0, se);
        dev->SetRenderState(D3DRS_SRGBWRITEENABLE, srgbRead);   // the spare keeps the picture's own encoding
        dev->SetPixelShader(s_smPsFxaaUltra);
        dev->SetPixelShaderConstantF(1, q, 1);
        dev->SetTexture(0, src); SmaaSampler(dev, 0, true, srgbRead);
        SmaaQuad(dev);
        dev->SetRenderTarget(0, rt);
        dev->SetRenderState(D3DRS_SRGBWRITEENABLE, srgbWrite);
        dev->SetPixelShader(s_smPsCas);
        dev->SetPixelShaderConstantF(1, cs, 1);
        dev->SetTexture(0, s_smEdges); SmaaSampler(dev, 0, false, srgbRead);
        SmaaQuad(dev);
        se->Release();
    } else if (mode == 8) {                              // TAA: the resolve into the history, then sharpening to the target
        IDirect3DTexture9* show = src;
        if (s_taaRun && !s_taaRef) {
            if (taaSmaa) SmaaWeights(dev, src, kSmaa[2], 0.f, half, rtm);
            int i = s_taaSeq & 1;
            float maskFlag = s_taaMaskOn[i] ? (s_taaMaskOn[i ^ 1] ? 2.f : 1.f) : 0.f;
            float c[16] = {s_taaUse && g_tsDbg != 2 ? 1.f : 0.f, s_taaUse ? 1.f : 0.f, maskFlag, g_tsDbg == 1 ? 1.f : 0.f,
                           s_taaJx, s_taaJy, 0.05f, 0.2f,
                           2.25f, 1.0f, 0.75f, 0.03f,
                           0.5f, taaSmaa ? 1.f : 0.f, 5.588238f * (float)(s_taaSeq & 63), 0.f};
            IDirect3DSurface9 *sh = nullptr, *sd = nullptr, *rt1 = nullptr;
            s_taaHist[i]->GetSurfaceLevel(0, &sh);
            s_tsDepthCopy[i]->GetSurfaceLevel(0, &sd);
            dev->GetRenderTarget(1, &rt1);
            dev->SetRenderTarget(0, sh);
            dev->SetRenderTarget(1, sd);
            dev->SetRenderState(D3DRS_SRGBWRITEENABLE, FALSE);
            dev->SetRenderState(D3DRS_COLORWRITEENABLE1, 0xF);
            dev->SetVertexShader(s_smVsCopy); dev->SetPixelShader(s_smPsTaa);
            dev->SetVertexShaderConstantF(0, half, 1);
            dev->SetPixelShaderConstantF(0, rtm, 1);
            dev->SetPixelShaderConstantF(1, s_taaR, 4);
            dev->SetPixelShaderConstantF(5, c, 4);
            dev->SetTexture(0, src); SmaaSampler(dev, 0, false, FALSE);
            dev->SetTexture(1, s_taaHist[i ^ 1]); SmaaSampler(dev, 1, true, FALSE);
            dev->SetTexture(2, s_tsDepth); SmaaSampler(dev, 2, false, FALSE);
            dev->SetTexture(3, s_tsDepthCopy[i ^ 1]); SmaaSampler(dev, 3, false, FALSE);
            dev->SetTexture(4, s_taaMask[i]); SmaaSampler(dev, 4, false, FALSE);
            dev->SetTexture(5, s_taaMask[i ^ 1]); SmaaSampler(dev, 5, false, FALSE);
            dev->SetTexture(6, taaSmaa ? s_smWeights : nullptr); SmaaSampler(dev, 6, false, FALSE);
            SmaaQuad(dev);
            for (DWORD st = 0; st < 7; ++st) dev->SetTexture(st, nullptr);
            dev->SetRenderTarget(1, rt1);
            if (rt1) rt1->Release();
            sh->Release(); sd->Release();
            show = s_taaHist[i];
        }
        // TAA SHARPNESS, from the history to the target
        float cs[4] = {0.f, g_tsDbg == 4 || s_taaRef ? 0.f : std::min(1.f, std::max(0.f, g_cfg.taaSharp)), 1.f, 0.f};
        dev->SetRenderTarget(0, rt);
        dev->SetRenderState(D3DRS_SRGBWRITEENABLE, srgbWrite);
        OutPass(dev, show, show == src ? srgbRead : FALSE, cs, half, rtm);
    } else if (mode <= 1) {                              // a copy, or FXAA: one pass
        dev->SetRenderTarget(0, rt);
        dev->SetRenderState(D3DRS_SRGBWRITEENABLE, srgbWrite);
        dev->SetVertexShader(s_smVsCopy); dev->SetPixelShader(mode ? s_smPsFxaa : s_smPsCopy);
        dev->SetVertexShaderConstantF(0, half, 1);
        dev->SetPixelShaderConstantF(0, rtm, 1);
        dev->SetTexture(0, src); SmaaSampler(dev, 0, mode != 0, srgbRead);
        SmaaQuad(dev);
    } else {
        bool ts = mode == 7 && s_tsRun;
        SmaaWeights(dev, src, kSmaa[mode == 7 ? 3 : mode - 2], ts ? (s_tsIdx ? 2.f : 1.f) : 0.f, half, rtm);
        IDirect3DSurface9* se = nullptr;
        s_smEdges->GetSurfaceLevel(0, &se);
        // 3: the blend, into the target (Temporal SMAA: into the spare target, which the edges are done with)
        dev->SetRenderTarget(0, ts ? se : rt);
        dev->SetRenderState(D3DRS_SRGBWRITEENABLE, ts ? FALSE : srgbWrite);
        dev->SetVertexShader(s_smVsBlend); dev->SetPixelShader(s_smPsBlend);
        dev->SetTexture(0, src); SmaaSampler(dev, 0, true, ts ? FALSE : srgbRead);
        dev->SetTexture(1, s_smWeights); SmaaSampler(dev, 1, true, FALSE);
        dev->SetTexture(2, nullptr);
        SmaaQuad(dev);
        if (ts) {
            // 4: the resolve: this frame's SMAA picture, sharpened, with the previous one's, into the target; the
            // sharpened picture and the depth are kept for the frames to come (three targets at once)
            float sj = s_tsIdx ? -1.f : 1.f;
            float t[12] = {s_tsUse && g_tsDbg != 2 ? 1.f : 0.f, s_tsUse ? 1.f : 0.f, 0.5f, g_tsDbg == 1 ? 1.f : 0.f,
                           1e4f, 1.25f, 0.03f, 64.f, sj, sj, g_tsDbg == 5 ? 10.f : 0.01f, g_tsDbg == 4 ? 0.f : 0.4f};
            float t2[4] = {s_tsUse2 && g_tsDbg != 2 ? 1.f : 0.f, 0.01f, 0.5f, g_tsDbg == 6 ? 1.f : 0.f};
            IDirect3DSurface9 *sh = nullptr, *sd = nullptr, *rt1 = nullptr, *rt2 = nullptr;
            s_tsHist[s_tsSlot]->GetSurfaceLevel(0, &sh);
            s_tsDepthCopy[s_tsIdx]->GetSurfaceLevel(0, &sd);
            dev->GetRenderTarget(1, &rt1); dev->GetRenderTarget(2, &rt2);
            // with grain to add, the resolve goes to the picture's copy (done with by now) and OutPass to the target
            IDirect3DSurface9* sc = nullptr;
            bool out = s_grain.on && src == s_smColor && SmaaPS(dev, kCasPs, &s_smPsCas) && SUCCEEDED(src->GetSurfaceLevel(0, &sc));
            dev->SetRenderTarget(0, out ? sc : rt);
            dev->SetRenderTarget(1, sh);
            dev->SetRenderTarget(2, sd);
            dev->SetRenderState(D3DRS_SRGBWRITEENABLE, FALSE);
            dev->SetRenderState(D3DRS_COLORWRITEENABLE1, 0xF);
            dev->SetRenderState(D3DRS_COLORWRITEENABLE2, 0xF);
            dev->SetVertexShader(s_smVsCopy); dev->SetPixelShader(s_smPsTsResolve);
            dev->SetVertexShaderConstantF(0, half, 1);
            dev->SetPixelShaderConstantF(0, rtm, 1);
            dev->SetPixelShaderConstantF(1, s_tsR, 4);
            dev->SetPixelShaderConstantF(5, t, 3);
            dev->SetPixelShaderConstantF(8, s_tsR2, 4);
            dev->SetPixelShaderConstantF(12, t2, 1);
            dev->SetTexture(0, s_smEdges); SmaaSampler(dev, 0, false, FALSE);
            dev->SetTexture(1, s_tsHist[(s_tsSlot + 2) % 3]); SmaaSampler(dev, 1, true, FALSE);
            dev->SetTexture(2, s_tsDepth); SmaaSampler(dev, 2, false, FALSE);
            dev->SetTexture(3, s_tsDepthCopy[s_tsIdx ^ 1]); SmaaSampler(dev, 3, false, FALSE);
            dev->SetTexture(4, s_tsHist[(s_tsSlot + 1) % 3]); SmaaSampler(dev, 4, true, FALSE);
            dev->SetTexture(5, s_smWeights); SmaaSampler(dev, 5, false, FALSE);
            SmaaQuad(dev);
            for (DWORD st = 0; st < 6; ++st) dev->SetTexture(st, nullptr);
            dev->SetRenderTarget(1, rt1); dev->SetRenderTarget(2, rt2);
            if (rt1) rt1->Release();
            if (rt2) rt2->Release();
            sh->Release(); sd->Release();
            if (out) {
                const float none[4] = {0.f, 0.f, 1.f, 0.f};
                dev->SetRenderTarget(0, rt);
                OutPass(dev, src, FALSE, none, half, rtm);
                sc->Release();
            }
        }
        se->Release();
    }
    // the game's state as it was
    dev->SetRenderTarget(0, rt);
    dev->SetDepthStencilSurface(ds);
    if (ds) ds->Release();
    s_smState->Apply();
    g_modDraw = false;
    return true;
}
static const char* AaName(int mode) { return mode == 0 ? "off" : mode == 1 ? "FXAA" : mode == 6 ? "FXAA Ultra" : mode == 7 ? "Temporal SMAA" : mode == 8 ? "TAA" : kSmaa[mode - 2].name; }
static void AaDevice(IDirect3DDevice9* dev) {
    if (s_smDev == dev) return;
    if (s_smDev) {           // a new device: what belonged to the old one is gone with it
        s_smEdges = s_smWeights = s_smColor = s_areaTex = s_searchTex = nullptr; s_smState = nullptr; s_smW = s_smH = 0;
        s_smVsEdge = s_smVsWeight = s_smVsBlend = s_smVsCopy = nullptr;
        s_smPsEdge = s_smPsWeight[0] = s_smPsWeight[1] = s_smPsBlend = s_smPsCopy = s_smPsFxaa = s_smPsFxaaUltra = s_smPsCas = s_smPsCasGrain = nullptr; GrainDrop();
        s_smPsTsResolve = s_smPsTaa = s_psTaaMask[0] = s_psTaaMask[1] = nullptr;
        s_tsHist[0] = s_tsHist[1] = s_tsHist[2] = s_tsDepthCopy[0] = s_tsDepthCopy[1] = s_tsDepth = nullptr;
        s_taaHist[0] = s_taaHist[1] = s_taaMask[0] = s_taaMask[1] = nullptr; s_taaW = s_taaH = 0; s_taaHistOk = false;
        s_tsDepthW = s_tsDepthH = s_tsW = s_tsH = 0; s_tsHistOk = s_tsHist2Ok = false;
    }
    s_smDev = dev;
}

// At the game's own FXAA draw: the chosen anti-aliasing instead, from the pass's texture into its target, read and
// written the way the game's pass would. The game draws its FXAA pass in the city. Every choice but the temporal ones is drawn there instead (FXAA too: it
// used to leave the game's FXAA in and smooth again before the HUD). Temporal SMAA and TAA run before the HUD (on
// the back buffer), so here the picture is only copied: the game's FXAA under them blurred the picture they work
// on, and cost about 0.4 ms of a 4K frame.
void GpuProfLabel(IDirect3DDevice9* d, const char* label);
bool PostFxGameAa(IDirect3DDevice9* dev) {
    int mode = g_cfg.aaMode;
    if (mode < 0 || mode > 8 || s_smFailed) return false;
    extern bool g_keepUnused;
    bool temporal = mode == 7 || mode == 8;
    if (temporal && g_keepUnused) return false;
    GpuProfLabel(dev, temporal ? "mod: a copy in place of the game's FXAA (TAA is before the HUD)" : "mod: anti-aliasing in the game's FXAA pass");
    AaDevice(dev);
    IDirect3DBaseTexture9* bt = nullptr;
    IDirect3DTexture9* src = nullptr;
    IDirect3DSurface9 *rt = nullptr, *srcSurf = nullptr;
    if (SUCCEEDED(dev->GetTexture(0, &bt)) && bt) { bt->QueryInterface(kIID_Texture9, (void**)&src); bt->Release(); }
    dev->GetRenderTarget(0, &rt);
    bool ok = false;
    D3DSURFACE_DESC sd = {}, rd = {};
    if (src && rt && SUCCEEDED(src->GetLevelDesc(0, &sd)) && SUCCEEDED(rt->GetDesc(&rd)) && SUCCEEDED(src->GetSurfaceLevel(0, &srcSurf)))
        ok = srcSurf != rt && sd.Width == rd.Width && sd.Height == rd.Height;
    if (srcSurf) srcSurf->Release();
    DWORD srgbRead = FALSE, srgbWrite = FALSE;
    dev->GetSamplerState(0, D3DSAMP_SRGBTEXTURE, &srgbRead);
    dev->GetRenderState(D3DRS_SRGBWRITEENABLE, &srgbWrite);
    {
        static int n = 0;
        if (n < 2 && src && rt) { ++n; Log("Anti-aliasing: the game's FXAA pass reads %ux%u fmt %d (sRGB %lu), writes %ux%u fmt %d (sRGB %lu)", sd.Width, sd.Height, (int)sd.Format, srgbRead, rd.Width, rd.Height, (int)rd.Format, srgbWrite); }
    }
    if (ok && temporal) {
        ok = AaRun(dev, src, rt, 0, srgbRead, srgbWrite);
        static int logged = 0;
        if (ok && !logged) { logged = 1; Log("Anti-aliasing: %s runs before the HUD; the game's FXAA pass is a copy", AaName(mode)); }
        if (src) src->Release();
        if (rt) rt->Release();
        return ok;
    }
    if (ok) ok = AaRun(dev, src, rt, mode, srgbRead, srgbWrite);
    if (ok) {
        g_aaDone = true;
        static int logged = -1;
        if (logged != mode) { logged = mode; Log("Anti-aliasing: %s at %ux%u, in the game's FXAA pass", AaName(mode), rd.Width, rd.Height); }
    }
    if (src) src->Release();
    if (rt) rt->Release();
    return ok;
}

// Temporal SMAA's frame: its textures, and the motion from the previous frame's camera to this one's.
static bool TsInverse(const double* m, double* o) {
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
// Clip now -> clip in an earlier frame (m: this frame's view-projection, inv its inverse, pm the earlier one's);
// false for a cut (another camera, a teleport).
static bool TsMotion(const double* m, const double* inv, const double* pm, float* out) {
    double r[16];
    for (int a = 0; a < 4; ++a) for (int b = 0; b < 4; ++b) {
        double v = 0; for (int k = 0; k < 4; ++k) v += pm[a * 4 + k] * inv[k * 4 + b]; r[a * 4 + b] = v;
    }
    double fc = sqrt(m[12] * m[12] + m[13] * m[13] + m[14] * m[14]), fp = sqrt(pm[12] * pm[12] + pm[13] * pm[13] + pm[14] * pm[14]);
    double dot = fc > 0 && fp > 0 ? (m[12] * pm[12] + m[13] * pm[13] + m[14] * pm[14]) / (fc * fp) : 0;
    double pc[4], pp[4], ip[16];
    bool posOk = TsInverse(pm, ip);
    for (int a = 0; a < 4; ++a) { pc[a] = inv[a * 4 + 3]; pp[a] = posOk ? ip[a * 4 + 3] : 0; }
    double jump = 0;
    if (posOk && fabs(pc[3]) > 1e-9 && fabs(pp[3]) > 1e-9)
        for (int a = 0; a < 3; ++a) { double d = pc[a] / pc[3] - pp[a] / pp[3]; jump += d * d; }
    for (int i = 0; i < 16; ++i) out[i] = (float)r[i];
    return dot > 0.9 && posOk && jump < 9.0;
}
// TAA's frame: its textures (history, depth, character masks) and the camera's motion.
static bool TaaPrepare(IDirect3DDevice9* dev, const D3DSURFACE_DESC& rd) {
    if (s_taaFailed || !s_tsDepth) return false;
    if (s_tsDepthW != rd.Width || s_tsDepthH != rd.Height) {
        s_taaFailed = true;
        Log("TAA: the scene depth is %ux%u, the picture %ux%u: no TAA", s_tsDepthW, s_tsDepthH, rd.Width, rd.Height);
        return false;
    }
    if (!s_taaHist[0] || !s_tsDepthCopy[0] || s_taaW != rd.Width || s_taaH != rd.Height || s_taaFmt != rd.Format) {
        IDirect3DTexture9** t[] = {&s_taaHist[0], &s_taaHist[1], &s_taaMask[0], &s_taaMask[1]};
        for (auto p : t) if (*p) { (*p)->Release(); *p = nullptr; }
        D3DCAPS9 caps = {};
        dev->GetDeviceCaps(&caps);
        HRESULT hr = caps.NumSimultaneousRTs >= 2 ? S_OK : E_FAIL;
        for (int i = 0; i < 2 && SUCCEEDED(hr); ++i)
            if (FAILED(dev->CreateTexture(rd.Width, rd.Height, 1, D3DUSAGE_RENDERTARGET, D3DFMT_A16B16G16R16F, D3DPOOL_DEFAULT, &s_taaHist[i], nullptr)))
                hr |= dev->CreateTexture(rd.Width, rd.Height, 1, D3DUSAGE_RENDERTARGET, D3DFMT_A8R8G8B8, D3DPOOL_DEFAULT, &s_taaHist[i], nullptr);
        for (int i = 0; i < 2 && SUCCEEDED(hr); ++i)
            if (FAILED(dev->CreateTexture(rd.Width, rd.Height, 1, D3DUSAGE_RENDERTARGET, D3DFMT_R5G6B5, D3DPOOL_DEFAULT, &s_taaMask[i], nullptr)))
                hr |= dev->CreateTexture(rd.Width, rd.Height, 1, D3DUSAGE_RENDERTARGET, D3DFMT_A8R8G8B8, D3DPOOL_DEFAULT, &s_taaMask[i], nullptr);
        if (SUCCEEDED(hr) && (!s_tsDepthCopy[0] || s_tsW != rd.Width || s_tsH != rd.Height)) {
            for (int i = 0; i < 2; ++i) if (s_tsDepthCopy[i]) { s_tsDepthCopy[i]->Release(); s_tsDepthCopy[i] = nullptr; }
            for (int i = 0; i < 2 && SUCCEEDED(hr); ++i) hr |= dev->CreateTexture(rd.Width, rd.Height, 1, D3DUSAGE_RENDERTARGET, D3DFMT_R32F, D3DPOOL_DEFAULT, &s_tsDepthCopy[i], nullptr);
            s_tsHistOk = s_tsHist2Ok = false;
        }
        if (FAILED(hr) || !s_taaHist[0] || !s_taaHist[1] || !s_taaMask[0] || !s_taaMask[1] || !s_tsDepthCopy[0] || !s_tsDepthCopy[1]) {
            for (auto p : t) if (*p) { (*p)->Release(); *p = nullptr; }
            s_taaFailed = true; Log("TAA: no room for its pictures at %ux%u: no TAA", rd.Width, rd.Height);
            return false;
        }
        s_taaW = rd.Width; s_taaH = rd.Height; s_taaFmt = rd.Format; s_taaHistOk = false; s_taaMaskOn[0] = s_taaMaskOn[1] = false;
        Log("TAA: pictures %ux%u", rd.Width, rd.Height);
    }
    TaaOffset(s_taaSeq, &s_taaJx, &s_taaJy);
    float vp[16];
    s_taaUse = false;
    if (!ShadersWorldCamera(vp)) { s_taaHistOk = false; return true; }
    double m[16], inv[16];
    for (int i = 0; i < 16; ++i) m[i] = vp[i];
    if (!TsInverse(m, inv)) { s_taaHistOk = false; return true; }
    if (s_taaHistOk) s_taaUse = TsMotion(m, inv, s_taaPrevM, s_taaR);
    for (int i = 0; i < 16; ++i) s_taaPrevM[i] = m[i];
    s_taaHistOk = true;
    return true;
}
static bool TsPrepare(IDirect3DDevice9* dev, const D3DSURFACE_DESC& rd) {
    if (s_tsFailed || !s_tsDepth) return false;
    if (s_tsDepthW != rd.Width || s_tsDepthH != rd.Height) {
        s_tsFailed = true;
        Log("Temporal SMAA: the scene depth is %ux%u, the picture %ux%u: SMAA Ultra instead", s_tsDepthW, s_tsDepthH, rd.Width, rd.Height);
        return false;
    }
    if (!s_tsHist[0] || s_tsW != rd.Width || s_tsH != rd.Height || s_tsFmt != rd.Format) {
        IDirect3DTexture9** t[] = {&s_tsHist[0], &s_tsHist[1], &s_tsHist[2], &s_tsDepthCopy[0], &s_tsDepthCopy[1]};
        for (auto p : t) if (*p) { (*p)->Release(); *p = nullptr; }
        D3DCAPS9 caps = {};
        dev->GetDeviceCaps(&caps);
        HRESULT hr = caps.NumSimultaneousRTs >= 3 ? S_OK : E_FAIL;
        for (int i = 0; i < 3 && SUCCEEDED(hr); ++i) hr |= dev->CreateTexture(rd.Width, rd.Height, 1, D3DUSAGE_RENDERTARGET, rd.Format, D3DPOOL_DEFAULT, &s_tsHist[i], nullptr);
        for (int i = 0; i < 2 && SUCCEEDED(hr); ++i) hr |= dev->CreateTexture(rd.Width, rd.Height, 1, D3DUSAGE_RENDERTARGET, D3DFMT_R32F, D3DPOOL_DEFAULT, &s_tsDepthCopy[i], nullptr);
        if (FAILED(hr) || !s_tsHist[0] || !s_tsHist[1] || !s_tsHist[2] || !s_tsDepthCopy[0] || !s_tsDepthCopy[1]) {
            for (auto p : t) if (*p) { (*p)->Release(); *p = nullptr; }
            s_tsFailed = true; Log("Temporal SMAA: no room for its pictures at %ux%u (or fewer than 3 render targets at once): SMAA Ultra instead", rd.Width, rd.Height);
            return false;
        }
        s_tsW = rd.Width; s_tsH = rd.Height; s_tsFmt = rd.Format; s_tsHistOk = s_tsHist2Ok = false;
        Log("Temporal SMAA: pictures %ux%u", rd.Width, rd.Height);
    }
    float vp[16];
    s_tsUse = s_tsUse2 = false;
    if (!ShadersWorldCamera(vp)) { s_tsHistOk = s_tsHist2Ok = false; return true; }   // no world drawn this frame
    double m[16], inv[16];
    for (int i = 0; i < 16; ++i) m[i] = vp[i];
    if (!TsInverse(m, inv)) { s_tsHistOk = s_tsHist2Ok = false; return true; }
    if (s_tsHistOk) s_tsUse = TsMotion(m, inv, s_tsPrevM, s_tsR);
    if (s_tsHist2Ok && s_tsUse) s_tsUse2 = TsMotion(m, inv, s_tsPrev2M, s_tsR2);
    for (int i = 0; i < 16; ++i) { s_tsPrev2M[i] = s_tsPrevM[i]; s_tsPrevM[i] = m[i]; }
    s_tsHist2Ok = s_tsHistOk;
    s_tsHistOk = true;
    return true;
}

// The picture on the back buffer, smoothed in place (through a copy of it). where: for the log.
static void AaOnBackBuffer(IDirect3DDevice9* dev, IDirect3DSurface9* rt, const char* where) {
    int mode = g_cfg.aaMode;
    g_aaDone = true;
    if (mode <= 0 || mode > 8 || s_smFailed) return;
    GpuProfLabel(dev, "mod: anti-aliasing on the back buffer (copy, then the chosen anti-aliasing)");
    static int lastMode = -1;
    if (mode != lastMode) { lastMode = mode; s_tsHistOk = s_tsHist2Ok = s_taaHistOk = false; s_taaMaskOn[0] = s_taaMaskOn[1] = false; }
    AaDevice(dev);
    D3DSURFACE_DESC rd;
    if (FAILED(rt->GetDesc(&rd)) || rd.MultiSampleType != D3DMULTISAMPLE_NONE) return;
    if (s_smColor) { D3DSURFACE_DESC cd; s_smColor->GetLevelDesc(0, &cd); if (cd.Width != rd.Width || cd.Height != rd.Height || cd.Format != rd.Format) { s_smColor->Release(); s_smColor = nullptr; } }
    if (!s_smColor && FAILED(dev->CreateTexture(rd.Width, rd.Height, 1, D3DUSAGE_RENDERTARGET, rd.Format, D3DPOOL_DEFAULT, &s_smColor, nullptr))) { s_smColor = nullptr; return; }
    IDirect3DSurface9* cs = nullptr;
    s_smColor->GetSurfaceLevel(0, &cs);
    g_modDraw = true;
    HRESULT hr = dev->StretchRect(rt, nullptr, cs, nullptr, D3DTEXF_NONE);
    g_modDraw = false;
    cs->Release();
    // Temporal SMAA's and TAA's shaders are made in the background the first time (see ShaderLater): until then
    // Temporal SMAA shows SMAA Ultra and TAA FXAA Ultra. Both are started once any anti-aliasing runs, one after
    // the other, so switching to them later is quick.
    bool tsDone = s_smPsTsResolve || s_jobTs.state >= 2, taaDone = s_smPsTaa || s_jobTaa.state >= 2;
    if ((mode == 8 || tsDone) && !taaDone && s_jobTaa.state == 0) TaaShaderReady(dev);     // the chosen mode's first
    if ((mode != 8 || taaDone) && !tsDone && s_jobTs.state == 0) TsShaderReady(dev);
    int run = mode == 8 && !TaaShaderReady(dev) ? 6 : mode;
    s_tsRun = run == 7 && TsShaderReady(dev) && TsPrepare(dev, rd);
    s_taaRun = run == 8 && TaaPrepare(dev, rd);
    bool ran = SUCCEEDED(hr) && AaRun(dev, s_smColor, rt, run, FALSE, FALSE);
    if (s_tsRun) { if (!ran) s_tsHistOk = s_tsHist2Ok = false; s_tsIdx ^= 1; s_tsSlot = (s_tsSlot + 1) % 3; }
    if (s_taaRun) { if (!ran) s_taaHistOk = false; ++s_taaSeq; s_taaMaskOn[s_taaSeq & 1] = false; }
    s_temporalRan = ran && (s_tsRun || s_taaRun) ? s_temporalRan + 1 : 0;
    s_tsRun = s_taaRun = false;
    if (!ran) return;
    static int logged = -1;
    static const char* lastWhere = nullptr;
    if (logged != mode || lastWhere != where) { logged = mode; lastWhere = where; Log("Anti-aliasing: %s at %ux%u, %s", AaName(mode), rd.Width, rd.Height, where); }
}
// The first draw of a frame with a HUD or menu camera: if it draws on the back buffer, the picture so far (the
// world, with the game's effects) is smoothed first.
void PostFxAaBeforeUi(IDirect3DDevice9* dev) {
    IDirect3DSurface9 *rt = nullptr, *bb = nullptr;
    dev->GetRenderTarget(0, &rt);
    dev->GetBackBuffer(0, 0, D3DBACKBUFFER_TYPE_MONO, &bb);
    if (rt && rt == bb) AaOnBackBuffer(dev, rt, "before the HUD");
    if (rt) rt->Release();
    if (bb) bb->Release();
}
// At Present, for a frame that had no HUD or menu draw on the back buffer: the whole picture.
void PostFxAaPresent(IDirect3DDevice9* dev) {
    if (!g_aaDone) {
        IDirect3DSurface9* bb = nullptr;
        if (SUCCEEDED(dev->GetBackBuffer(0, 0, D3DBACKBUFFER_TYPE_MONO, &bb)) && bb) { AaOnBackBuffer(dev, bb, "on a frame without HUD"); bb->Release(); }
    }
    if (!g_aaDone) s_temporalRan = 0;
    g_aaDone = false;
    GrainDrop();
    float unused[16]; ShadersWorldCamera(unused);        // a new frame: count its cameras afresh
}

bool PostFxRender(IDirect3DDevice9* dev) {
    if (s_dev && s_dev != dev) {
        // a new device: the old objects belonged to the old one, drop them
        s_vs = nullptr; s_psBright = s_psBlur = s_psFinal = nullptr;
        s_scene = s_half = s_q1 = s_q2 = nullptr;
        s_w = s_h = 0; s_shaderFailed = false;
    }
    s_dev = dev;
    ++s_frame;
    if (!CreateShaders(dev)) return false;
    IDirect3DSurface9* bb = nullptr;
    if (FAILED(dev->GetBackBuffer(0, 0, D3DBACKBUFFER_TYPE_MONO, &bb)) || !bb) return false;
    D3DSURFACE_DESC bd; bb->GetDesc(&bd);
    if (bd.MultiSampleType != D3DMULTISAMPLE_NONE || !EnsureTargets(dev, bd.Width, bd.Height, bd.Format)) { bb->Release(); return false; }

    IDirect3DSurface9 *sScene, *sHalf, *sQ1, *sQ2;
    s_scene->GetSurfaceLevel(0, &sScene); s_half->GetSurfaceLevel(0, &sHalf);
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

    const Settings& c = g_cfg;
    IDirect3DTexture9* src = s_scene;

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

    // No sharpening: it went with TAA (1.10), and the picture is sharp as the game draws it.
    float sharpAmt = 0.f, sharpMix = 0.f;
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
    sScene->Release(); sHalf->Release(); sQ1->Release(); sQ2->Release();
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
