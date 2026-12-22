// In-game settings menu (Dear ImGui), FPS counter and start-up hint
#include "common.h"
#include "imgui.h"
#include "imgui_impl_dx9.h"
#include "imgui_impl_win32.h"
#include <shellapi.h>
#include <math.h>
#include <set>
#include <algorithm>

extern IMGUI_IMPL_API LRESULT ImGui_ImplWin32_WndProcHandler(HWND hWnd, UINT msg, WPARAM wParam, LPARAM lParam);
extern float g_pfxSplit;

bool g_restartPending = false;
static bool s_ready = false, s_objectsValid = false;
static WNDPROC s_origProc = nullptr;
static Settings s_startCfg;               // what the running game was started with
static DWORD s_startTick = 0, s_lastMouseMsg = 0;
static float s_cursorX = -1, s_cursorY = -1;
static int s_prevDiButtons = 0;
static float s_uiScale = 1.f;
static int s_fontPx = 0;
static UINT s_bbW = 1920, s_bbH = 1080;

// fps counter
static LARGE_INTEGER s_qpf, s_lastFrame;
static float s_fps = 0, s_ms = 0;

static LRESULT CALLBACK AsmrWndProc(HWND h, UINT m, WPARAM w, LPARAM l) {
    if (m == WM_MOUSEMOVE) s_lastMouseMsg = GetTickCount();
    if (m == WM_KEYDOWN && w == VK_F8 && g_cfg.dbgTaaKeys && !(l & 0x40000000) && !(GetKeyState(VK_CONTROL) & 0x8000)) PostFxCaptureStart((GetKeyState(VK_SHIFT) & 0x8000) != 0);
    if (m == WM_KEYDOWN && w == VK_F6 && g_cfg.dbgTaaKeys && !(l & 0x40000000) && !(GetKeyState(VK_CONTROL) & 0x8000)) {
        static const char* names[9] = {"Anti-aliasing off", "FXAA (the game's)", "SMAA Low", "SMAA Medium", "SMAA High", "SMAA Ultra", "FXAA Ultra", "Temporal SMAA", "TAA"};
        g_cfg.aaMode = (g_cfg.aaMode + 1) % 9;      // debug: compare the anti-aliasing choices
        MenuNote(names[g_cfg.aaMode]);
        Log("Debug anti-aliasing: %s", names[g_cfg.aaMode]);
    }
    if (m == WM_KEYDOWN && w == VK_F12 && g_cfg.dbgTaaKeys && !(l & 0x40000000)) {
        static const char* names[7] = {"Temporal SMAA: normal", "Temporal SMAA: show what counts as moved", "Temporal SMAA: no history", "Temporal SMAA: no offset",
                                       "Temporal SMAA: no sharpening", "Temporal SMAA: no 2x2 block", "Temporal SMAA: history not held in"};
        g_tsDbg = (g_tsDbg + 1) % 7;                // debug: Temporal SMAA's and TAA's parts
        MenuNote(names[g_tsDbg]);
        Log("Debug: %s", names[g_tsDbg]);
    }
    if (g_menuOpen && s_ready) {
        ImGui_ImplWin32_WndProcHandler(h, m, w, l);
        switch (m) {
        case WM_KEYDOWN: case WM_KEYUP: case WM_SYSKEYDOWN: case WM_SYSKEYUP: case WM_CHAR:
        case WM_LBUTTONDOWN: case WM_LBUTTONUP: case WM_RBUTTONDOWN: case WM_RBUTTONUP:
        case WM_MBUTTONDOWN: case WM_MBUTTONUP: case WM_MOUSEWHEEL: case WM_MOUSEMOVE: case WM_INPUT:
            if (m == WM_KEYDOWN && w == VK_F1) break;
            if (m == WM_SYSKEYDOWN && w == VK_F4) break;   // keep Alt+F4 working
            return 0;
        }
    }
    return CallWindowProcW(s_origProc, h, m, w, l);
}

static void LoadFonts() {
    ImGuiIO& io = ImGui::GetIO();
    io.Fonts->Clear();
    int px = (int)lroundf(s_bbH / 1080.f * 19.f);
    if (px < 15) px = 15;
    s_fontPx = px;
    char win[MAX_PATH];
    GetWindowsDirectoryA(win, MAX_PATH);
    std::string f = std::string(win) + "\\Fonts\\segoeui.ttf";
    ImFont* font = nullptr;
    if (GetFileAttributesA(f.c_str()) != INVALID_FILE_ATTRIBUTES) font = io.Fonts->AddFontFromFileTTF(f.c_str(), (float)px);
    if (!font) { ImFontConfig c; c.SizePixels = (float)px; io.Fonts->AddFontDefault(&c); }
    s_uiScale = px / 19.f;
}

static void Style() {
    ImGuiStyle& s = ImGui::GetStyle();
    s = ImGuiStyle();
    ImGui::StyleColorsDark(&s);
    s.WindowRounding = 6; s.FrameRounding = 4; s.GrabRounding = 4; s.TabRounding = 4; s.ScrollbarRounding = 6;
    s.WindowPadding = ImVec2(16, 14); s.FramePadding = ImVec2(10, 6); s.ItemSpacing = ImVec2(10, 8);
    s.WindowBorderSize = 1; s.FrameBorderSize = 0;
    ImVec4* c = s.Colors;
    ImVec4 red(0.80f, 0.11f, 0.13f, 1.f), redH(0.92f, 0.20f, 0.20f, 1.f), blue(0.10f, 0.20f, 0.45f, 1.f), blueH(0.16f, 0.30f, 0.62f, 1.f);
    c[ImGuiCol_WindowBg]        = ImVec4(0.05f, 0.06f, 0.10f, 0.96f);
    c[ImGuiCol_Border]          = ImVec4(0.80f, 0.11f, 0.13f, 0.55f);
    c[ImGuiCol_TitleBg]         = ImVec4(0.45f, 0.05f, 0.07f, 1.f);
    c[ImGuiCol_TitleBgActive]   = red;
    c[ImGuiCol_FrameBg]         = ImVec4(0.12f, 0.14f, 0.22f, 1.f);
    c[ImGuiCol_FrameBgHovered]  = ImVec4(0.18f, 0.22f, 0.36f, 1.f);
    c[ImGuiCol_FrameBgActive]   = blueH;
    c[ImGuiCol_Button]          = blue;
    c[ImGuiCol_ButtonHovered]   = blueH;
    c[ImGuiCol_ButtonActive]    = red;
    c[ImGuiCol_Header]          = blue;
    c[ImGuiCol_HeaderHovered]   = blueH;
    c[ImGuiCol_HeaderActive]    = red;
    c[ImGuiCol_Tab]             = ImVec4(0.12f, 0.14f, 0.24f, 1.f);
    c[ImGuiCol_TabHovered]      = redH;
    c[ImGuiCol_TabSelected]     = red;
    c[ImGuiCol_SliderGrab]      = red;
    c[ImGuiCol_SliderGrabActive]= redH;
    c[ImGuiCol_CheckMark]       = redH;
    c[ImGuiCol_NavCursor]       = ImVec4(1.f, 0.85f, 0.25f, 1.f);
    c[ImGuiCol_Separator]       = ImVec4(0.80f, 0.11f, 0.13f, 0.4f);
    s.ScaleAllSizes(s_uiScale);
}

void MenuInit(IDirect3DDevice9* dev, HWND hwnd) {
    QueryPerformanceFrequency(&s_qpf);
    QueryPerformanceCounter(&s_lastFrame);
    s_startCfg = g_cfg;
    s_startTick = GetTickCount();
    IDirect3DSurface9* bb;
    if (SUCCEEDED(dev->GetBackBuffer(0, 0, D3DBACKBUFFER_TYPE_MONO, &bb))) {
        D3DSURFACE_DESC d; bb->GetDesc(&d); s_bbW = d.Width; s_bbH = d.Height; bb->Release();
    }
    IMGUI_CHECKVERSION();
    ImGui::CreateContext();
    ImGuiIO& io = ImGui::GetIO();
    io.IniFilename = nullptr;
    io.LogFilename = nullptr;
    io.ConfigFlags |= ImGuiConfigFlags_NavEnableKeyboard | ImGuiConfigFlags_NavEnableGamepad | ImGuiConfigFlags_NoMouseCursorChange;
    LoadFonts();
    Style();
    ImGui_ImplWin32_Init(hwnd);
    ImGui_ImplDX9_Init(dev);
    io.BackendFlags |= ImGuiBackendFlags_HasGamepad;
    s_origProc = (WNDPROC)SetWindowLongPtrW(hwnd, GWLP_WNDPROC, (LONG_PTR)&AsmrWndProc);
    s_ready = true;
    s_objectsValid = true;
    Log("Menu ready (%ux%u, font %d px)", s_bbW, s_bbH, s_fontPx);
}

void MenuLost() {
    if (s_ready && s_objectsValid) { ImGui_ImplDX9_InvalidateDeviceObjects(); s_objectsValid = false; }
}
void MenuReset() {
    s_objectsValid = true; // objects are recreated by the backend on the next NewFrame
}

// ------------------------------------------------------------------ helpers
static bool s_changed = false;
static void Changed() { s_changed = true; }
static void Tip(const char* t) {
    if (ImGui::IsItemHovered(ImGuiHoveredFlags_DelayShort | ImGuiHoveredFlags_AllowWhenDisabled) || ImGui::IsItemFocused()) {
        if (ImGui::IsItemFocused() && !ImGui::IsItemHovered() && !ImGui::GetIO().NavVisible) return;
        ImGui::SetNextWindowSize(ImVec2(420 * s_uiScale, 0));
        ImGui::BeginTooltip(); ImGui::TextWrapped("%s", t); ImGui::EndTooltip();
    }
}
static void RestartTag() { ImGui::SameLine(); ImGui::TextDisabled("(restart)"); }
static bool Check(const char* l, int* v, const char* tip = nullptr) {
    bool b = *v != 0;
    bool r = ImGui::Checkbox(l, &b);
    if (r) { *v = b ? 1 : 0; Changed(); }
    if (tip) Tip(tip);
    return r;
}
static bool SliderF(const char* l, float* v, float mn, float mx, const char* fmt = "%.2f", const char* tip = nullptr) {
    ImGui::SetNextItemWidth(ImGui::GetContentRegionAvail().x * 0.55f);
    bool r = ImGui::SliderFloat(l, v, mn, mx, fmt);
    if (r) Changed();
    if (tip) Tip(tip);
    return r;
}
static bool ComboI(const char* l, int* v, const char* const* names, const int* values, int n, const char* tip = nullptr) {
    int cur = 0;
    for (int i = 0; i < n; ++i) if (values[i] == *v) cur = i;
    ImGui::SetNextItemWidth(ImGui::GetContentRegionAvail().x * 0.55f);
    bool r = false;
    if (ImGui::BeginCombo(l, names[cur])) {
        for (int i = 0; i < n; ++i) {
            if (ImGui::Selectable(names[i], i == cur)) { *v = values[i]; r = true; Changed(); }
            if (i == cur) ImGui::SetItemDefaultFocus();
        }
        ImGui::EndCombo();
    }
    if (tip) Tip(tip);
    return r;
}

static bool NeedsRestart() {
    const Settings &a = g_cfg, &b = s_startCfg;
    return a.renderer != b.renderer || a.width != b.width || a.height != b.height || a.refresh != b.refresh ||
           a.displayMode != b.displayMode || a.vsync != b.vsync || a.aspect != b.aspect || a.aa != b.aa ||
           a.aniso != b.aniso || a.motionBlur != b.motionBlur || a.renderScale != b.renderScale ||
           a.halo != b.halo || a.particles != b.particles || a.lightShafts != b.lightShafts ||
           a.godRays != b.godRays || a.shadowDetail != b.shadowDetail || a.ssao != b.ssao ||
           a.drawDistance != b.drawDistance || a.cityLife != b.cityLife || a.shadowNoPCF != b.shadowNoPCF ||
           a.modeFilter != b.modeFilter || a.cpuThreads != b.cpuThreads || a.dxvkHud != b.dxvkHud ||
           a.dxvkAniso != b.dxvkAniso || a.lodBias != b.lodBias || a.frameLatency != b.frameLatency || a.gpuNvidia != b.gpuNvidia;
}

// ------------------------------------------------------------------ tabs
static void TabDisplay() {
    ImGui::SeparatorText("Now running");
    ImGui::Text("%u x %u, %s", s_bbW, s_bbH, g_rendererNote);

    ImGui::SeparatorText("Renderer");
    static const char* rn[] = {"Vulkan (DXVK)", "DirectX 9"};
    static const int rv[] = {R_VULKAN, R_D3D9};
    ComboI("Graphics API", &g_cfg.renderer, rn, rv, 2,
           "Vulkan through DXVK is the default: smoother frame times, better performance on AMD and Intel, "
           "and fewer driver crashes. Turn it off to go back to the game's original DirectX 9.");
    RestartTag();

    ImGui::SeparatorText("Screen");
    static const char* dm[] = {"Fullscreen", "Borderless window", "Windowed"};
    static const int dmv[] = {DM_FULLSCREEN, DM_BORDERLESS, DM_WINDOWED};
    ComboI("Display mode", &g_cfg.displayMode, dm, dmv, 3,
           "Borderless covers the whole monitor without exclusive fullscreen, so Alt+Tab is instant. "
           "In borderless mode a lower resolution is scaled up to fill the screen.");
    RestartTag();
    {
        static const char* rs[] = {"50%", "60%", "70%", "80%", "90%", "100%", "110%", "120%", "130%", "140%", "150%", "160%", "170%", "180%", "190%", "200%"};
        static const int rsv[] = {50, 60, 70, 80, 90, 100, 110, 120, 130, 140, 150, 160, 170, 180, 190, 200};
        ComboI("Render scale", &g_cfg.renderScale, rs, rsv, 16,
               "The game renders at this share of the resolution and the picture is scaled to the screen. Above 100% "
               "(supersampling) edges and fine detail are cleaner at a cost in speed; below 100% it is faster and softer. "
               "Anything but 100% uses a borderless window. 200% at 4K needs a fast graphics card.");
        RestartTag();
    }

    // resolutions from the monitor
    static std::vector<std::pair<int, int>> res;
    static std::vector<int> rates;
    if (res.empty()) {
        std::set<std::pair<int, int>> s;
        DEVMODEW d = {}; d.dmSize = sizeof(d);
        for (DWORD i = 0; EnumDisplaySettingsW(nullptr, i, &d); ++i) if (d.dmPelsWidth >= 1024 && d.dmBitsPerPel >= 24) s.insert({(int)d.dmPelsWidth, (int)d.dmPelsHeight});
        res.assign(s.begin(), s.end());
        std::sort(res.begin(), res.end(), [](auto& a, auto& b) { return a.first * a.second > b.first * b.second; });
    }
    char cur[64]; snprintf(cur, 64, "%d x %d", g_cfg.width, g_cfg.height);
    ImGui::SetNextItemWidth(ImGui::GetContentRegionAvail().x * 0.55f);
    if (ImGui::BeginCombo("Resolution", cur)) {
        for (auto& r : res) {
            char l[64]; snprintf(l, 64, "%d x %d  (%.2f:1)", r.first, r.second, (float)r.first / r.second);
            bool sel = r.first == g_cfg.width && r.second == g_cfg.height;
            if (ImGui::Selectable(l, sel)) { g_cfg.width = r.first; g_cfg.height = r.second; g_cfg.refresh = 0; Changed(); }
            if (sel) ImGui::SetItemDefaultFocus();
        }
        ImGui::EndCombo();
    }
    Tip("Any resolution your monitor supports, including 4K and ultrawide. The aspect ratio and field of view follow it automatically.");
    RestartTag();

    rates.clear();
    { DEVMODEW d = {}; d.dmSize = sizeof(d); std::set<int> s;
      for (DWORD i = 0; EnumDisplaySettingsW(nullptr, i, &d); ++i) if ((int)d.dmPelsWidth == g_cfg.width && (int)d.dmPelsHeight == g_cfg.height) s.insert(d.dmDisplayFrequency);
      rates.assign(s.rbegin(), s.rend()); }
    char rl[32]; if (g_cfg.refresh > 0) snprintf(rl, 32, "%d Hz", g_cfg.refresh); else snprintf(rl, 32, "Highest");
    ImGui::BeginDisabled(g_cfg.displayMode != DM_FULLSCREEN);
    ImGui::SetNextItemWidth(ImGui::GetContentRegionAvail().x * 0.55f);
    if (ImGui::BeginCombo("Refresh rate", rl)) {
        if (ImGui::Selectable("Highest", g_cfg.refresh == 0)) { g_cfg.refresh = 0; Changed(); }
        for (int r : rates) { char l[32]; snprintf(l, 32, "%d Hz", r); if (ImGui::Selectable(l, g_cfg.refresh == r)) { g_cfg.refresh = r; Changed(); } }
        ImGui::EndCombo();
    }
    Tip("Fullscreen only. Borderless and windowed use the desktop refresh rate.");
    ImGui::EndDisabled();
    RestartTag();

    Check("Vertical sync", &g_cfg.vsync, "Removes tearing. With a frame rate cap at or below your refresh rate this adds very little latency.");
    RestartTag();
    static const char* ar[] = {"Automatic (match resolution)", "32:9", "21:9", "16:9", "16:10", "4:3", "5:4"};
    static const int arv[] = {4, 6, 5, 3, 2, 1, 0};
    ComboI("Aspect ratio", &g_cfg.aspect, ar, arv, 7,
           "Automatic follows the resolution, so 21:9, 32:9 and every other shape are right instead of stretched. The others tell the game the screen has that shape, whatever the resolution.");
    RestartTag();
}

static void TabPerformance() {
    ImGui::SeparatorText("Frame rate");
    static const char* fn[] = {"Match refresh rate", "30", "60", "75", "90", "100", "120", "144", "165", "175", "180", "200", "240", "280", "300", "360", "500 (uncapped)"};
    static const int fv[] = {0, 30, 60, 75, 90, 100, 120, 144, 165, 175, 180, 200, 240, 280, 300, 360, 500};
    if (ComboI("Frame rate limit", &g_cfg.fpsCap, fn, fv, 17,
               "The game was locked to 60 FPS. The engine now runs at this rate with the real frame time, so the game speed stays right, and frames are paced precisely. Applies instantly."))
        PatchesUpdate();
    if (!g_patchFps) ImGui::TextColored(ImVec4(1, .5f, .3f, 1), "Frame limiter not found in this Game.exe - the cap cannot be changed.");
    Check("Show FPS counter", &g_cfg.showFps);

    ImGui::SeparatorText("Field of view");
    float base = FovCurrentBaseH();
    bool custom = g_cfg.fov > 1.f;
    if (ImGui::Checkbox("Custom field of view", &custom)) {
        g_cfg.fov = custom ? roundf(base) : 0.f;
        Changed(); PatchesUpdate();
    }
    Tip("Widens or narrows the world and cutscene camera by the same amount for every camera mode, so web-swinging still "
        "widens the view and zoomed shots still zoom. Menus, loading screens and the HUD keep their size.");
    ImGui::BeginDisabled(!custom || !g_patchFov);
    float f = custom ? g_cfg.fov : roundf(base);
    if (SliderF("Horizontal FOV", &f, 50.f, 120.f, "%.0f deg",
                "Measured across the screen at your aspect ratio, for the standard camera (walking, fighting, perching).")) {
        g_cfg.fov = roundf(f); PatchesUpdate();
    }
    ImGui::EndDisabled();
    Check("Lock FOV in cutscenes", &g_cfg.fovLockCutscenes,
          "Story cutscenes keep the game's own field of view; your setting applies again when gameplay resumes.");
    ImGui::TextDisabled("Game default: %.0f deg (45 deg vertical, from the game's own camera data)", base);
    if (custom) ImGui::TextDisabled("Web-swinging: %.0f deg in the original game, %.0f deg with this setting", FovSwingH(false), FovSwingH(true));
    float live = FovLiveH(false);
    if (live > 1.f) ImGui::TextDisabled("Camera right now: %.0f deg from the game, shown at %.0f deg", live, FovLiveH(true));
    if (ImGui::Button("Back to game default")) { g_cfg.fov = 0.f; Changed(); PatchesUpdate(); }
    if (ImGui::TreeNode("Advanced")) {
        ImGui::TextWrapped("The slider is matched to the game's standard 45 degree camera. If a mod or a level changes the standard "
                           "camera, stand still in normal gameplay and use the current view as the reference instead.");
        if (ImGui::Button("Use the current view as the reference")) { FovUseCurrentAsDefault(); Changed(); }
        ImGui::SameLine();
        if (ImGui::Button("Use the game's 45 degrees")) { FovResetDefault(); Changed(); }
        if (g_cfg.fovBaseV > 1.f) ImGui::TextDisabled("Reference: %.1f deg vertical (custom)", g_cfg.fovBaseV);
        ImGui::TreePop();
    }
    if (!g_patchFov) ImGui::TextColored(ImVec4(1, .5f, .3f, 1), "Camera code not found in this Game.exe - FOV cannot be changed.");

    ImGui::SeparatorText("Camera");
    static const char* cc[] = {"Off", "Slow (half speed)", "Game speed"};
    static const int ccv[] = {0, 1, 2};
    ComboI("Auto-center", &g_cfg.camCenter, cc, ccv, 3,
           "On foot, the camera turns back behind Spider-Man as he runs. Slow takes twice as long as the original game. "
           "Off leaves the camera where you point it.");
    Check("Auto-center in fights", &g_cfg.camCombatCenter,
          "In fights the camera turns to follow the action, at the game's own speed. Off leaves it where you point it.");
    bool same = !g_cfg.camStandZoom;
    if (ImGui::Checkbox("Same distance standing still", &same)) { g_cfg.camStandZoom = !same; Changed(); }
    Tip("The game moves the camera in close when Spider-Man stands still and back out when he walks or runs. "
        "On keeps it at the walking and running distance all the time.");
    Check("Camera shake", &g_cfg.cameraShake, "The shaking of the camera on hard landings, explosions and big enemies' steps.");
    ImGui::TextDisabled("Camera options apply at once (auto-center in fights: from the next fight).");
}

static void TabGraphics() {
    ImGui::SeparatorText("Anti-aliasing");
    static const char* am[] = {"Off", "FXAA (the game's)", "FXAA Ultra", "SMAA Low", "SMAA Medium", "SMAA High", "SMAA Ultra", "Temporal SMAA", "TAA"};
    static const int amv[] = {0, 1, 6, 2, 3, 4, 5, 7, 8};
    ComboI("Anti-aliasing", &g_cfg.aaMode, am, amv, 9,
           "Smooths jagged edges where the game does it, before the HUD, so text and icons stay sharp. SMAA follows the "
           "shape of each edge and keeps textures crisp. FXAA Ultra catches more faint and long edges than FXAA, "
           "then sharpens everything but the edges, so textures stay crisp. Temporal SMAA adds a second sample per pixel from the "
           "frame before (the camera moves a quarter pixel each frame), which calms shimmering on thin and shiny detail. TAA blends "
           "many frames, each seen from a slightly different spot: the most stable picture, a little softer; characters keep "
           "their detail. TAA is the default. Applies at once.");
    if (g_cfg.aaMode == 8)
        SliderF("TAA sharpness", &g_cfg.taaSharp, 0.f, 1.f, "%.2f", "How much TAA's picture is sharpened (contrast-adaptive, so edges do not ring). 0 shows TAA as it blends.");
    if (g_cfg.aaMode == 8)
        Check("SMAA where TAA has no history", &g_cfg.taaFallback, "Where TAA has no earlier picture to blend with (something just came into view, the screen's edge, a cut, characters in motion), edges are smoothed with SMAA 1x of the current frame instead. Costs about 0.2 ms at 4K.");
    ImGui::TextDisabled("For supersampling on top, raise Render scale on the Display tab (140%% is about 2x, 200%% is 4x).");
    ImGui::SeparatorText("Quality");
    static const char* pn[] = {"Very Low", "Low", "Medium", "High", "Amazing", "Custom"};
    static const int pv[] = {0, 1, 2, 3, 4, 5};
    int p = g_cfg.preset;
    if (ComboI("Preset", &p, pn, pv, 6, "Same presets as the launcher. Changing any option below switches to Custom.")) {
        if (p <= 4) SettingsApplyPreset(p); else g_cfg.preset = 5;
    }
    RestartTag();
    int before = s_changed; s_changed = false;
    static const char* af[] = {"Off", "2x", "4x", "8x", "16x"}; static const int afv[] = {0, 2, 4, 8, 16};
    ComboI("Texture filtering", &g_cfg.aniso, af, afv, 5);
    static const char* sd[] = {"Low", "Medium", "High", "Very High"}; static const int sdv[] = {1, 2, 3, 4};
    ComboI("Shadow detail", &g_cfg.shadowDetail, sd, sdv, 4);
    static const char* sr[] = {"Automatic", "1024", "2048", "4096", "8192"}; static const int srv[] = {0, 1024, 2048, 4096, 8192};
    ComboI("Shadow resolution", &g_cfg.shadowRes, sr, srv, 5, "Size of the shadow map. Automatic is the game's own: 1024 to 4096 by shadow detail. 8192 gives the sharpest shadows.");
    static const char* so[] = {"Off", "Low", "High"}; static const int sov[] = {0, 1, 3};
    ComboI("Ambient occlusion", &g_cfg.ssao, so, sov, 3);
    static const char* lmh[] = {"Low", "Medium", "High"}; static const int lmhv[] = {1, 2, 3};
    static const char* ls[] = {"Off", "Low", "Medium", "High"}; static const int lsv[] = {0, 1, 2, 3};
    ComboI("Light shafts", &g_cfg.lightShafts, ls, lsv, 4, "The beams of light from lamps and through windows. Off applies at once, the quality steps after a restart.");
    ComboI("Particles", &g_cfg.particles, lmh, lmhv, 3);
    ComboI("City life density", &g_cfg.cityLife, lmh, lmhv, 3,
           "Traffic and pedestrians. PCGamingWiki: Low can stop street-level audio from cutting out on some systems.");
    Check("God rays", &g_cfg.godRays);
    Check("Depth of field", &g_cfg.dof);
    Check("Motion blur", &g_cfg.motionBlur);
    Check("Bloom", &g_cfg.bloom);
    Check("Heat haze", &g_cfg.heat);
    Check("Halo glow", &g_cfg.halo);
    Check("Lens flare", &g_cfg.lensFlare, "The blue streak lines and star flares on lights, and the lens flares in the city.");
    Check("HUD at screen edges", &g_cfg.hudEdges, "On a screen wider than 16:9 (ultrawide), the HUD's corner and side pieces sit at the screen's edges. Off: the whole HUD stays in the middle 16:9 part, as on a 16:9 screen. Menus always stay in the middle.");
    Check("Web Rush overlay", &g_cfg.webRushOverlay, "The view from inside Spider-Man's mask while you hold Web Rush: the tint and the hex-patterned lenses. Off shows the world as it is (the target markers stay).");
    ImGui::BeginDisabled(!g_cfg.webRushOverlay);
    Check("Fit the Web Rush overlay to the screen", &g_cfg.screenFxFit, "The overlay is made for the game's own field of view on a 16:9 screen. With a wider field of view or an ultrawide screen its edges showed: hard edges, light strips at the sides and the lenses shrunk into the middle. This draws it as the game would at its own field of view, stretched to the width of wider screens.");
    ImGui::EndDisabled();
    Check("Compatible shadow filtering", &g_cfg.shadowNoPCF,
          "Turn on if shadows flicker, look blocky or vanish (mostly an AMD / Intel problem on DirectX 9).");
    if (s_changed) g_cfg.preset = 5;
    s_changed = s_changed || before;
    ImGui::TextDisabled("Quality options apply after a restart.");
    static const char* dd[] = {"Original", "Automatic", "150%", "200%", "300%", "400%"}; static const int ddv[] = {0, 1, 150, 200, 300, 400};
    ComboI("Detail distance", &g_cfg.lodDistance, dd, ddv, 6,
           "How far away buildings, cars, people and props keep their detailed models, and how far small things are drawn at all. The game was "
           "set up for a narrow view: a wide field of view alone brought the simple models more than twice as near. Automatic draws as much "
           "as the PC has time for at your frame rate, from the game's distance up to 4 times as far. Applies at once.");
    static const char* rd[] = {"Original", "High", "Ultra"}; static const int rdv[] = {0, 1, 2};
    ComboI("Shadow distance", &g_cfg.shadowRange, rd, rdv, 3,
           "The sun's shadows in the city. The game stops small things (cars, people, lamps) casting a shadow from about 25 m on and spends most of the "
           "shadow map close to the camera. High spreads it evenly and keeps the small shadows; Ultra also reaches 1.6 times as far. Applies at once.");
    Check("Sun shadows from both sides of walls", &g_cfg.shadowTwoSided,
          "Walls seen from behind the sun cast no shadow in the original (one-sided surfaces), so light leaked through them. Applies at once.");
    Check("Film grain (the game's)", &g_cfg.gameGrain, "The game's own grain, drawn in some levels and cutscenes. Applies at once.");
    Check("Color grading (the game's)", &g_cfg.gameGrading, "The game's own color look for each place. Off shows the colors before it. Applies at once.");
    Check("Fog (the game's)", &g_cfg.gameFog, "The game's own fog and haze. Off gives a clear view into the distance. Applies at once.");
    Check("Sharp shadows on characters (full light boxes)", &g_cfg.shadowFullBoxes,
          "Each shadowed light gets its whole quarter of the shadow map instead of a quarter or half of it: shadows cast onto characters (a collar on a coat, hair on a face) are 2 to 4 times as detailed. Applies at once.");
    Check("Four-tap shadow filter on characters", &g_cfg.shadowTapFix,
          "The game sends characters' shaders a shadow map size of 0, so three of their four shadow filter taps miss and the shadow shows hard steps. This fills it in (the shadow stays as dark as before). Applies at once.");
    Check("Shadow bias follows resolution", &g_cfg.shadowBiasFix,
          "With shadow maps above 2048 the game's shadow bias shrinks, and faces and clothes start shadowing themselves: small hard-edged marks and thin streaks. This gives characters the bias the game was tuned for (the level keeps the game's own, so walls still block light at their foot). Applies at once.");
    Check("Keep the lab light in the lab", &g_cfg.lightLeakFix,
          "Oscorp's BioDome lab light (chapter 1) shone through the walls into the corridors around the lab, with the robot's shadow moving in it: its shadows leave out the walls. This keeps that light to the lab. Applies at once.");
    Check("Lamp shadow edge fix", &g_cfg.shadowEdgeFix,
          "Some lamps leak a thin line of light past the edge of a door frame (the diagonal line on the BIOLAB doors in Oscorp). This keeps the frame's shadow going to the edge of the lamp's beam. Applies at once.");

    ImGui::SeparatorText("Vulkan (DXVK)");
    ImGui::BeginDisabled(g_cfg.renderer != R_VULKAN);
    Check("Force 16x texture filtering", &g_cfg.dxvkAniso, "Sharper ground and wall textures at an angle, on every surface.");
    SliderF("Texture sharpness (LOD bias)", &g_cfg.lodBias, -1.5f, 0.f, "%.2f", "Negative values pick sharper texture mipmaps. Can shimmer below -0.75.");
    static const char* fl[] = {"1 (lowest latency)", "2", "3"}; static const int flv[] = {1, 2, 3};
    ComboI("Frames queued", &g_cfg.frameLatency, fl, flv, 3, "How many frames the CPU may prepare ahead. 1 feels most responsive.");
    Check("Report a GeForce to the game", &g_cfg.gpuNvidia,
          "The game has separate code for AMD cards (depth formats, shadow sampling) and was tuned on GeForce cards. "
          "With this on it takes its GeForce path on any GPU, as PCGamingWiki's fix does. Your real GPU still does the work.");
    Check("DXVK performance overlay", &g_cfg.dxvkHud, "GPU name, frame times, GPU load and memory in the top left corner.");
    ImGui::EndDisabled();
    RestartTag();
}

static void TabPostFx() {
    Check("Enable post-processing", &g_cfg.pfxEnabled);
    if (!g_pfxError.empty()) ImGui::TextColored(ImVec4(1, .5f, .3f, 1), "Post-processing error: %s", g_pfxError.c_str());
    ImGui::BeginDisabled(!g_cfg.pfxEnabled);
    static const char* pn[] = {"Off", "Clean", "Vivid", "Cinematic", "Comic Book", "Noir", "Golden Hour", "Night City", "Custom"};
    static const int pv[] = {0, 1, 2, 3, 4, 5, 6, 7, 8};
    int p = g_cfg.pfxPreset;
    if (ComboI("Look", &p, pn, pv, 9)) { if (p <= 7) PostFxApplyPreset(p); else g_cfg.pfxPreset = 8; }
    static bool compare = false;
    ImGui::Checkbox("Compare with original (left side)", &compare);
    g_pfxSplit = compare ? 0.5f : 0.f;

    int before = s_changed; s_changed = false;
    ImGui::SeparatorText("Detail");
    if (Check("Chromatic aberration", &g_cfg.chromaOn, "Color fringes toward the screen edges, like a cheap lens.") && g_cfg.chromaOn && g_cfg.chroma <= 0.f) g_cfg.chroma = 0.25f;
    ImGui::BeginDisabled(!g_cfg.chromaOn);
    SliderF("Aberration strength", &g_cfg.chroma, 0.f, 1.f);
    ImGui::EndDisabled();
    ImGui::SeparatorText("Bloom");
    Check("Soft bloom", &g_cfg.bloomFx);
    SliderF("Bloom amount", &g_cfg.bloomAmount, 0.f, 1.f);
    SliderF("Bloom threshold", &g_cfg.bloomThreshold, 0.f, 1.f);
    SliderF("Bloom radius", &g_cfg.bloomRadius, 0.25f, 3.f);
    ImGui::SeparatorText("Color");
    SliderF("Exposure", &g_cfg.exposure, -2.f, 2.f, "%.2f EV");
    SliderF("Brightness", &g_cfg.brightness, -1.f, 1.f);
    SliderF("Contrast", &g_cfg.contrast, 0.5f, 1.6f);
    SliderF("Saturation", &g_cfg.saturation, 0.f, 2.f);
    SliderF("Vibrance", &g_cfg.vibrance, -1.f, 1.f, "%.2f", "Boosts dull colors more than colors that are already strong.");
    SliderF("Gamma", &g_cfg.gamma, 0.5f, 2.f);
    SliderF("Temperature", &g_cfg.temperature, -1.f, 1.f, "%.2f", "Negative is cooler (blue), positive is warmer (orange).");
    SliderF("Tint", &g_cfg.tint, -1.f, 1.f, "%.2f", "Negative is magenta, positive is green.");
    ImGui::SeparatorText("Tone");
    SliderF("Shadows", &g_cfg.shadows, -1.f, 1.f);
    SliderF("Midtones", &g_cfg.midtones, -1.f, 1.f);
    SliderF("Highlights", &g_cfg.highlights, -1.f, 1.f);
    static const char* tm[] = {"None", "Filmic (ACES)", "Soft (Reinhard)", "Punchy (Hable)"}; static const int tmv[] = {0, 1, 2, 3};
    ComboI("Tone curve", &g_cfg.tonemap, tm, tmv, 4);
    ImGui::SeparatorText("Lens and film");
    if (Check("Vignette", &g_cfg.vignetteOn, "Darkens the screen corners.") && g_cfg.vignetteOn && g_cfg.vignette <= 0.f) g_cfg.vignette = 0.35f;
    ImGui::BeginDisabled(!g_cfg.vignetteOn);
    SliderF("Vignette strength", &g_cfg.vignette, 0.f, 1.f);
    SliderF("Vignette size", &g_cfg.vignetteRadius, 0.2f, 1.2f);
    SliderF("Vignette softness", &g_cfg.vignetteSoft, 0.05f, 1.f);
    ImGui::EndDisabled();
    SliderF("Film grain", &g_cfg.grain, 0.f, 1.f);
    SliderF("Grain size", &g_cfg.grainSize, 0.5f, 3.f);
    Check("Dithering", &g_cfg.dither, "Hides color banding in skies and dark scenes.");
    if (s_changed) g_cfg.pfxPreset = 8;
    s_changed = s_changed || before;
    if (ImGui::Button("Reset this look")) PostFxApplyPreset(g_cfg.pfxPreset > 7 ? 1 : g_cfg.pfxPreset);
    ImGui::EndDisabled();
    ImGui::TextDisabled("Post-processing applies instantly.");
}

static void TabController() {
    ImGui::SeparatorText("Connected");
    ImGui::TextUnformatted(InputDescribePads().c_str());
    Check("PlayStation, Switch and other controllers", &g_cfg.padExtra,
          "DualShock 4, DualSense, Switch Pro and most other pads work as player one when no Xbox controller is plugged in. "
          "On-screen prompts stay in the Xbox style.");
    static const char* mc[] = {"Back + Start  (Share + Options)", "L3 + R3  (click both sticks)", "Keyboard only (F1)"};
    static const int mcv[] = {1, 2, 0};
    ComboI("Open this menu with", &g_cfg.menuCombo, mc, mcv, 3);
    ImGui::SeparatorText("Camera stick");
    SliderF("Horizontal speed", &g_cfg.camSensX, 0.25f, 2.f, "%.2fx");
    SliderF("Vertical speed", &g_cfg.camSensY, 0.25f, 2.f, "%.2fx");
    SliderF("Response curve", &g_cfg.stickCurve, 0.5f, 2.5f, "%.2f", "Above 1 gives finer aim near the center, below 1 makes small movements faster.");
    SliderF("Right stick deadzone", &g_cfg.deadzoneR, 0.f, 0.4f, "%.2f", "Extra deadzone on top of the game's. Raise it if the camera drifts.");
    Check("Invert horizontal", &g_cfg.invertX);
    Check("Invert vertical", &g_cfg.invertY);
    ImGui::SeparatorText("Movement and buttons");
    SliderF("Left stick deadzone", &g_cfg.deadzoneL, 0.f, 0.4f, "%.2f", "Raise it if Spider-Man walks on his own.");
    SliderF("Vibration", &g_cfg.vibration, 0.f, 2.f, "%.2fx");
    Check("Swap A and B (Nintendo layout)", &g_cfg.swapAB);
    ImGui::TextDisabled("Controller options apply instantly.");
    ImGui::TextDisabled("To give any button another job: the game's Settings, CONTROLLER tab.");
    ImGui::TextDisabled("Keyboard and mouse keys: the game's Settings, CONTROLS, CONTROLS SCHEME, then Q / E.");
}

static void TabFixes() {
    ImGui::SeparatorText("Applied automatically");
    ImGui::BulletText("60 FPS cap removed%s", g_patchFps ? "" : "  (NOT FOUND in this Game.exe)");
    ImGui::BulletText("Field of view control%s", g_patchFov ? "" : "  (NOT FOUND in this Game.exe)");
    ImGui::BulletText("Launcher no longer needed: settings live here (fixes the greyed-out Launch button and 2 GB VRAM bar)");
    ImGui::BulletText("Correct aspect ratio and FOV for ultrawide and other screen shapes; menus, HUD and videos stay 16:9, unstretched");
    ImGui::BulletText("Video memory reported below 2 GB (the engine overflows with modern cards)");
    ImGui::BulletText("No safe-mode fallback after an unclean exit");
    ImGui::BulletText("4GB patch: %s", LaaApplied() ? "applied (the game can use 4 GB of memory)"
                                                    : "not applied (turn on the option below and restart)");
    ImGui::BulletText("Game Settings menu: %s", g_nativeData ? "VIDEO, GRAPHICS and CONTROLLER tabs added"
                                                             : "original (turn on the option below and restart)");

    ImGui::SeparatorText("Options");
    Check("Steady frame time", &g_cfg.steadyTime,
          "Frames shown at a steady rate (VSync or the limiter) give the game exactly the frame period, so everything moves the same "
          "amount each frame. Measured differences are paid back slowly, so the game never drifts from real time.");
    Check("Physics at the frame rate", &g_cfg.physSync,
          "The game steps physics in fixed 1/60 s steps, so above 60 FPS physics objects moved only on some frames. "
          "With this on it steps once per frame (still 60 Hz below 60 FPS). Turning it on takes a restart if it was off at start.");
    Check("Game logic at the frame rate", &g_cfg.tickSync,
          "The game runs its logic (Spider-Man's moves, the web swing, enemies, what the camera follows) in fixed 1/60 s ticks, so "
          "above 60 FPS Spider-Man moved only on every other frame, which showed as stutter while swinging. With this on it ticks "
          "once per frame (still 60 Hz below 60 FPS). Applies at once.");
    Check("Smooth cutscenes", &g_cfg.smoothCutscenes,
          "Cutscenes take their timing from their soundtrack, which the game reads in whole milliseconds, so the picture moved in "
          "uneven steps and now and then stood still for a frame. With this on they move by the frame time and are steered "
          "gently toward the soundtrack, so they stay in step with the voices.");
    {
        ImGui::BeginDisabled(!g_cfg.smoothCutscenes);
        ImGui::SetNextItemWidth(ImGui::GetContentRegionAvail().x * 0.55f);
        if (ImGui::SliderInt("Lip sync (ms)", &g_cfg.lipSyncMs, -100, 300, "%d ms")) Changed();
        Tip("How far cutscene pictures are held behind their soundtrack (the sound that much ahead); 10 ms by default. "
            "Raise it if mouths still move before the words, lower it if they move after. Works with Smooth cutscenes.");
        ImGui::EndDisabled();
    }
    Check("Fix the screen shape", &g_cfg.aspectFix,
          "Gives the game the picture's real shape. Without it, ultrawide and windowed screens stretch the menus and HUD.");
    Check("Skip start-up movies", &g_cfg.skipIntros, "Marvel, Columbia, Activision and Beenox logos and the Oscorp intro. The five files in "
          "Video\\LogosIntros get \".asmr-off\" added to their names; turning this off renames them back. Applies on the next start.");
    Check("4GB patch Game.exe automatically", &g_cfg.autoLaa,
          "Lets the 32-bit game use 4 GB of memory instead of 2 GB. The mod sets the flag on Game.exe once and restarts the game "
          "into it; the original is kept as Game.exe.4gb-backup.");
    Check("VIDEO, GRAPHICS and CONTROLLER tabs in the game's Settings menu", &g_cfg.nativeRows,
          "Adds VIDEO, GRAPHICS and CONTROLLER to Settings in the game's own menus, in the game's six languages. Their data goes into "
          "Data\\Common.pkz (its original header is kept in ASMReborn\\backup); turning this off puts the original back on the next start.");
    RestartTag();
    Check("Skip the old launcher", &g_cfg.skipLauncher,
          "Starting ASMLauncher.exe (or the game from Steam) opens the game straight away. Hold Shift while starting to see the launcher.");
    Check("Clean display mode list", &g_cfg.modeFilter,
          "Gives the engine a short list of refresh rates per resolution. Fixes start-up crashes and the 800x600 fallback on "
          "monitors and laptops that report many modes.");
    RestartTag();
    static const char* cl[] = {"Off", "4", "8", "12", "16"}; static const int clv[] = {0, 4, 8, 12, 16};
    ComboI("Run the game on N CPU threads", &g_cfg.cpuThreads, cl, clv, 5,
           "Keeps the game on the first N threads of your CPU. The 2012 engine was built for 2-8 cores: try 8 only if the "
           "game crashes at random on a CPU with many threads. Off uses all threads.");
    RestartTag();
    Check("High precision timer", &g_cfg.highPrioTimer, "1 ms Windows timer for even frame pacing.");
    RestartTag();

    ImGui::SeparatorText("Files");
    ImGui::TextWrapped("Settings: ASMReborn\\ASMReborn.ini    Log: ASMReborn\\ASMReborn.log");
    if (ImGui::Button("Open mod folder")) ShellExecuteW(nullptr, L"open", g_modDir.c_str(), nullptr, nullptr, SW_SHOWNORMAL);
}

static void TabAbout() {
    ImGui::Text("%s %s", ASMR_NAME, ASMR_VERSION);
    ImGui::TextWrapped("Modern PC fixes and options for The Amazing Spider-Man (2012).");
    ImGui::SeparatorText("Controls");
    ImGui::BulletText("F1 or Back + Start: open / close this menu");
    ImGui::BulletText("Controller: D-pad or left stick to move, A to change, B to go back, LB / RB to switch tabs");
    ImGui::BulletText("Keyboard: arrow keys, Enter and Escape, or the mouse");
    ImGui::BulletText("The game ignores your controller, keyboard and mouse while the menu is open");
    ImGui::BulletText("B or Escape closes the menu");
    ImGui::SeparatorText("Built with");
    ImGui::BulletText("DXVK %s - Vulkan translation (zlib license)", "3.2.1");
    ImGui::BulletText("SDL2 - controller support (zlib license)");
    ImGui::BulletText("Dear ImGui - this menu (MIT license)");
}

// ------------------------------------------------------------------ frame
static void FeedPad(ImGuiIO& io) {
    XINPUT_STATE st;
    bool ok = InputPoll(st);
    WORD b = ok ? st.Gamepad.wButtons : 0;
    if (g_cfg.swapAB) { WORD a = b & XINPUT_GAMEPAD_A, bb = b & XINPUT_GAMEPAD_B; b = (b & ~0x3000) | (a ? XINPUT_GAMEPAD_B : 0) | (bb ? XINPUT_GAMEPAD_A : 0); }
    struct { WORD x; ImGuiKey k; } m[] = {
        {XINPUT_GAMEPAD_A, ImGuiKey_GamepadFaceDown}, {XINPUT_GAMEPAD_B, ImGuiKey_GamepadFaceRight},
        {XINPUT_GAMEPAD_X, ImGuiKey_GamepadFaceLeft}, {XINPUT_GAMEPAD_Y, ImGuiKey_GamepadFaceUp},
        {XINPUT_GAMEPAD_DPAD_UP, ImGuiKey_GamepadDpadUp}, {XINPUT_GAMEPAD_DPAD_DOWN, ImGuiKey_GamepadDpadDown},
        {XINPUT_GAMEPAD_DPAD_LEFT, ImGuiKey_GamepadDpadLeft}, {XINPUT_GAMEPAD_DPAD_RIGHT, ImGuiKey_GamepadDpadRight},
        {XINPUT_GAMEPAD_LEFT_SHOULDER, ImGuiKey_GamepadL1}, {XINPUT_GAMEPAD_RIGHT_SHOULDER, ImGuiKey_GamepadR1},
        {XINPUT_GAMEPAD_START, ImGuiKey_GamepadStart}, {XINPUT_GAMEPAD_BACK, ImGuiKey_GamepadBack},
    };
    for (auto& e : m) io.AddKeyEvent(e.k, (b & e.x) != 0);
    auto axis = [&](ImGuiKey k, float v) { v = (v - 0.25f) / 0.75f; io.AddKeyAnalogEvent(k, v > 0.f, v < 0 ? 0 : v > 1 ? 1 : v); };
    float lx = ok ? st.Gamepad.sThumbLX / 32767.f : 0, ly = ok ? st.Gamepad.sThumbLY / 32767.f : 0;
    axis(ImGuiKey_GamepadLStickLeft, -lx); axis(ImGuiKey_GamepadLStickRight, lx);
    axis(ImGuiKey_GamepadLStickUp, ly);    axis(ImGuiKey_GamepadLStickDown, -ly);
    io.AddKeyAnalogEvent(ImGuiKey_GamepadL2, ok && st.Gamepad.bLeftTrigger > 60, ok ? st.Gamepad.bLeftTrigger / 255.f : 0);
    io.AddKeyAnalogEvent(ImGuiKey_GamepadR2, ok && st.Gamepad.bRightTrigger > 60, ok ? st.Gamepad.bRightTrigger / 255.f : 0);
}

static void FeedMouse(ImGuiIO& io) {
    RECT cr; GetClientRect(g_hwnd, &cr);
    float sx = cr.right > 0 ? (float)s_bbW / cr.right : 1.f, sy = cr.bottom > 0 ? (float)s_bbH / cr.bottom : 1.f;
    if (s_cursorX < 0) { s_cursorX = s_bbW * 0.5f; s_cursorY = s_bbH * 0.5f; }
    if (GetTickCount() - s_lastMouseMsg < 250) {
        POINT p; GetCursorPos(&p); ScreenToClient(g_hwnd, &p);
        s_cursorX = p.x * sx; s_cursorY = p.y * sy;
    } else {
        s_cursorX += g_mouseDX * 1.2f * s_uiScale; s_cursorY += g_mouseDY * 1.2f * s_uiScale;
        s_cursorX = std::min(std::max(s_cursorX, 0.f), (float)s_bbW - 1);
        s_cursorY = std::min(std::max(s_cursorY, 0.f), (float)s_bbH - 1);
        if (g_mouseButtons != s_prevDiButtons) {
            io.AddMouseButtonEvent(0, (g_mouseButtons & 1) != 0);
            io.AddMouseButtonEvent(1, (g_mouseButtons & 2) != 0);
            s_prevDiButtons = g_mouseButtons;
        }
    }
    g_mouseDX = g_mouseDY = 0;
    io.AddMousePosEvent(s_cursorX, s_cursorY);
}

// A short note at the bottom of the screen, for the game's own Settings menu ("applies after a restart").
static char s_note[160];
static DWORD s_noteTick = 0;
void MenuNote(const char* text) {
    snprintf(s_note, sizeof(s_note), "%s", text);
    s_noteTick = GetTickCount();
}

void MenuDraw(IDirect3DDevice9* dev) {
    if (!s_ready) return;
    LARGE_INTEGER now; QueryPerformanceCounter(&now);
    float dt = (float)(now.QuadPart - s_lastFrame.QuadPart) / s_qpf.QuadPart;
    s_lastFrame = now;
    if (dt > 0) { s_ms = s_ms * 0.92f + dt * 1000.f * 0.08f; s_fps = s_ms > 0 ? 1000.f / s_ms : 0; }

    bool toast = GetTickCount() - s_startTick < 9000;
    bool note = s_noteTick && GetTickCount() - s_noteTick < 3500;
    if (!g_menuOpen && !g_cfg.showFps && !toast && !note) return;

    IDirect3DSurface9* bb;
    if (SUCCEEDED(dev->GetBackBuffer(0, 0, D3DBACKBUFFER_TYPE_MONO, &bb))) {
        D3DSURFACE_DESC d; bb->GetDesc(&d); bb->Release();
        if (d.Width != s_bbW || d.Height != s_bbH) {
            s_bbW = d.Width; s_bbH = d.Height;
            ImGui_ImplDX9_InvalidateDeviceObjects();
            LoadFonts(); Style();
        }
    }
    ImGui_ImplDX9_NewFrame();
    ImGui_ImplWin32_NewFrame();
    ImGuiIO& io = ImGui::GetIO();
    io.DisplaySize = ImVec2((float)s_bbW, (float)s_bbH);
    io.MouseDrawCursor = g_menuOpen;
    if (g_menuOpen) { FeedPad(io); FeedMouse(io); }
    else { g_mouseDX = g_mouseDY = 0; }
    ImGui::NewFrame();

    if (g_cfg.showFps) {
        char t[64]; snprintf(t, 64, "%.0f FPS  %.1f ms", s_fps, s_ms);
        ImVec2 sz = ImGui::CalcTextSize(t);
        ImVec2 pos(s_bbW - sz.x - 18 * s_uiScale, 12 * s_uiScale);
        ImDrawList* dl = ImGui::GetForegroundDrawList();
        dl->AddRectFilled(ImVec2(pos.x - 8, pos.y - 4), ImVec2(pos.x + sz.x + 8, pos.y + sz.y + 4), IM_COL32(0, 0, 0, 150), 4);
        dl->AddText(pos, IM_COL32(255, 255, 255, 235), t);
    }
    if (note && !g_menuOpen) {
        ImVec2 sz = ImGui::CalcTextSize(s_note);
        float a = std::min(1.f, (3500 - (GetTickCount() - s_noteTick)) / 600.f);
        ImVec2 pos((s_bbW - sz.x) * 0.5f, s_bbH - sz.y - 30 * s_uiScale);
        ImDrawList* dl = ImGui::GetForegroundDrawList();
        dl->AddRectFilled(ImVec2(pos.x - 16, pos.y - 10), ImVec2(pos.x + sz.x + 16, pos.y + sz.y + 10), IM_COL32(0, 0, 0, (int)(200 * a)), 6);
        dl->AddText(pos, IM_COL32(255, 255, 255, (int)(255 * a)), s_note);
        toast = false;
    }
    if (toast && !g_menuOpen) {
        const char* t = "The " ASMR_NAME " " ASMR_VERSION;
        ImVec2 sz = ImGui::CalcTextSize(t);
        float a = std::min(1.f, (9000 - (GetTickCount() - s_startTick)) / 1000.f);
        ImVec2 pos((s_bbW - sz.x) * 0.5f, s_bbH - sz.y - 60 * s_uiScale);
        ImDrawList* dl = ImGui::GetForegroundDrawList();
        dl->AddRectFilled(ImVec2(pos.x - 16, pos.y - 10), ImVec2(pos.x + sz.x + 16, pos.y + sz.y + 10), IM_COL32(160, 20, 26, (int)(210 * a)), 6);
        dl->AddText(pos, IM_COL32(255, 255, 255, (int)(255 * a)), t);
    }

    if (g_menuOpen) {
        ImVec2 size(std::min(980.f * s_uiScale, s_bbW * 0.92f), std::min(760.f * s_uiScale, s_bbH * 0.9f));
        ImGui::SetNextWindowSize(size, ImGuiCond_Always);
        ImGui::SetNextWindowPos(ImVec2(s_bbW * 0.5f, s_bbH * 0.5f), ImGuiCond_Always, ImVec2(0.5f, 0.5f));
        static bool focused = false;
        if (!focused) { ImGui::SetNextWindowFocus(); focused = true; }
        bool open = true;
        if (ImGui::Begin(ASMR_NAME "  " ASMR_VERSION "###asmr", &open, ImGuiWindowFlags_NoCollapse | ImGuiWindowFlags_NoResize | ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoSavedSettings)) {
            float footer = ImGui::GetFrameHeightWithSpacing() * 1.6f;
            if (ImGui::BeginTabBar("tabs")) {
                struct { const char* name; void (*fn)(); } tabs[] = {
                    {"Display", TabDisplay}, {"Performance & FOV", TabPerformance}, {"Graphics", TabGraphics},
                    {"Post-processing", TabPostFx}, {"Controller", TabController}, {"Fixes", TabFixes}, {"About", TabAbout}};
                const int nTabs = (int)(sizeof(tabs) / sizeof(tabs[0]));
                static int curTab = 0;
                int force = -1;
                if (ImGui::IsKeyPressed(ImGuiKey_GamepadL1, false)) force = (curTab + nTabs - 1) % nTabs;
                if (ImGui::IsKeyPressed(ImGuiKey_GamepadR1, false)) force = (curTab + 1) % nTabs;
                for (int ti = 0; ti < nTabs; ++ti) {
                    auto& t = tabs[ti];
                    if (ImGui::BeginTabItem(t.name, nullptr, ti == force ? ImGuiTabItemFlags_SetSelected : 0)) {
                        curTab = ti;
                        ImGui::BeginChild("page", ImVec2(0, -footer), ImGuiChildFlags_NavFlattened);
                        t.fn();
                        ImGui::EndChild();
                        ImGui::EndTabItem();
                    }
                }
                ImGui::EndTabBar();
            }
            ImGui::Separator();
            g_restartPending = NeedsRestart();
            if (g_restartPending) {
                ImGui::TextColored(ImVec4(1.f, 0.8f, 0.3f, 1.f), "Some changes apply after a restart.");
                ImGui::SameLine();
                if (ImGui::Button("Restart now")) { SettingsSave(); RestartGame(); }
                Tip("Closes and reopens the game. Progress since your last save is lost.");
                ImGui::SameLine();
            }
            float bw = ImGui::CalcTextSize("Close").x + ImGui::GetStyle().FramePadding.x * 4;
            ImGui::SetCursorPosX(ImGui::GetWindowWidth() - bw - ImGui::GetStyle().WindowPadding.x);
            if (ImGui::Button("Close")) open = false;
        }
        ImGui::End();
        bool bClose = ImGui::IsKeyPressed(ImGuiKey_GamepadFaceRight, false) && !ImGui::IsPopupOpen("", ImGuiPopupFlags_AnyPopupId) && !ImGui::IsAnyItemActive();
        if (!open || bClose || ImGui::IsKeyPressed(ImGuiKey_Escape, false)) { MenuToggle(); focused = false; }
        if (s_changed) { s_changed = false; PatchesUpdate(); }
    }

    ImGui::EndFrame();
    ImGui::Render();
    ImGui_ImplDX9_RenderDrawData(ImGui::GetDrawData());
}

LRESULT MenuWndProc(HWND, UINT, WPARAM, LPARAM, bool& handled) { handled = false; return 0; }
