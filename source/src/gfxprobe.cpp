// Textures the game creates are noted for the lens flare test (always). With [Debug] dbgGfxProbe=1, also a record of what the game creates on the graphics device, for
// finding the shadow maps, the depth buffer and the full-screen passes (FXAA, HUD) that shadow and LOD changes hook into.
//  - every distinct texture / render target / depth surface (size, format, usage) with the Game.exe address
//    that asked for it, in ASMReborn.log;
//  - every shader the game compiles at run time (it builds its HLSL with D3DCompiler_43): the source, entry
//    point and target, appended to ASMReborn\shaders.txt (first 40 MB).
#include "common.h"
#include "MinHook.h"
#include <set>
#include <tuple>

typedef HRESULT (WINAPI* CreateTexture_t)(IDirect3DDevice9*, UINT, UINT, UINT, DWORD, D3DFORMAT, D3DPOOL, IDirect3DTexture9**, HANDLE*);
typedef HRESULT (WINAPI* CreateRT_t)(IDirect3DDevice9*, UINT, UINT, D3DFORMAT, D3DMULTISAMPLE_TYPE, DWORD, BOOL, IDirect3DSurface9**, HANDLE*);
typedef HRESULT (WINAPI* CreateDS_t)(IDirect3DDevice9*, UINT, UINT, D3DFORMAT, D3DMULTISAMPLE_TYPE, DWORD, BOOL, IDirect3DSurface9**, HANDLE*);
static CreateTexture_t o_CreateTexture;
static CreateRT_t o_CreateRT;
static CreateDS_t o_CreateDS;
static CRITICAL_SECTION s_cs;
static std::set<std::tuple<UINT, UINT, int, DWORD, int, uintptr_t>> s_seen;

static void InitCs() { static bool i = false; if (!i) { i = true; InitializeCriticalSection(&s_cs); } }

static void Note(const char* what, UINT w, UINT h, D3DFORMAT f, DWORD usage, int pool, UINT levels, void* ret) {
    EnterCriticalSection(&s_cs);
    bool fresh = s_seen.size() < 600 && s_seen.insert(std::make_tuple(w, h, (int)f, usage, pool, (uintptr_t)ret)).second;
    LeaveCriticalSection(&s_cs);
    if (!fresh) return;
    char fmt[8] = {};
    if ((DWORD)f > 0xffff) { memcpy(fmt, &f, 4); } else snprintf(fmt, sizeof(fmt), "%d", (int)f);
    Log("GfxProbe %s %ux%u fmt=%s usage=0x%lX pool=%d levels=%u from %p", what, w, h, fmt, usage, pool, levels, ret);
}

static HRESULT WINAPI Hk_CreateTexture(IDirect3DDevice9* d, UINT w, UINT h, UINT lv, DWORD usage, D3DFORMAT f, D3DPOOL pool, IDirect3DTexture9** t, HANDLE* sh) {
    if (g_cfg.dbgGfxProbe && (usage & (D3DUSAGE_RENDERTARGET | D3DUSAGE_DEPTHSTENCIL) || w >= 512))
        Note("texture", w, h, f, usage, pool, lv, __builtin_return_address(0));
    HRESULT hr;
    { PerfScope pc(PF_TEXCREATE, (int64_t)w * h); hr = o_CreateTexture(d, w, h, lv, usage, f, pool, t, sh); }
    if (SUCCEEDED(hr) && t && *t) { extern void FlareTextureCreated(void*); FlareTextureCreated(*t); ButtonsTextureCreated(*t); }
    // the scene's depth, which the game keeps in a readable INTZ texture: Temporal SMAA reprojects with it
    if (SUCCEEDED(hr) && t && *t && f == (D3DFORMAT)MAKEFOURCC('I', 'N', 'T', 'Z') && (usage & D3DUSAGE_DEPTHSTENCIL) && InGameCode(__builtin_return_address(0)))
        AaCaptureDepth(*t, w, h);
    return hr;
}
static HRESULT WINAPI Hk_CreateRT(IDirect3DDevice9* d, UINT w, UINT h, D3DFORMAT f, D3DMULTISAMPLE_TYPE ms, DWORD q, BOOL lock, IDirect3DSurface9** s, HANDLE* sh) {
    Note("rendertarget", w, h, f, ms, 0, 1, __builtin_return_address(0));
    return o_CreateRT(d, w, h, f, ms, q, lock, s, sh);
}
static HRESULT WINAPI Hk_CreateDS(IDirect3DDevice9* d, UINT w, UINT h, D3DFORMAT f, D3DMULTISAMPLE_TYPE ms, DWORD q, BOOL disc, IDirect3DSurface9** s, HANDLE* sh) {
    Note("depth", w, h, f, ms, 0, 1, __builtin_return_address(0));
    return o_CreateDS(d, w, h, f, ms, q, disc, s, sh);
}

// ------------------------------------------------------------------ shader sources
typedef HRESULT (WINAPI* D3DCompile_t)(const void*, SIZE_T, const char*, const void*, void*, const char*, const char*, UINT, UINT, void**, void**);
static D3DCompile_t o_D3DCompile;
static FILE* s_dump = nullptr;
static long s_dumped = 0;
static int s_count = 0;
static HRESULT WINAPI Hk_D3DCompile(const void* src, SIZE_T len, const char* name, const void* defs, void* inc, const char* entry,
                                    const char* target, UINT f1, UINT f2, void** code, void** err) {
    EnterCriticalSection(&s_cs);
    ++s_count;
    if (s_dump && s_dumped < 40 * 1024 * 1024 && src) {
        fprintf(s_dump, "\n=====SHADER %d entry=%s target=%s name=%s len=%lu caller=%p\n", s_count, entry ? entry : "", target ? target : "",
                name ? name : "", (unsigned long)len, __builtin_return_address(0));
        fwrite(src, 1, len, s_dump);
        s_dumped += (long)len + 128;
        if (s_count % 32 == 0) fflush(s_dump);
    }
    LeaveCriticalSection(&s_cs);
    return o_D3DCompile(src, len, name, defs, inc, entry, target, f1, f2, code, err);
}

void GfxProbeCompiler(HMODULE m) {
    if (!g_cfg.dbgGfxProbe || o_D3DCompile || !m) return;
    void* p = (void*)GetProcAddress(m, "D3DCompile");
    if (!p) { Log("GfxProbe: no D3DCompile export"); return; }
    InitCs();
    if (!s_dump) { std::wstring f = g_modDir + L"shaders.txt"; s_dump = _wfopen(f.c_str(), L"wb"); }
    CodeHook(p, (void*)&Hk_D3DCompile, (void**)&o_D3DCompile, "D3DCompile (probe)");
}

void GfxProbeDevice(IDirect3DDevice9* dev) {
    static bool once = false;
    if (once) return;
    once = true;
    InitCs();
    void* p;
    if ((p = VtableHook(dev, 23, (void*)&Hk_CreateTexture))) o_CreateTexture = (CreateTexture_t)p;
    if (!g_cfg.dbgGfxProbe) return;
    if ((p = VtableHook(dev, 28, (void*)&Hk_CreateRT))) o_CreateRT = (CreateRT_t)p;
    if ((p = VtableHook(dev, 29, (void*)&Hk_CreateDS))) o_CreateDS = (CreateDS_t)p;
    Log("GfxProbe: device creation calls are logged");
}

