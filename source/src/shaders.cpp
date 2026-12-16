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
struct ShaderInfo { uint32_t hash = 0, len = 0; uint32_t tags = 0; int dofBool = -1, bokehBool = -1, ssaoBool = -1; uint32_t shadowBools = 0, sunShadowBools = 0; };
enum : uint32_t { kDofBlur = 1, kDofMix = 2, kShadowMask = 4, kAlphaRef79 = 8, kShadowParams69 = 16, kShadowOffsets = 32, kUsesC65 = 64, kBorderTol = 128, kScatterBox = 256 };

static CRITICAL_SECTION s_cs;
static std::unordered_map<void*, ShaderInfo> s_ps;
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
    for (auto& c : k) {
        if (c.name.find("DOF") != std::string::npos) s.tags |= kDofBlur;
        if (c.name == "bDepthOfField" && c.set == 0) { s.tags |= kDofMix; s.dofBool = c.reg; }
        if (c.name == "bBokeh" && c.set == 0) s.bokehBool = c.reg;
        if (c.name == "bSSAO" && c.set == 0 && c.reg < 16) s.ssaoBool = c.reg;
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
        if (c.set == 2 && c.reg <= 69 && c.reg + (c.count ? c.count : 1) > 65) s.tags |= kUsesC65;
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
// 4 SSAO and all shadows), F11 scales the shadow pass's depth bias (x1, x2, x4, x8, x0.5).
static int s_fxTest = 0, s_biasStep = 0, s_arefStep = 0, s_pcfStep = 0;
static const float kPcfK[3] = {1.f, 0.5f, 0.25f};   // shadow map size the shaders are told: wider filter taps
static const float kArefMin[4] = {0.f, 0.35f, 0.5f, 0.65f};
static const float kBiasK[6] = {1.f, 2.f, 4.f, 8.f, 0.5f, 1.f};   // 5: the game's own bias (size fix off)
static ShaderInfo s_curInfo;
// Debug sweep (dbgFxKeys + F8): consecutive frames, each with one of these, so the same pose can be compared.
struct SweepStep { int fx, pcf, bias; const char* name; };
static const SweepStep kSweep[] = {
    {0, 0, 0, "normal"}, {0, 0, 5, "game's shadow bias (fix off)"}, {2, 0, 0, "sun shadows off"}, {0, 0, 0, "normal"},
    {0, 0, 5, "game's shadow bias (fix off)"}, {1, 0, 0, "SSAO off"}, {0, 0, 0, "normal"},
    {0, 0, 5, "game's shadow bias (fix off)"}, {0, 0, 1, "shadow bias x2 more"}, {0, 0, 0, "normal again"}};
int FxSweepCount() { return (int)(sizeof(kSweep) / sizeof(kSweep[0])); }
const char* FxSweepSet(int i) {
    if (i < 0 || i >= FxSweepCount()) { s_fxTest = 0; s_pcfStep = 0; s_biasStep = 0; return "done"; }
    s_fxTest = kSweep[i].fx; s_pcfStep = kSweep[i].pcf; s_biasStep = kSweep[i].bias;
    return kSweep[i].name;
}
static IDirect3DPixelShader9* s_curMix = nullptr;   // the current pixel shader is a final mix (has bBokeh)
static int s_curBokehReg = -1;
static void NoteDraw() {
    if (!g_cfg.dbgShaderDump || !s_curPs) return;
    auto it = s_ps.find(s_curPs);
    if (it == s_ps.end() || !(it->second.tags & kDofMix)) return;
    ++s_mixDraws;
    if (it->second.dofBool >= 0 && s_psB[it->second.dofBool]) ++s_dofOn;
    if (it->second.bokehBool >= 0 && s_psB[it->second.bokehBool]) ++s_bokehOn;
    memcpy(s_focal, s_psC[136], 16); memcpy(s_zbuf, s_psC[137], 16);
}
// ------------------------------------------------------------------ shadow edge smoothing
// Every shadow lookup (the lit materials' four hardware-filtered taps and the screen-space shadow passes) goes
// through the shadow map sections' scale and offset (c65..c68). With TAA on, the offsets are moved by a different
// sub-texel amount each frame (an R2 sequence over a square shadowAAWidth texels wide), so the stair-steps of the
// shadow map land on different pixels each frame and TAA averages them into a smooth edge. Only draws whose shader
// reads the section offsets get the moved copy, for that draw only.
static float s_jx = 0.f, s_jy = 0.f;       // this frame's offset in shadow-map texels
static uint32_t s_jitFrame = 1;
float g_shadowAAWidthDbg = -1.f;           // debug override of the width (F2), < 0: setting
static float ShadowAAWidth() {
    if (g_shadowAAWidthDbg >= 0.f) return g_shadowAAWidthDbg;
    return (g_cfg.shadowAA && g_cfg.taa && g_cfg.pfxEnabled) ? g_cfg.shadowAAWidth : 0.f;
}
static void ShadowJitterFrame() {
    ++s_jitFrame;
    float w = ShadowAAWidth();
    uint32_t n = s_jitFrame % 64u;
    float a = 0.5f + n * 0.7548776662f, b = 0.5f + n * 0.5698402910f;
    s_jx = w > 0.f ? (a - floorf(a) - 0.5f) * w : 0.f;
    s_jy = w > 0.f ? (b - floorf(b) - 0.5f) * w : 0.f;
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
    } else if (s_shLog == 1) s_shLog = 2;
}
typedef HRESULT (WINAPI* SetVSF_t)(IDirect3DDevice9*, UINT, const float*, UINT);
static SetVSF_t o_SetVSF;
static HRESULT WINAPI Hk_SetVSF(IDirect3DDevice9* d, UINT start, const float* f, UINT n) {
    if (f) for (UINT i = 0; i < n && start + i < 256; ++i) memcpy(s_vsC[start + i], f + i * 4, 16);
    return o_SetVSF(d, start, f, n);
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
    s_dsAtlas = false;
    if (ds) { D3DSURFACE_DESC dd; if (SUCCEEDED(ds->GetDesc(&dd))) { int S = GameShadowSize(); s_dsAtlas = S > 0 && (int)dd.Width == S && (int)dd.Height == S; } }
    return o_SetDS(d, ds);
}
static HRESULT WINAPI Hk_SetVP(IDirect3DDevice9* d, const D3DVIEWPORT9* vp) {
    if (s_shLog == 2 && vp && s_dsAtlas) Log("  shadow viewport %lu %lu %lu x %lu", vp->X, vp->Y, vp->Width, vp->Height);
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
    if (s_vpBig && s_dsAtlas && n == 1 && r && (DWORD)r->x1 == s_vpOrig.X && (DWORD)r->y1 == s_vpOrig.Y &&
        (DWORD)(r->x2 - r->x1) == s_vpOrig.Width && (DWORD)(r->y2 - r->y1) == s_vpOrig.Height) {
        UINT q = (UINT)GameShadowSize() / 2;
        D3DRECT b = {r->x1, r->y1, r->x1 + (LONG)q, r->y1 + (LONG)q};
        return o_Clear(d, 1, &b, f, c, z, st);
    }
    return o_Clear(d, n, r, f, c, z, st);
}
static HRESULT WINAPI Hk_SetSR(IDirect3DDevice9* d, const RECT* r) {
    if (r && s_dsAtlas && ShadowFullBoxes()) {
        UINT q = BoxQuarter(r->left, r->top, r->right - r->left, r->bottom - r->top);
        if (q) { RECT b = {r->left, r->top, r->left + (LONG)q, r->top + (LONG)q}; return o_SetSR(d, &b); }
    }
    return o_SetSR(d, r);
}

static void FxKeys() {
    if (!g_cfg.dbgFxKeys) return;
    static bool f10 = false, f11 = false;
    bool k10 = (GetAsyncKeyState(VK_F10) & 0x8000) != 0, k11 = (GetAsyncKeyState(VK_F11) & 0x8000) != 0;
    if (k10 && !f10) {
        static const char* n[] = {"normal", "SSAO off", "sun shadows off", "all shadows off", "SSAO and all shadows off"};
        s_fxTest = (s_fxTest + 1) % 5; Log("Debug lighting test: %s", n[s_fxTest]);
    }
    if (k11 && !f11) { s_biasStep = (s_biasStep + 1) % 6; Log("Debug shadow depth bias x%.1f%s", kBiasK[s_biasStep], s_biasStep == 5 ? " (game's own, size fix off)" : ""); }
    extern bool g_taaNoReject;
    static bool f6 = false;
    bool k6 = (GetAsyncKeyState(VK_F6) & 0x8000) != 0;
    if (k6 && !f6) { g_taaNoReject = !g_taaNoReject; Log("Debug TAA moving-object check %s", g_taaNoReject ? "off" : "on"); }
    f6 = k6;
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
    if (k2 && !f2 && (GetAsyncKeyState(VK_CONTROL) & 0x8000)) {
        static const char* n[] = {"settings", "game's own", "four taps (strength kept)", "four taps, full strength", "four taps, full light boxes"};
        g_shFixDbg = (g_shFixDbg + 1) % 5;
        Log("Debug shadow fix: %s", n[g_shFixDbg]);
    } else if (k2 && !f2) {
        static const float w[] = {-1.f, 0.f, 1.f, 1.5f, 2.f, 3.f}; static int i = 0;
        i = (i + 1) % 6; g_shadowAAWidthDbg = w[i];
        Log("Debug shadow smoothing width %s%.1f", w[i] < 0 ? "setting " : "", w[i] < 0 ? ShadowAAWidth() : w[i]);
    }
    f3 = k3; f2 = k2;
    f10 = k10; f11 = k11; f7 = k7;
}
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

// ------------------------------------------------------------------ device hooks
static HRESULT WINAPI Hk_CreatePS(IDirect3DDevice9* d, const DWORD* fn, IDirect3DPixelShader9** out) {
    HRESULT hr = o_CreatePS(d, fn, out);
    if (SUCCEEDED(hr) && out && *out) {
        ShaderInfo s = Describe(fn, true);
        EnterCriticalSection(&s_cs);
        s_ps[*out] = s;
        LeaveCriticalSection(&s_cs);
    }
    return hr;
}
static HRESULT WINAPI Hk_CreateVS(IDirect3DDevice9* d, const DWORD* fn, IDirect3DVertexShader9** out) {
    HRESULT hr = o_CreateVS(d, fn, out);
    if (SUCCEEDED(hr) && out && *out && g_cfg.dbgShaderDump) Describe(fn, false);
    return hr;
}
static HRESULT WINAPI Hk_SetPS(IDirect3DDevice9* d, IDirect3DPixelShader9* ps) {
    s_curPs = ps;
    s_curMix = nullptr; s_curBokehReg = -1; s_curInfo = ShaderInfo();
    if (ps) {
        EnterCriticalSection(&s_cs);
        auto it = s_ps.find(ps);
        if (it != s_ps.end()) {
            if (it->second.bokehBool >= 0 && it->second.bokehBool < 16) { s_curMix = ps; s_curBokehReg = it->second.bokehBool; }
            s_curInfo = it->second;
        }
        LeaveCriticalSection(&s_cs);
    }
    NoteBind(ps);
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
    if (f) for (UINT i = 0; i < n && start + i < 160; ++i) memcpy(s_psC[start + i], f + i * 4, 16);
    if (g_cfg.dbgFxKeys && f && start <= 79 && start + n > 79) {
        const float* a = f + (79 - start) * 4;
        static float seen[16]; static int ns = 0;
        bool known = false;
        for (int i = 0; i < ns; ++i) if (seen[i] == a[0]) known = true;
        if (!known && ns < 16) { seen[ns++] = a[0]; Log("Alpha cut-out value (c79) %g %g %g %g with shader %08x", a[0], a[1], a[2], a[3], s_curInfo.hash); }
    }
    return o_SetPSF(d, start, f, n);
}
static HRESULT WINAPI Hk_DrawP(IDirect3DDevice9* d, D3DPRIMITIVETYPE t, UINT a, UINT b) { NoteDraw(); ShadowLogDraw(); ShadowJit j(d); BokehOff g(d); FxTest x(d); if (x.skip) return D3D_OK; return o_DrawP(d, t, a, b); }
static HRESULT WINAPI Hk_DrawIP(IDirect3DDevice9* d, D3DPRIMITIVETYPE t, INT a, UINT b, UINT c, UINT e, UINT f) { NoteDraw(); ShadowLogDraw(); ShadowJit j(d); BokehOff g(d); FxTest x(d); if (x.skip) return D3D_OK; return o_DrawIP(d, t, a, b, c, e, f); }
static HRESULT WINAPI Hk_DrawPUP(IDirect3DDevice9* d, D3DPRIMITIVETYPE t, UINT a, const void* b, UINT c) { NoteDraw(); ShadowLogDraw(); ShadowJit j(d); BokehOff g(d); FxTest x(d); if (x.skip) return D3D_OK; return o_DrawPUP(d, t, a, b, c); }
typedef HRESULT (WINAPI* SetRS_t)(IDirect3DDevice9*, D3DRENDERSTATETYPE, DWORD);
static SetRS_t o_SetRS;
static DWORD ScaleBias(DWORD v);
static HRESULT WINAPI Hk_SetRS(IDirect3DDevice9* d, D3DRENDERSTATETYPE s, DWORD v) {
    if (s == D3DRS_DEPTHBIAS) s_rawConst = v;
    if (s == D3DRS_SLOPESCALEDEPTHBIAS) s_rawSlope = v;
    if (s == D3DRS_DEPTHBIAS || s == D3DRS_SLOPESCALEDEPTHBIAS) v = ScaleBias(v);
    if (g_cfg.dbgFxKeys && (s == D3DRS_DEPTHBIAS || s == D3DRS_SLOPESCALEDEPTHBIAS)) {
        static int n = 0;
        float f; memcpy(&f, &v, 4);
        if (n < 60) { ++n; Log("Render state %s = %g", s == D3DRS_DEPTHBIAS ? "depth bias" : "slope bias", f); }
    }
    return o_SetRS(d, s, v);
}
static DWORD ScaleBias(DWORD v) {
    {
        // Only the shadow passes set a depth bias (sun: slope -0.5, const -2.5e-6; other lights: -2, -2.4e-7). The
        // game tuned it for a 1024-2048 shadow map: the slope part is counted in shadow-map texels, so a bigger map
        // shrinks it in world terms (x4 at 8192) and faces and clothes start shadowing themselves near the edge of the
        // light (small hard-edged patches and streaks). Scaling the bias with the map keeps the game's own amount.
        float k = s_biasStep ? kBiasK[s_biasStep] : 1.f;
        if (g_cfg.shadowBiasFix && s_biasStep != 5) { int sz = GameShadowSize(); if (sz > 2048 && sz <= 16384) k *= sz / 2048.f; }
        // a widened light box has smaller texels again: the same in world terms means as much more bias
        k *= s_boxK;
        if (k != 1.f) { float f; memcpy(&f, &v, 4); f *= k; memcpy(&v, &f, 4); }
    }
    return v;
}
static void ReapplyBias(IDirect3DDevice9* d) {
    // the game only sets the bias when its own value changes; when the box (and so the scale) changes, send it again
    if (o_SetRS) { o_SetRS(d, D3DRS_SLOPESCALEDEPTHBIAS, ScaleBias(s_rawSlope)); o_SetRS(d, D3DRS_DEPTHBIAS, ScaleBias(s_rawConst)); }
}
static HRESULT WINAPI Hk_SetPSB(IDirect3DDevice9* d, UINT start, const BOOL* b, UINT n) {
    if (b) for (UINT i = 0; i < n && start + i < 16; ++i) s_psB[start + i] = b[i];
    return o_SetPSB(d, start, b, n);
}

void ShadersInstall(IDirect3DDevice9* dev) {
    static bool once = false;
    if (once) return;
    once = true;
    InitializeCriticalSection(&s_cs);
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
    if (g_cfg.dbgFxKeys) {
        if ((p = VtableHook(dev, 94, (void*)&Hk_SetVSF))) o_SetVSF = (SetVSF_t)p;
        Log("Debug lighting test keys on (F10, F11)");
    }
    if (g_cfg.dbgShaderDump) {
        if ((p = VtableHook(dev, 91, (void*)&Hk_CreateVS))) o_CreateVS = (CreateVS_t)p;
        Log("Shaders: catalogue and depth of field counts on (dbgShaderDump)");
    }
}
