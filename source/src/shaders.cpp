// The game's shaders, told apart by the constant table (CTAB) in their bytecode: the names of the constants
// say what a shader does (vDOFFocalPlanes: depth of field, bDepthOfField: the switch in the final mix, ...).
// The game ships its shaders compiled, so this is the only description there is.
//
// Depth of field: the game has two. The one its setting (RenderingFlags NO_DOF) switches is an older one
// (bDepthOfField in the final mix) that the game never turns on; the one it really uses is a bokeh depth of
// field (bBokeh, with its own focus pass), which runs every frame whatever the setting says. That is why the
// setting did nothing (PCGamingWiki). With depth of field off, the mod now turns bBokeh off for the final mix's
// draw. That draw also adds the god rays, scaled by what the bokeh left uncovered, so they keep working (they
// stopped when the bokeh pass was removed by force).
//  - always: shaders are catalogued when the game creates them (cheap: once per shader);
//  - [Debug] dbgShaderDump=1: every shader's constants go to ASMReborn\shaders.txt and its bytecode to
//    ASMReborn\shaders\<ps|vs>_<hash>.bin, and the depth of field passes are counted in the log.
#include "common.h"
#include <emmintrin.h>
#include <cmath>
#include <unordered_map>
#include <vector>
#include <string>

typedef HRESULT (WINAPI* CreatePS_t)(IDirect3DDevice9*, const DWORD*, IDirect3DPixelShader9**);
typedef HRESULT (WINAPI* CreateVS_t)(IDirect3DDevice9*, const DWORD*, IDirect3DVertexShader9**);
typedef HRESULT (WINAPI* SetPS_t)(IDirect3DDevice9*, IDirect3DPixelShader9*);
typedef HRESULT (WINAPI* SetPSB_t)(IDirect3DDevice9*, UINT, const BOOL*, UINT);
typedef HRESULT (WINAPI* SetPSF_t)(IDirect3DDevice9*, UINT, const float*, UINT);
typedef HRESULT (WINAPI* DrawP_t)(IDirect3DDevice9*, D3DPRIMITIVETYPE, UINT, UINT);
typedef HRESULT (WINAPI* DrawIP_t)(IDirect3DDevice9*, D3DPRIMITIVETYPE, INT, UINT, UINT, UINT, UINT);
typedef HRESULT (WINAPI* DrawPUP_t)(IDirect3DDevice9*, D3DPRIMITIVETYPE, UINT, const void*, UINT);
static SetPSF_t o_SetPSF;
static DrawP_t o_DrawP;
static DrawIP_t o_DrawIP;
static DrawPUP_t o_DrawPUP;
static CreatePS_t o_CreatePS;
static CreateVS_t o_CreateVS;
static SetPS_t o_SetPS;
static SetPSB_t o_SetPSB;

struct CtabConst { std::string name; int set, reg, count; };
struct ShaderInfo { uint32_t hash = 0, len = 0; uint32_t tags = 0; int dofBool = -1, bokehBool = -1, ssaoBool = -1, godBool = -1, godTex = -1, fogColor = -1; uint32_t shadowBools = 0, sunShadowBools = 0, grainBools = 0, gradeBools = 0, fogBools = 0; };
enum : uint32_t { kDofBlur = 1, kDofMix = 2, kShadowMask = 4, kAlphaRef79 = 8, kShadowParams69 = 16, kShadowOffsets = 32, kUsesC65 = 64, kBorderTol = 128, kScatterBox = 256, kParticleVS = 512, kLightPass = 1024, kSkinned = 2048, kFxaaPass = 4096,
                  kGodRayGen = 8192, kGodRayApply = 16384,
                  kBokehEarly = 32768, kBokehLate = 65536, kPlainPass = 131072, kSsao = 262144, kSsaoBlur = 524288, kShaft = 1048576 };

static CRITICAL_SECTION s_cs;
static std::unordered_map<void*, ShaderInfo> s_ps;
static volatile uint32_t s_shGen = 1;            // counts shaders created
static FILE* s_index = nullptr;

// Length in DWORDs of SM2/SM3 bytecode (version token .. end token), 0 when it does not look like it.
static uint32_t CodeLength(const DWORD* code) {
    if (!code) return 0;
    DWORD v = code[0];
    if ((v & 0xFFFE0000) != 0xFFFE0000 || ((v >> 8) & 0xFF) < 2) return 0;
    uint32_t i = 1;
    while (i < 1u << 20) {
        DWORD t = code[i];
        if (t == 0x0000FFFF) return i + 1;
        if ((t & 0xFFFF) == 0xFFFE) { i += 1 + (t >> 16); continue; }
        i += 1 + ((t >> 24) & 0xF);
    }
    return 0;
}

static void ParseCtab(const DWORD* code, uint32_t len, std::vector<CtabConst>& out) {
    for (uint32_t i = 1; i < len;) {
        DWORD t = code[i];
        if (t == 0x0000FFFF) break;
        if ((t & 0xFFFF) != 0xFFFE) { i += 1 + ((t >> 24) & 0xF); continue; }
        uint32_t n = t >> 16;
        if (n >= 7 && code[i + 1] == MAKEFOURCC('C', 'T', 'A', 'B')) {
            const uint8_t* base = (const uint8_t*)&code[i + 2];
            uint32_t size = (n - 1) * 4;
            const DWORD* h = (const DWORD*)base;
            uint32_t count = h[3], info = h[4];
            for (uint32_t c = 0; c < count && info + c * 20 + 20 <= size; ++c) {
                const uint8_t* ci = base + info + c * 20;
                uint32_t nameOff = *(const DWORD*)ci;
                CtabConst k;
                k.set = *(const WORD*)(ci + 4); k.reg = *(const WORD*)(ci + 6); k.count = *(const WORD*)(ci + 8);
                if (nameOff < size) k.name.assign((const char*)base + nameOff, strnlen((const char*)base + nameOff, size - nameOff));
                out.push_back(k);
            }
            return;
        }
        i += 1 + n;
    }
}

static uint32_t Fnv(const void* p, size_t n) {
    uint32_t h = 2166136261u;
    for (size_t i = 0; i < n; ++i) { h ^= ((const uint8_t*)p)[i]; h *= 16777619u; }
    return h;
}

static ShaderInfo Describe(const DWORD* code, bool ps) {
    ShaderInfo s;
    s.len = CodeLength(code);
    if (!s.len) return s;
    s.hash = Fnv(code, s.len * 4);
    std::vector<CtabConst> k;
    ParseCtab(code, s.len, k);
    bool pixSize = false, texS0 = false, colorT = false, maskT = false, texelOff = false, focal = false, depthT = false, mix = false;
    for (auto& c : k) {
        if (ps) {   // the bokeh depth of field's own passes (PostFXBokehMask, ...MaskExpand, ...Near/FarSource, ...Blur, ...Blend)
            if (c.name == "ColorT") colorT = true;
            if (c.name == "MaskT") maskT = true;
            if (c.name == "vTexelOffset") texelOff = true;
            if (c.name == "vDOFFocalPlanes") focal = true;
            if (c.name == "DepthT") depthT = true;
            if (c.name == "bBokeh") mix = true;
            if (c.name == "normalBufferTexObj") s.tags |= kSsao;       // PostFXSSAO
            if (c.name == "ssaoTexObj") s.tags |= kSsaoBlur;           // PostFXSSAOBlurHor / ...Ver
            if (c.name == "kf4CoCConst" || c.name == "FarBokehT" || c.name == "NearBokehT") s.tags |= kBokehLate;
        }
        if (c.name.find("DOF") != std::string::npos) s.tags |= kDofBlur;
        if (c.name == "bDepthOfField" && c.set == 0) { s.tags |= kDofMix; s.dofBool = c.reg; }
        if (c.name == "bBokeh" && c.set == 0) s.bokehBool = c.reg;
        if (c.name == "bGodRays" && c.set == 0 && c.reg < 16) s.godBool = c.reg;
        // the god rays' own passes (PostFXGodRayDepthMask, ...Brighten, ...RadialBlur) and their separate apply pass
        if (ps && c.set == 2 && (c.name == "kf4MaskParam" || c.name == "kf4BrightenColor" || c.name == "kf4RadialParam0")) s.tags |= kGodRayGen;
        if (ps && c.set == 3 && c.name == "GodRayT" && c.reg < 16) { s.tags |= kGodRayApply; s.godTex = c.reg; }
        if (c.name == "bSSAO" && c.set == 0 && c.reg < 16) s.ssaoBool = c.reg;
        // the final mix's film grain and colour grading (two lookup tables and a tint), and fog wherever it is mixed in
        if (ps && c.set == 0 && c.reg < 16) {
            if (c.name == "bGrain") s.grainBools |= 1u << c.reg;
            if (c.name == "bColorization" || c.name == "bColorizationBlendLUT" || c.name == "bMonochrome") s.gradeBools |= 1u << c.reg;
            if (c.name == "bFogActive" || c.name == "kPS_bFog") s.fogBools |= 1u << c.reg;
        }
        if (ps && c.set == 2 && c.reg < 160 && (c.name == "kPS_FogColor" || c.name == "kf4FogColor")) s.fogColor = c.reg;
        if (c.name.rfind("kbShadowEnable", 0) == 0 && c.set == 0 && c.reg < 16) {
            s.shadowBools |= 1u << c.reg;
            if (c.name == "kbShadowEnable0") s.sunShadowBools |= 1u << c.reg;
        }
        if (c.name == "kPS_ShadowParams") s.tags |= kShadowMask;
        if (c.name == "kf4Material_StageAlphaRef" && c.set == 2 && c.reg == 79) s.tags |= kAlphaRef79;
        if ((c.name == "kf4ShadowParams" || c.name == "kPS_ShadowParams") && c.set == 2 && c.reg == 69) s.tags |= kShadowParams69;
        if ((c.name == "kf4ShadowMapOffset" || c.name == "kPS_ShadowMapOffset") && c.set == 2 && c.reg == 65 && c.count == 4) s.tags |= kShadowOffsets;
        if (c.name == "kPS_BorderTolerance" && c.set == 2 && c.reg == 144) s.tags |= kBorderTol;
        if (c.name == "kPS_ShadowMapOffset" && c.set == 2 && c.reg == 136) s.tags |= kScatterBox;   // light shafts
        if (c.set == 2 && c.reg <= 69 && c.reg + (c.count ? c.count : 1) > 65 && ps) s.tags |= kUsesC65;
        if (!ps && c.name == "kPTime") s.tags |= kParticleVS;
        if (!ps && c.name.find("Bones") != std::string::npos) s.tags |= kSkinned;   // characters (kf4Bones, kVS_Bones)
        if (ps && c.set == 2 && c.name.rfind("kf4LightShadow", 0) == 0) s.tags |= kLightPass;
        if (ps && c.set == 2 && (c.name == "kPS_QuadAB" || c.name == "kPS_ShaftColor")) s.tags |= kShaft;   // LightBeam, LightShaftCopy
        if (ps && c.name == "fDPixelSizePS") pixSize = true;
        if (ps && c.name == "Tex" && c.set == 3) texS0 = true;
    }
    if (ps && ((focal && depthT && !mix && k.size() <= 4) || (maskT && texelOff && !colorT))) s.tags |= kBokehEarly;
    if (ps && colorT && maskT && k.size() == 2) s.tags |= kBokehLate;
    // A plain pass with a texture "s0" and nothing else (PostFXDown2x2, PostFXGaussian3x3): the bokeh uses them too.
    if (ps && k.size() == 1 && k[0].name == "s0" && k[0].set == 3) s.tags |= kPlainPass;
    // The game's FXAA pass (PostFXFXAA.hlsl, three versions): the only pixel shaders with just a texture "Tex" and
    // the pixel size "fDPixelSizePS", and long. Its draw is where the game smooths edges, before the HUD.
    if (pixSize && texS0 && k.size() == 2 && s.len > 800) {
        s.tags |= kFxaaPass;
        Log("Anti-aliasing: the game's FXAA shader %08x", s.hash);
    }
    if (g_cfg.dbgShaderDump) {
        static int dumped = 0;
        if (dumped < 6000) {
            ++dumped;
            if (!s_index) {
                s_index = _wfopen((g_modDir + L"shaders.txt").c_str(), L"wb");
                CreateDirectoryW((g_modDir + L"shaders").c_str(), nullptr);
            }
            if (s_index) {
                static const char* sets[] = {"b", "i", "c", "s"};
                fprintf(s_index, "%s_%08x %u words:", ps ? "ps" : "vs", s.hash, s.len);
                for (auto& c : k) fprintf(s_index, " %s=%s%d%s", c.name.c_str(), c.set < 4 ? sets[c.set] : "?", c.reg,
                                          c.count > 1 ? ("+" + std::to_string(c.count)).c_str() : "");
                fprintf(s_index, "\n");
                fflush(s_index);
            }
            wchar_t f[MAX_PATH];
            swprintf(f, MAX_PATH, L"%lsshaders\\%ls_%08x.bin", g_modDir.c_str(), ps ? L"ps" : L"vs", s.hash);
            if (FILE* b = _wfopen(f, L"wb")) { fwrite(code, 4, s.len, b); fclose(b); }
        }
    }
    return s;
}

// ------------------------------------------------------------------ depth of field (debug counts)
static void* s_curPs = nullptr;
static BOOL s_psB[16];
static float s_psC[160][4];
static std::unordered_map<uint32_t, LONG> s_binds;
static LONG s_mixDraws = 0, s_dofOn = 0, s_bokehOn = 0;
static float s_focal[4], s_zbuf[4];
static void NoteBind(void* ps) {
    if (!g_cfg.dbgShaderDump) return;
    auto it = s_ps.find(ps);
    if (it != s_ps.end() && (it->second.tags & (kDofBlur | kDofMix))) ++s_binds[it->second.hash];
}
// [Debug] dbgFxKeys=1: F10 switches parts of the lighting off to compare (1 SSAO, 2 sun shadows, 3 all shadows,
// 4 SSAO and all shadows), F11 scales the shadow pass's slope bias (x1, x0.5, x0.25, x0.125, x2, the game's own,
// the 1.09 scaling).
static int s_fxTest = 0, s_biasStep = 0, s_arefStep = 0, s_pcfStep = 0;
static const float kPcfK[3] = {1.f, 0.5f, 0.25f};   // shadow map size the shaders are told: wider filter taps
static const float kArefMin[4] = {0.f, 0.35f, 0.5f, 0.65f};
static const float kBiasK[8] = {1.f, 0.5f, 0.25f, 0.125f, 2.f, 1.f, 1.f, 1.f};   // slope part; 5: the game's own bias (no scaling
// at all); 6: the 1.09 scaling, where the constant part grew with the map too
static const char* kBiasName[8] = {"x1", "x0.5", "x0.25", "x0.125", "x2", "game's own, no scaling", "1.09 (constant part scaled too)", "1.09 slope (the level gets the characters' amount)"};
static ShaderInfo s_curInfo;
// Debug sweep (dbgFxKeys + F8): consecutive frames, each with one of these, so the same pose can be compared.
struct SweepStep { int fx, pcf, bias, shfix; float aa; int edge; const char* name; };
extern int g_shFixDbg, g_edgeFixDbg; extern float g_shadowAAWidthDbg;
static const SweepStep kSweep[] = {
    {0, 0, 0, 0, -1.f, -1, "normal (HUD at the screen edges)"}, {14, 0, 0, 0, -1.f, -1, "HUD in the middle 16:9"},
    {12, 0, 0, 0, -1.f, -1, "Web Rush view as the game draws it"}, {0, 0, 0, 0, -1.f, -1, "normal again"}};
int FxSweepCount() { return (int)(sizeof(kSweep) / sizeof(kSweep[0])); }
const char* FxSweepSet(int i) {
    if (i < 0 || i >= FxSweepCount()) { s_fxTest = 0; s_pcfStep = 0; s_biasStep = 0; g_shFixDbg = 0; g_shadowAAWidthDbg = -1.f; g_edgeFixDbg = -1; return "done"; }
    s_fxTest = kSweep[i].fx; s_pcfStep = kSweep[i].pcf; s_biasStep = kSweep[i].bias; g_shFixDbg = kSweep[i].shfix; g_shadowAAWidthDbg = kSweep[i].aa;
    g_edgeFixDbg = kSweep[i].edge;
    return kSweep[i].name;
}
static IDirect3DPixelShader9* s_curMix = nullptr;   // the current pixel shader is a final mix (has bBokeh)
static int s_curBokehReg = -1, s_curGodReg = -1;
static void NoteDraw() {
    if (!g_cfg.dbgShaderDump || !s_curPs) return;
    auto it = s_ps.find(s_curPs);
    if (it == s_ps.end() || !(it->second.tags & kDofMix)) return;
    ++s_mixDraws;
    if (it->second.dofBool >= 0 && s_psB[it->second.dofBool]) ++s_dofOn;
    if (it->second.bokehBool >= 0 && s_psB[it->second.bokehBool]) ++s_bokehOn;
    memcpy(s_focal, s_psC[136], 16); memcpy(s_zbuf, s_psC[137], 16);
}
// ------------------------------------------------------------------ shadow lookups moved (debug)
// Every shadow lookup (the lit materials' four hardware-filtered taps and the screen-space shadow passes) goes
// through the shadow map sections' scale and offset (c65..c68). The offsets can be moved by a different sub-texel
// amount each frame (eight positions within a square some texels wide). This was the shadow smoothing that worked
// with TAA; TAA is gone (1.10), so only the debug width (F2 with dbgFxKeys) moves them now. Only draws whose
// shader reads the section offsets get the moved copy, for that draw only.
static float s_jx = 0.f, s_jy = 0.f;       // this frame's offset in shadow-map texels
static uint32_t s_jitFrame = 1;
float g_shadowAAWidthDbg = -1.f;           // debug override of the width (F2), < 0: setting
static float ShadowAAWidth() {
    if (g_shadowAAWidthDbg >= 0.f) return g_shadowAAWidthDbg;
    return 0.f;
}
// The offsets: eight points of a rook pattern (no two share a row or a column), in pairs mirrored through the
// centre, one pair after the other. Every two frames average to no offset at all, so on moving characters (where
// TAA keeps less of the past) the shadow edge does not flicker; still pictures still get eight positions.
// (1.08 used 64 points of an R2 sequence, whose slow drift showed as flicker under moving chins and collars.)
static void ShadowJitterFrame() {
    ++s_jitFrame;
    float w = ShadowAAWidth();
    static const int kPts[4][2] = {{1, -5}, {3, 7}, {5, 1}, {7, -3}};
    uint32_t n = s_jitFrame % 8u;
    float sgn = (n & 1) ? -1.f : 1.f;
    s_jx = w > 0.f ? sgn * kPts[n >> 1][0] / 16.f * w : 0.f;
    s_jy = w > 0.f ? sgn * kPts[n >> 1][1] / 16.f * w : 0.f;
}
int g_shFixDbg = 0;                        // debug (Ctrl+F2): 0 settings, 1 game's own, 2 taps, 3 taps full strength, 4 taps + full boxes
bool ShadowFullBoxes() { return g_shFixDbg == 4 ? true : g_shFixDbg >= 1 ? false : g_cfg.shadowFullBoxes != 0; }
// Light boxes. Each shadowed light (and each sun cascade) has a quarter of the shadow map (slot 0 top left, 1 top
// right, 2 bottom left, 3 bottom right) but draws into only part of it: the quarter times the light's own resolution
// fraction (often 0.25 or 0.5). With full light boxes the mod widens that box to the whole quarter, without touching
// the game's code: while the game draws a light's shadow (a square viewport at a quarter's corner on the shadow map),
// the viewport (and a clear or scissor rectangle of the same box) covers the whole quarter, so the same view of the
// light is drawn with 2 to 4 times the pixels each way; and wherever a shader reads that box (the section scale and
// offset c65..c68, and the screen-space passes' border clamp c144) it is told the whole quarter. A box never leaves
// its own quarter, so nothing overlaps.
static bool BoxExpand(float* c) {
    float h = c[0];
    if (!(h > 0.f) || h >= 0.2499f || fabsf(c[1] + h) > 1e-6f) return false;
    float ox = c[2] - h, oy = c[3] - h;
    auto corner = [](float o) { return fabsf(o) < 1e-4f || fabsf(o - 0.5f) < 1e-4f; };
    if (!corner(ox) || !corner(oy)) return false;
    ox = ox > 0.25f ? 0.5f : 0.f; oy = oy > 0.25f ? 0.5f : 0.f;
    c[0] = 0.25f; c[1] = -0.25f; c[2] = ox + 0.25f; c[3] = oy + 0.25f;
    return true;
}
bool ShadowTapFix() { return g_shFixDbg == 1 ? false : g_shFixDbg >= 2 ? true : g_cfg.shadowTapFix != 0; }
bool ShadowKeepStrength() { return g_shFixDbg == 3 ? false : g_shFixDbg >= 2 ? true : g_cfg.shadowTapFix == 1; }
// The lit materials (characters and other moving things) are sent the shadow map size as 0 (c69.x, with the
// lights' fade in .y .z), but their shaders space their four filter taps 1/size apart: three of the four taps
// land at infinity, past the edge of the shadow map, and read as lit. What is left is one 2x2 tap, which shows
// the shadow map's texels as hard steps, and shadows on characters at a quarter of their strength. With the fix
// the size is filled in, so the four taps make the 3x3 filter the shader was written for; "keep strength" (the
// default) scales each shadowed light's shadow amount (c34, c40, c46, c52 .x) by a quarter, so characters look
// as dark as before, only smoother.
struct ShadowJit {
    IDirect3DDevice9* d; bool offs = false, size = false, str = false, tol = false, scat = false;
    explicit ShadowJit(IDirect3DDevice9* dev) : d(dev) {
        if ((s_curInfo.tags & kScatterBox) && ShadowFullBoxes()) {
            float c[4]; memcpy(c, s_psC[136], 16);
            if (BoxExpand(c)) { o_SetPSF(d, 136, c, 1); scat = true; }
        }
        if (!(s_curInfo.tags & kShadowOffsets)) return;
        float atlas = s_psC[69][0];
        bool mat = !(s_curInfo.tags & kShadowMask);
        if (mat && !(atlas > 1.f) && ShadowTapFix()) {
            int S = GameShadowSize();
            if (S > 0) {
                float v[4] = {(float)S, s_psC[69][1], s_psC[69][2], s_psC[69][3]};
                o_SetPSF(d, 69, v, 1); size = true; atlas = (float)S;
                if (ShadowKeepStrength()) {
                    static const int reg[4] = {34, 40, 46, 52};
                    for (int i = 0; i < 4; ++i) { float a[4]; memcpy(a, s_psC[reg[i]], 16); a[0] *= 0.25f; o_SetPSF(d, reg[i], a, 1); }
                    str = true;
                }
            }
        }
        bool boxes = ShadowFullBoxes(), any = false;
        float v[4][4];
        for (int i = 0; i < 4; ++i) {
            memcpy(v[i], s_psC[65 + i], 16);
            if (boxes && BoxExpand(v[i])) any = true;
        }
        if (any && (s_curInfo.tags & kBorderTol)) {
            // the screen-space pass clamps to its box (c144: lowest u v, highest u v): widen it the same way
            int idx = (int)s_psC[142][0];
            if (idx >= 0 && idx < 4) {
                const float* o = s_psC[65 + idx];
                float oh = o[0], ox = o[2] - oh, oy = o[3] - oh, nx = v[idx][2] - 0.25f, ny = v[idx][3] - 0.25f;
                if (oh > 0.f && oh < 0.2499f) {
                    float r = 0.25f / oh, c[4];
                    c[0] = nx + (s_psC[144][0] - ox) * r; c[1] = ny + (s_psC[144][1] - oy) * r;
                    c[2] = nx + (s_psC[144][2] - ox) * r; c[3] = ny + (s_psC[144][3] - oy) * r;
                    o_SetPSF(d, 144, c, 1); tol = true;
                }
            }
        }
        if ((s_jx != 0.f || s_jy != 0.f) && atlas > 1.f) {
            float t = 1.f / atlas;
            for (int i = 0; i < 4; ++i) if (v[i][0] != 0.f || v[i][1] != 0.f) { v[i][2] += s_jx * t; v[i][3] += s_jy * t; any = true; }
        }
        if (any) { o_SetPSF(d, 65, v[0], 4); offs = true; }
    }
    ~ShadowJit() {
        if (offs) o_SetPSF(d, 65, s_psC[65], 4);
        if (tol) o_SetPSF(d, 144, s_psC[144], 1);
        if (scat) o_SetPSF(d, 136, s_psC[136], 1);
        if (size) o_SetPSF(d, 69, s_psC[69], 1);
        if (str) { o_SetPSF(d, 34, s_psC[34], 1); o_SetPSF(d, 40, s_psC[40], 1); o_SetPSF(d, 46, s_psC[46], 1); o_SetPSF(d, 52, s_psC[52], 1); }
    }
};

// ------------------------------------------------------------------ shadow layout dump (debug, F3)
// One frame: every distinct set of shadow constants the lit materials and the shadow passes use, with how many
// draws used it, the cascade matrices' scale (vertex shader c25..c40), and the viewports drawn into the shadow map.
static float s_vsC[256][4];
static bool s_ldVpNew = false;              // light dump: a new shadow viewport, log its first draw
static IDirect3DBaseTexture9* s_texS[4];     // textures on stages 0..3
static IDirect3DSurface9* s_ldPre = nullptr; static bool s_ldAfter = false, s_ldMaskSaved = false; static char s_ldName[32];
static bool s_ldAllViews = true;               // light dump: shadow views of every lamp (not only area lights)
static int s_ldLightN = 0, s_ldViews = 0, s_ldSeq = 0;   // light dump: lights and shadow views saved, draws logged
static bool s_ldNoShadowPass = false;           // light dump: the armed draw has no shadow to take away
bool g_ldWantDepth = false;                  // light dump: save the scene depth when the frame is done (postfx)
static int s_shLog = 0;                    // 1 armed, 2 this frame
static std::unordered_map<std::string, int> s_shSets;
static std::vector<std::string> s_shOrder;
static std::unordered_map<std::string, std::string> s_shExtra;
static void ShadowLogDraw() {
    if (s_shLog != 2 || !(s_curInfo.tags & (kShadowParams69 | kShadowMask))) return;
    char b[1600]; int n = 0;
    auto R = [&](int r) { n += snprintf(b + n, sizeof(b) - n, " c%d(%.6g %.6g %.6g %.6g)", r, s_psC[r][0], s_psC[r][1], s_psC[r][2], s_psC[r][3]); };
    bool mask = (s_curInfo.tags & kShadowMask) != 0;
    n += snprintf(b + n, sizeof(b) - n, "%s b%d%d%d%d", mask ? "MASK" : "MAT", s_psB[0], s_psB[1], s_psB[2], s_psB[3]);
    for (int r = 65; r <= 72; ++r) R(r);
    if (!mask) { R(34); R(40); R(46); R(52); }
    if (mask) { R(138); R(139); R(140); R(141); R(142); R(144); }
    std::string k(b, n);
    auto it = s_shSets.find(k);
    if (it != s_shSets.end()) { ++it->second; return; }
    s_shSets[k] = 1; s_shOrder.push_back(k);
    std::string extra = std::string(" | shader ") + std::to_string(s_curInfo.hash);
    if (!mask) {
        // the cascade matrices' x and y rows: shadow-space units per world unit
        char v[700]; int m = 0;
        for (int c = 0; c < 4; ++c) {
            const float* x = s_vsC[25 + c * 4]; const float* y = s_vsC[26 + c * 4];
            m += snprintf(v + m, sizeof(v) - m, " casc%d |x| %.5g |y| %.5g t(%.5g %.5g)", c,
                          sqrtf(x[0] * x[0] + x[1] * x[1] + x[2] * x[2]), sqrtf(y[0] * y[0] + y[1] * y[1] + y[2] * y[2]), x[3], y[3]);
        }
        extra += std::string(" VS") + v;
    }
    s_shExtra[k] = extra;
}
static void ShadowLogFrame() {
    if (s_shLog == 2) {
        Log("Shadow dump: %zu sets (shadow map %d)", s_shOrder.size(), GameShadowSize());
        for (auto& k : s_shOrder) {
            Log("  %d draws: %s%s", s_shSets[k], k.c_str(), s_shExtra[k].c_str());
        }
        s_shSets.clear(); s_shOrder.clear(); s_shExtra.clear(); s_shLog = 0;
    } else if (s_shLog == 1) { s_shLog = 2; s_ldLightN = 0; s_ldViews = 0; s_ldSeq = 0; s_ldMaskSaved = false; }
}
typedef HRESULT (WINAPI* SetVSF_t)(IDirect3DDevice9*, UINT, const float*, UINT);
static SetVSF_t o_SetVSF;
// The mod's own passes in the middle of the game's frame (the anti-aliasing that replaces the game's FXAA draw):
// while g_modDraw is set the hooks pass calls straight on and keep nothing, so what they know of the game's state
// is still right once the pass has put the game's state back.
volatile bool g_modDraw = false;
// c0 to c3 are the view-projection. The temporal anti-aliasings move c0 and c1 by a part of a pixel for every draw of the
// scene (TsJitter). Until 1.14 that was set before and taken back after each of them: two more calls a draw, for
// thousands of draws with the same camera. Now the moved rows stay in the device (s_devJit) until a draw does not
// want them or the game sends new ones, and new ones are moved on their way in when the last draw wanted that.
static uint32_t s_vpVer = 1;                    // counts changes of c0 to c3
static bool s_devJit = false, s_jitLast = false; static float s_devJx = 0.f, s_devJy = 0.f;
static bool JitterNow(float* jx, float* jy);
static inline void MoveRows(float* r, float jx, float jy) {
    for (int k = 0; k < 4; ++k) { r[k] = s_vsC[0][k] + jx * s_vsC[3][k]; r[4 + k] = s_vsC[1][k] + jy * s_vsC[3][k]; }
}
// Copies n shader constants. The compiler makes "rep movs" of a memcpy of unknown length, whose start alone takes
// longer than the few registers most calls bring; with some forty thousand calls a frame that was noticeable.
static inline void CopyRegs(float (*to)[4], const float* f, UINT n) {
    for (UINT i = 0; i < n; ++i) { _mm_storeu_ps(to[i], _mm_loadu_ps(f + i * 4)); __asm__ volatile("" ::: "memory"); }
}
static inline bool SameRegs(const float (*a)[4], const float* f, UINT n) {
    for (UINT i = 0; i < n; ++i)
        if (_mm_movemask_epi8(_mm_cmpeq_epi32(_mm_castps_si128(_mm_loadu_ps(a[i])), _mm_castps_si128(_mm_loadu_ps(f + i * 4)))) != 0xFFFF) return false;
    return true;
}
static HRESULT WINAPI Hk_SetVSF(IDirect3DDevice9* d, UINT start, const float* f, UINT n) {
    if (g_modDraw) return o_SetVSF(d, start, f, n);
    if (!f || start >= 256) return o_SetVSF(d, start, f, n);
    UINT keep = std::min(n, 256u - start);
    if (start >= 4) { CopyRegs(s_vsC + start, f, keep); return o_SetVSF(d, start, f, n); }
    if (!SameRegs(s_vsC + start, f, std::min(n, 4u - start))) ++s_vpVer;
    CopyRegs(s_vsC + start, f, keep);
    if (start == 0 && n >= 2 && n <= 64) {
        float jx, jy;
        if (s_jitLast && JitterNow(&jx, &jy)) {
            alignas(16) float t[64][4]; CopyRegs(t, f, n); MoveRows(t[0], jx, jy);
            s_devJit = true; s_devJx = jx; s_devJy = jy;
            return o_SetVSF(d, 0, t[0], n);
        }
        s_devJit = false;
        return o_SetVSF(d, start, f, n);
    }
    HRESULT hr = o_SetVSF(d, start, f, n);
    if (s_devJit) { s_devJit = false; o_SetVSF(d, 0, s_vsC[0], 2); }
    return hr;
}
typedef HRESULT (WINAPI* SetVP_t)(IDirect3DDevice9*, const D3DVIEWPORT9*);
typedef HRESULT (WINAPI* SetDS_t)(IDirect3DDevice9*, IDirect3DSurface9*);
typedef HRESULT (WINAPI* Clear_t)(IDirect3DDevice9*, DWORD, const D3DRECT*, DWORD, D3DCOLOR, float, DWORD);
typedef HRESULT (WINAPI* SetSR_t)(IDirect3DDevice9*, const RECT*);
static SetVP_t o_SetVP; static SetDS_t o_SetDS; static Clear_t o_Clear; static SetSR_t o_SetSR;
static bool s_dsAtlas = false;            // the bound depth buffer is the shadow map
static D3DVIEWPORT9 s_vpOrig;             // the game's box while it is widened
static bool s_vpBig = false;
static float s_boxK = 1.f;                // how much the current shadow viewport was widened
static DWORD s_rawSlope = 0, s_rawConst = 0;
static void ReapplyBias(IDirect3DDevice9* d);
// A square box at a quarter's corner of the shadow map, smaller than the quarter: the quarter's size, else 0.
static UINT BoxQuarter(DWORD x, DWORD y, DWORD w, DWORD h) {
    UINT S = (UINT)GameShadowSize(), q = S / 2;
    if (S < 512 || w != h || w < 64 || w >= q) return 0;
    if ((x != 0 && x != q) || (y != 0 && y != q)) return 0;
    return q;
}
static HRESULT WINAPI Hk_SetDS(IDirect3DDevice9* d, IDirect3DSurface9* ds) {
    if (g_modDraw) return o_SetDS(d, ds);
    s_dsAtlas = false;
    if (ds) { D3DSURFACE_DESC dd; if (SUCCEEDED(ds->GetDesc(&dd))) { int S = GameShadowSize(); s_dsAtlas = S > 0 && (int)dd.Width == S && (int)dd.Height == S; } }
    return o_SetDS(d, ds);
}
static HRESULT WINAPI Hk_SetVP(IDirect3DDevice9* d, const D3DVIEWPORT9* vp) {
    if (g_modDraw) return o_SetVP(d, vp);
    if (s_shLog == 2 && vp && s_dsAtlas) { Log("  shadow viewport %lu %lu %lu x %lu", vp->X, vp->Y, vp->Width, vp->Height); s_ldVpNew = true; }
    float k = 1.f; HRESULT hr;
    UINT q = (vp && s_dsAtlas && ShadowFullBoxes()) ? BoxQuarter(vp->X, vp->Y, vp->Width, vp->Height) : 0;
    if (q) {
        D3DVIEWPORT9 v = *vp; v.Width = v.Height = q;
        s_vpOrig = *vp; s_vpBig = true; k = (float)q / (float)vp->Width;
        hr = o_SetVP(d, &v);
    } else { s_vpBig = false; hr = o_SetVP(d, vp); }
    if (k != s_boxK) { s_boxK = k; ReapplyBias(d); }
    return hr;
}
static HRESULT WINAPI Hk_Clear(IDirect3DDevice9* d, DWORD n, const D3DRECT* r, DWORD f, D3DCOLOR c, float z, DWORD st) {
    if (g_modDraw) return o_Clear(d, n, r, f, c, z, st);
    if (s_vpBig && s_dsAtlas && n == 1 && r && (DWORD)r->x1 == s_vpOrig.X && (DWORD)r->y1 == s_vpOrig.Y &&
        (DWORD)(r->x2 - r->x1) == s_vpOrig.Width && (DWORD)(r->y2 - r->y1) == s_vpOrig.Height) {
        UINT q = (UINT)GameShadowSize() / 2;
        D3DRECT b = {r->x1, r->y1, r->x1 + (LONG)q, r->y1 + (LONG)q};
        return o_Clear(d, 1, &b, f, c, z, st);
    }
    return o_Clear(d, n, r, f, c, z, st);
}
static HRESULT WINAPI Hk_SetSR(IDirect3DDevice9* d, const RECT* r) {
    if (g_modDraw) return o_SetSR(d, r);
    if (r && s_dsAtlas && ShadowFullBoxes()) {
        UINT q = BoxQuarter(r->left, r->top, r->right - r->left, r->bottom - r->top);
        if (q) { RECT b = {r->left, r->top, r->left + (LONG)q, r->top + (LONG)q}; return o_SetSR(d, &b); }
    }
    return o_SetSR(d, r);
}

static void FlareKeys();
static void FlareLogFrame();
static bool EdgeFixOn();
static void FxKeys() {
    if (!g_cfg.dbgFxKeys) return;
    if (GetAsyncKeyState(VK_CONTROL) & 0x8000) {   // Ctrl+F2 below; Ctrl+F3 / F5 / F6 / F7 are the flare keys
        static bool c2 = false;
        bool k2 = (GetAsyncKeyState(VK_F2) & 0x8000) != 0;
        if (k2 && !c2) {
            static const char* n[] = {"settings", "game's own", "four taps (strength kept)", "four taps, full strength", "four taps, full light boxes"};
            g_shFixDbg = (g_shFixDbg + 1) % 5;
            Log("Debug shadow fix: %s", n[g_shFixDbg]);
        }
        c2 = k2;
        static bool c4 = false;
        bool k4 = (GetAsyncKeyState(VK_F4) & 0x8000) != 0;
        if (k4 && !c4) {
            g_edgeFixDbg = g_edgeFixDbg < 0 ? 0 : g_edgeFixDbg == 0 ? 1 : -1;
            Log("Debug lamp shadow edge fix %s", g_edgeFixDbg < 0 ? (EdgeFixOn() ? "setting (on)" : "setting (off)") : g_edgeFixDbg ? "on" : "off");
        }
        c4 = k4;
        return;
    }
    if (GetAsyncKeyState(VK_SHIFT) & 0x8000) return;   // Shift+F keys: camera debug (camera.cpp)
    static bool f10 = false, f11 = false;
    bool k10 = (GetAsyncKeyState(VK_F10) & 0x8000) != 0, k11 = (GetAsyncKeyState(VK_F11) & 0x8000) != 0;
    if (k10 && !f10) {
        static const char* n[] = {"normal", "SSAO off", "sun shadows off", "all shadows off", "SSAO and all shadows off"};
        s_fxTest = (s_fxTest + 1) % 5; Log("Debug lighting test: %s", n[s_fxTest]);
    }
    if (k11 && !f11) { s_biasStep = (s_biasStep + 1) % 8; Log("Debug shadow depth bias %s", kBiasName[s_biasStep]); }
    static bool f7 = false;
    bool k7 = (GetAsyncKeyState(VK_F7) & 0x8000) != 0;
    if (k7 && !f7) { s_arefStep = (s_arefStep + 1) % 4; Log("Debug alpha cut-out at least %.2f", kArefMin[s_arefStep]); }
    static bool f4 = false, f5 = false;
    bool k4 = (GetAsyncKeyState(VK_F4) & 0x8000) != 0, k5 = (GetAsyncKeyState(VK_F5) & 0x8000) != 0;
    if (k4 && !f4) { g_dbgFreeze = !g_dbgFreeze; Log("Debug freeze %s", g_dbgFreeze ? "on" : "off"); }
    if (k5 && !f5) { s_pcfStep = (s_pcfStep + 1) % 3; Log("Debug shadow filter taps x%.0f apart", 1.f / kPcfK[s_pcfStep]); }
    f4 = k4; f5 = k5;
    static bool f3 = false, f2 = false;
    bool k3 = (GetAsyncKeyState(VK_F3) & 0x8000) != 0, k2 = (GetAsyncKeyState(VK_F2) & 0x8000) != 0;
    if (k3 && !f3 && !s_shLog) { s_shLog = 1; Log("Shadow dump requested"); }
    if (k2 && !f2) {
        static const float w[] = {-1.f, 0.f, 1.f, 1.5f, 2.f, 3.f}; static int i = 0;
        i = (i + 1) % 6; g_shadowAAWidthDbg = w[i];
        Log("Debug shadow smoothing width %s%.1f", w[i] < 0 ? "setting " : "", w[i] < 0 ? ShadowAAWidth() : w[i]);
    }
    f3 = k3; f2 = k2;
    f10 = k10; f11 = k11; f7 = k7;
}
static void HudEdgesPresent();
static void CharFrame();
static void GpuKeys();
static void BokehFrame();
static void AoFrame();
void ShadersPresent() { CharFrame(); GpuKeys(); BokehFrame(); AoFrame(); if (g_cfg.dbgFxKeys) FlareKeys(); FlareLogFrame(); HudEdgesPresent(); }   // render thread, each Present
void ShadersFrame() {
    FxKeys();
    ShadowJitterFrame();
    ShadowLogFrame();
    if (!g_cfg.dbgShaderDump) return;
    static DWORD last = 0;
    if (GetTickCount() - last < 2000) return;
    last = GetTickCount();
    std::string b;
    for (auto& kv : s_binds) { char t[40]; snprintf(t, 40, " %08x:%ld", kv.first, kv.second); b += t; }
    Log("Shaders: %zu pixel shaders; DOF-related binds in 2 s:%s; final mix draws %ld, bDepthOfField on %ld, bBokeh on %ld; focal %.2f %.2f %.2f %.2f zbuf %.3f %.3f (setting %s)",
        s_ps.size(), b.c_str(), s_mixDraws, s_dofOn, s_bokehOn, s_focal[0], s_focal[1], s_focal[2], s_focal[3], s_zbuf[0], s_zbuf[1], g_cfg.dof ? "on" : "off");
    s_binds.clear(); s_mixDraws = s_dofOn = s_bokehOn = 0;
}

// ------------------------------------------------------------------ lens flares
// The lens flares (the blue streak lines and star flares on lights indoors, and the flares in the city) are
// particles the levels place by those lights (VFXPart_FlareInterior...), drawn with the game's ordinary particle
// shaders, so they are told apart by their texture. With lensFlare off, blended draws with a flare texture are
// skipped.
// Debug (dbgFxKeys): Ctrl+F3 lists one frame's blended draws by shader and texture (with the hashes); Ctrl+F5 /
// Ctrl+F6 skip one of those groups at a time (next / previous), Ctrl+F7 skips every particle draw.
typedef HRESULT (WINAPI* SetTex_t)(IDirect3DDevice9*, DWORD, IDirect3DBaseTexture9*);
typedef HRESULT (WINAPI* SetVS_t)(IDirect3DDevice9*, IDirect3DVertexShader9*);
static SetTex_t o_SetTex; static SetVS_t o_SetVS;
static IDirect3DBaseTexture9* s_tex0 = nullptr;
static std::unordered_map<void*, ShaderInfo> s_vs;
static ShaderInfo s_curVsInfo;
static DWORD s_rsBlend = 0, s_rsSrc = 2, s_rsDst = 1, s_rsZWrite = 1;
static std::unordered_map<void*, uint32_t> s_texHash;      // texture -> contents hash (0: not readable)
// The lens flare textures, by the hash of their top level as the game uploads it (the same bytes as the DDS in
// the game's packages, so the list was made from those): for each, the full-size texture and the ones the lower
// texture qualities load (one and two mip levels down), with all its levels or one.
//   VFXFlareBlue_DA (the blue streak line on interior lights), VFXGlowFlare_DA (star flare, BaseGameplay),
//   VFXLensFlareHalo_D (ring) and VFXGlowFlare2_D (flare with ghosts) in the city.
static const uint32_t kFlareTex[] = {
    0x6e533d9d, 0x80e1b8b0, 0xf3c099e9, 0xd717615b, 0x1cc70f54, 0xdc23301f,   // VFXFlareBlue_DA 256x32
    0x8cbc09a7, 0xf29b198d, 0x028f287f, 0x10147744, 0x3f51e1fe, 0x1aa4657a,   // VFXGlowFlare_DA 256x256
    0x3518777a, 0x2a7161fc, 0xe5c4f567, 0xaaa08f60, 0x7c863d10, 0x01378c04,   // VFXLensFlareHalo_D 256x256
    0xe2109354, 0xdce2d3ee, 0x4eb403bd, 0x417a394e, 0x5f7ee89a, 0x39436526};  // VFXGlowFlare2_D 256x256
static bool IsFlareTex(uint32_t h) { for (uint32_t f : kFlareTex) if (h && f == h) return true; return false; }
// The contents hash is taken when the game fills a texture's top level (its own lock of the whole level, before
// it unlocks it), so the mod never locks a texture itself. Only managed textures of the flare textures' sizes are
// hashed (256x32 and 256x256, and one and two mip levels down): hashing every texture up to 512x512 cost the game
// time on each texture streamed in, which in the city, while swinging, is hundreds a second.
static bool FlareSize(UINT w, UINT h) {
    return (w == 256 && (h == 32 || h == 256)) || (w == 128 && (h == 16 || h == 128)) || (w == 64 && (h == 8 || h == 64));
}
static void TexInfo(IDirect3DBaseTexture9* bt, char* info, size_t infoLen) {
    snprintf(info, infoLen, "?");
    if (!bt || bt->GetType() != D3DRTYPE_TEXTURE) return;
    auto* t = (IDirect3DTexture9*)bt;
    D3DSURFACE_DESC d0;
    if (FAILED(t->GetLevelDesc(0, &d0))) return;
    char f[8] = {};
    if ((DWORD)d0.Format > 0xffff) memcpy(f, &d0.Format, 4); else snprintf(f, sizeof(f), "%d", (int)d0.Format);
    snprintf(info, infoLen, "%ux%u %s levels %lu pool %d usage 0x%lx", d0.Width, d0.Height, f, t->GetLevelCount(), (int)d0.Pool, d0.Usage);
}
static bool HashCandidate(IDirect3DTexture9* t, D3DSURFACE_DESC* out) {
    D3DSURFACE_DESC d;
    if (!t || FAILED(t->GetLevelDesc(0, &d))) return false;
    if (d.Pool != D3DPOOL_MANAGED || !(FlareSize(d.Width, d.Height) || ((g_cfg.dbgFxKeys || g_cfg.dbgPerf == 2) && d.Width <= 512 && d.Height <= 512 && d.Width >= 4 && d.Height >= 4))) return false;
    *out = d;
    return true;
}
static uint32_t HashBits(const D3DSURFACE_DESC& d, DWORD levels, const void* bits, INT pitch) {
    uint32_t fmt = (uint32_t)d.Format, rows = d.Height, rowBytes;
    bool dxt1 = fmt == MAKEFOURCC('D', 'X', 'T', '1'), dxt = dxt1 || fmt == MAKEFOURCC('D', 'X', 'T', '2') || fmt == MAKEFOURCC('D', 'X', 'T', '3') ||
               fmt == MAKEFOURCC('D', 'X', 'T', '4') || fmt == MAKEFOURCC('D', 'X', 'T', '5') || fmt == MAKEFOURCC('A', 'T', 'I', '2');
    if (dxt) { rows = (d.Height + 3) / 4; rowBytes = (d.Width + 3) / 4 * (dxt1 ? 8 : 16); }
    else {
        uint32_t bpp = 4;
        switch (d.Format) {
            case D3DFMT_A8: case D3DFMT_L8: case D3DFMT_P8: bpp = 1; break;
            case D3DFMT_A8L8: case D3DFMT_R5G6B5: case D3DFMT_A1R5G5B5: case D3DFMT_X1R5G5B5: case D3DFMT_A4R4G4B4: case D3DFMT_L16: case D3DFMT_R16F: bpp = 2; break;
            case D3DFMT_A16B16G16R16: case D3DFMT_A16B16G16R16F: case D3DFMT_G32R32F: bpp = 8; break;
            case D3DFMT_A32B32G32R32F: bpp = 16; break;
            default: break;
        }
        rowBytes = d.Width * bpp;
    }
    if (pitch > 0 && (uint32_t)pitch < rowBytes) rowBytes = (uint32_t)pitch;
    uint32_t h = 2166136261u;
    auto mix = [&](const void* p, size_t len) { const uint8_t* b = (const uint8_t*)p; for (size_t i = 0; i < len; ++i) { h ^= b[i]; h *= 16777619u; } };
    uint32_t hdr[4] = {d.Width, d.Height, fmt, levels};
    mix(hdr, sizeof(hdr));
    for (uint32_t y = 0; y < rows; ++y) mix((const uint8_t*)bits + (size_t)y * pitch, rowBytes);
    return h ? h : 1;
}
static CRITICAL_SECTION s_texCs;
struct PendLock { IDirect3DTexture9* tex; void* bits; INT pitch; };
static std::unordered_map<void*, PendLock> s_pendLock;   // texture or its top surface -> the game's lock of the top level
static uint32_t CachedTexHash(IDirect3DBaseTexture9* t) {
    EnterCriticalSection(&s_texCs);
    auto it = s_texHash.find(t);
    uint32_t h = it != s_texHash.end() ? it->second : 0;
    LeaveCriticalSection(&s_texCs);
    return h;
}
static bool s_texHooks = false;
void FlareTextureCreated(void* t) {   // a new texture where an old one was: it gets its hash when it is filled
    if (!s_texHooks) return;
    EnterCriticalSection(&s_texCs); s_texHash.erase(t); LeaveCriticalSection(&s_texCs);
}
typedef HRESULT (WINAPI* TexLock_t)(IDirect3DTexture9*, UINT, D3DLOCKED_RECT*, const RECT*, DWORD);
typedef HRESULT (WINAPI* TexUnlock_t)(IDirect3DTexture9*, UINT);
typedef HRESULT (WINAPI* SurfLock_t)(IDirect3DSurface9*, D3DLOCKED_RECT*, const RECT*, DWORD);
typedef HRESULT (WINAPI* SurfUnlock_t)(IDirect3DSurface9*);
static TexLock_t o_TexLock; static TexUnlock_t o_TexUnlock; static SurfLock_t o_SurfLock; static SurfUnlock_t o_SurfUnlock;
static void NotePending(void* key, IDirect3DTexture9* t, const D3DLOCKED_RECT* r) {
    EnterCriticalSection(&s_texCs); s_pendLock[key] = {t, r->pBits, r->Pitch}; LeaveCriticalSection(&s_texCs);
}
static void FinishPending(void* key) {
    PendLock p{};
    EnterCriticalSection(&s_texCs);
    auto it = s_pendLock.find(key);
    if (it != s_pendLock.end()) { p = it->second; s_pendLock.erase(it); }
    LeaveCriticalSection(&s_texCs);
    if (!p.tex || !p.bits) return;
    if (ButtonsCandidate(p.tex)) { ButtonsFilled(p.tex, p.bits, p.pitch); return; }   // the fonts' button pictures
    D3DSURFACE_DESC d;
    if (!HashCandidate(p.tex, &d)) return;
    PerfScope ph(PF_TEXHASH, (int64_t)d.Width * d.Height);
    uint32_t h = HashBits(d, p.tex->GetLevelCount(), p.bits, p.pitch);
    EnterCriticalSection(&s_texCs); s_texHash[p.tex] = h; LeaveCriticalSection(&s_texCs);
}
static HRESULT WINAPI Hk_TexLock(IDirect3DTexture9* t, UINT lv, D3DLOCKED_RECT* r, const RECT* rc, DWORD f) {
    HRESULT hr;
    { PerfScope pl(PF_TEXLOCK); hr = o_TexLock(t, lv, r, rc, f); }
    D3DSURFACE_DESC d;
    if (SUCCEEDED(hr) && lv == 0 && !rc && r && !(f & D3DLOCK_READONLY) && (HashCandidate(t, &d) || ButtonsCandidate(t))) NotePending(t, t, r);
    return hr;
}
static HRESULT WINAPI Hk_TexUnlock(IDirect3DTexture9* t, UINT lv) {
    if (lv == 0) FinishPending(t);
    return o_TexUnlock(t, lv);
}
static const GUID kIID_Tex9 = {0x85c31227, 0x3de5, 0x4f00, {0x9b, 0x3a, 0xf1, 0x1a, 0xc3, 0x8c, 0x18, 0xb5}};
static HRESULT WINAPI Hk_SurfLock(IDirect3DSurface9* s, D3DLOCKED_RECT* r, const RECT* rc, DWORD f) {
    HRESULT hr;
    { PerfScope pl(PF_TEXLOCK); hr = o_SurfLock(s, r, rc, f); }
    if (SUCCEEDED(hr) && !rc && r && !(f & D3DLOCK_READONLY)) {
        IDirect3DTexture9* t = nullptr;
        if (SUCCEEDED(s->GetContainer(kIID_Tex9, (void**)&t)) && t) {
            D3DSURFACE_DESC d, sd;
            IDirect3DSurface9* top = nullptr;
            bool font = ButtonsCandidate(t) && SUCCEEDED(t->GetLevelDesc(0, &d));   // a font: d is its top level
            if ((font || HashCandidate(t, &d)) && SUCCEEDED(s->GetDesc(&sd)) && sd.Width == d.Width && sd.Height == d.Height) NotePending(s, t, r);
            (void)top;
            t->Release();
        }
    }
    return hr;
}
static HRESULT WINAPI Hk_SurfUnlock(IDirect3DSurface9* s) {
    FinishPending(s);
    return o_SurfUnlock(s);
}
static void TexHooksInstall(IDirect3DDevice9* dev) {
    IDirect3DTexture9* t = nullptr;
    if (FAILED(dev->CreateTexture(8, 8, 1, 0, D3DFMT_A8R8G8B8, D3DPOOL_MANAGED, &t, nullptr)) || !t) { Log("Lens flares: no texture to hook"); return; }
    void* p;
    if ((p = VtableHook(t, 19, (void*)&Hk_TexLock))) o_TexLock = (TexLock_t)p;
    if ((p = VtableHook(t, 20, (void*)&Hk_TexUnlock))) o_TexUnlock = (TexUnlock_t)p;
    IDirect3DSurface9* s = nullptr;
    if (SUCCEEDED(t->GetSurfaceLevel(0, &s)) && s) {
        if ((p = VtableHook(s, 13, (void*)&Hk_SurfLock))) o_SurfLock = (SurfLock_t)p;
        if ((p = VtableHook(s, 14, (void*)&Hk_SurfUnlock))) o_SurfUnlock = (SurfUnlock_t)p;
        s->Release();
    }
    t->Release();
    s_texHooks = o_TexLock && o_TexUnlock && o_SurfLock && o_SurfUnlock;
    Log("Lens flares: texture uploads %s", s_texHooks ? "hashed" : "not hooked");
}
static bool IsParticleDraw() { return (s_curVsInfo.tags & kParticleVS) != 0; }
// census (debug)
// The vertices of the draw being made (set by the draw hooks): which part of the vertex buffer, or the caller's data.
struct DrawVerts { int kind = 0; UINT first = 0, count = 0; const void* up = nullptr; UINT upStride = 0; };
static DrawVerts s_dv;
static UINT PrimVerts(D3DPRIMITIVETYPE t, UINT n) {
    switch (t) { case D3DPT_TRIANGLELIST: return n * 3; case D3DPT_TRIANGLESTRIP: case D3DPT_TRIANGLEFAN: return n + 2;
                 case D3DPT_LINELIST: return n * 2; case D3DPT_LINESTRIP: return n + 1; default: return n; }
}
// The draw's own extent (its vertices' positions, before the world matrix): HUD pieces are drawn from their anchor,
// and a piece can reach far from it (a tutorial box beside the button prompt it hangs from). Read only from vertex
// buffers the CPU may read (managed, system memory, or not write-only) or from the caller's data; static buffers are
// remembered for a while.
struct BoxKey { void* vb; UINT start, size; bool operator==(const BoxKey& o) const { return vb == o.vb && start == o.start && size == o.size; } };
struct BoxKeyHash { size_t operator()(const BoxKey& k) const { return (size_t)k.vb ^ ((size_t)k.start * 2654435761u) ^ ((size_t)k.size << 7); } };
struct Box { bool ok; float lo[3], hi[3]; };
static std::unordered_map<BoxKey, Box, BoxKeyHash> s_boxes;
static DWORD s_boxesAt = 0;
static bool DrawBox(IDirect3DDevice9* d, float lo[3], float hi[3]) {
    if (!s_dv.kind || !s_dv.count || s_dv.count > 65536) return false;
    int posOff = -1, posStream = 0, posType = -1;
    IDirect3DVertexDeclaration9* decl = nullptr;
    if (SUCCEEDED(d->GetVertexDeclaration(&decl)) && decl) {
        D3DVERTEXELEMENT9 el[MAXD3DDECLLENGTH]; UINT n = 0;
        if (SUCCEEDED(decl->GetDeclaration(el, &n)))
            for (UINT i = 0; i < n && el[i].Stream != 0xff; ++i)
                if (el[i].Usage == D3DDECLUSAGE_POSITION && el[i].UsageIndex == 0) { posOff = el[i].Offset; posStream = el[i].Stream; posType = el[i].Type; break; }
        decl->Release();
    } else {
        DWORD fvf = 0;
        if (SUCCEEDED(d->GetFVF(&fvf)) && (fvf & D3DFVF_POSITION_MASK) == D3DFVF_XYZ) { posOff = 0; posType = D3DDECLTYPE_FLOAT3; }
    }
    if (posOff < 0 || (posType != D3DDECLTYPE_FLOAT2 && posType != D3DDECLTYPE_FLOAT3 && posType != D3DDECLTYPE_FLOAT4)) return false;
    int comps = posType == D3DDECLTYPE_FLOAT2 ? 2 : 3;
    auto scan = [&](const uint8_t* base, UINT stride) {
        for (int k = 0; k < 3; ++k) { lo[k] = 1e30f; hi[k] = -1e30f; }
        for (UINT i = 0; i < s_dv.count; ++i) {
            const float* v = (const float*)(base + (size_t)i * stride + posOff);
            for (int k = 0; k < 3; ++k) { float x = k < comps ? v[k] : 0.f; if (x < lo[k]) lo[k] = x; if (x > hi[k]) hi[k] = x; }
        }
        return lo[0] <= hi[0] && fabsf(lo[0]) < 1e6f && fabsf(hi[0]) < 1e6f;
    };
    if (s_dv.kind == 3) return posStream == 0 && s_dv.up && s_dv.upStride && scan((const uint8_t*)s_dv.up, s_dv.upStride);
    IDirect3DVertexBuffer9* vb = nullptr; UINT off = 0, stride = 0;
    if (FAILED(d->GetStreamSource(posStream, &vb, &off, &stride)) || !vb) return false;
    D3DVERTEXBUFFER_DESC vd;
    bool ok = false;
    if (SUCCEEDED(vb->GetDesc(&vd)) && stride) {
        UINT start = off + s_dv.first * stride, size = s_dv.count * stride;
        bool readable = vd.Pool == D3DPOOL_MANAGED || vd.Pool == D3DPOOL_SYSTEMMEM || !(vd.Usage & D3DUSAGE_WRITEONLY);
        bool keep = !(vd.Usage & D3DUSAGE_DYNAMIC);
        if (GetTickCount() - s_boxesAt > 10000) { s_boxes.clear(); s_boxesAt = GetTickCount(); }
        BoxKey key{vb, start, size};
        auto it = keep ? s_boxes.find(key) : s_boxes.end();
        if (it != s_boxes.end()) {
            ok = it->second.ok; memcpy(lo, it->second.lo, 12); memcpy(hi, it->second.hi, 12);
        } else if (readable && (UINT64)start + size <= vd.Size) {
            void* p = nullptr;
            if (SUCCEEDED(vb->Lock(start, size, &p, D3DLOCK_READONLY)) && p) { ok = scan((const uint8_t*)p, stride); vb->Unlock(); }
            if (keep) { Box b; b.ok = ok; memcpy(b.lo, lo, 12); memcpy(b.hi, hi, 12); s_boxes[key] = b; }
        }
    }
    vb->Release();
    return ok;
}
struct FlareGroup { uint32_t ps, vs; void* tex; DWORD src, dst; bool particle; int draws; DWORD blend = 0; float dEye = 1e9f; float c[8][4] = {};
                    float zn = 0, zf = 0, oxMin = 9, oxMax = -9, cxMin = 9, cxMax = -9; int boxes = 0; };
// The camera a draw uses, from its view-projection rows (c2 = A c3 - A n in D3D's perspective): near and far plane.
// The HUD and loading screens use near 0.01, far 15.3; menus far 100; the world near 0.1, far 800 (log, patches.cpp).
static bool ViewNearFarNow(float* zn, float* zf) {
    const float* z = s_vsC[2]; const float* w = s_vsC[3];
    float ww = w[0] * w[0] + w[1] * w[1] + w[2] * w[2];
    if (ww < 1e-8f) return false;
    float A = (z[0] * w[0] + z[1] * w[1] + z[2] * w[2]) / ww;
    if (!(A > 1.0000001f)) return false;
    float n = (A * w[3] - z[3]) / A;
    *zn = n; *zf = A * n / (A - 1.f);
    return n > 0.f;
}
static bool ViewNearFar(float* zn, float* zf) {      // asked several times a draw: worked out when c0 to c3 change
    static uint32_t ver = 0; static bool ok = false; static float n = 0.f, f = 0.f;
    if (ver != s_vpVer) { ver = s_vpVer; ok = ViewNearFarNow(&n, &f); }
    if (ok) { *zn = n; *zf = f; }
    return ok;
}
// Where the draw's world origin lands across the screen (-1 left edge .. 1 right edge).
static bool OriginNdcX(float* x) {
    float p[4] = {s_vsC[4][3], s_vsC[5][3], s_vsC[6][3], 1.f};
    float cx = 0, cw = 0;
    for (int i = 0; i < 4; ++i) { cx += s_vsC[0][i] * p[i]; cw += s_vsC[3][i] * p[i]; }
    if (!(cw > 1e-6f)) return false;
    *x = cx / cw; return true;
}
// Where the middle of the draw's own extent lands across the screen; *box says whether its vertices could be read
// (if not, the anchor is used).
static bool PieceNdcX(IDirect3DDevice9* d, float* x, bool* box) {
    float lo[3], hi[3];
    *box = DrawBox(d, lo, hi);
    if (!*box) return OriginNdcX(x);
    float c[4] = {(lo[0] + hi[0]) * 0.5f, (lo[1] + hi[1]) * 0.5f, (lo[2] + hi[2]) * 0.5f, 1.f}, w[4];
    for (int r = 0; r < 3; ++r) w[r] = s_vsC[4 + r][0] * c[0] + s_vsC[4 + r][1] * c[1] + s_vsC[4 + r][2] * c[2] + s_vsC[4 + r][3];
    w[3] = 1.f;
    float cx = 0, cw = 0;
    for (int i = 0; i < 4; ++i) { cx += s_vsC[0][i] * w[i]; cw += s_vsC[3][i] * w[i]; }
    if (!(cw > 1e-6f)) return OriginNdcX(x);
    *x = cx / cw; return true;
}
// The draw's own extent on the screen (-1 .. 1 each way, y up), from its vertices.
static bool PieceNdcBox(IDirect3DDevice9* d, float* x0, float* x1, float* y0, float* y1) {
    float lo[3], hi[3];
    if (!DrawBox(d, lo, hi)) return false;
    *x0 = *y0 = 1e9f; *x1 = *y1 = -1e9f;
    for (int c = 0; c < 8; ++c) {
        float p[3] = {c & 1 ? hi[0] : lo[0], c & 2 ? hi[1] : lo[1], c & 4 ? hi[2] : lo[2]}, w[4] = {0, 0, 0, 1.f}, q[4] = {};
        for (int r = 0; r < 3; ++r) w[r] = s_vsC[4 + r][0] * p[0] + s_vsC[4 + r][1] * p[1] + s_vsC[4 + r][2] * p[2] + s_vsC[4 + r][3];
        for (int r = 0; r < 4; ++r) for (int i = 0; i < 4; ++i) q[r] += s_vsC[r][i] * w[i];
        if (!(q[3] > 1e-6f)) return false;
        float x = q[0] / q[3], y = q[1] / q[3];
        if (x < *x0) *x0 = x;
        if (x > *x1) *x1 = x;
        if (y < *y0) *y0 = y;
        if (y > *y1) *y1 = y;
    }
    return true;
}
// How far the draw's world origin (kf4World / kWorld rows c4..c6, .w) is from the camera (kf4EyePos c15): the
// game keeps its full-screen effects (Web Rush, spider-sense) in front of the camera, at its position.
static float EyeDist() {
    float dx = s_vsC[4][3] - s_vsC[15][0], dy = s_vsC[5][3] - s_vsC[15][1], dz = s_vsC[6][3] - s_vsC[15][2];
    return sqrtf(dx * dx + dy * dy + dz * dz);
}
// Speed probe (debug): the skinned draw nearest the camera this frame (Spider-Man, when the camera follows him).
static float s_charPos[3], s_charEye[3], s_charD = 1e30f;
void ProbeChar(const float* pos, const float* eye);
static void CharNote() {
    if (!g_cfg.dbgSpeedProbe || !(s_curVsInfo.tags & kSkinned)) return;
    float d = EyeDist();
    if (d < s_charD && d > 0.3f) { s_charD = d; s_charPos[0] = s_vsC[4][3]; s_charPos[1] = s_vsC[5][3]; s_charPos[2] = s_vsC[6][3]; memcpy(s_charEye, s_vsC[15], 12); }
}
static void CharFrame() {
    if (!g_cfg.dbgSpeedProbe) return;
    if (s_charD < 1e29f) ProbeChar(s_charPos, s_charEye);
    s_charD = 1e30f;
}
static int s_flLog = 0;                   // 1 armed, 2 this frame
static std::vector<FlareGroup> s_flGroups, s_flLast;
static int s_flSkip = -1;                 // index into s_flLast
static bool s_flSkipAllParticles = false;
static void FlareLogDraw(IDirect3DDevice9* d) {
    if (s_flLog != 2) return;
    float de = EyeDist();
    float zn = 0, zf = 0, ox = 0;
    bool nf = ViewNearFar(&zn, &zf), hud = nf && zf < 50.f, hasX = OriginNdcX(&ox);
    if (!s_rsBlend && !(de < 1.f) && !hud) return;   // blended draws, anything kept at the camera, the HUD camera's
    for (auto& g : s_flGroups)
        if (g.ps == s_curInfo.hash && g.vs == s_curVsInfo.hash && g.tex == s_tex0 && g.src == s_rsSrc && g.dst == s_rsDst && g.blend == s_rsBlend &&
            fabsf(g.zf - zf) < 0.5f) {
            ++g.draws; if (de < g.dEye) g.dEye = de;
            if (hasX) { if (ox < g.oxMin) g.oxMin = ox; if (ox > g.oxMax) g.oxMax = ox; }
            if (hud) { float cx; bool bx; if (PieceNdcX(d, &cx, &bx)) { if (cx < g.cxMin) g.cxMin = cx; if (cx > g.cxMax) g.cxMax = cx; } g.boxes += bx; }
            return;
        }
    FlareGroup g{s_curInfo.hash, s_curVsInfo.hash, s_tex0, s_rsSrc, s_rsDst, IsParticleDraw(), 1};
    g.blend = s_rsBlend; g.dEye = de; g.zn = zn; g.zf = zf;
    if (hasX) g.oxMin = g.oxMax = ox;
    if (hud) { float cx; bool bx; if (PieceNdcX(d, &cx, &bx)) g.cxMin = g.cxMax = cx; g.boxes = bx; }
    memcpy(g.c, s_vsC, 7 * 16); memcpy(g.c[7], s_vsC[15], 16);
    s_flGroups.push_back(g);
}
static void FlareLogFrame() {
    if (s_flLog == 2) {
        Log("Blended draws: %zu groups", s_flGroups.size());
        int i = 0;
        for (auto& g : s_flGroups) {
            char info[160] = "no texture";
            if (g.tex) TexInfo((IDirect3DBaseTexture9*)g.tex, info, sizeof(info));
            uint32_t h = g.tex ? CachedTexHash((IDirect3DBaseTexture9*)g.tex) : 0;
            Log("  [%d] %d draws: ps %08x vs %08x%s blend %s%lu/%lu tex %p %s hash %08x%s eye %.3f%s view %.3f..%.1f x %.3f..%.3f", i++, g.draws, g.ps, g.vs, g.particle ? " (particle)" : "",
                g.blend ? "" : "OFF ", g.src, g.dst, g.tex, info, h, IsFlareTex(h) ? " LENS FLARE" : "", g.dEye, g.dEye < 0.05f ? " AT CAMERA" : "",
                g.zn, g.zf, g.oxMin, g.oxMax);
            if (g.zf > 0.f && g.zf < 50.f) Log("      piece x %.3f..%.3f (%d of %d from their vertices)", g.cxMin, g.cxMax, g.boxes, g.draws);
            if (g.dEye < 1.f)
                for (int r = 0; r < 8; ++r) Log("      c%-2d %10.4f %10.4f %10.4f %10.4f", r < 7 ? r : 15, g.c[r][0], g.c[r][1], g.c[r][2], g.c[r][3]);
        }
        s_flLast = s_flGroups; s_flGroups.clear(); s_flLog = 0; s_flSkip = -1;
    } else if (s_flLog == 1) s_flLog = 2;
}
static bool FlareSkip() {
    if (s_flSkipAllParticles && IsParticleDraw()) return true;
    if (s_flSkip >= 0 && s_flSkip < (int)s_flLast.size()) {
        const FlareGroup& g = s_flLast[s_flSkip];
        if (g.ps == s_curInfo.hash && g.tex == s_tex0 && g.vs == s_curVsInfo.hash) return true;
    }
    if (g_cfg.lensFlare || !s_tex0 || !s_rsBlend) return false;
    return IsFlareTex(CachedTexHash(s_tex0));
}
// Ctrl+F8 (after Ctrl+F3): one frame with nothing skipped, then one frame without each listed group in turn, then
// one with nothing skipped again, each saved whole (960x540, before TAA) as cap_fl<set>_<i>.raw.
static int s_flSweep = -2, s_flSweepSet = 0;
void PostFxCaptureSmall(IDirect3DDevice9* dev, const wchar_t* name);
void FlareSweepCapture(IDirect3DDevice9* dev) {
    if (s_flSweep < -1) return;
    wchar_t nm[64]; swprintf(nm, 64, L"cap_fl%d_%02d.raw", s_flSweepSet, s_flSweep + 1);
    PostFxCaptureSmall(dev, nm);
    int n = (int)s_flLast.size();
    ++s_flSweep;
    if (s_flSweep > n) { s_flSweep = -2; s_flSkip = -1; Log("Flare sweep %d done (%d groups)", s_flSweepSet, n); return; }
    s_flSkip = s_flSweep < n ? s_flSweep : -1;
}
extern std::vector<std::pair<uint32_t, uint32_t>> g_ovDbgSet;
static void FlareKeys() {
    if (!g_cfg.dbgFxKeys || !(GetAsyncKeyState(VK_CONTROL) & 0x8000)) return;
    static bool f10 = false, f11 = false;   // Ctrl+F10: the group chosen with Ctrl+F5/F6 is a screen effect; Ctrl+F11: none
    bool k10 = (GetAsyncKeyState(VK_F10) & 0x8000) != 0, k11 = (GetAsyncKeyState(VK_F11) & 0x8000) != 0;
    if (k10 && !f10 && s_flSkip >= 0 && s_flSkip < (int)s_flLast.size()) {
        g_ovDbgSet.push_back({s_flLast[s_flSkip].ps, s_flLast[s_flSkip].vs});
        Log("Debug screen effect: group [%d] ps %08x vs %08x (%zu marked)", s_flSkip, s_flLast[s_flSkip].ps, s_flLast[s_flSkip].vs, g_ovDbgSet.size());
        s_flSkip = -1;
    }
    if (k11 && !f11) { g_ovDbgSet.clear(); Log("Debug screen effects: none marked"); }
    f10 = k10; f11 = k11;
    static bool f3 = false, f5 = false, f6 = false, f7 = false;
    bool k3 = (GetAsyncKeyState(VK_F3) & 0x8000) != 0, k5 = (GetAsyncKeyState(VK_F5) & 0x8000) != 0;
    bool k6 = (GetAsyncKeyState(VK_F6) & 0x8000) != 0, k7 = (GetAsyncKeyState(VK_F7) & 0x8000) != 0;
    if (k3 && !f3 && !s_flLog) { s_flLog = 1; Log("Blended draw list requested"); }
    if ((k5 && !f5) || (k6 && !f6)) {
        int n = (int)s_flLast.size();
        s_flSkip += k5 ? 1 : -1;
        if (s_flSkip >= n) s_flSkip = -1;
        if (s_flSkip < -1) s_flSkip = n - 1;
        if (s_flSkip >= 0 && s_flSkip < n) Log("Debug skipping group [%d]: ps %08x vs %08x tex %p", s_flSkip, s_flLast[s_flSkip].ps, s_flLast[s_flSkip].vs, s_flLast[s_flSkip].tex);
        else { s_flSkip = -1; Log("Debug skipping no group"); }
    }
    static bool f8 = false;
    bool k8 = (GetAsyncKeyState(VK_F8) & 0x8000) != 0;
    if (k8 && !f8 && s_flSweep < -1 && !s_flLast.empty()) { s_flSweep = -1; s_flSkip = -1; ++s_flSweepSet; Log("Flare sweep %d: %zu groups", s_flSweepSet, s_flLast.size()); }
    f8 = k8;
    static bool f9 = false;
    bool k9 = (GetAsyncKeyState(VK_F9) & 0x8000) != 0;
    if (k9 && !f9) { g_cfg.lensFlare = !g_cfg.lensFlare; Log("Debug lens flare %s", g_cfg.lensFlare ? "on" : "off"); }
    f9 = k9;
    if (k7 && !f7) { s_flSkipAllParticles = !s_flSkipAllParticles; Log("Debug particles %s", s_flSkipAllParticles ? "hidden" : "shown"); }
    f3 = k3; f5 = k5; f6 = k6; f7 = k7;
}

// ------------------------------------------------------------------ device hooks
// "if !b11": DXVK 3.x reads the switch and leaves out the "not" (dxbc-spirv, Converter::handleIf), so the block runs when it
// must not and the other way round. Of the game's own shaders one has it, PostFXMainOpaque, which mixes the fog in: its
// "if (!bFogDome) no fog where the depth is 1" never ran, and the haze lay over the whole sky, clouds and sunset with it.
// Written without the "not", as "if b11; else; ...", it means the same to every driver. false: nothing to change.
static const DWORD* InsLen(const DWORD* p) {         // the next instruction (shader model 2 and 3)
    return (*p & 0xffff) == 0xfffe ? p + 1 + (*p >> 16 & 0x7fff) : p + 1 + (*p >> 24 & 15);
}
static void PutWithoutIfNot(const DWORD* p, const DWORD* end, std::vector<DWORD>& o, int* n) {
    while (p < end) {
        const DWORD* next = InsLen(p);
        const DWORD op = *p & 0xffff;
        const bool ifNot = op == 40 && next == p + 2 && (p[1] >> 24 & 15) == 13 && ((p[1] >> 28 & 7) | (p[1] >> 8 & 0x18)) == 14;   // if, "not", a b register
        if (!ifNot) { o.insert(o.end(), p, next); p = next; continue; }
        const DWORD *els = nullptr, *fin = nullptr; int depth = 0;
        for (const DWORD* q = next; q < end; q = InsLen(q)) {
            const DWORD k = *q & 0xffff;
            if (k == 40 || k == 41) ++depth;
            else if (k == 43 && depth-- == 0) { fin = q; break; }
            else if (k == 42 && depth == 0) els = q;
        }
        if (!fin) { o.insert(o.end(), p, next); p = next; continue; }
        ++*n;
        o.push_back(p[0]); o.push_back(p[1] & 0xf0ffffff);
        if (els) PutWithoutIfNot(els + 1, fin, o, n);
        o.push_back(42);                                    // else
        PutWithoutIfNot(next, els ? els : fin, o, n);
        o.push_back(*fin);                                  // endif
        p = fin + 1;
    }
}
static bool WithoutIfNot(const DWORD* fn, std::vector<DWORD>& o) {
    if (!fn || (*fn >> 8 & 0xff) < 2 || (*fn >> 8 & 0xff) > 3) return false;
    const DWORD* end = fn + 1; bool any = false;
    for (int guard = 0; *end != 0x0000ffff; end = InsLen(end)) {
        if (++guard > 1 << 16) return false;
        if ((*end & 0xffff) == 40 && (end[1] >> 24 & 15) == 13) any = true;
    }
    if (!any) return false;
    int n = 0;
    o.clear(); o.push_back(*fn);
    PutWithoutIfNot(fn + 1, end, o, &n);
    o.push_back(0x0000ffff);
    static int logs = 0;
    if (n && ++logs <= 20) Log("Shader with a negated switch rewritten for DXVK (%d place%s, %zu words)", n, n == 1 ? "" : "s", o.size());
    return n > 0;
}
static HRESULT WINAPI Hk_CreatePS(IDirect3DDevice9* d, const DWORD* fn, IDirect3DPixelShader9** out) {
    PerfScope pc(PF_SHADER);
    std::vector<DWORD> alt;
    HRESULT hr = WithoutIfNot(fn, alt) ? o_CreatePS(d, alt.data(), out) : o_CreatePS(d, fn, out);
    if (SUCCEEDED(hr) && out && *out) {
        ShaderInfo s = Describe(fn, true);
        EnterCriticalSection(&s_cs);
        s_ps[*out] = s; ++s_shGen;
        LeaveCriticalSection(&s_cs);
    }
    return hr;
}
static void Hud2DNote(uint32_t hash, const DWORD* fn, size_t len);   // below, at Hud2DFit
static HRESULT WINAPI Hk_CreateVS(IDirect3DDevice9* d, const DWORD* fn, IDirect3DVertexShader9** out) {
    PerfScope pc(PF_SHADER);
    std::vector<DWORD> alt;
    HRESULT hr = WithoutIfNot(fn, alt) ? o_CreateVS(d, alt.data(), out) : o_CreateVS(d, fn, out);
    if (SUCCEEDED(hr) && out && *out) {
        ShaderInfo s = Describe(fn, false);
        Hud2DNote(s.hash, fn, s.len);
        EnterCriticalSection(&s_cs);
        s_vs[*out] = s; ++s_shGen;
        LeaveCriticalSection(&s_cs);
    }
    return hr;
}
// What a shader is, without the map and its lock for every bind: a small table of the shaders bound lately, emptied
// whenever one is created (its address may be an old one's).
struct InfoSlot { void* p; ShaderInfo info; };
static InfoSlot s_psCache[1024], s_vsCache[1024];
static ShaderInfo InfoOf(std::unordered_map<void*, ShaderInfo>& all, InfoSlot* cache, void* p) {
    if (!p) return ShaderInfo();
    static uint32_t gen[2] = {0, 0}; uint32_t& g = gen[cache == s_vsCache];
    if (g != s_shGen) { g = s_shGen; for (int i = 0; i < 1024; ++i) cache[i].p = nullptr; }
    uint32_t k = (uint32_t)(uintptr_t)p; InfoSlot& e = cache[(k >> 4 ^ k >> 14) & 1023];
    if (e.p != p) {
        e.info = ShaderInfo();
        EnterCriticalSection(&s_cs);
        auto it = all.find(p);
        if (it != all.end()) e.info = it->second;
        LeaveCriticalSection(&s_cs);
        e.p = p;
    }
    return e.info;
}
static HRESULT WINAPI Hk_SetVS(IDirect3DDevice9* d, IDirect3DVertexShader9* vs) {
    if (g_modDraw) return o_SetVS(d, vs);
    PerfScope pb(PF_BIND);
    static uint32_t gen = 0; static void* cur = nullptr;
    if (vs == cur && gen == s_shGen) return o_SetVS(d, vs);
    gen = s_shGen; cur = vs;
    s_curVsInfo = InfoOf(s_vs, s_vsCache, vs);
    return o_SetVS(d, vs);
}
static HRESULT WINAPI Hk_SetTex(IDirect3DDevice9* d, DWORD stage, IDirect3DBaseTexture9* t) {
    if (g_modDraw) return o_SetTex(d, stage, t);
    PerfScope pb(PF_BIND);
    t = ButtonsSwap(d, t);   // the font with the pad's buttons
    if (stage == 0) s_tex0 = t;
    if (stage < 4) s_texS[stage] = t;
    return o_SetTex(d, stage, t);
}
static HRESULT WINAPI Hk_SetPS(IDirect3DDevice9* d, IDirect3DPixelShader9* ps) {
    if (g_modDraw) return o_SetPS(d, ps);
    PerfScope pb(PF_BIND);
    static uint32_t gen = 0;
    if (ps == s_curPs && gen == s_shGen) return o_SetPS(d, ps);
    gen = s_shGen;
    s_curPs = ps;
    s_curInfo = InfoOf(s_ps, s_psCache, ps);
    bool mix = s_curInfo.bokehBool >= 0 && s_curInfo.bokehBool < 16;
    s_curMix = mix ? ps : nullptr; s_curBokehReg = mix ? s_curInfo.bokehBool : -1;
    s_curGodReg = s_curInfo.godBool;
    NoteBind(ps);
    if (s_curInfo.tags & kFxaaPass) { static int n = 0; if (n < 3) { ++n; Log("Anti-aliasing: the game binds its FXAA shader %08x", s_curInfo.hash); } }
    return o_SetPS(d, ps);
}
// Depth of field off: the final mix is drawn with bBokeh off, then the game's value is put back.
struct BokehOff {
    IDirect3DDevice9* d; bool on = false;
    explicit BokehOff(IDirect3DDevice9* dev) : d(dev) {
        if (s_curMix && !g_cfg.dof && s_psB[s_curBokehReg]) { BOOL f = FALSE; o_SetPSB(d, s_curBokehReg, &f, 1); on = true; }
    }
    ~BokehOff() { if (on) { BOOL t = TRUE; o_SetPSB(d, s_curBokehReg, &t, 1); } }
};
// God rays off. The game's flag for them (QualitySettings 0x40000, which the GOD RAYS row writes) is not what the
// renderer goes by: the city's lighting turns them on whatever it says. So with god rays off the final mix is drawn
// with bGodRays off (then the game's value is put back), the three passes that make them (depth mask, brighten,
// radial blur) are skipped, which also saves their time on the graphics card, and the pass that adds them to the
// picture (PostFXGodRayApply: scene + rays x their alpha) reads a clear black picture in place of the rays.
struct GodRaysOff {
    IDirect3DDevice9* d; bool on = false;
    explicit GodRaysOff(IDirect3DDevice9* dev) : d(dev) {
        if (!g_cfg.godRays && s_curGodReg >= 0 && s_psB[s_curGodReg]) { BOOL f = FALSE; o_SetPSB(d, s_curGodReg, &f, 1); on = true; }
    }
    ~GodRaysOff() { if (on) { BOOL t = TRUE; o_SetPSB(d, s_curGodReg, &t, 1); } }
};
// The game's film grain, colour grading and fog off (1.15). Grain and grading are branches of the final mix
// (PostFXMain: bGrain; bColorization, bColorizationBlendLUT, bMonochrome): with the branch off the shader does not
// even read their textures. Fog is mixed in by the scene pass (PostFXMainOpaque, bFogActive) and by everything drawn
// after it (particles, decals, trails, see-through materials) as fog x the fog colour's alpha: branches off, and the
// colour's alpha 0 where there is no branch. The game's own values are put back after the draw.
struct LookOff {
    IDirect3DDevice9* d; uint32_t bools = 0; int fog = -1; bool flat = false;
    explicit LookOff(IDirect3DDevice9* dev) : d(dev) {
        bool later = false;                     // the grain is drawn after a temporal anti-aliasing (postfx.cpp)
        if (s_curInfo.grainBools) for (int i = 0; s_curInfo.grainBools >> i; ++i)
            if ((s_curInfo.grainBools >> i & 1) && s_psB[i]) {
                extern bool PostFxTakeGrain(IDirect3DDevice9*, const float (*)[4]), PostFxFlatGrain(IDirect3DDevice9*);
                if (g_cfg.gameGrain) later = PostFxTakeGrain(d, s_psC + 147); else flat = PostFxFlatGrain(d);
            }
        if (g_cfg.gameGrain && g_cfg.gameGrading && g_cfg.gameFog && !later) return;
        uint32_t want = ((g_cfg.gameGrain && !later) || flat ? 0 : s_curInfo.grainBools) | (g_cfg.gameGrading ? 0 : s_curInfo.gradeBools) | (g_cfg.gameFog ? 0 : s_curInfo.fogBools);
        for (int i = 0; want >> i; ++i) if ((want >> i & 1) && s_psB[i]) { BOOL f = FALSE; o_SetPSB(d, i, &f, 1); bools |= 1u << i; }
        if (!g_cfg.gameFog && s_curInfo.fogColor >= 0 && s_psC[s_curInfo.fogColor][3] != 0.f) {
            fog = s_curInfo.fogColor;
            float c[4] = {s_psC[fog][0], s_psC[fog][1], s_psC[fog][2], 0.f};
            o_SetPSF(d, fog, c, 1);
        }
    }
    ~LookOff() {
        for (int i = 0; bools >> i; ++i) if (bools >> i & 1) { BOOL t = TRUE; o_SetPSB(d, i, &t, 1); }
        if (fog >= 0) o_SetPSF(d, fog, s_psC[fog], 1);
        if (flat) { extern void PostFxFlatGrainEnd(IDirect3DDevice9*); PostFxFlatGrainEnd(d); }
    }
};
static IDirect3DTexture9* s_clearTex = nullptr;   // 1x1, all zero: no god rays
static IDirect3DTexture9* ClearTex(IDirect3DDevice9* d) {
    if (s_clearTex) return s_clearTex;
    if (FAILED(d->CreateTexture(1, 1, 1, 0, D3DFMT_A8R8G8B8, D3DPOOL_MANAGED, &s_clearTex, nullptr)) || !s_clearTex) { s_clearTex = nullptr; return nullptr; }
    D3DLOCKED_RECT r;
    if (SUCCEEDED(s_clearTex->LockRect(0, &r, nullptr, 0))) { *(DWORD*)r.pBits = 0; s_clearTex->UnlockRect(0); }
    return s_clearTex;
}
struct GodRayApplyOff {
    IDirect3DDevice9* d; int stage = -1;
    explicit GodRayApplyOff(IDirect3DDevice9* dev) : d(dev) {
        if (g_cfg.godRays || !(s_curInfo.tags & kGodRayApply) || s_curInfo.godTex < 0) return;
        if (IDirect3DTexture9* t = ClearTex(d)) { stage = s_curInfo.godTex; o_SetTex(d, stage, t); }
    }
    ~GodRayApplyOff() { if (stage >= 0) o_SetTex(d, stage, stage < 4 ? s_texS[stage] : nullptr); }
};
// Depth of field off: the final mix is drawn with bBokeh off (BokehOff), so nothing the bokeh passes make is ever
// read, yet the game draws them every frame (half and quarter size: about 0.4 ms of a 4K frame). They are left out:
// from the focus mask (PostFXBokehMask) on, every bokeh pass, and the plain downsizing and blurring passes between
// the mask and the bokeh's colour passes; any other pass ends the run.
bool g_keepUnused = false;                 // debug (dbgPerf, F10): draw them anyway (and the game's FXAA under TAA), to compare

// Ambient occlusion with less memory traffic (1.14). The game draws its SSAO, two 4-tap blurs and a 3x3 pass at full
// size into A16B16G16R16F targets (8 bytes a pixel) though only alpha is used: about 1.5 ms of a 4K frame in free roam.
// The first three now go into the mod's own A8R8G8B8 targets (4 bytes a pixel) and each next pass reads them there;
// the 3x3 pass reads the last one and writes the game's own target as before, so the lit-scene pass is unchanged.
// The AO is in [0, 1] (the SSAO pass ends in mad_sat), so 8 bits keep it within 1/255 before the 3x3 average.
// If the run ends another way, the last result is copied into the game's target at once. F10 (dbgPerf) compares.
static IDirect3DTexture9* s_aoTex[2] = {};
static IDirect3DSurface9* s_aoSurf[2] = {};
static UINT s_aoW = 0, s_aoH = 0;
static IDirect3DBaseTexture9* s_aoGameTex[2] = {};   // the game's target whose contents are in s_aoTex[i] now
static IDirect3DSurface9* s_aoGameSurf[2] = {};      // (its surface, held)
static int s_aoStep = 0, s_aoLast = -1;              // passes done in the mod's targets; the one written last
static bool s_aoBroken = false;
static IDirect3DDevice9* s_aoDev = nullptr;
static void AoForget() {
    for (int i = 0; i < 2; ++i) { if (s_aoGameSurf[i]) s_aoGameSurf[i]->Release(); s_aoGameSurf[i] = nullptr; s_aoGameTex[i] = nullptr; }
    s_aoStep = 0; s_aoLast = -1;
}
void ShadersAoLost() {
    AoForget();
    for (int i = 0; i < 2; ++i) { if (s_aoSurf[i]) s_aoSurf[i]->Release(); if (s_aoTex[i]) s_aoTex[i]->Release(); s_aoSurf[i] = nullptr; s_aoTex[i] = nullptr; }
    s_aoW = s_aoH = 0;
}
// Put the last result where the game expects it (the run did not end with the 3x3 pass).
static void AoFlush(IDirect3DDevice9* d) {
    if (s_aoLast >= 0 && s_aoGameSurf[s_aoLast]) {
        HRESULT hr = d->StretchRect(s_aoSurf[s_aoLast], nullptr, s_aoGameSurf[s_aoLast], nullptr, D3DTEXF_POINT);
        static int n = 0;
        if (n < 4) { ++n; Log("Ambient occlusion: the run ended after %d passes; copied back (0x%08lX)", s_aoStep, hr); }
    }
    AoForget();
}
static bool AoEnsure(IDirect3DDevice9* d, UINT w, UINT h) {
    if (s_aoTex[0] && s_aoW == w && s_aoH == h) return true;
    ShadersAoLost();
    for (int i = 0; i < 2; ++i) {
        if (FAILED(d->CreateTexture(w, h, 1, D3DUSAGE_RENDERTARGET, D3DFMT_A8R8G8B8, D3DPOOL_DEFAULT, &s_aoTex[i], nullptr)) || !s_aoTex[i] ||
            FAILED(s_aoTex[i]->GetSurfaceLevel(0, &s_aoSurf[i]))) {
            ShadersAoLost(); s_aoBroken = true; Log("Ambient occlusion: could not make its %ux%u targets; drawn as the game does", w, h); return false;
        }
    }
    s_aoW = w; s_aoH = h;
    Log("Ambient occlusion: its passes go into two %ux%u 32-bit targets", w, h);
    return true;
}
struct AoLight {
    IDirect3DDevice9* d; IDirect3DSurface9* gameRt = nullptr; IDirect3DBaseTexture9* gameTex = nullptr;
    D3DVIEWPORT9 vp = {}; int out = -1; bool sub = false, last = false; DWORD srgbW = 0, srgbR = 0;
    explicit AoLight(IDirect3DDevice9* dev) : d(dev) {
        uint32_t t = s_curInfo.tags;
        s_aoDev = dev;
        bool ssao = (t & kSsao) != 0, blur = (t & kSsaoBlur) != 0, plain = (t & kPlainPass) != 0;
        if (!s_aoStep && !ssao) return;
        if (s_aoStep && !ssao && !(blur && s_aoStep < 3) && !(plain && s_aoStep == 3)) { AoFlush(d); return; }
        if (ssao && s_aoStep) AoFlush(d);
        if (g_keepUnused || s_aoBroken) return;
        if (!ssao) {                            // read the previous pass from the mod's target
            int src = -1;
            for (int i = 0; i < 2; ++i) if (s_aoGameTex[i] && s_texS[0] == s_aoGameTex[i]) src = i;
            if (src < 0) { AoFlush(d); return; }
            o_SetTex(d, 0, s_aoTex[src]); sub = true;
            d->GetSamplerState(0, D3DSAMP_SRGBTEXTURE, &srgbR); if (srgbR) d->SetSamplerState(0, D3DSAMP_SRGBTEXTURE, FALSE);
            if (plain) { last = true; return; } // the 3x3 pass writes the game's own target
            out = src ^ 1;
        } else out = 0;
        D3DSURFACE_DESC sd;
        if (FAILED(d->GetRenderTarget(0, &gameRt)) || !gameRt || FAILED(gameRt->GetDesc(&sd)) || sd.Format != D3DFMT_A16B16G16R16F ||
            FAILED(gameRt->GetContainer(__uuidof(IDirect3DBaseTexture9), (void**)&gameTex)) || !gameTex || !AoEnsure(d, sd.Width, sd.Height)) {
            out = -1; if (gameTex) { gameTex->Release(); gameTex = nullptr; }
            if (sub) { o_SetTex(d, 0, s_texS[0]); if (srgbR) d->SetSamplerState(0, D3DSAMP_SRGBTEXTURE, TRUE); sub = false; }
            if (s_aoStep) AoFlush(d);
            return;
        }
        gameTex->Release();                     // only compared, the surface is held
        d->GetViewport(&vp);
        d->SetRenderTarget(0, s_aoSurf[out]);
        d->SetViewport(&vp);
        d->GetRenderState(D3DRS_SRGBWRITEENABLE, &srgbW); if (srgbW) d->SetRenderState(D3DRS_SRGBWRITEENABLE, FALSE);
    }
    ~AoLight() {
        if (sub) { o_SetTex(d, 0, s_texS[0]); if (srgbR) d->SetSamplerState(0, D3DSAMP_SRGBTEXTURE, TRUE); }
        if (out >= 0) {
            d->SetRenderTarget(0, gameRt);
            d->SetViewport(&vp);
            if (srgbW) d->SetRenderState(D3DRS_SRGBWRITEENABLE, TRUE);
            if (s_aoGameSurf[out]) s_aoGameSurf[out]->Release();
            s_aoGameSurf[out] = gameRt; gameRt = nullptr;   // held until the run ends
            s_aoGameTex[out] = gameTex;
            s_aoLast = out; ++s_aoStep;
        }
        if (last) AoForget();
        if (gameRt) gameRt->Release();
    }
};
static void AoFrame() { if (s_aoStep && s_aoDev) AoFlush(s_aoDev); }
static int s_bokehRun = 0;                 // 0 none, 1 after the mask, 2 after the bokeh's colour passes began
static void BokehFrame() { s_bokehRun = 0; }
static bool BokehSkip() {
    uint32_t t = s_curInfo.tags;
    if (g_cfg.dof || g_keepUnused) { s_bokehRun = 0; return false; }
    bool skip = false;
    if (t & kBokehEarly) { if (!s_bokehRun) s_bokehRun = 1; skip = true; }
    else if (t & kBokehLate) { if (s_bokehRun) { s_bokehRun = 2; skip = true; } }
    else if ((t & kPlainPass) && s_bokehRun == 1) skip = true;
    else s_bokehRun = 0;
    if (skip) {
        static uint32_t seen[16]; static int n = 0;
        bool known = false;
        for (int i = 0; i < n; ++i) if (seen[i] == s_curInfo.hash) known = true;
        if (!known && n < 16) { seen[n++] = s_curInfo.hash; Log("Depth of field off: the bokeh pass with shader %08x is left out", s_curInfo.hash); }
    }
    return skip;
}
// LIGHT SHAFTS off: the beams of lamps (LightBeam), the shafts with shadows in them (made into a target of their own)
// and the pass that adds those to the picture are not drawn.
static bool ShaftSkip() { return !g_cfg.lightShafts && (s_curInfo.tags & (kShaft | kScatterBox)); }
static bool GodRaySkip() {
    if (!(s_curInfo.tags & (kGodRayGen | kGodRayApply))) return false;
    static uint32_t seen[8]; static int ns = 0;
    bool known = false;
    for (int i = 0; i < ns; ++i) if (seen[i] == s_curInfo.hash) known = true;
    if (!known && ns < 8) {
        seen[ns++] = s_curInfo.hash;
        Log("God rays: the game draws its %s pass (shader %08x)%s", s_curInfo.tags & kGodRayApply ? "apply" : "making", s_curInfo.hash,
            !g_cfg.godRays && (s_curInfo.tags & kGodRayGen) ? ", skipped (god rays off)" : "");
    }
    return !g_cfg.godRays && (s_curInfo.tags & kGodRayGen);
}
typedef HRESULT (WINAPI* SetRS_t)(IDirect3DDevice9*, D3DRENDERSTATETYPE, DWORD);
static SetRS_t o_SetRS;
// Debug lighting test: bools switched off for one draw, then put back; a shadow mask draw is skipped.
struct FxTest {
    IDirect3DDevice9* d; uint32_t off = 0; bool skip = false, aref = false, pcf = false;
    explicit FxTest(IDirect3DDevice9* dev) : d(dev) {
        if (s_pcfStep && (s_curInfo.tags & kShadowParams69) && s_psC[69][0] > 1.f) {
            float v[4] = {s_psC[69][0] * kPcfK[s_pcfStep], s_psC[69][1], s_psC[69][2], s_psC[69][3]};
            o_SetPSF(d, 69, v, 1); pcf = true;
        }
        if (s_arefStep && (s_curInfo.tags & kAlphaRef79) && s_psC[79][0] > 0.f && s_psC[79][0] < kArefMin[s_arefStep]) {
            float v[4] = {kArefMin[s_arefStep], s_psC[79][1], s_psC[79][2], s_psC[79][3]};
            o_SetPSF(d, 79, v, 1); aref = true;
        }
        if (!s_fxTest) return;
        if (s_fxTest == 9) { skip = s_curInfo.hash == 0x9403e270u; return; }   // the BioDome lab's big teal light off
        if (s_fxTest == 11) return;   // the lab light with the game's reach (LabLight below)
        if (s_fxTest >= 12 && s_fxTest <= 14) return;   // the Web Rush view and the HUD (ScreenOverlay, HudEdges below)
        uint32_t want = 0;
        if ((s_fxTest == 1 || s_fxTest == 4) && s_curInfo.ssaoBool >= 0) want |= 1u << s_curInfo.ssaoBool;
        if (s_fxTest == 2) want |= s_curInfo.sunShadowBools;
        if (s_fxTest >= 3) want |= s_curInfo.shadowBools;
        if (s_fxTest >= 2 && (s_curInfo.tags & kShadowMask)) skip = true;
        for (int r = 0; r < 16; ++r)
            if ((want >> r & 1) && s_psB[r]) { BOOL f = FALSE; o_SetPSB(d, r, &f, 1); off |= 1u << r; }
    }
    ~FxTest() {
        for (int r = 0; r < 16; ++r) if (off >> r & 1) { BOOL t = TRUE; o_SetPSB(d, r, &t, 1); }
        if (aref) o_SetPSF(d, 79, s_psC[79], 1);
        if (pcf) o_SetPSF(d, 69, s_psC[69], 1);
    }
};

static HRESULT WINAPI Hk_SetPSF(IDirect3DDevice9* d, UINT start, const float* f, UINT n) {
    if (g_modDraw) return o_SetPSF(d, start, f, n);
    if (f && start < 160) CopyRegs(s_psC + start, f, std::min(n, 160u - start));
    if (g_cfg.dbgFxKeys && f && start <= 79 && start + n > 79) {
        const float* a = f + (79 - start) * 4;
        static float seen[16]; static int ns = 0;
        bool known = false;
        for (int i = 0; i < ns; ++i) if (seen[i] == a[0]) known = true;
        if (!known && ns < 16) { seen[ns++] = a[0]; Log("Alpha cut-out value (c79) %g %g %g %g with shader %08x", a[0], a[1], a[2], a[3], s_curInfo.hash); }
    }
    return o_SetPSF(d, start, f, n);
}
// Light dump (debug, with F3): the same frame, in drawing order: each shadow viewport with the light's view-projection
// (vertex shader c0..c3 of its first draw), each screen-space shadow pass and each deferred light, and the
// textures the first area light reads (its shadow mask s2, the depth s1) saved as ASMReborn\ld_<name>.raw.
static void SaveSurfRaw(IDirect3DDevice9* d, IDirect3DSurface9* src, const char* name);
static void SaveTexRaw(IDirect3DDevice9* d, IDirect3DBaseTexture9* bt, const char* name) {
    if (!bt || bt->GetType() != D3DRTYPE_TEXTURE) return;
    IDirect3DSurface9* src = nullptr;
    if (FAILED(((IDirect3DTexture9*)bt)->GetSurfaceLevel(0, &src))) return;
    SaveSurfRaw(d, src, name);
    src->Release();
}
static RECT s_ldCrop = {0, 0, 0, 0};          // light dump: part of the screen saved (empty: all)
static bool s_ldHalf = true;                  // light dump: screen-sized surfaces are saved at half size (every other pixel)
void LdSaveTex(IDirect3DDevice9* d, IDirect3DBaseTexture9* t, const char* name) { SaveTexRaw(d, t, name); }
void LdSaveSurfNoCrop(IDirect3DDevice9* d, IDirect3DSurface9* s, const char* name) { RECT c = s_ldCrop; bool h = s_ldHalf; s_ldCrop = {0, 0, 0, 0}; s_ldHalf = false; SaveSurfRaw(d, s, name); s_ldCrop = c; s_ldHalf = h; }
static void SaveSurfRaw(IDirect3DDevice9* d, IDirect3DSurface9* src, const char* name) {
    IDirect3DSurface9 *rt = nullptr, *sys = nullptr;
    D3DSURFACE_DESC dd; src->GetDesc(&dd);
    const RECT* cr = nullptr;
    if (s_ldCrop.right > s_ldCrop.left && (UINT)s_ldCrop.right <= dd.Width && (UINT)s_ldCrop.bottom <= dd.Height) {
        cr = &s_ldCrop; dd.Width = s_ldCrop.right - s_ldCrop.left; dd.Height = s_ldCrop.bottom - s_ldCrop.top;
    } else if (s_ldHalf && dd.Width >= 2560) { dd.Width /= 2; dd.Height /= 2; }
    Log("LD save %s: %lu x %lu format %d usage %lx pool %d", name, dd.Width, dd.Height, (int)dd.Format, dd.Usage, (int)dd.Pool);
    if (SUCCEEDED(d->CreateRenderTarget(dd.Width, dd.Height, dd.Format, D3DMULTISAMPLE_NONE, 0, FALSE, &rt, nullptr)) &&
        SUCCEEDED(d->StretchRect(src, cr, rt, nullptr, D3DTEXF_POINT)) &&
        SUCCEEDED(d->CreateOffscreenPlainSurface(dd.Width, dd.Height, dd.Format, D3DPOOL_SYSTEMMEM, &sys, nullptr)) &&
        SUCCEEDED(d->GetRenderTargetData(rt, sys))) {
        D3DLOCKED_RECT lr;
        if (SUCCEEDED(sys->LockRect(&lr, nullptr, D3DLOCK_READONLY))) {
            wchar_t f[MAX_PATH]; swprintf(f, MAX_PATH, L"%lsld_%hs.raw", g_modDir.c_str(), name);
            if (FILE* o = _wfopen(f, L"wb")) {
                uint32_t h[4] = {dd.Width, dd.Height, (uint32_t)dd.Format, (uint32_t)lr.Pitch};
                fwrite(h, 4, 4, o);
                for (UINT y = 0; y < dd.Height; ++y) fwrite((const char*)lr.pBits + y * lr.Pitch, 1, lr.Pitch, o);
                fclose(o);
            }
            sys->UnlockRect();
        }
    } else Log("LD save %s failed", name);
    if (sys) sys->Release();
    if (rt) rt->Release();
}
static bool IsAreaFrustum(const float* z, const float* w);
static bool IsPersp(const float* z, const float* w, float minNear);
static bool IsPerspFrustum(const float* z, const float* w) { return IsPersp(z, w, 0.f); }
static void LightLogDraw(IDirect3DDevice9* d) {
    if (s_shLog != 2) return;
    char b[3200]; int n = 0;
    auto C = [&](const float (*c)[4], int r) { n += snprintf(b + n, sizeof(b) - n, " c%d(%.7g %.7g %.7g %.7g)", r, c[r][0], c[r][1], c[r][2], c[r][3]); };
    if (s_dsAtlas) {
        if (!s_ldVpNew) return;
        s_ldVpNew = false;
        D3DVIEWPORT9 vp; d->GetViewport(&vp);
        n += snprintf(b + n, sizeof(b) - n, "LD caster vp(%lu %lu %lu %lu) vs=%08x", vp.X, vp.Y, vp.Width, vp.Height, s_curVsInfo.hash);
        for (int r = 0; r < 7; ++r) C(s_vsC, r);
        Log("%s", b);
        return;
    }
    // every draw from the first screen-space shadow pass to the last light, with its stencil set-up
    int& seq = s_ldSeq;
    if ((s_curInfo.tags & kShadowMask) && !seq) seq = 1;
    if (seq && seq < 200) {
        DWORD v[14] = {}; static const D3DRENDERSTATETYPE rs[14] = {D3DRS_COLORWRITEENABLE, D3DRS_STENCILENABLE, D3DRS_STENCILFUNC, D3DRS_STENCILREF,
            D3DRS_STENCILMASK, D3DRS_STENCILWRITEMASK, D3DRS_STENCILPASS, D3DRS_STENCILFAIL, D3DRS_STENCILZFAIL, D3DRS_TWOSIDEDSTENCILMODE,
            D3DRS_CCW_STENCILFUNC, D3DRS_CCW_STENCILPASS, D3DRS_CULLMODE, D3DRS_ZFUNC};
        for (int i = 0; i < 14; ++i) d->GetRenderState(rs[i], &v[i]);
        Log("LD seq %d ps=%08x vs=%08x tags=%x cw%lx st%lu f%lu ref%lu m%lx wm%lx pass%lu fail%lu zfail%lu two%lu ccwf%lu ccwpass%lu cull%lu zf%lu c4w %.4g %.4g %.4g",
            seq, s_curInfo.hash, s_curVsInfo.hash, s_curInfo.tags, v[0], v[1], v[2], v[3], v[4], v[5], v[6], v[7], v[8], v[9], v[10], v[11], v[12], v[13],
            s_vsC[4][2], s_vsC[5][2], s_vsC[6][2]);
        ++seq;
    }
    // lights without a shadow (a point light's shader has no shadow constant, so it is not tagged): their shading draws
    bool ulight = false;
    if (seq && !(s_curInfo.tags & (kShadowMask | kLightPass)) && (s_curInfo.hash == 0xa121a0ffu || s_curInfo.hash == 0xbccc9cf7u)) {
        DWORD cw = 0; d->GetRenderState(D3DRS_COLORWRITEENABLE, &cw);
        ulight = cw != 0;
    }
    if (!(s_curInfo.tags & (kShadowMask | kLightPass)) && !ulight) return;
    IDirect3DSurface9* rt = nullptr; d->GetRenderTarget(0, &rt);
    D3DVIEWPORT9 vp; d->GetViewport(&vp);
    bool mask = (s_curInfo.tags & kShadowMask) != 0;
    n += snprintf(b + n, sizeof(b) - n, "LD %s ps=%08x vs=%08x rt=%p vp(%lu %lu %lu %lu) s0=%p s1=%p s2=%p b%d%d%d%d%d%d", mask ? "mask" : ulight ? "ulight" : "light",
                  s_curInfo.hash, s_curVsInfo.hash, (void*)rt, vp.X, vp.Y, vp.Width, vp.Height, (void*)s_texS[0], (void*)s_texS[1], (void*)s_texS[2],
                  s_psB[0], s_psB[1], s_psB[2], s_psB[3], s_psB[4], s_psB[5]);
    if (mask && (s_ldAllViews ? IsPerspFrustum(s_psC[140], s_psC[141]) : IsAreaFrustum(s_psC[140], s_psC[141]))) {
        int idx = (int)s_psC[142][0];
        if (s_ldViews < 8 && idx >= 0 && idx < 4) {
            float v[4]; memcpy(v, s_psC[65 + idx], 16);
            if (ShadowFullBoxes()) BoxExpand(v);
            float box[4] = {v[2] - v[0], v[3] + v[1], v[2] + v[0], v[3] - v[1]};
            char nm[32]; snprintf(nm, sizeof(nm), "shadowview%d_s%d", s_ldViews++, idx);
            void PostFxShadowView(IDirect3DDevice9*, IDirect3DBaseTexture9*, const float*, const char*);
            Log("LD %s: box %.5f %.5f %.5f %.5f", nm, box[0], box[1], box[2], box[3]);
            PostFxShadowView(d, s_texS[0], box, nm);
        }
    }
    if (mask) { for (int r = 65; r <= 69; ++r) C(s_psC, r); for (int r = 135; r <= 144; ++r) C(s_psC, r); }
    else for (int r = ulight ? 128 : 135; r <= 149; ++r) C(s_psC, r);
    n += snprintf(b + n, sizeof(b) - n, " VS");
    for (int r = 4; r <= 6; ++r) C(s_vsC, r);
    { DWORD cw = 0, st = 0, cull = 0, zf = 0, ze = 0; d->GetRenderState(D3DRS_COLORWRITEENABLE, &cw); d->GetRenderState(D3DRS_STENCILENABLE, &st);
      d->GetRenderState(D3DRS_CULLMODE, &cull); d->GetRenderState(D3DRS_ZFUNC, &zf); d->GetRenderState(D3DRS_ZENABLE, &ze);
      n += snprintf(b + n, sizeof(b) - n, " cw%lx st%lu cull%lu z%lu/%lu", cw, st, cull, ze, zf); }
    Log("%s", b);
    if (rt) rt->Release();
    // every deferred light: its light buffer before, after, and drawn again without its shadow (part of the screen)
    int& nLight = s_ldLightN;
    if (!mask && nLight < 24) {
        s_ldNoShadowPass = ulight;
        if (nLight == 0) g_ldWantDepth = true;
        if (s_curInfo.hash == 0x45c30a1au && !s_ldMaskSaved) { s_ldMaskSaved = true; SaveTexRaw(d, s_texS[2], "mask"); }
        IDirect3DSurface9* cur = nullptr; d->GetRenderTarget(0, &cur);
        if (cur) {
            D3DSURFACE_DESC dd; cur->GetDesc(&dd);
            if (s_ldPre) { s_ldPre->Release(); s_ldPre = nullptr; }
            if (SUCCEEDED(d->CreateRenderTarget(dd.Width, dd.Height, dd.Format, D3DMULTISAMPLE_NONE, 0, FALSE, &s_ldPre, nullptr)) &&
                SUCCEEDED(d->StretchRect(cur, nullptr, s_ldPre, nullptr, D3DTEXF_POINT))) {
                snprintf(s_ldName, sizeof(s_ldName), "L%02d_%08x", nLight, s_curInfo.hash);
                char nm[48]; snprintf(nm, sizeof(nm), "%s_pre", s_ldName); SaveSurfRaw(d, s_ldPre, nm);
                s_ldAfter = true;
            }
            cur->Release();
        }
        ++nLight;
    }
}
// After the armed draw: save the result, then draw it once more into the "before" copy with no shadow (c143 = 0).
template <class F> static void LightDumpAfter(IDirect3DDevice9* d, F draw) {
    if (!s_ldAfter) return;
    s_ldAfter = false;
    IDirect3DSurface9* cur = nullptr; d->GetRenderTarget(0, &cur);
    if (!cur || !s_ldPre) { if (cur) cur->Release(); return; }
    char nm[48]; snprintf(nm, sizeof(nm), "%s_post", s_ldName); SaveSurfRaw(d, cur, nm);
    if (s_ldNoShadowPass) { cur->Release(); s_ldPre->Release(); s_ldPre = nullptr; return; }
    D3DVIEWPORT9 vp; d->GetViewport(&vp); RECT sr; d->GetScissorRect(&sr);
    d->SetRenderTarget(0, s_ldPre); d->SetViewport(&vp); d->SetScissorRect(&sr);
    float z[4] = {0, 0, 0, 0}; o_SetPSF(d, 143, z, 1);
    draw();
    o_SetPSF(d, 143, s_psC[143], 1);
    snprintf(nm, sizeof(nm), "%s_noshadow", s_ldName); SaveSurfRaw(d, s_ldPre, nm);
    d->SetRenderTarget(0, cur); d->SetViewport(&vp); d->SetScissorRect(&sr);
    cur->Release(); s_ldPre->Release(); s_ldPre = nullptr;
}
// z: the projection's depth row, w: its w row (row . position). True for a perspective frustum whose near plane is at
// least a metre from its apex (an area light: the near plane is the light's rectangle). Light dump only.
static bool IsAreaFrustum(const float* z, const float* w) { return IsPersp(z, w, 1.f); }
static bool IsPersp(const float* z, const float* w, float minNear) {
    float ww = w[0] * w[0] + w[1] * w[1] + w[2] * w[2];
    if (ww < 0.25f) return false;   // not a perspective projection (the sun's cascades)
    int i = fabsf(w[0]) > fabsf(w[1]) ? 0 : 1; if (fabsf(w[2]) > fabsf(w[i])) i = 2;
    float k = z[i] / w[i];
    for (int j = 0; j < 3; ++j) if (fabsf(z[j] - k * w[j]) > 1e-3f * (fabsf(z[j]) + 1e-2f)) return false;
    if (!(k > 1.00001f)) return false;
    float c = z[3] - k * w[3], nw = -c / k;   // near plane, in w's units
    return nw / sqrtf(ww) >= minNear;
}
// Lamp shadow edges. A shadowed lamp (a spot, or a lit doorway or window) sees the world through a square: its
// shadow map holds, for each direction in that square, how far its light gets. The square is just big enough for the
// lamp's beam, so near its edges the beam is faint, and the level is built to block it there. Where a door frame
// runs along the square's edge but not quite parallel to it, a sliver at the very edge is left with nothing in it,
// and the faint light that goes through the sliver is drawn as a thin bright line wherever it lands: the diagonal
// line across the BIOLAB doors in Oscorp (chapter 1, from the room the man in the suit comes out of), which the
// game draws without the mod too. The fix replaces the game's screen-space shadow pass for these lamps (the shader
// that turns the shadow map into the shadow on screen) with the same pass plus one more check: a point in the
// outermost 3% of the square (on each side) is also in shadow when the shadow map, just inside that band, holds
// something much nearer the lamp than the point (closer than 80% of its distance, so a wall the light only grazes
// does not shadow itself). Everywhere else, and wherever nothing near is in the way, the pass gives exactly the
// game's result; at the edge band it can only add shadow, never take it away.
static const char* kEdgeMaskSrc = R"(
sampler2D ShadowMap : register(s0);
sampler2D DepthTexture : register(s1);
float4 Box[4] : register(c65);
float4 ShadowParams : register(c69);
float4 ZBufConsts : register(c135);
float4 UnprojXY : register(c136);
float4 HalfPixel : register(c137);
float4 VS0 : register(c138);
float4 VS1 : register(c139);
float4 VS2 : register(c140);
float4 VS3 : register(c141);
float4 SectionIndex : register(c142);
float T(float2 uv, float z) { return tex2Dproj(ShadowMap, float4(uv, z, 1)).x; }
float Taps(float2 uv, float z, float h) {
#if TAPS == 4
    return (4 - T(uv, z) - T(uv + float2(h, 0), z) - T(uv + float2(h, h), z) - T(uv + float2(-h, h), z)) * 0.25;
#else
    return 1 - T(uv + float2(h, h), z);
#endif
}
float4 main(float4 t : TEXCOORD0) : COLOR0 {
    float2 ndc = t.xy / t.w;
    float2 suv = ndc * 0.5 + HalfPixel.xy + 0.5;
    float d = tex2D(DepthTexture, suv).x;
    float zv = ZBufConsts.z / ((d - ZBufConsts.x) * ZBufConsts.y - ZBufConsts.w);
    float4 p = float4(ndc * zv * UnprojXY.xy, zv, 1);
    float w = dot(p, VS3);
    float3 s = float3(dot(p, VS0), dot(p, VS1), dot(p, VS2)) / w;
    float x = SectionIndex.x, i = x >= 0 ? floor(x) : ceil(x);
    float4 b = i == 0 ? Box[0] : i == 1 ? Box[1] : i == 2 ? Box[2] : i == 3 ? Box[3] : 0;
    float h = 0.5 / ShadowParams.x;
    float sh = Taps(s.xy * b.xy + b.zw, s.z, h);
    // the edge band: depth row = A * w row + B (a perspective projection), so a depth at k times the distance is A + B / (k w)
    float ww = dot(VS3.xyz, VS3.xyz);
    float A = dot(VS2.xyz, VS3.xyz) / max(ww, 1e-12), B = VS2.w - A * VS3.w;
    float2 c = clamp(s.xy, -0.97, 0.97);
    float g = Taps(c * b.xy + b.zw, A + B / (0.8 * w), h);
    if (ww < 0.25 || all(c == s.xy)) g = 0;
    sh = max(sh, g);
    return float4(sh, sh, sh, sh);
}
)";
int g_edgeFixDbg = -1;                     // debug (Ctrl+F4): -1 setting, 0 off, 1 on
static bool EdgeFixOn() { return g_edgeFixDbg >= 0 ? g_edgeFixDbg != 0 : g_cfg.shadowEdgeFix != 0; }
IDirect3DPixelShader9* PostFxCompileGamePS(IDirect3DDevice9* dev, const std::string& src);
static IDirect3DPixelShader9* s_edgePS[2] = {};   // four taps (the game's ps 512c65b8), one tap (ps 20bceb43)
static IDirect3DDevice9* s_edgeDev = nullptr;   // shaders survive a Reset; a new device drops them (they were the old one's)
static bool s_edgeTried = false;
struct EdgeGuard {
    IDirect3DDevice9* d; bool set = false;
    explicit EdgeGuard(IDirect3DDevice9* dev) : d(dev) {
        if (!(s_curInfo.tags & kShadowMask) || !EdgeFixOn()) return;
        int k = s_curInfo.hash == 0x512c65b8u ? 0 : s_curInfo.hash == 0x20bceb43u ? 1 : -1;
        if (k < 0) return;
        if (s_edgeDev != d) { s_edgePS[0] = s_edgePS[1] = nullptr; s_edgeTried = false; s_edgeDev = d; }
        if (!s_edgeTried) {
            s_edgeTried = true;
            for (int j = 0; j < 2; ++j) {
                s_edgePS[j] = PostFxCompileGamePS(d, std::string("#define TAPS ") + (j ? "1" : "4") + "\n" + kEdgeMaskSrc);
                if (!s_edgePS[j]) Log("Lamp shadow edge fix: shader %d did not compile, fix off", j);
            }
        }
        if (!s_edgePS[k]) return;
        o_SetPS(d, s_edgePS[k]); set = true;
    }
    ~EdgeGuard() { if (set) o_SetPS(d, (IDirect3DPixelShader9*)s_curPs); }
};
// The BioDome lab's light (Oscorp, chapter 1). The lab is lit by one big teal lamp at its centre (the omni shadow
// shader 9403e270, reach 25 m). Its shadows come from the lab's own props only (the robot, desks, people): the walls
// around the lab are not drawn into its shadow views, so its light went on through them into the corridors around the
// lab, up to 25 m away: a teal wash on their floors and walls, brightest on the pillar and the floor along the wall
// where the Rhino is led past, with the robot's moving shadow in it. The lab itself reaches about 10.5 m from the
// lamp (measured from the corridors, through its windows); the nearest corridor floor is 12.8 m away and the Rhino
// corridor 15 m. The lamp is kept to its lab: its fade-out (the game's: full to 5 m, none at 25 m) is redrawn as full
// to 8 m and none at 13 m, so the lab keeps its light and the corridors keep only their own lamps.
int g_leakFixDbg = -1;                     // debug: -1 setting, 0 off, 1 on
static bool LeakFixOn() { return g_leakFixDbg >= 0 ? g_leakFixDbg != 0 : g_cfg.lightLeakFix != 0; }
struct LabLight {
    IDirect3DDevice9* d; bool set = false;
    explicit LabLight(IDirect3DDevice9* dev) : d(dev) {
        if (s_curInfo.hash != 0x9403e270u || s_fxTest == 11 || !LeakFixOn()) return;
        const float* col = s_psC[140];
        if (fabsf(col[0] - 2.509804f) > 0.01f || fabsf(col[1] - 8.862745f) > 0.01f || fabsf(col[2] - 10.f) > 0.01f) return;
        if (fabsf(s_vsC[4][3] - 93.528f) > 0.1f || fabsf(s_vsC[5][3] - 4.673f) > 0.1f || fabsf(s_vsC[6][3] - 26.395f) > 0.1f) return;
        if (fabsf(s_psC[139][0] + 0.05f) > 1e-4f || fabsf(s_psC[139][1] - 1.25f) > 1e-4f) return;   // the game's own fade-out
        float att[4] = {-0.2f, 2.6f, s_psC[139][2], s_psC[139][3]};   // 1 at 8 m, 0 at 13 m
        o_SetPSF(d, 139, att, 1); set = true;
    }
    ~LabLight() { if (set) o_SetPSF(d, 139, s_psC[139], 1); }
};
// Web Rush view. Holding Web Rush shows the world from inside Spider-Man's mask: a tinted mask with two eye holes
// (ps a7f37da9, texture 512x256) and the hex-patterned lenses in them, lit by a reflection cube map (ps e356b6e7).
// The game keeps that mesh about 1.9 m in front of the camera, sized for the game's own field of view at 16:9. With
// a wider field of view (the FOV setting, up to 120) or a wider screen its edges came into view: hard edges, light
// strips along the sides and bottom where the tint stopped, and the lenses shrunk into the middle of the picture.
// It is drawn with the game's own projection instead (the field of view the camera asked for: clip x and y scaled
// back), and on screens wider than 16:9 stretched across the width, so it covers the picture as it was made to.
// webRushOverlay=0 leaves it out.
int g_overlayDbg = -1;                     // debug: -1 setting, 0 off, 1 on
std::vector<std::pair<uint32_t, uint32_t>> g_ovDbgSet;   // debug: more draws (ps, vs) treated as screen effects
static bool IsOverlayDraw() {
    uint32_t ps = s_curInfo.hash;
    if ((ps == 0xa7f37da9u || ps == 0xe356b6e7u) && s_rsBlend && EyeDist() < 3.f) return true;
    for (auto& p : g_ovDbgSet) if (p.first == ps && p.second == s_curVsInfo.hash) return true;
    return false;
}
// Temporal SMAA's sub-pixel offset (postfx.cpp): every draw with a world camera (a perspective view near 0.1,
// far 800: the game's world and cutscene cameras; not the HUD's or the menus', not the shadow maps') is moved by a
// fraction of a pixel through its view-projection rows (clip x and y plus that much of clip w). The cameras drawn
// with are counted, so the resolve gets the frame's main camera (the most drawn) without the offset.
struct TsCam { float m[16]; int n; };
static TsCam s_tsCams[4]; static int s_tsCamN = 0;
static uint32_t s_tsCamGen = 1;                 // a new frame's list of cameras
bool ShadersWorldCamera(float* vp) {
    int best = -1;
    for (int i = 0; i < s_tsCamN; ++i) if (best < 0 || s_tsCams[i].n > s_tsCams[best].n) best = i;
    if (best >= 0) memcpy(vp, s_tsCams[best].m, 64);
    s_tsCamN = 0; ++s_tsCamGen;
    return best >= 0;
}
static bool JitterNow(float* jx, float* jy) {
    if ((g_cfg.aaMode != 7 && g_cfg.aaMode != 8) || s_dsAtlas) return false;
    float zn, zf;
    if (!ViewNearFar(&zn, &zf) || zn < 0.03f || zn > 1.f || zf < 150.f || zf > 1e5f) return false;
    static uint32_t ver = 0, gen = 0; static int cam = -1;
    if (ver != s_vpVer || gen != s_tsCamGen) {
        ver = s_vpVer; gen = s_tsCamGen;
        for (cam = 0; cam < s_tsCamN && memcmp(s_tsCams[cam].m, s_vsC[0], 64); ++cam) {}
        if (cam == s_tsCamN) {
            if (s_tsCamN < 4) { memcpy(s_tsCams[s_tsCamN].m, s_vsC[0], 64); s_tsCams[s_tsCamN++].n = 0; }
            else cam = -1;
        }
    }
    if (cam >= 0) ++s_tsCams[cam].n;
    return AaJitter(jx, jy);
}
static void PlainView(IDirect3DDevice9* d) { if (s_devJit) { s_devJit = false; o_SetVSF(d, 0, s_vsC[0], 2); } }
// Before a draw: the device's view rows as it needs them.
static bool TsJitter(IDirect3DDevice9* d) {
    float jx, jy;
    bool want = JitterNow(&jx, &jy);
    s_jitLast = want;
    if (!want) { PlainView(d); return false; }
    if (!s_devJit || jx != s_devJx || jy != s_devJy) {
        float r[8]; MoveRows(r, jx, jy);
        o_SetVSF(d, 0, r, 2); s_devJit = true; s_devJx = jx; s_devJy = jy;
    }
    return true;
}
// TAA's character mask (postfx.cpp): each draw with bones (a character) that the offset moved is drawn a second
// time into the mask, the same way (its own vertex shader and constants, so the same place and depth), with a pixel
// shader that writes 1, depth test "less or equal" against what the first drawing left and no depth write. Every
// state changed for it is put back.
IDirect3DSurface9* AaTaaMask(IDirect3DDevice9* dev, bool ps3, IDirect3DPixelShader9** ps);
extern bool g_taaMaskClear;
static std::unordered_map<void*, bool> s_vsIs3;
template <class F> static void TaaMaskAfter(IDirect3DDevice9* d, bool jittered, F draw) {
    if (!jittered || g_cfg.aaMode != 8 || !(s_curVsInfo.tags & kSkinned)) return;
    IDirect3DVertexShader9* vs = nullptr;
    d->GetVertexShader(&vs);
    if (!vs) return;
    bool ps3 = true;
    auto it = s_vsIs3.find(vs);
    if (it != s_vsIs3.end()) ps3 = it->second;
    else {
        UINT n = 0;
        if (SUCCEEDED(vs->GetFunction(nullptr, &n)) && n >= 4) {
            std::vector<DWORD> f(n / 4 + 1);
            if (SUCCEEDED(vs->GetFunction(f.data(), &n))) ps3 = (f[0] & 0xFFFF) >= 0x0300;
        }
        s_vsIs3[vs] = ps3;
    }
    vs->Release();
    IDirect3DPixelShader9* mps = nullptr;
    IDirect3DSurface9* mask = AaTaaMask(d, ps3, &mps);
    if (!mask) return;
    bool clear = g_taaMaskClear;
    IDirect3DSurface9* ds = nullptr;
    d->GetDepthStencilSurface(&ds);
    D3DSURFACE_DESC dd = {}, md = {};
    bool ok = ds && SUCCEEDED(ds->GetDesc(&dd)) && SUCCEEDED(mask->GetDesc(&md)) && dd.Width == md.Width && dd.Height == md.Height;
    if (ds) ds->Release();
    g_modDraw = true;
    IDirect3DSurface9* rt[4] = {};
    for (DWORD i = 0; i < 4; ++i) d->GetRenderTarget(i, &rt[i]);
    D3DVIEWPORT9 vp; d->GetViewport(&vp);
    RECT sr; d->GetScissorRect(&sr);
    IDirect3DPixelShader9* ps = nullptr; d->GetPixelShader(&ps);
    static const D3DRENDERSTATETYPE kRs[] = {D3DRS_COLORWRITEENABLE, D3DRS_ALPHABLENDENABLE, D3DRS_SEPARATEALPHABLENDENABLE, D3DRS_ZENABLE,
                                             D3DRS_ZWRITEENABLE, D3DRS_ZFUNC, D3DRS_STENCILENABLE, D3DRS_SRGBWRITEENABLE, D3DRS_FOGENABLE,
                                             D3DRS_SCISSORTESTENABLE};
    DWORD old[sizeof(kRs) / sizeof(kRs[0])];
    for (size_t i = 0; i < sizeof(kRs) / sizeof(kRs[0]); ++i) d->GetRenderState(kRs[i], &old[i]);
    d->SetRenderTarget(0, mask);
    for (DWORD i = 1; i < 4; ++i) d->SetRenderTarget(i, nullptr);
    if (clear) {                                   // the frame's first: the mask starts empty
        D3DVIEWPORT9 full = {0, 0, md.Width, md.Height, 0.f, 1.f};
        d->SetViewport(&full);
        d->SetRenderState(D3DRS_SCISSORTESTENABLE, FALSE);
        d->SetRenderState(D3DRS_COLORWRITEENABLE, 0xF);
        d->Clear(0, nullptr, D3DCLEAR_TARGET, 0, 1.f, 0);
        d->SetRenderState(D3DRS_SCISSORTESTENABLE, old[9]);
    }
    if (ok) {
        d->SetViewport(&vp);
        d->SetScissorRect(&sr);
        d->SetPixelShader(mps);
        d->SetRenderState(D3DRS_COLORWRITEENABLE, 0xF);
        d->SetRenderState(D3DRS_ALPHABLENDENABLE, FALSE);
        d->SetRenderState(D3DRS_SEPARATEALPHABLENDENABLE, FALSE);
        d->SetRenderState(D3DRS_ZENABLE, TRUE);
        d->SetRenderState(D3DRS_ZWRITEENABLE, FALSE);
        d->SetRenderState(D3DRS_ZFUNC, D3DCMP_LESSEQUAL);
        d->SetRenderState(D3DRS_STENCILENABLE, FALSE);
        d->SetRenderState(D3DRS_SRGBWRITEENABLE, FALSE);
        d->SetRenderState(D3DRS_FOGENABLE, FALSE);
        draw();
    }
    for (DWORD i = 0; i < 4; ++i) { d->SetRenderTarget(i, rt[i]); if (rt[i]) rt[i]->Release(); }
    d->SetViewport(&vp);
    d->SetScissorRect(&sr);
    d->SetPixelShader(ps);
    if (ps) ps->Release();
    for (size_t i = 0; i < sizeof(kRs) / sizeof(kRs[0]); ++i) d->SetRenderState(kRs[i], old[i]);
    g_modDraw = false;
}
static bool PictureView(IDirect3DDevice9* d) {      // drawing onto the whole picture, not into a smaller target (the maps)
    D3DVIEWPORT9 v;
    return SUCCEEDED(d->GetViewport(&v)) && (int)v.Width == g_bbW && (int)v.Height == g_bbH;
}
// The game's other screen effects, such as the red tint when Spider-Man is hit (ps da5b33d8, with a camera of its own,
// 1 m in front of it), cover a 16:9 screen (1.12 of its half width), so on a wider one they ended in a hard edge
// before its sides. A blended mesh at the camera that covers the 16:9 part whole is drawn across the picture's width.
static bool TintDraw(IDirect3DDevice9* d, float* k) {
    if (!s_rsBlend || !g_cfg.aspectFix || s_dv.count > 2048 || !(EyeDist() < 3.f)) return false;
    float a = CameraShape(), zn, zf, x0, x1, y0, y1;
    if (!(a > 16.f / 9.f * 1.005f) || !ViewNearFar(&zn, &zf) || (zf > 90.f && zf < 110.f)) return false;   // menus stay in the middle
    if (!PictureView(d) || !PieceNdcBox(d, &x0, &x1, &y0, &y1)) return false;
    float s = 16.f / 9.f / a, half = (x1 - x0) * 0.5f;
    if (half < s * 0.98f || half > 1.f || fabsf(x0 + x1) > 0.06f || y0 > -0.98f || y1 < 0.98f) return false;
    *k = 1.f / s;
    return true;
}
struct ScreenOverlay {
    IDirect3DDevice9* d; bool set = false, skip = false;
    explicit ScreenOverlay(IDirect3DDevice9* dev) : d(dev) {
        if (s_fxTest == 12) return;
        if (!IsOverlayDraw()) {
            float w, q[4];
            if (!TintDraw(d, &w)) return;
            for (int i = 0; i < 4; ++i) q[i] = s_vsC[0][i] * w;
            o_SetVSF(d, 0, q, 1); set = true;
            return;
        }
        if (s_fxTest == 13 || !g_cfg.webRushOverlay) { skip = true; return; }
        bool on = g_overlayDbg >= 0 ? g_overlayDbg != 0 : g_cfg.screenFxFit != 0;
        if (!on) return;
        float in = FovLastIn(), out = FovLastOut(), k = 1.f;
        if (in > 1.f && out > 1.f && in < 179.f && out < 179.f) k = tanf(out * 0.00872664626f) / tanf(in * 0.00872664626f);
        float a = CameraShape(), sx = a > 16.f / 9.f + 0.01f ? a / (16.f / 9.f) : 1.f;
        if (fabsf(k - 1.f) < 1e-4f && sx == 1.f) return;
        float r[8];
        for (int i = 0; i < 4; ++i) { r[i] = s_vsC[0][i] * k * sx; r[4 + i] = s_vsC[1][i] * k; }
        o_SetVSF(d, 0, r, 2); set = true;
    }
    ~ScreenOverlay() { if (set) { s_devJit = false; o_SetVSF(d, 0, s_vsC[0], 2); } }
};
// HUD at the screen's edges (ultrawide). The game lays its HUD out for 16:9 and draws it as a small 3D scene with
// its own camera (near 0.01, far 15.3; menus use far 100); on a wider screen it sits in the middle 16:9 part
// (AspectFix gives the cameras the screen's real shape). Each HUD piece is drawn from its own anchor (the draw's
// world origin): a piece whose anchor lies in the outer part of the 16:9 layout's width is moved out by the room at
// that side of it (clip x plus that much of clip w), so the corner and side pieces sit at the screen's edges and
// the pieces in the middle stay where they are.
int g_hudEdgeDbg = -1;                     // debug: -1 setting, 0 off, 1 on
float g_hudEdgeT = 0.35f;                  // pieces further out than this share of the 16:9 half width move
static bool HudEdgesOn() { return g_hudEdgeDbg >= 0 ? g_hudEdgeDbg != 0 : g_cfg.hudEdges != 0; }
// Text is drawn from vertex buffers the CPU cannot read back; a text draw goes where the last piece drawn from the
// same place (the same world matrix: its box, its icon) went, this frame or the one before.
struct WorldShift { uint32_t key; float sh; };
static std::vector<WorldShift> s_wsNow, s_wsPrev;
static void HudEdgesPresent() { s_wsPrev.swap(s_wsNow); s_wsNow.clear(); }
static bool WorldShiftFind(const std::vector<WorldShift>& v, uint32_t k, float* sh) {
    for (auto it = v.rbegin(); it != v.rend(); ++it) if (it->key == k) { *sh = it->sh; return true; }
    return false;
}
// Pieces that span the 16:9 screen are drawn as wide as the picture: the frozen view of the world behind the open
// phone (a quad with a picture-size texture, 1.02 of the 16:9 half width) and the frame around it (one flat colour,
// 1.27), and the black band behind the title of the pause menu and its pages (1.31).
static const uint32_t kFlatPs = 0xc0e2d41b;
static float FullWidthScale(IDirect3DDevice9* d, float s, bool hud) {
    if (s_dv.count > 64 || s_rsBlend) return 1.f;
    float x0, x1, y0, y1;
    if (!PieceNdcBox(d, &x0, &x1, &y0, &y1)) return 1.f;
    float half = (x1 - x0) * 0.5f;
    if (half < s * 0.98f) return 1.f;
    if (hud) {
        bool pic = s_curInfo.hash == kFlatPs;
        if (!pic && s_tex0) {
            D3DSURFACE_DESC t;
            pic = s_tex0->GetType() == D3DRTYPE_TEXTURE && SUCCEEDED(((IDirect3DTexture9*)s_tex0)->GetLevelDesc(0, &t)) && (int)t.Width == g_bbW && (int)t.Height == g_bbH;
        }
        return pic && PictureView(d) ? 1.f / s : 1.f;
    }
    if (half < s * 1.15f || half > 1.03f || fabsf(x0 + x1) > 0.04f) return 1.f;
    bool top = y0 > 0.4f && y1 > 0.98f, bottom = y1 < -0.4f && y0 < -0.98f;
    return (top || bottom) && PictureView(d) ? 1.04f / half : 1.f;
}
struct HudEdges {
    IDirect3DDevice9* d; bool set = false;
    explicit HudEdges(IDirect3DDevice9* dev) : d(dev) {
        if (s_fxTest == 14 || !g_cfg.aspectFix) return;
        float a = CameraShape();
        if (!(a > 16.f / 9.f * 1.005f)) return;
        float zn, zf, ox;
        if (!ViewNearFar(&zn, &zf) || zn > 0.05f) return;
        bool hud = zf > 10.f && zf < 20.f, menu = zf > 90.f && zf < 110.f;
        if (!hud && !menu) return;
        float s = 16.f / 9.f / a;                          // share of the screen's width the 16:9 layout covers
        float r[4], k = FullWidthScale(d, s, hud);
        if (k != 1.f) {
            for (int i = 0; i < 4; ++i) r[i] = s_vsC[0][i] * k;
            o_SetVSF(d, 0, r, 1); set = true;
            return;
        }
        if (!hud) return;
        // The middle stays. A piece past the layout's edge moves out as well: that is where the game parks what it
        // hides (the small phone: 1.35 of the 16:9 half width), and on a wider screen that place is on the screen.
        // With the setting off only those move.
        float from = (HudEdgesOn() ? g_hudEdgeT : 1.02f) * s;
        auto rule = [&](float x) { return fabsf(x) <= from ? 0.f : (x > 0.f ? 1.f : -1.f) * (1.f - s); };
        uint32_t wk = Fnv(s_vsC[4], 48);
        bool box; float sh;
        if (!PieceNdcX(d, &ox, &box)) return;
        if (box) { sh = rule(ox); if (s_wsNow.size() < 256) s_wsNow.push_back({wk, sh}); }
        else if (!WorldShiftFind(s_wsNow, wk, &sh) && !WorldShiftFind(s_wsPrev, wk, &sh)) sh = rule(ox);
        if (sh == 0.f) return;
        for (int i = 0; i < 4; ++i) r[i] = s_vsC[0][i] + sh * s_vsC[3][i];
        o_SetVSF(d, 0, r, 1); set = true;
    }
    ~HudEdges() { if (set) { s_devJit = false; o_SetVSF(d, 0, s_vsC[0], 2); } }
};
// The game's 2D draws (HUD_Quad: the button hints along the bottom of the phone and the loading screens, the text of
// the first screens; HUD_2D and HUD_2DMasked: their pictures, the saving icon) give their corners in pixels
// (D3DFVF_XYZRHW, which skips the vertex shader), worked out as if the picture were 16:9, so on a wider screen they were
// stretched sideways and spread out. There they are drawn with the corners as a plain position and a copy of the
// shader that puts them in the middle 16:9 part ("mov o0, v0" made v0 * c0 + c1). Their scissor goes along.
static const uint32_t k2dVs[3] = {0xd5d67bfc, 0x12840aa2, 0x384997d7};
struct Hud2D {
    std::vector<DWORD> code;
    IDirect3DVertexShader9* vs = nullptr; float share = 0.f; int w = 0, h = 0;
    DWORD fvf = 0; IDirect3DVertexDeclaration9* decl = nullptr;
};
static Hud2D s_2d[3];
static void Hud2DNote(uint32_t hash, const DWORD* fn, size_t len) {
    for (int i = 0; i < 3; ++i) if (hash == k2dVs[i]) { EnterCriticalSection(&s_cs); if (s_2d[i].code.empty()) s_2d[i].code.assign(fn, fn + len); LeaveCriticalSection(&s_cs); }
}
static bool Hud2DReady(IDirect3DDevice9* d, int i, float s, DWORD fvf) {
    Hud2D& t = s_2d[i];
    if (t.fvf != fvf) {                                    // the same corners, as a position the shader gets
        if (t.decl) { t.decl->Release(); t.decl = nullptr; }
        t.fvf = fvf;
        D3DVERTEXELEMENT9 el[8]; UINT n = 0; WORD off = 16;
        el[n++] = {0, 0, D3DDECLTYPE_FLOAT4, 0, D3DDECLUSAGE_POSITION, 0};
        if (fvf & D3DFVF_DIFFUSE) { el[n++] = {0, off, D3DDECLTYPE_D3DCOLOR, 0, D3DDECLUSAGE_COLOR, 0}; off += 4; }
        UINT tex = (fvf & D3DFVF_TEXCOUNT_MASK) >> D3DFVF_TEXCOUNT_SHIFT;
        for (UINT k = 0; k < tex && k < 4; ++k) { el[n++] = {0, off, D3DDECLTYPE_FLOAT2, 0, D3DDECLUSAGE_TEXCOORD, (BYTE)k}; off += 8; }
        el[n] = D3DDECL_END();
        // corners in pixels, a colour and up to four pairs of texture coordinates; anything else is left alone
        bool ok = (fvf & D3DFVF_POSITION_MASK) == D3DFVF_XYZRHW && !(fvf & ~(DWORD)(D3DFVF_POSITION_MASK | D3DFVF_DIFFUSE | D3DFVF_TEXCOUNT_MASK)) && tex <= 4;
        if (!ok || FAILED(d->CreateVertexDeclaration(el, &t.decl))) { t.decl = nullptr; Log("2D HUD draws (%08x): vertex format %lx not as expected, left as they are", k2dVs[i], fvf); }
    }
    if (!t.decl) return false;
    if (t.share == s && t.w == g_bbW && t.h == g_bbH) return t.vs != nullptr;
    if (t.vs) { t.vs->Release(); t.vs = nullptr; }
    t.share = s; t.w = g_bbW; t.h = g_bbH;
    std::vector<DWORD> c, o;
    EnterCriticalSection(&s_cs); c = t.code; LeaveCriticalSection(&s_cs);
    size_t at = 0;
    for (size_t k = 1; k + 2 < c.size() && !at; ++k) if (c[k] == 0x02000001 && c[k + 1] == 0xe00f0000 && c[k + 2] == 0x90e40000) at = k;
    if (!at || c[0] != 0xfffe0300) { Log("2D HUD shader %08x: not as expected, left as it is", k2dVs[i]); return false; }
    const float v[2][4] = {{2.f * s / (float)g_bbW, -2.f / (float)g_bbH, 1.f, 0.f}, {-s, 1.f, 0.f, 1.f}};
    o.push_back(c[0]);
    for (DWORD r = 0; r < 2; ++r) {                        // def c0 / c1
        DWORD f[4]; memcpy(f, v[r], 16);
        o.push_back(0x05000051); o.push_back(0xa00f0000 | r); o.insert(o.end(), f, f + 4);
    }
    o.insert(o.end(), c.begin() + 1, c.begin() + at);
    const DWORD in[8] = {0x03000005, 0x800f0000, 0x90e40000, 0xa0e40000,     // mul r0, v0, c0
                         0x03000002, 0xe00f0000, 0x80e40000, 0xa0e40001};    // add o0, r0, c1 (one constant an instruction)
    o.insert(o.end(), in, in + 8);
    o.insert(o.end(), c.begin() + at + 3, c.end());
    HRESULT hr = o_CreateVS(d, o.data(), &t.vs);
    if (FAILED(hr)) t.vs = nullptr;
    Log("2D HUD draws (%08x) go in the middle %.3f of the picture's width (0x%08lX)", k2dVs[i], s, hr);
    return t.vs != nullptr;
}
struct Hud2DFit {
    IDirect3DDevice9* d; IDirect3DVertexShader9* vs = nullptr; DWORD fvf = 0; bool set = false, cut = false; RECT sr = {};
    explicit Hud2DFit(IDirect3DDevice9* dev) : d(dev) {
        int i = 0;
        while (i < 3 && s_curVsInfo.hash != k2dVs[i]) ++i;
        if (i == 3 || !g_cfg.aspectFix) return;
        float a = WantedShape();                           // the first screens come before the cameras have it
        if (!(a > 16.f / 9.f * 1.005f) || !PictureView(d)) return;
        if (FAILED(d->GetFVF(&fvf)) || !Hud2DReady(d, i, 16.f / 9.f / a, fvf) || FAILED(d->GetVertexShader(&vs))) return;
        d->SetVertexDeclaration(s_2d[i].decl); o_SetVS(d, s_2d[i].vs); set = true;
        if (SUCCEEDED(d->GetScissorRect(&sr)) && (sr.left > 0 || sr.right < g_bbW)) {   // some are drawn inside a scissor of their own size
            float s = 16.f / 9.f / a, m = (float)g_bbW * 0.5f;
            RECT r = sr;
            r.left = std::max(0L, (LONG)floorf(m + ((float)sr.left - m) * s)); r.right = std::min((LONG)g_bbW, (LONG)ceilf(m + ((float)sr.right - m) * s));
            if (r.right > r.left) { d->SetScissorRect(&r); cut = true; }
        }
    }
    ~Hud2DFit() {
        if (cut) d->SetScissorRect(&sr);
        if (set) { d->SetFVF(fvf); o_SetVS(d, vs); }
        if (vs) vs->Release();
    }
};
static void BiasForDraw(IDirect3DDevice9* d);
static void CullForDraw(IDirect3DDevice9* d);
// The game's FXAA draw: the anti-aliasing setting decides what is drawn there (PostFxGameAa).
// Otherwise the first draw of a frame with a HUD or menu camera (a near plane under 0.05; the world's is 0.1) has the
// picture smoothed before it (PostFxAaBeforeUi).
static bool GameAaDraw(IDirect3DDevice9* d) {
    if (s_curInfo.tags & kFxaaPass) {
        static int n = 0;
        if (n < 3) { ++n; Log("Anti-aliasing: the game's FXAA draw (shader %08x)", s_curInfo.hash); }
        return PostFxGameAa(d);
    }
    float zn, zf;
    if (!g_aaDone && ViewNearFar(&zn, &zf) && zn < 0.05f && zf < 1000.f) PostFxAaBeforeUi(d);
    return false;
}

// ------------------------------------------------------------------ GPU profile of one frame (debug, dbgPerf + F11)
// Each change of render target in that frame gets a timestamp query, so the log shows the graphics card's time for
// every pass (its target, draws and pixel shaders), the mod's own passes included (labelled).
struct GpuSeg { IDirect3DQuery9* q; UINT w, h; int fmt; int draws; uint32_t ps[6]; int nps; const char* label; uint32_t tags; };
static std::vector<GpuSeg> s_gseg;
static std::vector<IDirect3DQuery9*> s_gq;
static IDirect3DQuery9 *s_gDisj = nullptr, *s_gFreq = nullptr;
static int s_gprof = 0;                      // 1 armed, 2 recording this frame
static void* s_gRT = nullptr;
static void GpuMark(IDirect3DDevice9* d, const char* label, IDirect3DSurface9* rt) {
    size_t i = s_gseg.size();
    if (i >= 1500) return;
    if (i >= s_gq.size()) { IDirect3DQuery9* q = nullptr; if (FAILED(d->CreateQuery(D3DQUERYTYPE_TIMESTAMP, &q)) || !q) return; s_gq.push_back(q); }
    GpuSeg g = {}; g.q = s_gq[i]; g.label = label;
    if (rt) { D3DSURFACE_DESC sd; if (SUCCEEDED(rt->GetDesc(&sd))) { g.w = sd.Width; g.h = sd.Height; g.fmt = (int)sd.Format; } }
    g.q->Issue(D3DISSUE_END);
    s_gseg.push_back(g);
}
static void GpuDraw(IDirect3DDevice9* d) {
    if (s_gprof != 2) return;
    IDirect3DSurface9* rt = nullptr;
    d->GetRenderTarget(0, &rt);
    if (rt != s_gRT || s_gseg.empty()) { s_gRT = rt; GpuMark(d, nullptr, rt); }
    if (rt) rt->Release();
    GpuSeg& g = s_gseg.back();
    ++g.draws; g.tags |= s_curInfo.tags;
    bool seen = false;
    for (int k = 0; k < g.nps; ++k) if (g.ps[k] == s_curInfo.hash) seen = true;
    if (!seen && g.nps < 6) g.ps[g.nps++] = s_curInfo.hash;
}
void GpuProfLabel(IDirect3DDevice9* d, const char* label) { if (s_gprof == 2) { GpuMark(d, label, nullptr); s_gRT = (void*)1; } }
// Debug (dbgPerf): the graphics card's time for every frame, from one Present to the next, read four frames later
// (no waiting). Frames over 12 ms are logged, to tell a slow graphics card from a stall on the CPU side.
void GpuFrameTimes(IDirect3DDevice9* d) {
    if (!g_cfg.dbgPerf) return;
    struct Slot { IDirect3DQuery9 *disj = nullptr, *freq = nullptr, *t0 = nullptr, *t1 = nullptr; bool used = false; DWORD tick = 0; };
    static Slot slot[4]; static int cur = 0; static bool failed = false; static int logged = 0;
    if (failed) return;
    // end the frame that began at the last Present
    Slot& s = slot[cur];
    if (s.used) { s.t1->Issue(D3DISSUE_END); s.freq->Issue(D3DISSUE_END); s.disj->Issue(D3DISSUE_END); }
    // read the oldest one
    int old = (cur + 1) & 3;
    Slot& o = slot[old];
    if (o.used) {
        UINT64 f = 0, a = 0, b = 0; BOOL dj = FALSE;
        if (o.disj->GetData(&dj, sizeof(dj), 0) == S_OK && o.freq->GetData(&f, sizeof(f), 0) == S_OK &&
            o.t0->GetData(&a, sizeof(a), 0) == S_OK && o.t1->GetData(&b, sizeof(b), 0) == S_OK && f && b > a) {
            double ms = (double)(b - a) * 1000.0 / (double)f;
            if (ms > 12.0 && logged < 600) { ++logged; Log("GPU frame %.1f ms (the frame presented %lu ms ago)%s", ms, GetTickCount() - o.tick, dj ? " (disjoint)" : ""); }
        }
        o.used = false;
    }
    // begin the next frame in that slot
    if (!o.disj) {
        if (FAILED(d->CreateQuery(D3DQUERYTYPE_TIMESTAMPDISJOINT, &o.disj)) || FAILED(d->CreateQuery(D3DQUERYTYPE_TIMESTAMPFREQ, &o.freq)) ||
            FAILED(d->CreateQuery(D3DQUERYTYPE_TIMESTAMP, &o.t0)) || FAILED(d->CreateQuery(D3DQUERYTYPE_TIMESTAMP, &o.t1))) { failed = true; Log("GPU frame times: no timestamp queries"); return; }
    }
    o.disj->Issue(D3DISSUE_BEGIN); o.t0->Issue(D3DISSUE_END); o.used = true; o.tick = GetTickCount();
    cur = old;
}

void GpuProfPresentStart(IDirect3DDevice9* d) { if (s_gprof == 2) GpuMark(d, "mod: work at Present (post-processing, menus, overlay)", nullptr); }
void GpuProfPresentEnd(IDirect3DDevice9* d) {
    if (s_gprof == 1) {
        if (!s_gDisj) d->CreateQuery(D3DQUERYTYPE_TIMESTAMPDISJOINT, &s_gDisj);
        if (!s_gFreq) d->CreateQuery(D3DQUERYTYPE_TIMESTAMPFREQ, &s_gFreq);
        if (!s_gDisj || !s_gFreq) { Log("GPU profile: no timestamp queries"); s_gprof = 0; return; }
        s_gseg.clear(); s_gRT = nullptr;
        s_gDisj->Issue(D3DISSUE_BEGIN);
        GpuMark(d, "frame start (the Present before)", nullptr);
        s_gprof = 2;
        return;
    }
    if (s_gprof != 2) return;
    GpuMark(d, "end", nullptr);
    s_gDisj->Issue(D3DISSUE_END);
    s_gFreq->Issue(D3DISSUE_END);
    s_gprof = 0;
    UINT64 freq = 0; BOOL disj = FALSE;
    DWORD t0 = GetTickCount();
    while (s_gFreq->GetData(&freq, sizeof(freq), D3DGETDATA_FLUSH) == S_FALSE && GetTickCount() - t0 < 500) {}
    while (s_gDisj->GetData(&disj, sizeof(disj), D3DGETDATA_FLUSH) == S_FALSE && GetTickCount() - t0 < 500) {}
    std::vector<UINT64> ts(s_gseg.size(), 0);
    for (size_t i = 0; i < s_gseg.size(); ++i)
        while (s_gseg[i].q->GetData(&ts[i], sizeof(UINT64), D3DGETDATA_FLUSH) == S_FALSE && GetTickCount() - t0 < 1000) {}
    if (!freq) { Log("GPU profile: no timestamp frequency"); return; }
    double total = (double)(ts.back() - ts.front()) * 1000.0 / (double)freq;
    Log("GPU profile: %zu passes, %.2f ms from the Present before to this one%s", s_gseg.size() - 1, total, disj ? " (disjoint: not reliable)" : "");
    for (size_t i = 0; i + 1 < s_gseg.size(); ++i) {
        const GpuSeg& g = s_gseg[i];
        double ms = (double)(ts[i + 1] - ts[i]) * 1000.0 / (double)freq;
        char b[300]; int n = snprintf(b, sizeof(b), "  %3zu %7.3f ms", i, ms);
        if (g.label) n += snprintf(b + n, sizeof(b) - n, " %s", g.label);
        else n += snprintf(b + n, sizeof(b) - n, " target %ux%u fmt %d, %d draws%s%s%s, ps", g.w, g.h, g.fmt, g.draws,
                           g.tags & kShadowParams69 ? " [lit]" : "", g.tags & (kGodRayGen | kGodRayApply) ? " [god rays]" : "", g.tags & kDofBlur ? " [dof]" : "");
        if (!g.label) for (int k = 0; k < g.nps; ++k) n += snprintf(b + n, sizeof(b) - n, " %08x", g.ps[k]);
        Log("%s", b);
    }
}
static void GpuKeys() {
    if (!g_cfg.dbgPerf) return;
    static bool f11 = false;
    bool k = (GetAsyncKeyState(VK_F11) & 0x8000) != 0;
    if (k && !f11 && !s_gprof) { s_gprof = 1; Log("GPU profile requested"); }
    f11 = k;
    static bool f9 = false;
    k = (GetAsyncKeyState(VK_F9) & 0x8000) != 0;
    if (k && !f9) {   // read the settings file again: anything that applies at once does
        extern void PatchesUpdate();
        SettingsLoad(); PatchesUpdate();
        extern float g_shSplitDbg[4];
        extern void DbgPokesRead(); DbgPokesRead();
        wchar_t v[64]; std::wstring ini = g_modDir + L"ASMReborn.ini";
        for (int i = 0; i < 4; ++i) g_shSplitDbg[i] = 0.f;
        if (GetPrivateProfileStringW(L"Debug", L"dbgSplits", L"", v, 64, ini.c_str())) swscanf(v, L"%f,%f,%f,%f", &g_shSplitDbg[0], &g_shSplitDbg[1], &g_shSplitDbg[2], &g_shSplitDbg[3]);
        Log("Settings read again (debug, F9)");
    }
    f9 = k;
    static bool f10 = false;
    k = (GetAsyncKeyState(VK_F10) & 0x8000) != 0;
    if (k && !f10) { g_keepUnused = !g_keepUnused; Log("Unused passes (debug): %s", g_keepUnused ? "drawn, as the game does" : "left out"); }
    f10 = k;
}
// Every draw of the game's.
template <class F> static HRESULT GameDraw(IDirect3DDevice9* d, F draw) {
    PerfScope pm(PF_DRAWMOD);
    if (s_dsAtlas && !(s_shLog | s_gprof | s_flLog) && !g_cfg.dbgFxKeys) {     // into the shadow map: only these three matter
        PlainView(d); BiasForDraw(d); CullForDraw(d);
        PerfScope pd(PF_DRAW);
        return draw();
    }
    if (GameAaDraw(d)) return D3D_OK;
    NoteDraw(); CharNote(); BiasForDraw(d); CullForDraw(d); ShadowLogDraw(); LightLogDraw(d); FlareLogDraw(d);
    if (FlareSkip() || GodRaySkip() || ShaftSkip() || BokehSkip()) return D3D_OK;
    GpuDraw(d);
    ShadowJit j(d); EdgeGuard eg(d); LabLight ll(d);
    bool moved = TsJitter(d);
    ScreenOverlay so(d); HudEdges he(d); Hud2DFit h2(d); BokehOff g(d); GodRaysOff gr(d); GodRayApplyOff ga(d); LookOff lo(d); AoLight ao(d); FxTest x(d);
    if (x.skip || so.skip) return D3D_OK;
    HRESULT hr;
    { PerfScope pd(PF_DRAW); hr = draw(); }
    LightDumpAfter(d, draw);
    TaaMaskAfter(d, moved, draw);
    return hr;
}
static HRESULT WINAPI Hk_DrawP(IDirect3DDevice9* d, D3DPRIMITIVETYPE t, UINT a, UINT b) {
    if (g_modDraw) return o_DrawP(d, t, a, b);
    s_dv = {1, a, PrimVerts(t, b), nullptr, 0};
    return GameDraw(d, [&] { return o_DrawP(d, t, a, b); });
}
static HRESULT WINAPI Hk_DrawIP(IDirect3DDevice9* d, D3DPRIMITIVETYPE t, INT a, UINT b, UINT c, UINT e, UINT f) {
    if (g_modDraw) return o_DrawIP(d, t, a, b, c, e, f);
    s_dv = {2, (UINT)(a + (INT)b), c, nullptr, 0};
    return GameDraw(d, [&] { return o_DrawIP(d, t, a, b, c, e, f); });
}
static HRESULT WINAPI Hk_DrawPUP(IDirect3DDevice9* d, D3DPRIMITIVETYPE t, UINT a, const void* b, UINT c) {
    if (g_modDraw) return o_DrawPUP(d, t, a, b, c);
    s_dv = {3, 0, PrimVerts(t, a), b, c};
    return GameDraw(d, [&] { return o_DrawPUP(d, t, a, b, c); });
}
static DWORD ScaleBias(DWORD v, bool slope, bool skinned);
static DWORD s_rawCull = D3DCULL_CCW;       // the cull mode the game asked for
static bool s_cullForced = false;           // none is set instead (CullForDraw)
static bool s_biasSkinned = false;          // the slope bias last sent was the characters' amount
static HRESULT WINAPI Hk_SetRS(IDirect3DDevice9* d, D3DRENDERSTATETYPE s, DWORD v) {
    if (g_modDraw) return o_SetRS(d, s, v);
    if (s == D3DRS_CULLMODE) { s_rawCull = v; if (s_cullForced) return D3D_OK; }
    if (s == D3DRS_DEPTHBIAS) s_rawConst = v;
    else if (s == D3DRS_ALPHABLENDENABLE) s_rsBlend = v;
    else if (s == D3DRS_SRCBLEND) s_rsSrc = v;
    else if (s == D3DRS_DESTBLEND) s_rsDst = v;
    else if (s == D3DRS_ZWRITEENABLE) s_rsZWrite = v;
    if (s == D3DRS_SLOPESCALEDEPTHBIAS) s_rawSlope = v;
    if (s == D3DRS_DEPTHBIAS || s == D3DRS_SLOPESCALEDEPTHBIAS) v = ScaleBias(v, s == D3DRS_SLOPESCALEDEPTHBIAS, s_biasSkinned);
    if (g_cfg.dbgFxKeys && (s == D3DRS_DEPTHBIAS || s == D3DRS_SLOPESCALEDEPTHBIAS)) {
        static int n = 0;
        float f; memcpy(&f, &v, 4);
        if (n < 60) { ++n; Log("Render state %s = %g", s == D3DRS_DEPTHBIAS ? "depth bias" : "slope bias", f); }
    }
    return o_SetRS(d, s, v);
}
static DWORD ScaleBias(DWORD v, bool slope, bool skinned) {
    // Only the shadow passes set a depth bias (sun: slope -0.5, const -2.5e-6; other lights: -2, -2.4e-7). The slope
    // part is counted per shadow-map texel, so a bigger map (and a widened light box) shrinks it in world terms.
    // Characters (skinned meshes) get the amount the game was tuned for at a 2048 map: with less, faces and clothes
    // shadow themselves where the light only grazes them (small hard-edged patches and streaks, 1.07). The level
    // itself gets what the game gives it at the shadow resolution you chose (the widened boxes and the doubled map
    // only make its texels smaller, so those are made up for): with the characters' amount, the lab lights reached
    // under the corridor walls by the BioDome lab and lit a thin teal line along their foot (1.09).
    // The constant part is a plain depth offset that does not depend on the map size: scaling it too (1.09) pushed
    // the lab lights' depth test far enough to see through walls (the robot's shadow on the corridor outside the lab).
    int st = s_biasStep;
    float k = 1.f;
    if (st != 5 && (slope || st == 6)) {
        if (slope) k = kBiasK[st];
        int sz = GameShadowSize();
        if (g_cfg.shadowBiasFix && sz > 2048 && sz <= 16384) {
            int chosen = g_cfg.shadowRes;
            if (chosen != 1024 && chosen != 2048 && chosen != 4096 && chosen != 8192) chosen = sz;
            k *= (skinned || st >= 6) ? sz / 2048.f : (float)sz / (float)std::max(std::min(chosen, sz), 2048);
        }
        k *= s_boxK;   // a widened light box has smaller texels again
    }
    if (k != 1.f) { float f; memcpy(&f, &v, 4); f *= k; memcpy(&v, &f, 4); }
    return v;
}
static void ReapplyBias(IDirect3DDevice9* d) {
    // the game only sets the bias when its own value changes; when the box (and so the scale) changes, send it again
    if (o_SetRS) { o_SetRS(d, D3DRS_SLOPESCALEDEPTHBIAS, ScaleBias(s_rawSlope, true, s_biasSkinned)); o_SetRS(d, D3DRS_DEPTHBIAS, ScaleBias(s_rawConst, false, s_biasSkinned)); }
}
// Each draw into the shadow map: characters and the level get different slope biases (ScaleBias).
static void BiasForDraw(IDirect3DDevice9* d) {
    if (!s_dsAtlas || !o_SetRS) return;
    bool sk = (s_curVsInfo.tags & kSkinned) != 0;
    if (sk == s_biasSkinned) return;
    s_biasSkinned = sk;
    o_SetRS(d, D3DRS_SLOPESCALEDEPTHBIAS, ScaleBias(s_rawSlope, true, sk));
}
// The game leaves the far side of every surface out of the shadow map, as it does on screen. Walls, roofs and signs
// that only have the one side you see then cast nothing when the sun is behind them, and the ground in front of them
// is lit through them. The sun's cascades (slope bias -0.5; the other lights use -2) take both sides instead.
static void CullForDraw(IDirect3DDevice9* d) {
    bool want = false;
    if (s_dsAtlas && g_cfg.shadowTwoSided) { float f; memcpy(&f, &s_rawSlope, 4); want = f < 0.f && f > -1.f; }
    if (want == s_cullForced || !o_SetRS) return;
    s_cullForced = want;
    o_SetRS(d, D3DRS_CULLMODE, want ? (DWORD)D3DCULL_NONE : s_rawCull);
}
static HRESULT WINAPI Hk_SetPSB(IDirect3DDevice9* d, UINT start, const BOOL* b, UINT n) {
    if (g_modDraw) return o_SetPSB(d, start, b, n);
    if (b) for (UINT i = 0; i < n && start + i < 16; ++i) s_psB[start + i] = b[i];
    return o_SetPSB(d, start, b, n);
}

void ShadersInstall(IDirect3DDevice9* dev) {
    static bool once = false;
    if (once) return;
    once = true;
    InitializeCriticalSection(&s_cs);
    InitializeCriticalSection(&s_texCs);
    ButtonsLoad();
    TexHooksInstall(dev);
    void* p;
    if ((p = VtableHook(dev, 106, (void*)&Hk_CreatePS))) o_CreatePS = (CreatePS_t)p;
    if ((p = VtableHook(dev, 107, (void*)&Hk_SetPS))) o_SetPS = (SetPS_t)p;
    if ((p = VtableHook(dev, 113, (void*)&Hk_SetPSB))) o_SetPSB = (SetPSB_t)p;
    if ((p = VtableHook(dev, 81, (void*)&Hk_DrawP))) o_DrawP = (DrawP_t)p;
    if ((p = VtableHook(dev, 82, (void*)&Hk_DrawIP))) o_DrawIP = (DrawIP_t)p;
    if ((p = VtableHook(dev, 83, (void*)&Hk_DrawPUP))) o_DrawPUP = (DrawPUP_t)p;
    if ((p = VtableHook(dev, 109, (void*)&Hk_SetPSF))) o_SetPSF = (SetPSF_t)p;   // shadow smoothing, debug
    if ((p = VtableHook(dev, 57, (void*)&Hk_SetRS))) o_SetRS = (SetRS_t)p;       // shadow bias
    if ((p = VtableHook(dev, 39, (void*)&Hk_SetDS))) o_SetDS = (SetDS_t)p;       // full light boxes
    if ((p = VtableHook(dev, 47, (void*)&Hk_SetVP))) o_SetVP = (SetVP_t)p;
    if ((p = VtableHook(dev, 43, (void*)&Hk_Clear))) o_Clear = (Clear_t)p;
    if ((p = VtableHook(dev, 75, (void*)&Hk_SetSR))) o_SetSR = (SetSR_t)p;
    if ((p = VtableHook(dev, 94, (void*)&Hk_SetVSF))) o_SetVSF = (SetVSF_t)p;   // area light shadows, debug
    if (g_cfg.dbgFxKeys) Log("Debug lighting test keys on (F10, F11)");
    // lens flares: which particle draw uses which texture
    if ((p = VtableHook(dev, 91, (void*)&Hk_CreateVS))) o_CreateVS = (CreateVS_t)p;
    if ((p = VtableHook(dev, 92, (void*)&Hk_SetVS))) o_SetVS = (SetVS_t)p;
    if ((p = VtableHook(dev, 65, (void*)&Hk_SetTex))) o_SetTex = (SetTex_t)p;
    if (g_cfg.dbgShaderDump) Log("Shaders: catalogue and depth of field counts on (dbgShaderDump)");
}
