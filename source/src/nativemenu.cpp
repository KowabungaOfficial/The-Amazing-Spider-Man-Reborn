// The game's own Settings screen gets three more tabs, VIDEO, GRAPHICS and CONTROLLER, below GAME / AUDIO /
// CONTROLS.
//
// Three parts work together:
//  - data: Data\Common.pkz gets three tab titles (copies of CONTROLS; the six titles sit a little closer
//    together than the game's three, so the last one clears the main menu's frame), an options part for the
//    ADJUST BRIGHTNESS row and one more row below it (a copy of IN-WORLD MARKERS), and all the words in six
//    languages (pkzpatch.cpp, tools/menu_data/build_patch.py);
//  - text: the words come from the game's own text tables, so they follow the game's language;
//  - code: GameLogic.dll's Settings screen handles three tabs, and its GAME tab five rows. VIDEO, GRAPHICS and
//    CONTROLLER are pages shown on the GAME tab's panel: when one of them is chosen the GAME tab's rows (its
//    five, plus the one added) show that page's settings, and the page scrolls when it has more than six.
// GameLogic.dll is not covered by the executable's DRM checks, so its functions are hooked normally.
#include "common.h"
#include "MinHook.h"
#include <math.h>
#include <string>

extern bool g_nativeData;
void PatchesUpdate();

static uint8_t* s_gl = nullptr;            // GameLogic.dll base; addresses below are its preferred ones
static inline uint8_t* GL(uint32_t va) { return s_gl + (va - 0x10000000u); }
static inline uint8_t* Table(uint32_t va) { return *(uint8_t**)GL(va); }

// Engine interfaces GameLogic keeps pointers to (filled by GameLogic's init at 0x10007d70).
static const uint32_t kUi = 0x104e2420, kGfx = 0x104e23d8, kObj = 0x104e2428, kInput = 0x104e242c, kSnd = 0x104e240c, kTime = 0x104e23fc;
typedef int   (__cdecl* GetUi_t)(int type, uint32_t hash);
typedef int   (__cdecl* FindChild_t)(int ent, int zero, uint32_t hash);
typedef int   (__cdecl* FindSub_t)(int ent, int zero, int child, uint32_t hash);
typedef void  (__cdecl* SetText_t)(int ent, int zero, int child, int str);
typedef int   (__cdecl* GetString_t)(uint32_t hash);
typedef void  (__cdecl* PlayAnim_t)(int ent, int zero, int child, int anim, int a, int b, int c);
typedef void  (__cdecl* SetVis_t)(int ent, int zero, int child, int visible);
typedef float (__cdecl* Axis_t)(int action, int dev);
typedef bool  (__cdecl* Pressed_t)(int action, int dev);
typedef void  (__cdecl* Reset_t)(int ent, int a, int b);
typedef float (__cdecl* Dt_t)(int clock);

static int   GetUi(uint32_t h) { return ((GetUi_t)*(void**)(Table(kUi) + 0xc8))(0x102, h); }
static int   FindChild(int e, uint32_t h) { return e == -1 ? -1 : ((FindChild_t)*(void**)(Table(kGfx) + 0x11c))(e, 0, h); }
static int   FindSub(int e, int c, uint32_t h) { return e == -1 || c == -1 ? -1 : ((FindSub_t)*(void**)(Table(kGfx) + 0x164))(e, 0, c, h); }
static void  SetText(int e, int c, int s) { if (e != -1 && c != -1 && s != -1) ((SetText_t)*(void**)(Table(kGfx) + 0x138))(e, 0, c, s); }
static int   GetString(uint32_t h) { return ((GetString_t)*(void**)(Table(kObj) + 0x154))(h); }
static void  PlayAnim(int e, int c, int a) { if (e != -1 && c != -1 && a != -1) ((PlayAnim_t)*(void**)(Table(kGfx) + 0x17c))(e, 0, c, a, 0, -1, 0); }
static void  SetVis(int e, int c, bool v) { if (e != -1 && c != -1) ((SetVis_t)*(void**)(Table(kGfx) + 0x128))(e, 0, c, v ? 1 : 0); }
static float Axis(int action) { return ((Axis_t)*(void**)(Table(kInput) + 0x0))(action, 4); }
static bool  Pressed(int action, int dev) { return ((Pressed_t)*(void**)(Table(kInput) + 0x4))(action, dev); }
// Posts a menu input the way the Settings screen does for a click on its current tab (GameLogic 0x1015532e:
// a 0x20-byte message, 0x1007d090 fills it, 0x101a55f0 posts it): 0x3b accept (enter the tab), 0x3c back.
typedef void (__cdecl* Post_t)(void* dest, int, uint32_t kind, void* msg, int size, int);
static void PostMenuInput(int id) {
    struct { int id, a, b, c; float f1, f2; uint8_t x, y, pad[6]; } m = {id, 0, 0, 2, 1.f, 0.f, 1, 1, {}};
    ((Post_t)*(void**)(Table(0x104e2434) + 0x24))(*(void**)GL(0x10490964), 0, 0xa52ed4bd, &m, 0x20, -1);
}
static void  Register(int e) { if (e != -1) ((Reset_t)*(void**)(Table(kUi) + 0xfc))(e, 0, 0); }
static float Dt() { return ((Dt_t)*(void**)(Table(kTime) + 0x1c))(2); }
static float Threshold() { return *(float*)GL(0x10475d80); }      // stick threshold the menus use (0.3)
static float Cooldown() { return *(float*)GL(0x104754d4); }       // input cool-down the menus use (0.2 s)

// The engine's name hash (GameLogic 0x101ce3d0): CRC-32 of the upper-cased name, kept above 0x41a.
static uint32_t GHash(const char* s) {
    static uint32_t t[256];
    if (!t[1]) for (uint32_t i = 0; i < 256; ++i) { uint32_t c = i; for (int k = 0; k < 8; ++k) c = c & 1 ? (c >> 1) ^ 0xEDB88320u : c >> 1; t[i] = c; }
    uint32_t c = 0xFFFFFFFFu;
    for (; *s; ++s) { uint8_t ch = (uint8_t)*s; if (ch >= 'a' && ch <= 'z') ch -= 32; c = (c >> 8) ^ t[(c ^ ch) & 0xFF]; }
    c ^= 0xFFFFFFFFu;
    while (c <= 0x41a) c = (c >> 8) ^ t[(c ^ 0x2d) & 0xFF];
    return c;
}
static int Str(const char* key) { return GetString(GHash(key)); }

// ------------------------------------------------------------------ settings shown on the pages
// Every setting is a list of choices: a value and the text that names it.
struct Choice { int v; char key[24]; };
struct Item {
    const char* label;
    int  (*choices)(Choice* out);      // fills at most 32, returns the count
    int  (*get)();
    bool (*set)(int v);                // true when the change applies the next time the game starts
};
static void C(Choice& c, int v, const char* key) { c.v = v; snprintf(c.key, sizeof(c.key), "%s", key); }
static int OnOff(Choice* c) { C(c[0], 0, "ASMR_OFF"); C(c[1], 1, "ASMR_ON"); return 2; }
static int LowMedHigh(Choice* c) { C(c[0], 1, "ASMR_LOW"); C(c[1], 2, "ASMR_MEDIUM"); C(c[2], 3, "ASMR_HIGH"); return 3; }
static bool Custom() { g_cfg.preset = 5; return true; }

// frame rate and field of view: the numbers ascending, with the automatic choice (0: the display's refresh
// rate, or the game's own field of view) placed where its value falls, so one step from it is a small change
static const int kFovVals[] = {50, 55, 60, 65, 70, 75, 80, 85, 90, 95, 100, 105, 110, 115, 120};
static const int kFpsVals[] = {30, 60, 75, 90, 100, 120, 144, 165, 175, 180, 200, 240, 280, 300, 360, 500};
static int NumberChoices(bool fps, Choice* c) {
    const int* v = fps ? kFpsVals : kFovVals;
    int n = fps ? (int)(sizeof(kFpsVals) / sizeof(int)) : (int)(sizeof(kFovVals) / sizeof(int));
    int autoVal = fps ? AutoFps() : (int)lroundf(FovCurrentBaseH());
    int m = 0; bool placed = false;
    for (int i = 0; i < n; ++i) {
        if (!placed && v[i] > autoVal) { C(c[m++], 0, fps ? "ASMR_AUTO" : "ASMR_DEFAULT"); placed = true; }
        char k[24];
        if (fps && v[i] >= 500) snprintf(k, 24, "ASMR_UNLIMITED"); else snprintf(k, 24, "ASMR_N_%d", v[i]);
        C(c[m++], v[i], k);
    }
    if (!placed) C(c[m++], 0, fps ? "ASMR_AUTO" : "ASMR_DEFAULT");
    return m;
}

// resolutions: the desktop's, or a common size the display supports
static const int kRes[][2] = {{1280, 720}, {1280, 800}, {1280, 1024}, {1366, 768}, {1440, 900}, {1600, 900}, {1680, 1050}, {1920, 1080},
    {1920, 1200}, {2560, 1080}, {2560, 1440}, {2560, 1600}, {3440, 1440}, {3840, 1600}, {3840, 2160}, {5120, 1440}, {5120, 2160}, {7680, 2160}, {7680, 4320}};
static int ResChoices(Choice* c) {
    C(c[0], 0, "ASMR_DESKTOP");
    int m = 1;
    static bool have[32]; static bool listed = false;
    if (!listed) {
        listed = true;
        DEVMODEW dm = {}; dm.dmSize = sizeof(dm);
        for (DWORD i = 0; EnumDisplaySettingsW(nullptr, i, &dm); ++i)
            for (int r = 0; r < (int)(sizeof(kRes) / sizeof(kRes[0])); ++r)
                if ((int)dm.dmPelsWidth == kRes[r][0] && (int)dm.dmPelsHeight == kRes[r][1]) have[r] = true;
    }
    for (int r = 0; r < (int)(sizeof(kRes) / sizeof(kRes[0])) && m < 32; ++r) {
        if (!have[r] && !(g_cfg.width == kRes[r][0] && g_cfg.height == kRes[r][1])) continue;
        char k[24]; snprintf(k, 24, "ASMR_R_%dX%d", kRes[r][0], kRes[r][1]);
        C(c[m++], kRes[r][0] << 16 | kRes[r][1], k);
    }
    return m;
}

static const Item kVideo[] = {
    {"ASMR_RESOLUTION", ResChoices, [] { return g_cfg.width > 0 ? g_cfg.width << 16 | g_cfg.height : 0; },
        [](int v) { g_cfg.width = v >> 16; g_cfg.height = v & 0xffff; return true; }},
    {"ASMR_ASPECT_RATIO", [](Choice* c) { C(c[0], 4, "ASMR_AUTO"); C(c[1], 0, "ASMR_AR_5_4"); C(c[2], 1, "ASMR_AR_4_3"); C(c[3], 2, "ASMR_AR_16_10");
                                          C(c[4], 3, "ASMR_AR_16_9"); C(c[5], 5, "ASMR_AR_21_9"); C(c[6], 6, "ASMR_AR_32_9"); return 7; },
     [] { return g_cfg.aspect; }, [](int v) { g_cfg.aspect = v; return true; }},
    {"ASMR_RENDER_SCALE", [](Choice* c) { int m = 0; for (int p = 50; p <= 200; p += 10) { char k[24]; snprintf(k, 24, "ASMR_P_%d", p); C(c[m++], p, k); } return m; },
        [] { return g_cfg.renderScale; }, [](int v) { g_cfg.renderScale = v; return true; }},
    {"ASMR_DISPLAY_MODE", [](Choice* c) { C(c[0], DM_FULLSCREEN, "ASMR_FULLSCREEN"); C(c[1], DM_BORDERLESS, "ASMR_BORDERLESS"); C(c[2], DM_WINDOWED, "ASMR_WINDOWED"); return 3; },
        [] { return g_cfg.displayMode; }, [](int v) { g_cfg.displayMode = v; return true; }},
    {"ASMR_VSYNC", OnOff, [] { return g_cfg.vsync; }, [](int v) { g_cfg.vsync = v; return true; }},
    {"ASMR_FRAME_RATE", [](Choice* c) { return NumberChoices(true, c); }, [] { return g_cfg.fpsCap > 0 ? g_cfg.fpsCap : 0; },
        [](int v) { g_cfg.fpsCap = v; PatchesUpdate(); return false; }},
    {"ASMR_FIELD_OF_VIEW", [](Choice* c) { return NumberChoices(false, c); }, [] { return g_cfg.fov > 1.f ? (int)lroundf(g_cfg.fov) : 0; },
        [](int v) { g_cfg.fov = (float)v; PatchesUpdate(); return false; }},
    {"ASMR_CUTSCENE_FOV", OnOff, [] { return g_cfg.fovLockCutscenes; }, [](int v) { g_cfg.fovLockCutscenes = v; return false; }},
    {"ASMR_CAM_CENTER", [](Choice* c) { C(c[0], 0, "ASMR_OFF"); C(c[1], 1, "ASMR_SLOW"); C(c[2], 2, "ASMR_NORMAL"); return 3; },
        [] { return g_cfg.camCenter; }, [](int v) { g_cfg.camCenter = v; return false; }},
    {"ASMR_CAM_COMBAT", OnOff, [] { return g_cfg.camCombatCenter; }, [](int v) { g_cfg.camCombatCenter = v; return false; }},
    {"ASMR_CAM_STAND_ZOOM", OnOff, [] { return g_cfg.camStandZoom; }, [](int v) { g_cfg.camStandZoom = v; return false; }},
    {"ASMR_CAMERA_SHAKE", OnOff, [] { return g_cfg.cameraShake; }, [](int v) { g_cfg.cameraShake = v; return false; }},
    // -60 to 200 ms in steps of 20, and 10 ms (the default) between 0 and 20; the row shows the nearest choice
    {"ASMR_LIP_SYNC", [](Choice* c) { int m = 0; for (int v = -60; v <= 200; v += v == 0 ? 10 : v == 10 ? 10 : 20) { char k[24];
                                       if (v < 0) snprintf(k, 24, "ASMR_MS_M%d", -v); else snprintf(k, 24, "ASMR_MS_%d", v); C(c[m++], v, k); } return m; },
        [] { return g_cfg.lipSyncMs; }, [](int v) { g_cfg.lipSyncMs = v; return false; }},
    // Anti-aliasing: what the game's FXAA pass draws, and with SMAA Ultra two supersampling steps (the render
    // scale: 140% is about twice the pixels, 200% four times). Leaving a supersampling step puts the scale back.
    {"ASMR_ANTI_ALIASING", [](Choice* c) { C(c[0], 0, "ASMR_OFF"); C(c[1], 1, "ASMR_FXAA"); C(c[2], 6, "ASMR_FXAA_ULTRA"); C(c[3], 2, "ASMR_SMAA_LOW");
                                           C(c[4], 3, "ASMR_SMAA_MEDIUM"); C(c[5], 4, "ASMR_SMAA_HIGH"); C(c[6], 5, "ASMR_SMAA_ULTRA");
                                           C(c[7], 7, "ASMR_TSMAA"); C(c[8], 8, "ASMR_TAA"); C(c[9], 102, "ASMR_SMAA_SSAA_2X");
                                           C(c[10], 104, "ASMR_SMAA_SSAA_4X"); return 11; },
        [] { return g_cfg.aaMode == 5 && g_cfg.renderScale == 200 ? 104 : g_cfg.aaMode == 5 && g_cfg.renderScale == 140 ? 102 : g_cfg.aaMode; },
        [](int v) {
            int scale = v == 104 ? 200 : v == 102 ? 140 : (g_cfg.renderScale == 140 || g_cfg.renderScale == 200) ? 100 : g_cfg.renderScale;
            g_cfg.aaMode = v >= 100 ? 5 : v;
            bool restart = scale != g_cfg.renderScale;
            g_cfg.renderScale = scale;
            return restart; }},
    // TAA's sharpness, 0 to 100% (shown with every choice; it only does something with TAA)
    {"ASMR_TAA_SHARPNESS", [](Choice* c) { for (int i = 0; i <= 10; ++i) { char k[24]; snprintf(k, 24, "ASMR_P_%d", i * 10); C(c[i], i * 10, k); } return 11; },
        [] { return (int)lroundf(g_cfg.taaSharp * 10.f) * 10; }, [](int v) { g_cfg.taaSharp = v / 100.f; return false; }},
    // where TAA has no earlier picture to use, edges come from SMAA 1x of this frame
    {"ASMR_TAA_SMAA", OnOff, [] { return g_cfg.taaFallback; }, [](int v) { g_cfg.taaFallback = v; return false; }},
    {"ASMR_MOTION_BLUR", OnOff, [] { return g_cfg.motionBlur; }, [](int v) { g_cfg.motionBlur = v; return true; }},
    {"ASMR_DOF", OnOff, [] { return g_cfg.dof; }, [](int v) { g_cfg.dof = v; return false; }},
    {"ASMR_BLOOM", OnOff, [] { return g_cfg.bloom; }, [](int v) { g_cfg.bloom = v; return false; }},
    {"ASMR_VIGNETTE", OnOff, [] { return (int)(g_cfg.vignetteOn && g_cfg.vignette > 0.001f); },
        [](int v) { g_cfg.vignetteOn = v; if (v && g_cfg.vignette <= 0.001f) g_cfg.vignette = 0.35f; return false; }},
    {"ASMR_CHROMA", OnOff, [] { return (int)(g_cfg.chromaOn && g_cfg.chroma > 0.001f); },
        [](int v) { g_cfg.chromaOn = v; if (v && g_cfg.chroma <= 0.001f) g_cfg.chroma = 0.25f; return false; }},
};
static const Item kGraphics[] = {
    {"ASMR_PRESET", [](Choice* c) { C(c[0], 0, "ASMR_VERY_LOW"); C(c[1], 1, "ASMR_LOW"); C(c[2], 2, "ASMR_MEDIUM"); C(c[3], 3, "ASMR_HIGH");
                                     C(c[4], 4, "ASMR_AMAZING"); C(c[5], 5, "ASMR_CUSTOM"); return 6; },
        [] { return g_cfg.preset; }, [](int v) { if (v <= 4) SettingsApplyPreset(v); else g_cfg.preset = 5; return true; }},
    {"ASMR_TEXTURE_FILTERING", [](Choice* c) { C(c[0], 0, "ASMR_OFF"); C(c[1], 2, "ASMR_X_2"); C(c[2], 4, "ASMR_X_4"); C(c[3], 8, "ASMR_X_8"); C(c[4], 16, "ASMR_X_16"); return 5; },
        [] { return g_cfg.dxvkAniso && g_cfg.renderer == R_VULKAN ? 16 : g_cfg.aniso; },
        [](int v) { g_cfg.aniso = v; g_cfg.dxvkAniso = v == 16; return Custom(); }},
    {"ASMR_SHADOW_QUALITY", [](Choice* c) { C(c[0], 1, "ASMR_LOW"); C(c[1], 2, "ASMR_MEDIUM"); C(c[2], 3, "ASMR_HIGH"); C(c[3], 4, "ASMR_VERY_HIGH"); return 4; },
        [] { return g_cfg.shadowDetail; }, [](int v) { g_cfg.shadowDetail = v; return Custom(); }},
    {"ASMR_SHADOW_RES", [](Choice* c) { C(c[0], 0, "ASMR_AUTO"); C(c[1], 1024, "ASMR_N_1024"); C(c[2], 2048, "ASMR_N_2048"); C(c[3], 4096, "ASMR_N_4096");
                                        C(c[4], 8192, "ASMR_N_8192"); return 5; },
        [] { return g_cfg.shadowRes; }, [](int v) { g_cfg.shadowRes = v; return true; }},
    {"ASMR_SHADOW_DETAIL", [](Choice* c) { C(c[0], 0, "ASMR_ORIGINAL"); C(c[1], 1, "ASMR_SHARP"); return 2; },
        [] { return g_cfg.shadowFullBoxes ? 1 : 0; }, [](int v) { g_cfg.shadowFullBoxes = v; g_cfg.shadowTapFix = v ? 1 : 0; return false; }},
    {"ASMR_AO", [](Choice* c) { C(c[0], 0, "ASMR_OFF"); C(c[1], 1, "ASMR_LOW"); C(c[2], 3, "ASMR_HIGH"); return 3; },
        [] { return g_cfg.ssao; }, [](int v) { g_cfg.ssao = v; return Custom(); }},
    {"ASMR_LIGHT_SHAFTS", [](Choice* c) { C(c[0], 0, "ASMR_OFF"); C(c[1], 1, "ASMR_LOW"); C(c[2], 2, "ASMR_MEDIUM"); C(c[3], 3, "ASMR_HIGH"); return 4; }, [] { return g_cfg.lightShafts; }, [](int v) { g_cfg.lightShafts = v; return Custom(); }},
    {"ASMR_GOD_RAYS", OnOff, [] { return g_cfg.godRays; }, [](int v) { g_cfg.godRays = v; Custom(); return false; }},   // applies at once (shaders.cpp)
    {"ASMR_PARTICLES", LowMedHigh, [] { return g_cfg.particles; }, [](int v) { g_cfg.particles = v; return Custom(); }},
    // The launcher's DRAW DISTANCE is not offered: the PC game never reads it (QualitySettings bits 0x30000 have no
    // reader in Game.exe or GameLogic.dll). DETAIL DISTANCE is what does it: where the game changes to simpler models
    // and leaves things out (patches.cpp, LodFrame).
    {"ASMR_DETAIL_DISTANCE", [](Choice* c) { C(c[0], 0, "ASMR_ORIGINAL"); C(c[1], 1, "ASMR_AUTO"); C(c[2], 150, "ASMR_P_150"); C(c[3], 200, "ASMR_P_200");
                                             C(c[4], 300, "ASMR_P_300"); C(c[5], 400, "ASMR_P_400"); return 6; },
        [] { return g_cfg.lodDistance; }, [](int v) { g_cfg.lodDistance = v; return false; }},
    {"ASMR_SHADOW_DISTANCE", [](Choice* c) { C(c[0], 0, "ASMR_ORIGINAL"); C(c[1], 1, "ASMR_HIGH"); C(c[2], 2, "ASMR_ULTRA"); return 3; },
        [] { return g_cfg.shadowRange; }, [](int v) { g_cfg.shadowRange = v; return false; }},
    {"ASMR_LOD", [](Choice* c) { C(c[0], 0, "ASMR_NORMAL"); C(c[1], 1, "ASMR_HIGH"); C(c[2], 2, "ASMR_ULTRA"); return 3; },
        [] { return g_cfg.lodBias <= -0.9f ? 2 : g_cfg.lodBias <= -0.4f ? 1 : 0; },
        [](int v) { g_cfg.lodBias = v == 2 ? -1.f : v == 1 ? -0.5f : 0.f; return true; }},
    {"ASMR_CITY_LIFE", LowMedHigh, [] { return g_cfg.cityLife; }, [](int v) { g_cfg.cityLife = v; return Custom(); }},
    {"ASMR_HEAT", OnOff, [] { return g_cfg.heat; }, [](int v) { g_cfg.heat = v; return false; }},
    {"ASMR_HALO", OnOff, [] { return g_cfg.halo; }, [](int v) { g_cfg.halo = v; return Custom(); }},
    {"ASMR_FILM_GRAIN", OnOff, [] { return g_cfg.gameGrain; }, [](int v) { g_cfg.gameGrain = v; return false; }},
    {"ASMR_COLOR_GRADING", OnOff, [] { return g_cfg.gameGrading; }, [](int v) { g_cfg.gameGrading = v; return false; }},
    {"ASMR_FOG", OnOff, [] { return g_cfg.gameFog; }, [](int v) { g_cfg.gameFog = v; return false; }},
    {"ASMR_LENS_FLARE", OnOff, [] { return g_cfg.lensFlare; }, [](int v) { g_cfg.lensFlare = v; return false; }},
    {"ASMR_WEB_RUSH_OVERLAY", OnOff, [] { return g_cfg.webRushOverlay; }, [](int v) { g_cfg.webRushOverlay = v; return false; }},
    {"ASMR_HUD_EDGES", OnOff, [] { return g_cfg.hudEdges; }, [](int v) { g_cfg.hudEdges = v; return false; }},
};
// CONTROLLER: each row is one of the game's buttons (by what it does in the game) and the pad's button that does
// that job now. The row always shows the glyph of the game's button: the mod draws that glyph as the picture of
// the pad's button doing its job (buttons.cpp), so the row shows the pad's button, in the pad's style. Giving a job
// to a button that had another one gives that other job the button this row had (input.cpp, PadMapSet).
template<int B> static int PadChoices(Choice* c) {
    static const char* const kGlyph[PAD_MAPPED] = {"ASMR_PAD_A", "ASMR_PAD_B", "ASMR_PAD_X", "ASMR_PAD_Y", "ASMR_PAD_LB",
                                                   "ASMR_PAD_RB", "ASMR_PAD_LT", "ASMR_PAD_RT", "ASMR_PAD_BACK"};
    for (int p = 0; p < PAD_MAPPED; ++p) C(c[p], p, kGlyph[B]);
    return PAD_MAPPED;
}
template<int B> static int PadGet() { int m[PAD_MAPPED]; PadMap(m); return m[B]; }
template<int B> static bool PadSet(int v) { PadMapSet(B, v); return false; }
#define PAD_ROW(label, b) {label, PadChoices<b>, PadGet<b>, PadSet<b>}
static int Percents(Choice* c, int from, int to, int step) {
    int m = 0;
    for (int p = from; p <= to; p += step) { char k[24]; snprintf(k, 24, "ASMR_P_%d", p); C(c[m++], p, k); }
    return m;
}
static int CamSpeeds(Choice* c) { return Percents(c, 30, 200, 10); }
static int Deadzones(Choice* c) { return Percents(c, 0, 40, 5); }
static const Item kController[] = {
    PAD_ROW("ASMR_BTN_JUMP", 0), PAD_ROW("ASMR_BTN_ATTACK", 2), PAD_ROW("ASMR_BTN_WEB_SHOOT", 1), PAD_ROW("ASMR_BTN_DODGE", 3),
    PAD_ROW("ASMR_BTN_WEB_SWING", 7), PAD_ROW("ASMR_BTN_WEB_RUSH", 5), PAD_ROW("ASMR_BTN_WEB_RETREAT", 4),
    PAD_ROW("ASMR_BTN_PHOTO", 6), PAD_ROW("ASMR_BTN_PHONE", 8),
    // from here on ordinary settings (kPadRows above)
    {"ASMR_CAM_SPEED_X", CamSpeeds, [] { return (int)lroundf(g_cfg.camSensX * 10.f) * 10; }, [](int v) { g_cfg.camSensX = v / 100.f; return false; }},
    {"ASMR_CAM_SPEED_Y", CamSpeeds, [] { return (int)lroundf(g_cfg.camSensY * 10.f) * 10; }, [](int v) { g_cfg.camSensY = v / 100.f; return false; }},
    {"ASMR_INVERT_X", OnOff, [] { return g_cfg.invertX; }, [](int v) { g_cfg.invertX = v; return false; }},
    {"ASMR_INVERT_Y", OnOff, [] { return g_cfg.invertY; }, [](int v) { g_cfg.invertY = v; return false; }},
    {"ASMR_STICK_CURVE", [](Choice* c) { C(c[0], 70, "ASMR_FAST"); C(c[1], 100, "ASMR_LINEAR"); C(c[2], 150, "ASMR_PRECISE"); C(c[3], 200, "ASMR_VERY_PRECISE"); return 4; },
        [] { return (int)lroundf(g_cfg.stickCurve * 100.f); }, [](int v) { g_cfg.stickCurve = v / 100.f; return false; }},
    {"ASMR_DEADZONE_L", Deadzones, [] { return (int)lroundf(g_cfg.deadzoneL * 100.f); }, [](int v) { g_cfg.deadzoneL = v / 100.f; return false; }},
    {"ASMR_DEADZONE_R", Deadzones, [] { return (int)lroundf(g_cfg.deadzoneR * 100.f); }, [](int v) { g_cfg.deadzoneR = v / 100.f; return false; }},
    {"ASMR_VIBRATION", [](Choice* c) { return Percents(c, 0, 200, 10); }, [] { return (int)lroundf(g_cfg.vibration * 100.f); },
        [](int v) { g_cfg.vibration = v / 100.f; return false; }},
    {"ASMR_SWAP_AB", OnOff, [] { return g_cfg.swapAB; }, [](int v) { g_cfg.swapAB = v; return false; }},
};
static const int kPadRows = 9;             // CONTROLLER rows whose value is a picture of a button
#undef PAD_ROW
static const int kPages = 3;                // VIDEO, GRAPHICS, CONTROLLER
static const Item* PageItems(int pg, int* n) {
    if (pg == 0) { *n = (int)(sizeof(kVideo) / sizeof(kVideo[0])); return kVideo; }
    if (pg == 2) { *n = (int)(sizeof(kController) / sizeof(kController[0])); return kController; }
    *n = (int)(sizeof(kGraphics) / sizeof(kGraphics[0])); return kGraphics;
}
static int CurrentIndex(const Item& it, const Choice* c, int m) {
    int cur = it.get(), best = 0;
    for (int i = 0; i < m; ++i) {
        if (c[i].v == cur) return i;
        if (abs(c[i].v - cur) < abs(c[best].v - cur)) best = i;
    }
    return best;
}
static int ValueString(const Item& it) {
    Choice c[32]; int m = it.choices(c);
    return m ? Str(c[CurrentIndex(it, c, m)].key) : -1;
}
static void Defaults(int pg) {
    if (pg == 2) {
        PadMapReset();
        g_cfg.camSensX = g_cfg.camSensY = g_cfg.stickCurve = g_cfg.vibration = 1.f; g_cfg.deadzoneL = g_cfg.deadzoneR = 0.f;
        g_cfg.invertX = g_cfg.invertY = g_cfg.swapAB = 0;
        SettingsSave();
        MenuNote("Every button does its own job again, and the sticks and the vibration are back to the game's.");
        return;
    }
    if (pg == 0) {
        g_cfg.vsync = 1; g_cfg.fpsCap = 0; g_cfg.fov = 0.f; g_cfg.aaMode = 8; g_cfg.taaSharp = 0.5f; g_cfg.fovLockCutscenes = 1; g_cfg.lipSyncMs = 10;
        g_cfg.camCenter = 1; g_cfg.camCombatCenter = 1; g_cfg.camStandZoom = 1; g_cfg.cameraShake = 1; g_cfg.taaFallback = 1;
        g_cfg.motionBlur = 1; g_cfg.dof = 1; g_cfg.bloom = 1; g_cfg.vignetteOn = 0; g_cfg.chromaOn = 0;
    } else {
        SettingsApplyPreset(4); g_cfg.shadowRes = 0; g_cfg.lodBias = 0.f;
        g_cfg.shadowFullBoxes = 1; g_cfg.shadowTapFix = 1;
        g_cfg.lodDistance = 1; g_cfg.shadowRange = 1; g_cfg.gameGrain = g_cfg.gameGrading = g_cfg.gameFog = 1;
    }
    PatchesUpdate();
    SettingsSave();
    MenuNote("Defaults restored. Some of them take effect the next time the game starts.");
}

// ------------------------------------------------------------------ the GAME tab's rows
// The GAME tab object ("self") keeps five 0x3c-byte rows from +0x20: label entity +0, callback +0x10,
// options entity +0x14 (ADJUST BRIGHTNESS has none). Selected row +0x248, input cool-down +0x254 (seconds),
// active flag +0x258, the tab's sound set +0x1c. Rows 5 and 6 and row 4's options are the mod's entities.
struct Row {
    int ent = -1, opt = -1;
    int lText, lTextOn, lTextOff, lMark, lMarkOn, lMarkOff;
    int oText, oTextOn, oTextOff, oPaint, oPaintOn, oPaintOff, oLeft, oRight, oLeftAnim, oRightAnim;
};
static const int kSlots = 6;               // rows a page shows: the GAME tab's five and one more
static Row s_slot[kSlots];
static const char* kExtra[3] = {"ASMReborn_Row_Brightness_Options", "ASMReborn_Row_Extra", "ASMReborn_Row_Extra_Options"};
static void Resolve(Row& r) {
    r.lText = FindChild(r.ent, 0x3ded0030); r.lTextOn = FindSub(r.ent, r.lText, 0xca1ca029); r.lTextOff = FindSub(r.ent, r.lText, 0x375df838);
    r.lMark = FindChild(r.ent, 0x891c1008); r.lMarkOn = FindSub(r.ent, r.lMark, 0xfa035ff3); r.lMarkOff = FindSub(r.ent, r.lMark, 0x61880a3f);
    r.oText = FindChild(r.opt, 0x9f47b0c8); r.oTextOn = FindSub(r.opt, r.oText, 0x6a5a95da); r.oTextOff = FindSub(r.opt, r.oText, 0x5e7f2e23);
    r.oPaint = FindChild(r.opt, 0xa02e46a7); r.oPaintOn = FindSub(r.opt, r.oPaint, 0x3ed51e1c); r.oPaintOff = FindSub(r.opt, r.oPaint, 0xb9b550cc);
    r.oLeft = FindChild(r.opt, 0xdff8ae6f); r.oRight = FindChild(r.opt, 0xaa72e2e0);
    r.oLeftAnim = FindSub(r.opt, r.oLeft, 0xe01ace3); r.oRightAnim = FindSub(r.opt, r.oRight, 0x5d0268e2);
}
static uint8_t* s_self = nullptr;
template<class T> static T& F(uint32_t off) { return *(T*)(s_self + off); }

// Which tab the Settings screen shows: 0 GAME, 1 AUDIO, 2 CONTROLS (the game's own), 3 VIDEO, 4 GRAPHICS,
// 5 CONTROLLER. They are listed (and stepped through) in the order of kOrder: CONTROLLER sits right below CONTROLS
// (the order of the titles in rows.json).
static int s_vtab = 0;
static const int kOrder[6] = {0, 1, 2, 5, 3, 4};
static int Page() { return s_vtab >= 3 && s_vtab < 3 + kPages ? s_vtab - 3 : -1; }
static bool s_pageShown = false;            // the GAME tab's rows show a page now
static int s_sel[kPages], s_off[kPages];    // selected setting and first row shown, per page
static int s_tintIn = 0;                    // CONTROLLER: frames until the selected value gets its colours back
static int s_lastHover = -1;                // row the mouse was over: hovering selects only when it moves to another
static int s_wheel = 0;                     // mouse wheel not yet turned into whole notches

// Menu sound, the way the game's own rows play it: [kSnd]+0x14 looks the sound up, GameLogic 0x1001fa20
// plays it with the sound in esi and a flag in edi (two of the lookup's arguments stay on the stack for it).
extern "C" void __cdecl AsmrPlayUiSound(int sound, void* play, void* get);
extern "C" void __cdecl AsmrCallRowAnim(void* fn, uint8_t* self, int row);
extern "C" void __cdecl AsmrCallEsi(void* fn, uint8_t* self);
extern "C" int  __cdecl AsmrTabStep(uint8_t* cont, int dir);
extern "C" void AsmrTabStepThunk();
__asm__(
    ".intel_syntax noprefix\n"
    ".text\n"
    ".globl _AsmrPlayUiSound\n"
    "_AsmrPlayUiSound:\n"
    "    push ebx\n push esi\n push edi\n"
    "    mov ebx, [esp+20]\n"            // play (0x1001fa20)
    "    mov eax, [esp+24]\n"            // get ([kSnd]+0x14)
    "    mov ecx, [esp+16]\n"            // sound
    "    push -1\n push 0xff\n push ecx\n push 0x22\n"
    "    call eax\n"
    "    add esp, 8\n"
    "    mov edi, 0x80000001\n mov esi, eax\n"
    "    call ebx\n"
    "    add esp, 8\n"
    "    pop edi\n pop esi\n pop ebx\n"
    "    ret\n"
    // AsmrCallRowAnim(fn, self, row): calls a row function the way the game does (esi = tab, row on the stack)
    ".globl _AsmrCallRowAnim\n"
    "_AsmrCallRowAnim:\n"
    "    push esi\n"
    "    mov esi, [esp+12]\n"
    "    mov eax, [esp+8]\n"
    "    push dword ptr [esp+16]\n"
    "    call eax\n"
    "    pop esi\n"
    "    ret\n"
    // AsmrCallEsi(fn, self): a tab function that takes the tab in esi (and ebx) and nothing else
    ".globl _AsmrCallEsi\n"
    "_AsmrCallEsi:\n"
    "    push ebx\n push esi\n push edi\n push ebp\n"
    "    mov esi, [esp+24]\n"
    "    mov ebx, esi\n"
    "    mov eax, [esp+20]\n"
    "    call eax\n"
    "    pop ebp\n pop edi\n pop esi\n pop ebx\n"
    "    ret\n"
    // replaces the Settings screen's "next tab" (GameLogic 0x1007d2e0: eax = step, esi = tab, ecx = 3 tabs)
    // in its tab list (0x10154ce7, the screen in ebp); returns the game's tab in eax
    ".globl _AsmrTabStepThunk\n"
    "_AsmrTabStepThunk:\n"
    "    push ecx\n push edx\n"
    "    push eax\n push ebp\n"
    "    call _AsmrTabStep\n"
    "    add esp, 8\n"
    "    pop edx\n pop ecx\n"
    "    ret\n"
    ".att_syntax prefix\n");

static void UiSound(uint32_t off) {     // off: the sound's place in the tab's sound set (left +0x20, right +0x24, move +0x10)
    uint8_t* set = F<uint8_t*>(0x1c);
    if (!set) return;
    AsmrPlayUiSound(*(int*)(set + off), GL(0x1001fa20), *(void**)(Table(kSnd) + 0x14));
}

// The parts the game's GAME tab never shows: row 4's options, rows 5 and 6.
static void ShowExtra(bool on) {
    Row& r4 = s_slot[4];
    SetVis(r4.opt, r4.oText, on); SetVis(r4.opt, r4.oPaint, on); SetVis(r4.opt, r4.oLeft, on); SetVis(r4.opt, r4.oRight, on);
    for (int s = 5; s < kSlots; ++s) {
        Row& r = s_slot[s];
        SetVis(r.ent, r.lText, on); SetVis(r.ent, r.lMark, on);
        SetVis(r.opt, r.oText, on); SetVis(r.opt, r.oPaint, on); SetVis(r.opt, r.oLeft, on); SetVis(r.opt, r.oRight, on);
    }
    if (on) for (int s = 0; s < 4; ++s) { SetVis(s_slot[s].opt, s_slot[s].oLeft, true); SetVis(s_slot[s].opt, s_slot[s].oRight, true); }
}

// CONTROLLER's first rows show a button's picture instead of a word.
static bool PictureRow(int slot) { return Page() == 2 && s_off[2] + slot < kPadRows; }
static void Highlight(int slot, bool on) {
    if (slot < 0 || slot >= kSlots) return;
    Row& r = s_slot[slot];
    // The game's own row animations. They check the row they are given but animate the tab's selected row
    // (+0x248), so that is set to the row first: without it every highlight went to the first row while the
    // selection moved on, and left / right then changed a row other than the highlighted one.
    if (slot < 5) { F<int>(0x248) = slot; AsmrCallRowAnim(GL(on ? 0x1016a550 : 0x1016a6b0), s_self, slot); }
    if (slot >= 5) { PlayAnim(r.ent, r.lText, on ? r.lTextOn : r.lTextOff); PlayAnim(r.ent, r.lMark, on ? r.lMarkOn : r.lMarkOff); }
    if (slot >= 4) { PlayAnim(r.opt, r.oText, on ? r.oTextOn : r.oTextOff); PlayAnim(r.opt, r.oPaint, on ? r.oPaintOn : r.oPaintOff); }
    // CONTROLLER: the selected row's value keeps the unselected (white) text colour, so its button picture keeps
    // its own colours on the white brush instead of turning into a black shape
    if (on && PictureRow(slot)) PlayAnim(r.opt, r.oText, r.oTextOff);
}

static void PageTexts(int pg) {
    int n; const Item* it = PageItems(pg, &n);
    for (int s = 0; s < kSlots; ++s) {
        int i = s_off[pg] + s;
        if (i >= n) continue;
        SetText(s_slot[s].ent, s_slot[s].lText, Str(it[i].label));
        SetText(s_slot[s].opt, s_slot[s].oText, ValueString(it[i]));
    }
}

// Shows the current tab's content on the GAME tab's rows: a page, or the game's own rows.
static void ApplyContent() {
    if (!s_self) return;
    int pg = Page();
    if (pg < 0) {
        if (s_pageShown) {
            for (int s = 0; s < kSlots; ++s) Highlight(s, false);
            AsmrCallEsi(GL(0x1016a2c0), s_self);    // the game's own texts back (what it does on a refresh)
            s_pageShown = false;
        }
        ShowExtra(false);
        return;
    }
    if (!s_pageShown) for (int s = 0; s < kSlots; ++s) Highlight(s, false);
    ShowExtra(true);
    PageTexts(pg);
    s_pageShown = true;
}

// ------------------------------------------------------------------ input on a page
static void Move(int pg, int d) {
    int n; PageItems(pg, &n);
    int oldSlot = s_sel[pg] - s_off[pg], oldOff = s_off[pg];
    s_sel[pg] = (s_sel[pg] + d + n) % n;
    if (s_sel[pg] < s_off[pg]) s_off[pg] = s_sel[pg];
    if (s_sel[pg] > s_off[pg] + kSlots - 1) s_off[pg] = s_sel[pg] - (kSlots - 1);
    int newSlot = s_sel[pg] - s_off[pg];
    PadMapCommit();
    if (s_off[pg] != oldOff) PageTexts(pg);
    if (newSlot != oldSlot) { Highlight(oldSlot, false); Highlight(newSlot, true); }
    else if (pg == 2) { Row& r = s_slot[newSlot]; PlayAnim(r.opt, r.oText, PictureRow(newSlot) ? r.oTextOff : r.oTextOn); }   // another kind of row scrolled under the brush
    UiSound(0x10);
    F<float>(0x254) = Cooldown();
}

static void Change(int pg, int d) {
    int n; const Item* it = PageItems(pg, &n);
    const Item& item = it[s_sel[pg]];
    Choice c[32]; int m = item.choices(c);
    if (m < 2) return;
    int i = (CurrentIndex(item, c, m) + d + m) % m;
    bool restart = item.set(c[i].v);
    SettingsSave();
    if (item.set == kGraphics[0].set) PageTexts(pg);                     // a preset changes the other rows too
    else { Row& r = s_slot[s_sel[pg] - s_off[pg]]; SetText(r.opt, r.oText, Str(c[i].key)); }
    Row& r = s_slot[s_sel[pg] - s_off[pg]];
    PlayAnim(r.opt, d > 0 ? r.oRight : r.oLeft, d > 0 ? r.oRightAnim : r.oLeftAnim);   // arrow press
    UiSound(d > 0 ? 0x24 : 0x20);
    F<float>(0x254) = Cooldown();
    if (restart) MenuNote("This setting takes effect the next time the game starts.");
    static const char* const kPadName[PAD_MAPPED] = {"A", "B", "X", "Y", "LB", "RB", "LT", "RT", "Back"};
    if (pg == 2 && s_sel[pg] < kPadRows) Log("Settings menu: %s on the pad's %s", item.label, kPadName[c[i].v]);
    else Log("Settings menu: %s set to %s%s", item.label, c[i].key, restart ? " (after a restart)" : "");
}

static void PageInput(int pg) {
    if (Pressed(0x44, 4)) {            // the GAME tab's "Default" button
        Defaults(pg); PageTexts(pg); UiSound(0x24); F<float>(0x254) = Cooldown(); return;
    }
    // Holding a direction repeats it (after 0.4 s, about 8 rows or steps a second), like a list should; the game's
    // own menu input gives one step per press.
    static int s_holdV = 0, s_holdH = 0; static DWORD s_holdStart = 0;
    float y = Axis(0x36), x = Axis(0x35), t = Threshold();
    if (fabsf(y) > t) { Move(pg, y > 0 ? 1 : -1); s_holdV = y > 0 ? 1 : -1; s_holdH = 0; s_holdStart = GetTickCount(); return; }
    if (fabsf(x) > t) { Change(pg, x > 0 ? 1 : -1); s_holdH = x > 0 ? 1 : -1; s_holdV = 0; s_holdStart = GetTickCount(); return; }
    int hv, hh; InputHeld(&hv, &hh);
    if (s_holdV && hv != s_holdV) s_holdV = 0;
    if (s_holdH && hh != s_holdH) s_holdH = 0;
    if ((s_holdV || s_holdH) && GetTickCount() - s_holdStart > 400) {
        if (s_holdV) Move(pg, s_holdV); else Change(pg, s_holdH);
        F<float>(0x254) = 0.11f;
        return;
    }
    // Accept (Enter, A) changes nothing: it is the key that moves into the list, and it used to change the first
    // row in the same frame. Left / right and a mouse click change a setting.
}

// ------------------------------------------------------------------ GAME tab hooks
typedef void (__fastcall* Init_t)(uint8_t* self, void*);
typedef int  (__fastcall* Event_t)(uint8_t* self, void*, uint32_t ev, void* data);
typedef void (__fastcall* State_t)(uint8_t* self, void*, int arg);
static Init_t  o_Init;
static Event_t o_Event;
static State_t o_State;

static void __fastcall Hk_Init(uint8_t* self, void* edx) {
    o_Init(self, edx);
    s_self = self;
    int ids[3];
    for (int k = 0; k < 3; ++k) ids[k] = GetUi(GHash(kExtra[k]));
    for (int s = 0; s < 5; ++s) { s_slot[s].ent = F<int>(0x20 + s * 0x3c); s_slot[s].opt = F<int>(0x20 + s * 0x3c + 0x14); }
    s_slot[4].opt = ids[0];
    s_slot[5].ent = ids[1]; s_slot[5].opt = ids[2];
    int found = 0;
    for (int k = 0; k < 3; ++k) found += ids[k] != -1;
    Log("Settings menu: GAME tab %p, %d of 3 new row parts found; rows %08x/%08x %08x/%08x %08x/%08x %08x/%08x %08x/%08x", self, found,
        s_slot[0].ent, s_slot[0].opt, s_slot[1].ent, s_slot[1].opt, s_slot[2].ent, s_slot[2].opt, s_slot[3].ent, s_slot[3].opt, s_slot[4].ent, s_slot[4].opt);
    if (found != 3) { s_self = nullptr; return; }
    for (auto& r : s_slot) Resolve(r);
    Log("  row parts: label text %d mark %d, options text %d paint %d arrows %d %d", s_slot[5].lText, s_slot[5].lMark, s_slot[5].oText, s_slot[5].oPaint, s_slot[5].oLeft, s_slot[5].oRight);
    // the game's builder does this for every row label and options entity: it is what keeps their
    // animations running while the game is paused (pause menu)
    for (int k = 0; k < 3; ++k) Register(ids[k]);
    for (int s = 4; s < kSlots; ++s) Highlight(s, false);
    ShowExtra(false);
}

// Which state of the tab's state machine is current (0 = choosing rows).
static int TabState() {
    uint8_t* p = F<uint8_t>(0xe) == 1 ? s_self + 0x10 : *(uint8_t**)(s_self + 0x10) + F<uint8_t>(0xf) * 12;
    return *p;
}

// The mouse, the way the game's own rows take it (GameLogic 0x1016b53b): a row is selected when the mouse
// moves onto it, not while it rests there, so the keyboard and the controller can move away from the row under
// a still mouse. A click on the selected row changes it (left arrow: back, anywhere else: forward).
static int PageMouse(int pg, int hit, int part) {
    int n; PageItems(pg, &n);
    int slot = -1;
    for (int s = 0; s < kSlots; ++s)
        if (hit != -1 && (hit == s_slot[s].ent || hit == s_slot[s].opt) && s_off[pg] + s < n) { slot = s; break; }
    bool ready = F<float>(0x254) <= 0.f;
    if (slot >= 0) {
        int i = s_off[pg] + slot;
        Row& r = s_slot[slot];
        if (slot != s_lastHover && s_sel[pg] != i && ready) {
            Highlight(s_sel[pg] - s_off[pg], false);
            s_sel[pg] = i;
            PadMapCommit();
            Highlight(slot, true);
            UiSound(0x10);
            F<float>(0x254) = Cooldown();
        } else if (s_sel[pg] == i && ready && Pressed(2, -1)) {
            Change(pg, part == r.oLeft ? -1 : 1);
        }
    }
    if (ready) s_lastHover = slot;
    return slot >= 0;
}

// Mouse wheel: one row per notch, scrolling the page when the selection leaves it.
static void PageWheel(int pg) {
    s_wheel += (int)InterlockedExchange(&g_gameWheel, 0);
    while (s_wheel >= 120) { s_wheel -= 120; Move(pg, -1); }
    while (s_wheel <= -120) { s_wheel += 120; Move(pg, 1); }
}

static int __fastcall Hk_Event(uint8_t* self, void* edx, uint32_t ev, void* data) {
    if (self == s_self && s_pageShown && Page() >= 0) {
        int pg = Page();
        if (ev == 0xa8 && data && TabState() == 0 && F<uint8_t>(0x258)) {
            // the mouse: data+4 is the entity under the cursor, data+8 the part of it
            if (PageMouse(pg, ((int*)data)[1], ((int*)data)[2])) return 1;
        }
        if (ev == 0x705598e1) {                  // the tab gets the focus: the game selects its first row
            int r = o_Event(self, edx, ev, data);
            s_sel[pg] = 0; s_off[pg] = 0;
            PadMapCommit();
            PageTexts(pg);
            if (pg == 2) s_tintIn = 8;           // as in Highlight, once the game has lit its first row (a few frames on)
            return r;
        }
    }
    int r = o_Event(self, edx, ev, data);
    if (self == s_self && ev == 0xc3db41d6) ApplyContent();   // the game refreshed its row texts
    return r;
}

static void __fastcall Hk_State(uint8_t* self, void* edx, int arg) {
    int pg = Page();
    if (self == s_self && pg == 2 && s_tintIn > 0 && --s_tintIn == 0) {
        Row& r = s_slot[s_sel[pg] - s_off[pg]];
        if (PictureRow(s_sel[pg] - s_off[pg])) PlayAnim(r.opt, r.oText, r.oTextOff);
    }
    if (self != s_self || pg < 0 || !s_pageShown || TabState() != 0) { o_State(self, edx, arg); return; }
    static bool wasActive = false;
    bool active = F<uint8_t>(0x258) != 0;
    if (active && !wasActive && F<float>(0x254) < Cooldown()) F<float>(0x254) = Cooldown();   // the key that entered the list
    wasActive = active;
    if (active) PageWheel(pg);
    else { InterlockedExchange(&g_gameWheel, 0); s_wheel = 0; }
    if (F<uint8_t>(0x258) && F<float>(0x254) <= 0.f) {
        if (Pressed(0x3c, 4)) {                  // back to the tab list: the game's own code does it
            Highlight(s_sel[pg] - s_off[pg], false);
            F<int>(0x248) = 0;
            o_State(self, edx, arg);
            return;
        }
        PageInput(pg);
    }
    F<float>(0x254) -= Dt();
}

// ------------------------------------------------------------------ the Settings screen (tab list)
// HUDSettingMenu keeps its three tabs in 0x14-byte entries from +0x34: in / out animations, the header text
// (+0x3c), the tab's menu object (+0x40) and its title entity (+0x44). Current tab +0xa0, tab list active
// +0xa5, switch cool-down +0x70; the titles' text part +0x78 (animations on +0x7c, off +0x80) and their
// second part +0x84 (+0x88, +0x8c). VIDEO, GRAPHICS and CONTROLLER use the GAME entry with their own title and header.
static uint8_t* s_cont = nullptr;
static int s_gameTitle = -1, s_gameHeader = -1, s_title[kPages] = {-1, -1, -1}, s_header[kPages] = {-1, -1, -1};
static int TitleOf(int v) { return v >= 3 && v < 3 + kPages ? s_title[v - 3] : -1; }
template<class T> static T& CF(uint8_t* c, uint32_t off) { return *(T*)(c + off); }

static void SetVtab(uint8_t* c, int v) {
    bool page = v >= 3 && v < 3 + kPages;
    if (v != s_vtab && page) { s_sel[v - 3] = 0; s_off[v - 3] = 0; s_lastHover = -1; s_wheel = 0; }
    s_vtab = v;
    if (s_gameTitle == -1) return;
    CF<int>(c, 0x44) = page ? s_title[v - 3] : s_gameTitle;
    CF<int>(c, 0x3c) = page ? s_header[v - 3] : s_gameHeader;
}
static int EngineTab(int v) { return v == 1 ? 1 : v == 2 ? 2 : 0; }
static void SyncVtab(uint8_t* c) {
    int e = CF<int>(c, 0xa0);
    if (e == 1 || e == 2) s_vtab = e;
    else if (s_vtab == 1 || s_vtab == 2) s_vtab = 0;
}
static void TitleAnim(uint8_t* c, int title, bool on) {
    PlayAnim(title, CF<int>(c, 0x78), CF<int>(c, on ? 0x7c : 0x80));
    PlayAnim(title, CF<int>(c, 0x84), CF<int>(c, on ? 0x88 : 0x8c));
}

extern "C" int __cdecl AsmrTabStep(uint8_t* c, int dir) {
    SyncVtab(c);
    int before = EngineTab(s_vtab), pos = 0;
    while (pos < 3 + kPages && kOrder[pos] != s_vtab) ++pos;
    SetVtab(c, kOrder[(pos % (3 + kPages) + (dir > 0 ? 1 : -1) + 3 + kPages) % (3 + kPages)]);
    int after = EngineTab(s_vtab);
    if (before == 0 && after == 0) ApplyContent();   // the game shows the same panel again: new content now
    return after;
}

typedef void (__fastcall* Close_t)(uint8_t* self, void*, int arg);
typedef int  (__fastcall* CEvent_t)(uint8_t* self, void*, uint32_t ev, void* data);
static Close_t o_Close;
static CEvent_t o_CEvent;

// Our two titles get their words and the game's "not selected" look, the first time the tab list runs on
// a Settings screen (the game sets its own titles' words when the screen is built).
static uint8_t* s_titlesFor = nullptr;
static void SetupTitles(uint8_t* c) {
    if (c != s_cont) {                          // another Settings screen: start from its own GAME tab
        s_cont = c; s_vtab = 0; s_gameTitle = -1;
    }
    if (s_gameTitle == -1) { s_gameTitle = CF<int>(c, 0x44); s_gameHeader = CF<int>(c, 0x3c); }
    s_title[0] = GetUi(GHash("ASMReborn_Video_Title")); s_title[1] = GetUi(GHash("ASMReborn_Graphics_Title"));
    s_title[2] = GetUi(GHash("ASMReborn_Controller_Title"));
    s_header[0] = Str("ASMR_TAB_VIDEO"); s_header[1] = Str("ASMR_TAB_GRAPHICS"); s_header[2] = Str("ASMR_TAB_CONTROLLER");
    static int registered[kPages] = {-1, -1, -1};
    for (int k = 0; k < kPages; ++k) {
        if (s_title[k] == -1) continue;
        if (registered[k] != s_title[k]) { Register(s_title[k]); registered[k] = s_title[k]; }
        SetText(s_title[k], CF<int>(c, 0x78), s_header[k]);
        TitleAnim(c, s_title[k], s_vtab == 3 + k);
    }
    if (s_titlesFor != c) Log("Settings menu: tabs VIDEO %08x GRAPHICS %08x CONTROLLER %08x (GAME %08x), texts %08x %08x %08x", s_title[0], s_title[1],
                              s_title[2], s_gameTitle, s_header[0], s_header[1], s_header[2]);
    s_titlesFor = c;
}

// Leaving the Settings screen (its closing state, 0x10154e30, thiscall with one argument): the GAME entry
// gets its own title and header back, so the game's closing animations and its next opening use them.
static void __fastcall Hk_Close(uint8_t* c, void* edx, int arg) {
    if (s_vtab != 0 && c == s_cont) { SetVtab(c, 0); ApplyContent(); }
    o_Close(c, edx, arg);
}

typedef void (__fastcall* List_t)(uint8_t* self, void*, int arg);
static List_t o_List;
static void __fastcall Hk_List(uint8_t* c, void* edx, int arg) {
    if (c != s_titlesFor) SetupTitles(c);
    o_List(c, edx, arg);
}

// Whether the mouse is the device used last (and when it last moved): from the game's own DirectInput reads (real
// movement only, not the pointer being placed); the pointer's position is used only if the game never reads the
// mouse that way.
static DWORD MouseTime() {
    static POINT s_cur = {-1, -1}; static DWORD s_curMoved = 0;
    POINT cp;
    if (GetCursorPos(&cp) && (cp.x != s_cur.x || cp.y != s_cur.y)) { s_cur = cp; s_curMoved = GetTickCount(); }
    return g_lastMouseMove ? g_lastMouseMove : ((int)(s_curMoved - g_lastPadKey) > 400 ? s_curMoved : 0);
}
static bool MouseLast(DWORD mouseT) { return mouseT && (int)(mouseT - g_lastPadKey) > 0; }

static int __fastcall Hk_CEvent(uint8_t* c, void* edx, uint32_t ev, void* data) {
    if (ev == 0xb1c2860a) {                     // the screen opens (0x10154ef0): the game starts on its GAME tab
        if (c == s_cont && s_vtab != 0) SetVtab(c, 0);
        int r = o_CEvent(c, edx, ev, data);
        SetupTitles(c);                         // every time: the titles' words are lost when a level loads
        ApplyContent();
        return r;
    }
    // Hovering, without clicks: moving onto a row of the tab being shown enters that tab (the game's own accept,
    // as for a click on the tab), and moving onto a tab's title from inside a tab goes back to the tab list (the
    // game's own back), where hovering a title shows that tab. GAME and the mod's tabs know their rows; on AUDIO
    // and CONTROLS anything under the cursor that is not a tab title counts as a row.
    if (ev == 0xa8 && data && c == s_cont && c == s_titlesFor && s_gameTitle != -1 && g_cfg.menuHoverTabs) {
        int hit = ((int*)data)[1];
        bool title = hit != -1 && (hit == s_title[0] || hit == s_title[1] || hit == s_title[2] || hit == s_gameTitle ||
                                   hit == CF<int>(c, 0x44) || hit == CF<int>(c, 0x58) || hit == CF<int>(c, 0x6c));
        static DWORD s_lastPost = 0;
        bool calm = GetTickCount() - s_lastPost > 350 && CF<float>(c, 0x70) <= 0.f;
        // A title only counts once the cursor has stayed on it for a moment (the game sends this event every
        // frame while the cursor is over something): moving across the other titles on the way to a row (say
        // from GRAPHICS up to its first row) leaves the tab that was chosen.
        static int s_pendHit = -2; static DWORD s_pendT = 0;
        // Mouse only: the hover behaviour acts while the mouse is the device used last and is moving (it moved in the
        // last 250 ms). A controller or the keyboard still has to choose a tab (A / Enter), even with the pointer
        // resting on the rows, and after Esc or B a resting pointer does not enter the tab again (MouseTime).
        DWORD nowT = GetTickCount();
        DWORD mouseT = MouseTime();
        bool mouseLast = MouseLast(mouseT);
        bool moving = mouseLast && nowT - mouseT < 250;
        if (!mouseLast) s_pendHit = -2;
        if (g_cfg.dbgTaaKeys) {
            static bool was = false; static DWORD logged = 0;
            if (moving != was && nowT - logged > 300) {
                logged = nowT; was = moving;
                Log("Settings hover %s (mouse moved %lu ms ago%s, pad/keys %lu ms ago)", moving ? "active" : "idle",
                    mouseT ? nowT - mouseT : 0, g_lastMouseMove ? "" : ", from the pointer", g_lastPadKey ? nowT - g_lastPadKey : 0);
            }
        }
        if (title && mouseLast) {
            SyncVtab(c);
            int shown = Page() >= 0 ? TitleOf(s_vtab) : CF<int>(c, 0x44 + CF<int>(c, 0xa0) * 0x14);
            if (hit != shown) {
                if (hit != s_pendHit) { s_pendHit = hit; s_pendT = GetTickCount(); return 1; }
                if (GetTickCount() - s_pendT < 120) return 1;
            } else s_pendHit = -2;
        } else s_pendHit = -2;
        if (CF<uint8_t>(c, 0xa5) && hit != -1 && !title && calm && moving) {
            SyncVtab(c);
            bool row = false;
            if (s_vtab == 0 || Page() >= 0) {
                int pg = s_vtab - 3, n = 5;
                if (pg >= 0) PageItems(pg, &n);
                for (int sl = 0; sl < kSlots && !row; ++sl)
                    if ((pg < 0 ? sl < 5 : (pg >= 0 && s_off[pg] + sl < n)) && (hit == s_slot[sl].ent || hit == s_slot[sl].opt)) row = true;
            } else row = true;
            if (g_cfg.dbgTaaKeys) Log("Settings hover: tab %d entity %08x -> %s", s_vtab, hit, row ? "enter the tab" : "not a row");
            if (row) { PostMenuInput(0x3b); s_lastPost = GetTickCount(); return 1; }
        }
        if (!CF<uint8_t>(c, 0xa5) && title && calm && moving) {
            SyncVtab(c);
            int now = Page() >= 0 ? TitleOf(s_vtab) : CF<int>(c, 0x44 + CF<int>(c, 0xa0) * 0x14);
            if (hit != now) { PostMenuInput(0x3c); s_lastPost = GetTickCount(); return 1; }
        }
    }
    if (ev == 0xa8 && data && c == s_cont && c == s_titlesFor && CF<uint8_t>(c, 0xa5) && s_gameTitle != -1) {
        int hit = ((int*)data)[1];
        // GAME's title is the mod's to handle whenever the game's first tab holds another title (a page is shown,
        // or one was before AUDIO or CONTROLS): the game would not know GAME's title then
        SyncVtab(c);
        int target = hit == -1 ? -1 : hit == s_title[0] ? 3 : hit == s_title[1] ? 4 : hit == s_title[2] ? 5 :
                     (hit == s_gameTitle && (Page() >= 0 || CF<int>(c, 0x44) != s_gameTitle)) ? 0 : -1;
        // A pointer resting on a title only counts while the mouse is the device used last (or on a click), as with
        // the game's own titles: the keyboard and the controller can then move to another tab under a still mouse
        // (they used to be pulled back to the title under it every frame).
        if (target >= 0 && !MouseLast(MouseTime()) && !Pressed(2, -1)) target = -1;
        if (target >= 0) {
            int e = CF<int>(c, 0xa0);
            if (e != 0) {
                // from AUDIO or CONTROLS: the game switches to its first tab, which shows the chosen one
                int was = s_vtab;
                SetVtab(c, target);
                int r = o_CEvent(c, edx, ev, data);
                if (CF<int>(c, 0xa0) != 0) SetVtab(c, was);
                return r;
            }
            if (target == s_vtab) return o_CEvent(c, edx, ev, data);   // the game handles a click on the current tab
            if (CF<float>(c, 0x70) > 0.f) return 1;
            TitleAnim(c, CF<int>(c, 0x44), false);
            SetVtab(c, target);
            TitleAnim(c, CF<int>(c, 0x44), true);
            CF<float>(c, 0x70) = Cooldown();
            ApplyContent();
            return 1;
        }
    }
    // The game's own switch to AUDIO or CONTROLS (the mouse on their titles): the game's first tab gets GAME's
    // title and header back. Left with a page's title, GAME's own title was not one of the game's tabs any more,
    // so the mouse could no longer choose or light it.
    int shownBefore = CF<int>(c, 0xa0);
    int r = o_CEvent(c, edx, ev, data);
    int shownAfter = CF<int>(c, 0xa0);
    if (ev == 0xa8 && c == s_cont && s_gameTitle != -1 && shownBefore == 0 && (shownAfter == 1 || shownAfter == 2) &&
        CF<int>(c, 0x44) != s_gameTitle)
        SetVtab(c, shownAfter);
    return r;
}

// ------------------------------------------------------------------ install
static bool Expect(uint32_t va, const char* hex) {
    uint8_t b[32]; int n = 0;
    for (const char* p = hex; *p && n < 32;) {
        char* end; unsigned long v = strtoul(p, &end, 16);
        if (end == p) break;
        b[n++] = (uint8_t)v; p = end;
    }
    return !memcmp(GL(va), b, n);
}

void NativeMenuInstall(HMODULE gameLogic) {
    if (s_gl || !gameLogic) return;
    s_gl = (uint8_t*)gameLogic;
    if (!g_cfg.nativeRows || !g_nativeData) { Log("Settings menu tabs off (%s)", !g_cfg.nativeRows ? "setting" : "menu data not in place"); return; }
    bool known = Expect(0x101684e0, "83 EC 2C 53 55 56 57 8B F1") && Expect(0x1016af50, "55 8B EC 83 E4 F8 8B 45 08") &&
                 Expect(0x10169320, "55 8B EC 83 E4 F8 51 A1 FC") && Expect(0x1016a550, "83 7C 24 04 05 0F 83") &&
                 Expect(0x1016a6b0, "83 7C 24 04 05 0F 83") && Expect(0x1016a2c0, "80 3D 3E 09") &&
                 Expect(0x10154e30, "56 8B F1 80 BE A4 00 00 00 00") && Expect(0x101550f0, "55 8B EC 83 E4 F8 8B 45 08") &&
                 Expect(0x10154ce0, "B9 03 00 00 00 8B C7 E8") && Expect(0x10154970, "A1 28 24");
    if (!known) { Log("Settings menu tabs: this GameLogic.dll is not the known version"); return; }
    // the tab list's "next tab" call goes to AsmrTabStepThunk
    uint8_t call[5] = {0xE8};
    int32_t rel = (int32_t)((uint8_t*)&AsmrTabStepThunk - (GL(0x10154ce7) + 5));
    memcpy(call + 1, &rel, 4);
    bool ok = CodeHook(GL(0x101684e0), (void*)&Hk_Init, (void**)&o_Init, "GAME tab init") &&
              CodeHook(GL(0x1016af50), (void*)&Hk_Event, (void**)&o_Event, "GAME tab events") &&
              CodeHook(GL(0x10169320), (void*)&Hk_State, (void**)&o_State, "GAME tab input") &&
              CodeHook(GL(0x10154e30), (void*)&Hk_Close, (void**)&o_Close, "Settings screen closing") &&
              CodeHook(GL(0x101550f0), (void*)&Hk_CEvent, (void**)&o_CEvent, "Settings screen events") &&
              CodeHook(GL(0x10154970), (void*)&Hk_List, (void**)&o_List, "Settings screen tab list") &&
              WriteMem(GL(0x10154ce7), call, 5);
    Log(ok ? "Settings menu: VIDEO, GRAPHICS and CONTROLLER tabs added" : "Settings menu tabs: hooking failed");
}
