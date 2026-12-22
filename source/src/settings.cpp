// Settings file (ASMReborn\ASMReborn.ini) and the engine's registry configuration
#include "common.h"
#include <stdio.h>
#include <math.h>

Settings g_cfg;

struct Field { const char* section; const char* key; char type; size_t off; };
#define FI(sec, name) { sec, #name, 'i', offsetof(Settings, name) }
#define FF(sec, name) { sec, #name, 'f', offsetof(Settings, name) }

static const Field kFields[] = {
    FI("Display", renderer), FI("Display", width), FI("Display", height), FI("Display", refresh),
    FI("Display", displayMode), FI("Display", renderScale), FI("Display", vsync), FI("Display", aspect),
    FI("FrameRate", fpsCap), FI("FrameRate", showFps), FI("FrameRate", highPrioTimer), FI("FrameRate", steadyTime), FI("FrameRate", physSync), FI("FrameRate", tickSync), FI("FrameRate", smoothCutscenes), FI("FrameRate", lipSyncMs), FI("Display", aspectFix), FI("Display", fovLockCutscenes),
    FF("Camera", fov), FF("Camera", fovBaseV), FI("Camera", camCenter), FI("Camera", camCombatCenter), FI("Camera", camStandZoom), FI("Camera", cameraShake),
    FI("Graphics", preset), FI("Graphics", aa), FI("Graphics", aniso), FI("Graphics", dof),
    FI("Graphics", motionBlur), FI("Graphics", bloom), FI("Graphics", heat), FI("Graphics", halo),
    FI("Graphics", particles), FI("Graphics", lightShafts), FI("Graphics", godRays),
    FI("Graphics", shadowDetail), FI("Graphics", ssao), FI("Graphics", drawDistance),
    FI("Graphics", cityLife), FI("Graphics", shadowNoPCF), FI("Graphics", shadowRes), FI("Graphics", shadowRange), FI("Graphics", lodDistance), FI("Graphics", shadowTwoSided), FI("Graphics", gameGrain), FI("Graphics", gameGrading), FI("Graphics", gameFog), FI("Graphics", shadowBiasFix), FI("Graphics", shadowEdgeFix), FI("Graphics", lightLeakFix), FI("Graphics", screenFxFit), FI("Graphics", webRushOverlay), FI("Graphics", hudEdges), FI("Menu", menuHoverTabs), FI("Graphics", lensFlare), FI("Graphics", shadowPerLight), FI("Graphics", shadowTapFix), FI("Graphics", shadowFullBoxes), FI("Graphics", aaMode), FF("PostFX", taaSharp), FI("PostFX", taaFallback),
    FI("PostFX", pfxEnabled), FI("PostFX", pfxPreset),
    FF("PostFX", lumaClamp), FF("PostFX", chroma), FI("PostFX", chromaOn), FI("PostFX", vignetteOn), FI("PostFX", bloomFx), FF("PostFX", bloomAmount),
    FF("PostFX", bloomThreshold), FF("PostFX", bloomRadius), FF("PostFX", exposure),
    FF("PostFX", brightness), FF("PostFX", contrast), FF("PostFX", saturation), FF("PostFX", vibrance),
    FF("PostFX", gamma), FF("PostFX", temperature), FF("PostFX", tint), FF("PostFX", shadows),
    FF("PostFX", midtones), FF("PostFX", highlights), FI("PostFX", tonemap), FF("PostFX", vignette),
    FF("PostFX", vignetteRadius), FF("PostFX", vignetteSoft), FF("PostFX", grain), FF("PostFX", grainSize),
    FI("PostFX", dither),
    FI("Controller", padExtra), FF("Controller", deadzoneL), FF("Controller", deadzoneR),
    FF("Controller", stickCurve), FF("Controller", camSensX), FF("Controller", camSensY),
    FI("Controller", invertX), FI("Controller", invertY), FF("Controller", vibration),
    FI("Controller", swapAB), FI("Controller", menuCombo),
    FI("Controller", mapA), FI("Controller", mapB), FI("Controller", mapX), FI("Controller", mapY), FI("Controller", mapLB),
    FI("Controller", mapRB), FI("Controller", mapLT), FI("Controller", mapRT), FI("Controller", mapBack),
    FI("Fixes", skipIntros), FI("Fixes", skipLauncher), FI("Fixes", autoLaa), FI("Fixes", nativeRows), FI("Fixes", modeFilter), FI("Fixes", cpuThreads), FI("Fixes", dxvkHud),
    FI("Fixes", dxvkAniso), FI("Fixes", gpuNvidia), FF("Fixes", lodBias), FI("Fixes", frameLatency), FI("Fixes", firstRunDone),
    FI("Debug", dbgNoInput), FI("Debug", dbgNoWindow), FI("Debug", dbgNoMisc), FI("Debug", dbgNoPatches), FI("Debug", dbgNoDiag), FI("Debug", dbgPassthrough), FI("Debug", dbgPresentEvery), FI("Debug", dbgNoXinput), FI("Debug", dbgXinputDelay), FI("Debug", dbgNoFovWatch), FI("Debug", dbgNoVeh), FI("Debug", dbgNoDiagHooks), FI("Debug", dbgFovAll), FI("Debug", dbgFovMode), FI("Debug", dbgFovWatch), FI("Debug", dbgSpeedProbe), FI("Debug", dbgGfxProbe), FI("Debug", dbgCutsceneProbe), FI("Debug", dbgTaaKeys), FI("Debug", dbgVirtualPad), FI("Debug", dbgStallDump), FI("Debug", dbgShaderDump), FI("Debug", dbgLoadProbe), FI("Debug", dbgFxKeys), FI("Debug", dbgSaveProbe), FI("Debug", dbgPadTest), FI("Debug", dbgPerf), FI("Debug", dbgPadStyle), FI("Debug", dbgLanguage),
};

static std::wstring IniPath() { return g_modDir + L"ASMReborn.ini"; }

static void DesktopMode(int& w, int& h, int& hz) {
    DEVMODEW dm = {}; dm.dmSize = sizeof(dm);
    EnumDisplaySettingsW(nullptr, ENUM_CURRENT_SETTINGS, &dm);
    w = dm.dmPelsWidth; h = dm.dmPelsHeight; hz = dm.dmDisplayFrequency;
}

void SettingsLoad() {
    std::wstring ini = IniPath();
    bool exists = GetFileAttributesW(ini.c_str()) != INVALID_FILE_ATTRIBUTES;
    Settings s;
    if (!exists) {
        // First run: keep whatever the launcher configured, then fill in modern defaults.
        RegistryImport(s);
        int w, h, hz; DesktopMode(w, h, hz);
        if (s.width < 1024 || s.height < 600) { s.width = w; s.height = h; } // the launcher default is 800x600
        s.refresh = 0;
        s.aspect = 4;
        PostFxApplyPreset(1);
        Settings pf = g_cfg; // PostFxApplyPreset wrote into g_cfg
        #define CP(x) s.x = pf.x;
        CP(pfxPreset) CP(sharpen) CP(chroma) CP(bloomFx) CP(bloomAmount) CP(bloomThreshold)
        CP(bloomRadius) CP(exposure) CP(brightness) CP(contrast) CP(saturation) CP(vibrance) CP(gamma)
        CP(temperature) CP(tint) CP(shadows) CP(midtones) CP(highlights) CP(tonemap) CP(vignette)
        CP(vignetteRadius) CP(vignetteSoft) CP(grain) CP(grainSize) CP(dither)
        #undef CP
        Log("First run: created settings (imported launcher values, %dx%d)", s.width, s.height);
    } else {
        wchar_t sec[64], key[64], buf[64];
        for (auto& f : kFields) {
            MultiByteToWideChar(CP_ACP, 0, f.section, -1, sec, 64);
            MultiByteToWideChar(CP_ACP, 0, f.key, -1, key, 64);
            if (!GetPrivateProfileStringW(sec, key, L"", buf, 64, ini.c_str())) continue;
            if (f.type == 'i') *(int*)((char*)&s + f.off) = _wtoi(buf);
            else *(float*)((char*)&s + f.off) = (float)_wtof(buf);
        }
    }
    if (s.width <= 0 || s.height <= 0) { int hz; DesktopMode(s.width, s.height, hz); }
    // The game's own anti-aliasing stays on (FXAA high), so the game always draws its FXAA pass, before the HUD;
    // the mod's anti-aliasing setting decides what that pass draws (PostFxGameAa), and changing it needs no restart.
    s.aa = 3;
    // 1.09's TAA switch: someone who had TAA on and has not chosen an anti-aliasing since keeps TAA
    if (exists && GetPrivateProfileIntW(L"PostFX", L"taa", 0, ini.c_str()) == 1 && !GetPrivateProfileIntW(L"Graphics", L"aaMode", 0, ini.c_str())) s.aaMode = 8;
    if (s.aaMode < 0 || s.aaMode > 8) s.aaMode = 8;
    // LIP SYNC's default went from 100 ms to 10 ms in 1.10: a file from an earlier version still at 100 gets 10
    if (exists && s.lipSyncMs == 100) {
        wchar_t mod[96] = L"";
        GetPrivateProfileStringW(L"About", L"Mod", L"", mod, 96, ini.c_str());
        const wchar_t* v = wcsrchr(mod, L' ');
        if (!v || _wtof(v + 1) < 1.095) s.lipSyncMs = 10;
    }
    if (!(s.taaSharp >= 0.f && s.taaSharp <= 1.f)) s.taaSharp = 0.5f;
    g_cfg = s;
    if (!exists) SettingsSave();
}

void SettingsSave() {
    std::wstring ini = IniPath();
    wchar_t sec[64], key[64], buf[64];
    WritePrivateProfileStringW(L"About", L"Mod", L"" ASMR_NAME " " ASMR_VERSION, ini.c_str());
    WritePrivateProfileStringW(L"About", L"Note", L"Change these in game: press F1 or Back+Start", ini.c_str());
    WritePrivateProfileStringW(L"Fixes", L"cpuLimit", nullptr, ini.c_str());   // replaced by cpuThreads in 1.00
    // gone in 1.10: 1.09's TAA switch and strength (TAA is aaMode 8 now; its sharpness stays), and the mod's second FXAA
    static const wchar_t* kGone[][2] = {{L"PostFX", L"taa"}, {L"PostFX", L"taaStrength"}, {L"PostFX", L"fxaa"},
                                        {L"Graphics", L"shadowAA"}, {L"Graphics", L"shadowAAWidth"}};
    for (auto& g : kGone) WritePrivateProfileStringW(g[0], g[1], nullptr, ini.c_str());
    for (auto& f : kFields) {
        MultiByteToWideChar(CP_ACP, 0, f.section, -1, sec, 64);
        MultiByteToWideChar(CP_ACP, 0, f.key, -1, key, 64);
        // debug switches are only kept in the file while they are on
        if (!strcmp(f.section, "Debug") && f.type == 'i' && *(int*)((char*)&g_cfg + f.off) == 0) {
            WritePrivateProfileStringW(sec, key, nullptr, ini.c_str());
            continue;
        }
        if (f.type == 'i') swprintf(buf, 64, L"%d", *(int*)((char*)&g_cfg + f.off));
        else swprintf(buf, 64, L"%.4f", *(float*)((char*)&g_cfg + f.off));
        WritePrivateProfileStringW(sec, key, buf, ini.c_str());
    }
}

// Same values as GraphicsPreset.xml shipped with the game (0 Very Low .. 4 Amazing).
void SettingsApplyPreset(int p) {
    if (p < 0 || p > 4) return;
    static const int aniso[5] = {0, 2, 4, 8, 16};
    static const int dof[5]   = {0, 0, 0, 1, 1};
    static const int mb[5]    = {0, 0, 1, 1, 1};
    static const int city[5]  = {1, 1, 2, 2, 3};
    static const int dist[5]  = {1, 1, 2, 2, 3};
    static const int halo[5]  = {0, 0, 1, 1, 1};
    static const int bloom[5] = {0, 0, 0, 0, 1};
    static const int heat[5]  = {0, 0, 0, 1, 1};
    static const int part[5]  = {2, 1, 1, 3, 3};
    static const int shaft[5] = {1, 2, 1, 2, 3};
    static const int god[5]   = {0, 0, 1, 1, 1};
    static const int shad[5]  = {1, 2, 3, 4, 4};
    static const int ssao[5]  = {0, 0, 0, 1, 3};
    g_cfg.preset = p; g_cfg.aniso = aniso[p]; g_cfg.dof = dof[p]; g_cfg.motionBlur = mb[p];
    g_cfg.cityLife = city[p]; g_cfg.drawDistance = dist[p]; g_cfg.halo = halo[p]; g_cfg.bloom = bloom[p];
    g_cfg.heat = heat[p]; g_cfg.particles = part[p]; g_cfg.lightShafts = shaft[p]; g_cfg.godRays = god[p];
    g_cfg.shadowDetail = shad[p]; g_cfg.ssao = ssao[p];
}

// ---------------------------------------------------------------- registry (HKCU\Software\Activision\ASM)
static const wchar_t* kBase = L"Software\\Activision\\ASM";

static HKEY OpenKey(const wchar_t* sub, bool create) {
    std::wstring p = std::wstring(kBase) + (sub && *sub ? L"\\" : L"") + (sub ? sub : L"");
    HKEY k = nullptr;
    if (create) RegCreateKeyExW(HKEY_CURRENT_USER, p.c_str(), 0, nullptr, 0, KEY_READ | KEY_WRITE, nullptr, &k, nullptr);
    else RegOpenKeyExW(HKEY_CURRENT_USER, p.c_str(), 0, KEY_READ, &k);
    return k;
}
static void SetDw(HKEY k, const wchar_t* name, DWORD v) {
    if (k) RegSetValueExW(k, name, 0, REG_DWORD, (const BYTE*)&v, 4);
}
static bool GetDw(HKEY k, const wchar_t* name, int& out) {
    DWORD v, sz = 4, type;
    if (!k || RegQueryValueExW(k, name, nullptr, &type, (BYTE*)&v, &sz) != ERROR_SUCCESS || type != REG_DWORD) return false;
    out = (int)v; return true;
}

static DWORD QualityFlags(const Settings& s) {
    DWORD f = 0x200;
    if (s.drawDistance == 1) f |= 0x10000; else if (s.drawDistance >= 3) f |= 0x20000;
    f |= s.halo ? 0x1000 : 0x800;
    if (s.particles == 1) f |= 0x10; else if (s.particles >= 3) f |= 0x20;
    if (s.lightShafts <= 1) f |= 0x40; else if (s.lightShafts == 2) f |= 0x80; else if (s.lightShafts >= 3) f |= 0x100;
    if (s.godRays) f |= 0x40000;
    static const DWORD sd[5] = {0, 1, 2, 4, 8};
    f |= sd[s.shadowDetail < 0 ? 0 : s.shadowDetail > 4 ? 4 : s.shadowDetail];
    if (s.ssao == 1 || s.ssao == 2) f |= 0x80000; else if (s.ssao >= 3) f |= 0x100000;
    return f;
}
static DWORD RenderingFlags(const Settings& s) {
    DWORD f = 0;
    if (!s.dof) f |= 1;
    if (!s.bloom) f |= 2;
    if (!s.heat) f |= 4;
    return f;
}

void RegistryImport(Settings& s) {
    HKEY d = OpenKey(L"Settings\\Display", false);
    HKEY g = OpenKey(L"GameConfig", false);
    int v;
    if (GetDw(d, L"Width", v)) s.width = v;
    if (GetDw(d, L"Height", v)) s.height = v;
    if (GetDw(d, L"VSync", v)) s.vsync = v;
    if (GetDw(d, L"AntiAliasing", v)) s.aa = v;
    if (GetDw(d, L"MaxAniso", v)) s.aniso = v;
    if (GetDw(d, L"MotionBlur", v)) s.motionBlur = v;
    if (GetDw(d, L"Fullscreen", v)) s.displayMode = v ? DM_FULLSCREEN : DM_WINDOWED;
    if (GetDw(d, L"ForceShadowMapNoPCF", v)) s.shadowNoPCF = v;
    if (GetDw(d, L"RenderingFlags", v)) { s.dof = !(v & 1); s.bloom = !(v & 2); s.heat = !(v & 4); }
    if (GetDw(d, L"QualitySettings", v) && v) {
        s.drawDistance = (v & 0x10000) ? 1 : (v & 0x20000) ? 3 : 2;
        s.halo = (v & 0x1000) != 0;
        s.particles = (v & 0x10) ? 1 : (v & 0x20) ? 3 : 2;
        s.lightShafts = (v & 0x40) ? 1 : (v & 0x80) ? 2 : (v & 0x100) ? 3 : 1;
        s.godRays = (v & 0x40000) != 0;
        s.shadowDetail = (v & 8) ? 4 : (v & 4) ? 3 : (v & 2) ? 2 : 1;
        s.ssao = (v & 0x100000) ? 3 : (v & 0x80000) ? 1 : 0;
    }
    if (GetDw(g, L"CityLifeDensity", v)) s.cityLife = v;
    if (GetDw(g, L"GraphicsPreset", v)) s.preset = 5;
    if (d) RegCloseKey(d);
    if (g) RegCloseKey(g);
}

// Render scale: the game renders at the resolution times the scale and the picture is scaled to the screen when
// it is shown (more than 100%: supersampling, sharper and smoother; less: faster). A picture of another size than
// the screen's needs a borderless window, so a scale other than 100% runs borderless for the session.
static int s_runMode = -1;
int g_renderW = 0, g_renderH = 0;
void RunDisplayModeLatch() {
    if (g_cfg.renderScale < 50 || g_cfg.renderScale > 200) g_cfg.renderScale = 100;
    s_runMode = g_cfg.renderScale != 100 && g_cfg.displayMode == DM_FULLSCREEN ? DM_BORDERLESS : g_cfg.displayMode;
}
int RunDisplayMode() { if (s_runMode < 0) RunDisplayModeLatch(); return s_runMode; }

void RegistryApply() {
    if (g_cfg.dbgLanguage) {   // debug: the game's text language, set here before the engine reads it
        HKEY ins = OpenKey(L"Install", true);
        int lang = 0;
        bool had = GetDw(ins, L"Language", lang);
        if (g_cfg.dbgLanguage > 0) SetDw(ins, L"Language", (DWORD)g_cfg.dbgLanguage);
        else if (ins) RegDeleteValueW(ins, L"Language");
        Log("Debug language: Install\\Language was %s%d, now %d", had ? "" : "not set, ", lang, g_cfg.dbgLanguage);
        if (ins) RegCloseKey(ins);
    }
    HKEY d = OpenKey(L"Settings\\Display", true);
    HKEY g = OpenKey(L"GameConfig", true);
    HKEY sg = OpenKey(L"Settings\\Game", true);
    const Settings& s = g_cfg;
    int w = s.width, h = s.height;
    int mode = RunDisplayMode();
    if (mode == DM_BORDERLESS) {
        // Borderless renders at the chosen resolution and is scaled to the whole monitor.
        if (w <= 0 || h <= 0) { DEVMODEW dm = {}; dm.dmSize = sizeof(dm); EnumDisplaySettingsW(nullptr, ENUM_CURRENT_SETTINGS, &dm); w = dm.dmPelsWidth; h = dm.dmPelsHeight; }
        if (s.renderScale != 100 && w > 0 && h > 0) {
            int sw = (w * s.renderScale / 100) & ~1, sh = (h * s.renderScale / 100) & ~1;
            if (sw > 16384) { sh = sh * 16384 / sw & ~1; sw = 16384; }
            if (sh > 16384) { sw = sw * 16384 / sh & ~1; sh = 16384; }
            Log("Render scale %d%%: the game renders at %dx%d (shown at %dx%d)", s.renderScale, sw, sh, w, h);
            w = sw; h = sh;
        }
    }
    int hz = s.refresh;
    if (hz <= 0) {
        DEVMODEW dm = {}; dm.dmSize = sizeof(dm);
        hz = 60;
        for (DWORD i = 0; EnumDisplaySettingsW(nullptr, i, &dm); ++i)
            if ((int)dm.dmPelsWidth == w && (int)dm.dmPelsHeight == h && (int)dm.dmDisplayFrequency > hz) hz = dm.dmDisplayFrequency;
    }
    SetDw(d, L"Width", w);
    SetDw(d, L"Height", h);
    g_renderW = w; g_renderH = h;
    SetDw(d, L"RefreshRate", mode == DM_FULLSCREEN ? hz : 0);
    SetDw(d, L"Fullscreen", mode == DM_FULLSCREEN ? 1 : 0);
    SetDw(d, L"VSync", s.vsync ? 1 : 0);
    // "Automatic": use the matching launcher preset when the screen is 5:4, 4:3, 16:10 or 16:9, because the
    // engine's free-aspect mode (4) mis-places the menus at those shapes; only other shapes use mode 4.
    int ar = s.aspect < 0 || s.aspect > 6 ? 4 : s.aspect;
    g_aspectApplied = ar;
    if (ar >= 5) ar = 4;                    // 21:9 and 32:9: the free shape, set by AspectFix (patches.cpp)
    if (ar == 4 && g_aspectApplied == 4 && h > 0) {
        static const float presets[4] = {1.25f, 4.f / 3.f, 1.6f, 16.f / 9.f};
        float a = (float)w / (float)h;
        for (int i = 0; i < 4; ++i) if (fabsf(a - presets[i]) < 0.02f) ar = i;
    }
    SetDw(d, L"AspectRatio", ar);
    SetDw(d, L"AntiAliasing", s.aa);
    SetDw(d, L"MaxAniso", s.aniso);
    SetDw(d, L"MotionBlur", s.motionBlur ? 1 : 0);
    SetDw(d, L"QualitySettings", QualityFlags(s));
    SetDw(d, L"RenderingFlags", RenderingFlags(s));
    SetDw(d, L"ForceShadowMapNoPCF", s.shadowNoPCF ? 1 : 0);
    int p = s.preset > 4 ? 2 : s.preset;
    SetDw(g, L"GraphicsPreset", p);
    SetDw(g, L"FxPreset", p);
    SetDw(g, L"LightningPreset", p);
    SetDw(g, L"ShadowsPreset", p);
    SetDw(g, L"CityLifeDensity", s.cityLife);
    SetDw(g, L"AlreadyRun", 1);
    SetDw(sg, L"CleanQuit", 1);   // no "safe mode" fallback after a crash or a restart from the menu
    if (d) RegCloseKey(d);
    if (g) RegCloseKey(g);
    if (sg) RegCloseKey(sg);
    Log("Registry written: %dx%d @%d fullscreen=%d aspect=%d quality=0x%X rendering=0x%X", w, h, hz,
        mode == DM_FULLSCREEN, ar, QualityFlags(s), RenderingFlags(s));
}

void WriteDxvkConf() {
    std::wstring p = g_modDir + L"dxvk.conf";
    FILE* f = _wfopen(p.c_str(), L"w");
    if (!f) return;
    fprintf(f, "# Written by %s on every launch. Change these in game (F1 / Back+Start).\n", ASMR_NAME);
    fprintf(f, "# The game treats video memory as a signed 32-bit number, so report under 2 GB.\n");
    fprintf(f, "d3d9.maxAvailableMemory = 2048\n");
    fprintf(f, "d3d9.samplerAnisotropy = %d\n", g_cfg.dxvkAniso ? 16 : -1);
    fprintf(f, "d3d9.samplerLodBias = %.2f\n", g_cfg.lodBias);
    fprintf(f, "d3d9.maxFrameLatency = %d\n", g_cfg.frameLatency < 1 ? 1 : g_cfg.frameLatency > 3 ? 3 : g_cfg.frameLatency);
    fprintf(f, "d3d9.deferSurfaceCreation = False\n");
    if (g_cfg.gpuNvidia) {
        // The game has separate code for AMD cards (depth formats, shadow sampling) and tunes itself for the
        // GeForce cards it was made on; DXVK reports AMD for AMD and Intel GPUs. Report a GeForce GTX 680.
        fprintf(f, "# The game was tuned on GeForce cards; it is told it runs on one.\n");
        fprintf(f, "d3d9.customVendorId = 10de\n");
        fprintf(f, "d3d9.customDeviceId = 1180\n");
        fprintf(f, "d3d9.customDeviceDesc = \"NVIDIA GeForce GTX 680\"\n");
    }
    fclose(f);
}
