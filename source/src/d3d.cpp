// Direct3D 9 interception: device creation, display modes, Present/Reset
#include "common.h"
#include <cmath>
#include <algorithm>
#include <map>

HWND g_hwnd = nullptr;
int g_bbW = 0, g_bbH = 0;

typedef HRESULT (WINAPI* CreateDevice_t)(IDirect3D9*, UINT, D3DDEVTYPE, HWND, DWORD, D3DPRESENT_PARAMETERS*, IDirect3DDevice9**);
typedef UINT    (WINAPI* GetAdapterModeCount_t)(IDirect3D9*, UINT, D3DFORMAT);
typedef HRESULT (WINAPI* GetAdapterDisplayMode_t)(IDirect3D9*, UINT, D3DDISPLAYMODE*);
static GetAdapterDisplayMode_t o_GetAdapterDisplayMode;
typedef HRESULT (WINAPI* EnumAdapterModes_t)(IDirect3D9*, UINT, D3DFORMAT, UINT, D3DDISPLAYMODE*);
typedef HRESULT (WINAPI* Present_t)(IDirect3DDevice9*, const RECT*, const RECT*, HWND, const RGNDATA*);
typedef HRESULT (WINAPI* Reset_t)(IDirect3DDevice9*, D3DPRESENT_PARAMETERS*);
typedef HRESULT (WINAPI* SCPresent_t)(IDirect3DSwapChain9*, const RECT*, const RECT*, HWND, const RGNDATA*, DWORD);

static CreateDevice_t        o_CreateDevice;
static GetAdapterModeCount_t o_GetAdapterModeCount;
static EnumAdapterModes_t    o_EnumAdapterModes;
static Present_t             o_Present;
extern int64_t g_waitGpu;
static Reset_t               o_Reset;
static SCPresent_t           o_SCPresent;
static int  s_presentDepth = 0;
static bool s_rendererReady = false;

// ------------------------------------------------------------------ display mode list
// Modern monitors report many refresh rates per resolution. The engine keeps a fixed number per
// resolution (MAX_NUM_RATE_PER_RESOLUTION, unchecked in the retail build) and falls back to 800x600
// when the configured mode is not in its list. We give it a short, sorted list that always contains
// the configured mode.
static std::map<std::pair<UINT, D3DFORMAT>, std::vector<D3DDISPLAYMODE>> s_modes;

static std::vector<D3DDISPLAYMODE>& FilteredModes(IDirect3D9* d3d, UINT adapter, D3DFORMAT fmt) {
    auto key = std::make_pair(adapter, fmt);
    auto it = s_modes.find(key);
    if (it != s_modes.end()) return it->second;
    std::vector<D3DDISPLAYMODE> all, out;
    UINT n = o_GetAdapterModeCount(d3d, adapter, fmt);
    for (UINT i = 0; i < n; ++i) {
        D3DDISPLAYMODE m;
        if (SUCCEEDED(o_EnumAdapterModes(d3d, adapter, fmt, i, &m))) all.push_back(m);
    }
    std::map<std::pair<UINT, UINT>, std::vector<UINT>> rates;
    for (auto& m : all) rates[{m.Width, m.Height}].push_back(m.RefreshRate);
    if (g_cfg.width > 0 && !rates.count({(UINT)g_cfg.width, (UINT)g_cfg.height}))
        rates[{(UINT)g_cfg.width, (UINT)g_cfg.height}].push_back(60);
    // render scale: the game only renders at a size the display lists (else it falls back to 800x600)
    if (g_cfg.renderScale != 100 && g_renderW > 0 && !rates.count({(UINT)g_renderW, (UINT)g_renderH}))
        rates[{(UINT)g_renderW, (UINT)g_renderH}].push_back(60);
    for (auto& r : rates) {
        auto& v = r.second;
        std::sort(v.begin(), v.end());
        v.erase(std::unique(v.begin(), v.end()), v.end());
        std::vector<UINT> keep;
        UINT best60 = 0;
        for (UINT hz : v) if (hz <= 60) best60 = hz;
        if (best60) keep.push_back(best60);
        if (g_cfg.refresh > 0 && std::find(v.begin(), v.end(), (UINT)g_cfg.refresh) != v.end()) keep.push_back(g_cfg.refresh);
        keep.push_back(v.back());
        std::sort(keep.begin(), keep.end());
        keep.erase(std::unique(keep.begin(), keep.end()), keep.end());
        for (UINT hz : keep) {
            D3DDISPLAYMODE m = {r.first.first, r.first.second, hz, fmt};
            out.push_back(m);
        }
    }
    Log("Display modes for format %d: %u reported, %u given to the game", fmt, (unsigned)all.size(), (unsigned)out.size());
    return s_modes[key] = out;
}

// Render scale: in a window the game renders at most at the desktop's size, which it takes from here. Its own
// calls are told the desktop is the render-scale size, so it renders at that size (DXVK scales the picture to
// the window when it is shown).
static HRESULT WINAPI Hk_GetAdapterDisplayMode(IDirect3D9* d3d, UINT adapter, D3DDISPLAYMODE* m) {
    HRESULT hr = o_GetAdapterDisplayMode(d3d, adapter, m);
    if (SUCCEEDED(hr) && m && g_cfg.renderScale != 100 && g_renderW > 0 && InGameCode(__builtin_return_address(0))) {
        static bool logged = false;
        if (!logged) { logged = true; Log("Render scale: the game is told the desktop is %dx%d (it is %ux%u)", g_renderW, g_renderH, m->Width, m->Height); }
        m->Width = (UINT)g_renderW; m->Height = (UINT)g_renderH;
    }
    return hr;
}

static UINT WINAPI Hk_GetAdapterModeCount(IDirect3D9* d3d, UINT adapter, D3DFORMAT fmt) {
    if (!g_cfg.modeFilter && g_cfg.renderScale == 100) return o_GetAdapterModeCount(d3d, adapter, fmt);
    return (UINT)FilteredModes(d3d, adapter, fmt).size();
}
static HRESULT WINAPI Hk_EnumAdapterModes(IDirect3D9* d3d, UINT adapter, D3DFORMAT fmt, UINT i, D3DDISPLAYMODE* m) {
    if (!g_cfg.modeFilter && g_cfg.renderScale == 100) return o_EnumAdapterModes(d3d, adapter, fmt, i, m);
    auto& v = FilteredModes(d3d, adapter, fmt);
    if (!m) return D3DERR_INVALIDCALL;
    if (i >= v.size()) return D3DERR_INVALIDCALL;
    *m = v[i];
    return D3D_OK;
}

// ------------------------------------------------------------------ present parameters
static void FixParams(D3DPRESENT_PARAMETERS* pp) {
    if (!pp) return;
    if (RunDisplayMode() == DM_FULLSCREEN) {
        pp->Windowed = FALSE;
        int hz = g_cfg.refresh;
        if (hz <= 0) {
            DEVMODEW dm = {}; dm.dmSize = sizeof(dm);
            for (DWORD i = 0; EnumDisplaySettingsW(nullptr, i, &dm); ++i)
                if (dm.dmPelsWidth == pp->BackBufferWidth && dm.dmPelsHeight == pp->BackBufferHeight && (int)dm.dmDisplayFrequency > hz)
                    hz = dm.dmDisplayFrequency;
        }
        if (hz > 0) pp->FullScreen_RefreshRateInHz = hz;
        if (pp->BackBufferFormat == D3DFMT_UNKNOWN) pp->BackBufferFormat = D3DFMT_X8R8G8B8;
    } else {
        pp->Windowed = TRUE;
        pp->FullScreen_RefreshRateInHz = 0;
    }
    pp->PresentationInterval = g_cfg.vsync ? D3DPRESENT_INTERVAL_ONE : D3DPRESENT_INTERVAL_IMMEDIATE;
    if (pp->SwapEffect == D3DSWAPEFFECT_COPY && !pp->Windowed) pp->SwapEffect = D3DSWAPEFFECT_DISCARD;
    if (g_cfg.width > 0 && ((int)pp->BackBufferWidth != g_cfg.width || (int)pp->BackBufferHeight != g_cfg.height))
        Log("Note: the game asked for %ux%u (settings say %dx%d)", pp->BackBufferWidth, pp->BackBufferHeight, g_cfg.width, g_cfg.height);
    if (pp->BackBufferHeight) g_aspect = (float)pp->BackBufferWidth / (float)pp->BackBufferHeight;
    g_bbW = (int)pp->BackBufferWidth; g_bbH = (int)pp->BackBufferHeight;
}

// ------------------------------------------------------------------ device hooks
// Loading screens on screens that are not 16:9: the loading screen covers the 16:9 area in the middle while the
// game already draws the level behind it, so the sides showed pieces of the level (and of the loading screen's
// background) coming and going. While a loading screen is up the bars outside the 16:9 area are filled with
// black before the mod's own effects and overlay are drawn.
static void LoadingBars(IDirect3DDevice9* dev) {
    if (!dev || g_bbW <= 0 || g_bbH <= 0) return;
    float a = (float)g_bbW / (float)g_bbH;
    if (fabsf(a - 16.f / 9.f) < 0.02f || !LoadingScreenUp()) return;
    RECT r[2];
    if (a > 16.f / 9.f) {
        int w = (int)lroundf((float)g_bbH * 16.f / 9.f), x0 = (g_bbW - w) / 2;
        r[0] = {0, 0, x0, g_bbH}; r[1] = {x0 + w, 0, g_bbW, g_bbH};
    } else {
        int h = (int)lroundf((float)g_bbW * 9.f / 16.f), y0 = (g_bbH - h) / 2;
        r[0] = {0, 0, g_bbW, y0}; r[1] = {0, y0 + h, g_bbW, g_bbH};
    }
    IDirect3DSurface9* bb = nullptr;
    if (FAILED(dev->GetBackBuffer(0, 0, D3DBACKBUFFER_TYPE_MONO, &bb)) || !bb) return;
    for (const RECT& q : r) if (q.right > q.left && q.bottom > q.top) dev->ColorFill(bb, &q, D3DCOLOR_XRGB(0, 0, 0));
    bb->Release();
    static bool logged = false;
    if (!logged) { logged = true; Log("Loading screen on a %dx%d picture: bars outside 16:9 kept black", g_bbW, g_bbH); }
}

// On ultrawide and other screens that are not 16:9, loading screens and some menus draw only the 16:9 area in
// the middle and never clear the rest of the back buffer, so the sides showed whatever the swap chain's buffers
// held last and flickered between them. After each Present the next back buffer is filled with black first.
static void ClearSides(IDirect3DDevice9* dev) {
    if (!dev || g_bbW <= 0 || g_bbH <= 0 || fabsf((float)g_bbW / (float)g_bbH - 16.f / 9.f) < 0.02f) return;
    IDirect3DSurface9* bb = nullptr;
    if (SUCCEEDED(dev->GetBackBuffer(0, 0, D3DBACKBUFFER_TYPE_MONO, &bb)) && bb) {
        HRESULT hr = dev->ColorFill(bb, nullptr, D3DCOLOR_XRGB(0, 0, 0));
        static bool logged = false;
        if (!logged) { logged = true; Log("Sides of the %dx%d picture cleared each frame (0x%08lX)", g_bbW, g_bbH, hr); }
        bb->Release();
    }
}

void GpuProfPresentStart(IDirect3DDevice9* d);
void GpuProfPresentEnd(IDirect3DDevice9* d);
void GpuFrameTimes(IDirect3DDevice9* d);
static HRESULT WINAPI Hk_Present(IDirect3DDevice9* dev, const RECT* a, const RECT* b, HWND w, const RGNDATA* r) {
    if (s_presentDepth++ == 0) {
        PerfFrame();
        GpuProfPresentStart(dev);
        { PerfScope pw(PF_FRAMEWORK); LoadingBars(dev); if (s_rendererReady) RendererFrame(dev); }
        PatchesFrame(); MiscFrame();
        GpuProfPresentEnd(dev);
        GpuFrameTimes(dev);
    }
    HRESULT hr = S_OK;
    // Debug (dbgPresentEvery=2): only every second frame is shown, to run the game faster than the display.
    static int shown = 0;
    if (g_cfg.dbgPresentEvery < 2 || ++shown % g_cfg.dbgPresentEvery == 0) { PerfScope pp(PF_PRESENT); int64_t t = PerfNow(); hr = o_Present(dev, a, b, w, r); g_waitGpu += PerfNow() - t; }
    if (s_presentDepth == 1) { PresentReturned(); if (SUCCEEDED(hr)) ClearSides(dev); }
    --s_presentDepth;
    return hr;
}

static HRESULT WINAPI Hk_SCPresent(IDirect3DSwapChain9* sc, const RECT* a, const RECT* b, HWND w, const RGNDATA* r, DWORD f) {
    if (s_presentDepth++ == 0) {
        PerfFrame();
        IDirect3DDevice9* dev = nullptr;
        if (SUCCEEDED(sc->GetDevice(&dev)) && dev) { PerfScope pw(PF_FRAMEWORK); LoadingBars(dev); if (s_rendererReady) RendererFrame(dev); dev->Release(); }
        PatchesFrame();
        MiscFrame();
    }
    HRESULT hr;
    { PerfScope pp(PF_PRESENT); int64_t t = PerfNow(); hr = o_SCPresent(sc, a, b, w, r, f); g_waitGpu += PerfNow() - t; }
    if (s_presentDepth == 1) {
        PresentReturned();
        IDirect3DDevice9* dev = nullptr;
        if (SUCCEEDED(hr) && SUCCEEDED(sc->GetDevice(&dev)) && dev) { ClearSides(dev); dev->Release(); }
    }
    --s_presentDepth;
    return hr;
}

static HRESULT WINAPI Hk_Reset(IDirect3DDevice9* dev, D3DPRESENT_PARAMETERS* pp) {
    RendererLost();
    FixParams(pp);
    HRESULT hr = o_Reset(dev, pp);
    Log("Reset(%ux%u windowed=%d) -> 0x%08lX", pp ? pp->BackBufferWidth : 0, pp ? pp->BackBufferHeight : 0, pp ? pp->Windowed : -1, hr);
    if (SUCCEEDED(hr)) RendererReset(dev);
    PatchesUpdate();
    return hr;
}

static void HookDevice(IDirect3DDevice9* dev) {
    void* p;
    if ((p = VtableHook(dev, 17, (void*)&Hk_Present))) o_Present = (Present_t)p;
    if ((p = VtableHook(dev, 16, (void*)&Hk_Reset)))   o_Reset = (Reset_t)p;
    PerfHookDevice(dev);
    IDirect3DSwapChain9* sc = nullptr;
    if (SUCCEEDED(dev->GetSwapChain(0, &sc)) && sc) {
        if ((p = VtableHook(sc, 3, (void*)&Hk_SCPresent))) o_SCPresent = (SCPresent_t)p;
        sc->Release();
    }
}

static HRESULT WINAPI Hk_CreateDevice(IDirect3D9* d3d, UINT adapter, D3DDEVTYPE type, HWND focus, DWORD flags,
                                      D3DPRESENT_PARAMETERS* pp, IDirect3DDevice9** out) {
    FixParams(pp);
    WindowApplyBorderless(pp && pp->hDeviceWindow ? pp->hDeviceWindow : focus);
    HRESULT hr = o_CreateDevice(d3d, adapter, type, focus, flags, pp, out);
    if (FAILED(hr) && pp && !pp->Windowed && pp->FullScreen_RefreshRateInHz) {
        Log("CreateDevice failed (0x%08lX) at %u Hz, retrying at 60 Hz", hr, pp->FullScreen_RefreshRateInHz);
        pp->FullScreen_RefreshRateInHz = 60;
        hr = o_CreateDevice(d3d, adapter, type, focus, flags, pp, out);
    }
    Log("CreateDevice(%ux%u windowed=%d hz=%u interval=0x%X) -> 0x%08lX",
        pp ? pp->BackBufferWidth : 0, pp ? pp->BackBufferHeight : 0, pp ? pp->Windowed : -1,
        pp ? pp->FullScreen_RefreshRateInHz : 0, pp ? pp->PresentationInterval : 0, hr);
    if (SUCCEEDED(hr) && out && *out) {
        HWND wnd = pp && pp->hDeviceWindow ? pp->hDeviceWindow : focus;
        g_hwnd = wnd;
        HookDevice(*out);
        GfxProbeDevice(*out);
        ShadersInstall(*out);
        RendererInit(*out, wnd);
        s_rendererReady = true;
        PatchesUpdate();
    }
    return hr;
}

void HookD3D9(IDirect3D9* d3d) {
    void* p;
    if ((p = VtableHook(d3d, 16, (void*)&Hk_CreateDevice)))        o_CreateDevice = (CreateDevice_t)p;
    if ((p = VtableHook(d3d, 6,  (void*)&Hk_GetAdapterModeCount))) o_GetAdapterModeCount = (GetAdapterModeCount_t)p;
    if ((p = VtableHook(d3d, 7,  (void*)&Hk_EnumAdapterModes)))    o_EnumAdapterModes = (EnumAdapterModes_t)p;
    if ((p = VtableHook(d3d, 8,  (void*)&Hk_GetAdapterDisplayMode))) o_GetAdapterDisplayMode = (GetAdapterDisplayMode_t)p;
}
