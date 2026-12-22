// [Debug] dbgPerf=1: where a frame's time goes, to find stutters and how much of the CPU's time is the mod's.
// Every frame (Present to Present on the render thread) the mod adds up the time spent in its own work and in the
// Direct3D calls it watches; a frame that takes much longer than the frames before it is logged as a hitch with
// what happened during it (textures and shaders created, texture uploads looked at, buffers locked), and every
// 5 seconds a summary is logged (frame rate, slowest frames, and the per-frame averages).
// With the option off, nothing is timed (each probe is one test of a global).
#include "common.h"
#include <algorithm>
#include <vector>

volatile LONG g_perfOn = 0;
int g_perfCount[PF_BIND + 1];                // draws and binds in this frame (the render thread's)
static LARGE_INTEGER s_f;
static volatile LONG64 s_t[PF_N], s_b[PF_N];
static volatile LONG s_n[PF_N];
static const char* kName[PF_N] = {"mod at draws", "draw calls", "binds", "texture creates", "upload hashing", "shader creates",
                                  "Present", "mod frame work", "buffer locks", "texture locks", "buffer creates", "frame pacing",
                                  "Vulkan pipeline parts", "Vulkan pipeline links", "Vulkan full pipelines"};

int64_t PerfNow() { LARGE_INTEGER n; QueryPerformanceCounter(&n); return n.QuadPart; }
void PerfAdd(int c, int64_t ticks, int64_t bytes) {
    if (c < 0 || c >= PF_N) return;
    InterlockedAdd64(&s_t[c], ticks);
    if (bytes) InterlockedAdd64(&s_b[c], bytes);
    InterlockedIncrement(&s_n[c]);
}

struct FrameRec { float ms; float t[PF_N]; int n[PF_N]; int64_t b[PF_N]; };
static std::vector<FrameRec> s_win;          // this 5-second window
static int64_t s_lastFrame = 0, s_winStart = 0;
static float s_ema = 0.f;
static int s_hitches = 0;

void PerfInit() {
    if (!g_cfg.dbgPerf) return;
    QueryPerformanceFrequency(&s_f);
    g_perfOn = g_cfg.dbgPerf;
    Log("Perf probe on: hitches and 5-second summaries in this log");
}

// At each Present (before the mod's own frame work), on the render thread.
void PerfFrame() {
    if (!g_perfOn) return;
    // F12: god rays on / off, to compare two frames
    static bool f12 = false;
    bool k12 = (GetAsyncKeyState(VK_F12) & 0x8000) != 0;
    if (k12 && !f12) { g_cfg.godRays = !g_cfg.godRays; Log("Debug god rays %s", g_cfg.godRays ? "on" : "off"); }
    f12 = k12;
    int64_t now = PerfNow();
    FrameRec r = {};
    double k = 1000.0 / (double)s_f.QuadPart;
    for (int c = 0; c < PF_N; ++c) {
        r.t[c] = (float)(InterlockedExchange64(&s_t[c], 0) * k);
        r.n[c] = InterlockedExchange(&s_n[c], 0);
        if (c <= PF_BIND) { r.n[c] = g_perfCount[c]; g_perfCount[c] = 0; }
        r.b[c] = InterlockedExchange64(&s_b[c], 0);
    }
    r.t[PF_DRAWMOD] -= r.t[PF_DRAW];   // the mod's share of the draw hooks (the draws themselves are PF_DRAW)
    if (!s_lastFrame) { s_lastFrame = s_winStart = now; return; }
    r.ms = (float)((now - s_lastFrame) * k);
    s_lastFrame = now;
    // A hitch: much longer than the frames before it.
    if (s_ema > 0.f && r.ms > 12.f && r.ms > s_ema * 1.8f && s_hitches < 600) {
        ++s_hitches;
        char b[900]; int n = snprintf(b, sizeof(b), "Hitch %.1f ms (usual %.1f):", r.ms, s_ema);
        for (int c = 0; c < PF_N; ++c)
            if (r.n[c] && (r.t[c] >= 0.3f || c == PF_TEXCREATE || c == PF_SHADER || c == PF_BUFCREATE))
                n += r.b[c] ? snprintf(b + n, sizeof(b) - n, " %s %.1f ms (%d, %lld KB)", kName[c], r.t[c], r.n[c], (long long)(r.b[c] / 1024))
                            : snprintf(b + n, sizeof(b) - n, " %s %.1f ms (%d)", kName[c], r.t[c], r.n[c]);
        Log("%s", b);
    }
    s_ema = s_ema <= 0.f ? r.ms : s_ema * 0.95f + (r.ms < s_ema * 3.f ? r.ms : s_ema * 3.f) * 0.05f;
    s_win.push_back(r);
    if ((now - s_winStart) * k < 5000.0) return;
    // the 5-second summary
    size_t n = s_win.size();
    std::vector<float> ms(n);
    double sum = 0, tt[PF_N] = {}, nn[PF_N] = {}, bb[PF_N] = {};
    for (size_t i = 0; i < n; ++i) {
        ms[i] = s_win[i].ms; sum += ms[i];
        for (int c = 0; c < PF_N; ++c) { tt[c] += s_win[i].t[c]; nn[c] += s_win[i].n[c]; bb[c] += (double)s_win[i].b[c]; }
    }
    std::vector<float> sorted = ms; std::sort(sorted.begin(), sorted.end());
    float p50 = sorted[n / 2], p99 = sorted[(n * 99) / 100 < n ? (n * 99) / 100 : n - 1], mx = sorted[n - 1];
    int over20 = 0, over33 = 0;
    for (float m : ms) { if (m > 20.f) ++over20; if (m > 33.f) ++over33; }
    char b[1400]; int w = snprintf(b, sizeof(b), "Perf %zu frames, %.1f fps, frame %.2f ms (median %.2f, 1%% %.1f, slowest %.1f; %d over 20 ms, %d over 33 ms); per frame:",
                                   n, n * 1000.0 / sum, sum / n, p50, p99, mx, over20, over33);
    for (int c = 0; c < PF_N; ++c)
        if (nn[c]) w += bb[c] ? snprintf(b + w, sizeof(b) - w, " %s %.2f ms (%.1f, %.0f KB)", kName[c], tt[c] / n, nn[c] / n, bb[c] / n / 1024)
                              : snprintf(b + w, sizeof(b) - w, " %s %.2f ms (%.1f)", kName[c], tt[c] / n, nn[c] / n);
    Log("%s", b);
    // the game's quality flags (0x180000: SSAO) and its device flags (0x11: what SSAO needs), as it sees them now
    Log("Perf: game quality flags %08lX, device flags %02X", *(volatile DWORD*)0xa86320, *(volatile uint8_t*)0xa86a44);
    s_win.clear(); s_winStart = now;
}

// Buffers (debug only): how often the game creates vertex and index buffers and how long locking them takes
// (a lock that has to wait for the graphics card shows here).
typedef HRESULT (WINAPI* CreateVB_t)(IDirect3DDevice9*, UINT, DWORD, DWORD, D3DPOOL, IDirect3DVertexBuffer9**, HANDLE*);
typedef HRESULT (WINAPI* CreateIB_t)(IDirect3DDevice9*, UINT, DWORD, D3DFORMAT, D3DPOOL, IDirect3DIndexBuffer9**, HANDLE*);
typedef HRESULT (WINAPI* BufLock_t)(void*, UINT, UINT, void**, DWORD);
static CreateVB_t o_CreateVB; static CreateIB_t o_CreateIB; static BufLock_t o_VBLock, o_IBLock;
static HRESULT WINAPI Hk_CreateVB(IDirect3DDevice9* d, UINT len, DWORD u, DWORD fvf, D3DPOOL p, IDirect3DVertexBuffer9** o, HANDLE* h) {
    PerfScope s(PF_BUFCREATE, len); return o_CreateVB(d, len, u, fvf, p, o, h);
}
static HRESULT WINAPI Hk_CreateIB(IDirect3DDevice9* d, UINT len, DWORD u, D3DFORMAT f, D3DPOOL p, IDirect3DIndexBuffer9** o, HANDLE* h) {
    PerfScope s(PF_BUFCREATE, len); return o_CreateIB(d, len, u, f, p, o, h);
}
static HRESULT WINAPI Hk_VBLock(void* b, UINT off, UINT len, void** p, DWORD f) { PerfScope s(PF_BUFLOCK); return o_VBLock(b, off, len, p, f); }
static HRESULT WINAPI Hk_IBLock(void* b, UINT off, UINT len, void** p, DWORD f) { PerfScope s(PF_BUFLOCK); return o_IBLock(b, off, len, p, f); }
void PerfHookDevice(IDirect3DDevice9* dev) {
    if (!g_cfg.dbgPerf || o_CreateVB) return;
    void* p;
    if ((p = VtableHook(dev, 26, (void*)&Hk_CreateVB))) o_CreateVB = (CreateVB_t)p;
    if ((p = VtableHook(dev, 27, (void*)&Hk_CreateIB))) o_CreateIB = (CreateIB_t)p;
    IDirect3DVertexBuffer9* vb = nullptr; IDirect3DIndexBuffer9* ib = nullptr;
    if (SUCCEEDED(dev->CreateVertexBuffer(64, 0, 0, D3DPOOL_MANAGED, &vb, nullptr)) && vb) {
        if ((p = VtableHook(vb, 11, (void*)&Hk_VBLock))) o_VBLock = (BufLock_t)p;
        vb->Release();
    }
    if (SUCCEEDED(dev->CreateIndexBuffer(64, 0, D3DFMT_INDEX16, D3DPOOL_MANAGED, &ib, nullptr)) && ib) {
        if ((p = VtableHook(ib, 11, (void*)&Hk_IBLock))) o_IBLock = (BufLock_t)p;
        ib->Release();
    }
    Log("Perf probe: buffer hooks %s", o_VBLock && o_IBLock ? "in place" : "missing");
}

// DXVK's Vulkan pipelines (dbgPerf): vkCreateGraphicsPipelines through vulkan-1.dll's vkGetDeviceProcAddr, timed on
// whatever thread makes them. Parts (VK_PIPELINE_CREATE_LIBRARY_BIT), fast links (from parts, no link-time
// optimisation) and full pipelines (built from scratch or optimised, which DXVK does in the background when it can).
typedef void (*PFN_vkVoid)();
typedef PFN_vkVoid(__stdcall* PFN_GDPA)(void* dev, const char* name);
typedef int(__stdcall* PFN_CGP)(void* dev, uint64_t cache, uint32_t n, const void* infos, const void* alloc, uint64_t* out);
static PFN_GDPA o_GDPA = nullptr, o_GIPA = nullptr;
static PFN_CGP s_realCGP = nullptr;
struct VkHead { uint32_t sType; const VkHead* pNext; };
static int __stdcall My_CGP(void* dev, uint64_t cache, uint32_t n, const void* infos, const void* alloc, uint64_t* out) {
    int cat = PF_VKFULL;
    if (n) {
        const uint8_t* ci = (const uint8_t*)infos;            // VkGraphicsPipelineCreateInfo: sType, pNext, flags
        uint64_t flags = *(const uint32_t*)(ci + 8);
        bool fromParts = false;
        for (const VkHead* h = *(const VkHead* const*)(ci + 4); h; h = h->pNext) {
            if (h->sType == 1000290000) fromParts = true;                                   // VkPipelineLibraryCreateInfoKHR
            if (h->sType == 1000470005) flags = *(const uint64_t*)((const uint8_t*)h + 8);  // VkPipelineCreateFlags2CreateInfo
        }
        if (flags & 0x800) cat = PF_VKLIB;                    // VK_PIPELINE_CREATE_LIBRARY_BIT_KHR
        else if (fromParts && !(flags & 0x400)) cat = PF_VKLINK;   // no LINK_TIME_OPTIMIZATION
    }
    uint32_t libFlags = 0;
    if (n) for (const VkHead* h = *(const VkHead* const*)((const uint8_t*)infos + 4); h; h = h->pNext)
        if (h->sType == 1000320002) libFlags = *(const uint32_t*)((const uint8_t*)h + 8);   // VkGraphicsPipelineLibraryCreateInfoEXT
    int64_t t0 = PerfNow();
    int r = s_realCGP(dev, cache, n, infos, alloc, out);
    int64_t dt = PerfNow() - t0;
    PerfAdd(cat, dt);
    static volatile LONG logged = 0;
    double ms = (double)dt * 1000.0 / (double)s_f.QuadPart;
    if (ms > 10.0 && InterlockedIncrement(&logged) <= 400) {
        wchar_t* desc = nullptr; char tn[64] = "?";
        typedef HRESULT(WINAPI * PFN_GTD)(HANDLE, PWSTR*);
        static PFN_GTD gtd = (PFN_GTD)GetProcAddress(GetModuleHandleW(L"kernel32.dll"), "GetThreadDescription");
        if (gtd && SUCCEEDED(gtd(GetCurrentThread(), &desc)) && desc) { WideCharToMultiByte(CP_UTF8, 0, desc, -1, tn, sizeof(tn), nullptr, nullptr); LocalFree(desc); }
        Log("Vulkan %s %.1f ms (library parts %x) on thread %lu \"%s\"", cat == PF_VKLIB ? "pipeline part" : cat == PF_VKLINK ? "pipeline link" : "full pipeline",
            ms, libFlags, GetCurrentThreadId(), tn);
    }
    return r;
}
static PFN_vkVoid __stdcall My_GDPA(void* dev, const char* name) {
    PFN_vkVoid f = o_GDPA(dev, name);
    if (f && name && !strcmp(name, "vkCreateGraphicsPipelines")) { s_realCGP = (PFN_CGP)f; return (PFN_vkVoid)&My_CGP; }
    return f;
}
static PFN_vkVoid __stdcall My_GIPA(void* inst, const char* name) {
    PFN_vkVoid f = o_GIPA(inst, name);
    if (f && name && !strcmp(name, "vkCreateGraphicsPipelines")) { s_realCGP = (PFN_CGP)f; return (PFN_vkVoid)&My_CGP; }
    if (f && name && !strcmp(name, "vkGetDeviceProcAddr") && o_GDPA) return (PFN_vkVoid)&My_GDPA;
    return f;
}
void PerfHookVulkan() {
    if (!g_perfOn) return;
    HMODULE vk = LoadLibraryW(L"vulkan-1.dll");
    if (!vk) { Log("Perf probe: no vulkan-1.dll"); return; }
    bool a = CodeHook((void*)GetProcAddress(vk, "vkGetDeviceProcAddr"), (void*)&My_GDPA, (void**)&o_GDPA, "vkGetDeviceProcAddr");
    bool b = CodeHook((void*)GetProcAddress(vk, "vkGetInstanceProcAddr"), (void*)&My_GIPA, (void**)&o_GIPA, "vkGetInstanceProcAddr");
    Log("Perf probe: Vulkan pipeline timing %s", a && b ? "in place" : "not in place");
}
