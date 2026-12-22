// Amazing Spider-Man Reborn - shared declarations
#pragma once
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#define DIRECTINPUT_VERSION 0x0800
#include <windows.h>
#include <d3d9.h>
#include <dinput.h>
#include <xinput.h>
#include <stdint.h>
#include <string>
#include <vector>

#define ASMR_NAME    "Amazing Spider-Man Reborn"
#define ASMR_VERSION "1.15"

// ---------------------------------------------------------------- logging
void Log(const char* fmt, ...);

// ---------------------------------------------------------------- paths
extern std::wstring g_gameDir;   // folder that holds Game.exe (with trailing backslash)
extern std::wstring g_modDir;    // g_gameDir + L"ASMReborn\\"
extern bool g_isGame;            // false when loaded by the launcher or another tool

// ---------------------------------------------------------------- settings
enum DisplayMode { DM_FULLSCREEN = 0, DM_BORDERLESS = 1, DM_WINDOWED = 2 };
enum Renderer    { R_VULKAN = 0, R_D3D9 = 1 };

struct Settings {
    // display
    int renderer      = R_VULKAN;
    int width         = 0;     // 0 = desktop
    int height        = 0;
    int refresh       = 0;     // 0 = highest available
    int displayMode   = DM_FULLSCREEN;
    int renderScale   = 100;   // percent of the resolution the game renders at (50..200); not 100 runs borderless
    int vsync         = 1;
    int aspect        = 4;     // 0 5:4, 1 4:3, 2 16:10, 3 16:9, 4 auto (matches resolution), 5 21:9, 6 32:9
    // frame rate / camera
    int   fpsCap      = 0;     // 0 = match refresh rate
    int   showFps     = 0;
    float fov         = 0.f;   // 0 = game default, else horizontal degrees for the standard camera
    int   lensFlare = 1;         // the lights' lens flare particles (streaks and glows)
    int   menuHoverTabs = 1;     // Settings screen: hovering a tab's rows enters it, hovering a title leaves the rows
    int   fovLockCutscenes = 1; // keep the game's own FOV while a story cutscene plays
    float fovBaseV    = 0.f;   // 0 = the game's own 45 degree standard camera; otherwise a custom reference
    int   camCenter   = 1;     // the camera turning back behind Spider-Man on foot: 0 off, 1 at half the game's speed, 2 the game's speed
    int   camCombatCenter = 1; // the camera turning back in fights (the game's own speed): 1 on, 0 off
    int   cameraShake  = 1;    // the game's camera shake (landings, explosions, big enemies)
    int   camStandZoom = 1;    // 1 the game's (the camera moves in when Spider-Man stands still), 0 the same distance standing as running
    // game graphics (written to the registry for the engine)
    int preset        = 4;     // 0..4, 5 = custom
    int aa            = 3;     // the game's own anti-aliasing (registry): kept at 3 (FXAA high) so the game draws its FXAA pass
    int taaFallback   = 1;     // TAA: SMAA 1x on edges where there is no earlier picture to use
    int aaMode        = 8;     // what that pass draws: 0 off, 1 FXAA, 2..5 SMAA low / medium / high / ultra, 6 FXAA Ultra, 7 Temporal SMAA, 8 TAA (default)
    int aniso         = 16;
    int dof           = 1;
    int motionBlur    = 1;
    int bloom         = 1;
    int heat          = 1;
    int halo          = 1;
    int particles     = 3;     // 1 low, 2 medium, 3 high
    int lightShafts   = 3;     // 1..3
    int godRays       = 1;
    int shadowDetail  = 4;     // 1..4
    int ssao          = 3;     // 0 off, 1 low, 3 high
    int drawDistance  = 3;     // 1 low, 2 medium, 3 high
    int cityLife      = 3;     // 1..3
    int shadowNoPCF   = 0;
    int shadowTapFix  = 1;     // lit materials' shadow filter: 0 game's (one tap), 1 four taps, strength kept, 2 four taps, full strength
    int shadowPerLight = 1;    // with shadowFullBoxes: the shadow map twice shadowRes, so each light's shadow is shadowRes
    int shadowFullBoxes = 1;   // every shadowed light uses its whole quarter of the shadow map
    int shadowBiasFix = 1;     // characters get the shadow slope bias the game was tuned for at 2048 (no self-shadow patches)
    int screenFxFit  = 1;      // the Web Rush view (inside the mask) drawn with the game's own FOV, filling wide screens
    int webRushOverlay = 1;    // the Web Rush view (tinted mask and lenses) shown
    int hudEdges     = 1;      // on a screen wider than 16:9: the HUD's side pieces at the screen's edges (0: in the middle 16:9)
    int lightLeakFix = 1;      // the BioDome lab's light stays in the lab (its shadows leave out the walls)
    int shadowEdgeFix = 1;     // lamps: a door frame at the edge of a lamp's shadow view also shadows the last sliver (no thin light lines)
    int lodDistance   = 1;     // where the game changes to simpler models: 0 its own distances, 1 automatic (further while the frame rate holds), else % of its own
    int shadowTwoSided = 1;    // the sun's shadow map takes both sides of every surface (walls seen from the shaded side)
    int shadowRange   = 1;     // the sun's shadow distances outdoors: 0 the game's, 1 even steps (sharper from 25 m on), 2 also 1.6x as far
    int gameGrain     = 1;     // the game's own film grain
    int gameGrading   = 1;     // the game's own colour grading (its lookup tables and tints)
    int gameFog       = 1;     // the game's fog
    int shadowRes     = 0;     // 0 = the game's size for the shadow quality, else 1024 / 2048 / 4096 / 8192
    // post-processing
    int   pfxEnabled  = 1;
    int   pfxPreset   = 1;
    float sharpen     = 0.35f;
    float taaSharp    = 0.5f;    // TAA sharpness (CAS amount, 0..1)
    float chroma      = 0.0f;
    int   chromaOn    = 1;     // master switch for chromatic aberration
    int   vignetteOn  = 1;     // master switch for the vignette
    int   bloomFx     = 0;
    float bloomAmount = 0.25f;
    float bloomThreshold = 0.70f;
    float bloomRadius = 1.0f;
    float exposure    = 0.0f;
    float brightness  = 0.0f;
    float contrast    = 1.0f;
    float saturation  = 1.0f;
    float vibrance    = 0.15f;
    float gamma       = 1.0f;
    float temperature = 0.0f;
    float tint        = 0.0f;
    float shadows     = 0.0f;
    float midtones    = 0.0f;
    float highlights  = 0.0f;
    int   tonemap     = 0;     // 0 none, 1 filmic (ACES), 2 Reinhard, 3 Hable
    float vignette    = 0.0f;
    float vignetteRadius = 0.75f;
    float vignetteSoft = 0.45f;
    float grain       = 0.0f;
    float grainSize   = 1.0f;
    int   dither      = 1;
    float lumaClamp   = 0.08f;
    // controller
    int   padExtra    = 1;     // PlayStation / Switch / generic pads through SDL
    float deadzoneL   = 0.0f;  // extra deadzone 0..0.5 (game already applies its own)
    float deadzoneR   = 0.0f;
    float stickCurve  = 1.0f;  // response curve exponent for the right stick
    float camSensX    = 1.0f;
    float camSensY    = 1.0f;
    int   invertX     = 0;
    int   invertY     = 0;
    float vibration   = 1.0f;
    int   swapAB      = 0;
    int   menuCombo   = 1;     // 1 = Back+Start, 2 = L3+R3, 0 = keyboard only
    // the controller's buttons (Settings > CONTROLLER): for each of the game's buttons, the pad's button that does
    // its job (0 A, 1 B, 2 X, 3 Y, 4 LB, 5 RB, 6 LT, 7 RT, 8 Back, by place on the pad; Xbox layout)
    int   mapA = 0, mapB = 1, mapX = 2, mapY = 3, mapLB = 4, mapRB = 5, mapLT = 6, mapRT = 7, mapBack = 8;
    // fixes / advanced
    int   skipIntros  = 1;
    int   skipLauncher = 1;
    int   autoLaa      = 1;     // set the 4GB flag on Game.exe automatically
    int   nativeRows   = 1;     // VIDEO and GRAPHICS tabs in the game's own Settings menu
    int   modeFilter  = 1;
    int   cpuThreads  = 0;     // 0 = off: run the game on all CPU threads
    int   dxvkHud     = 0;
    int   dxvkAniso   = 1;     // force 16x anisotropic filtering in DXVK
    int   gpuNvidia   = 1;     // DXVK tells the game it runs on a GeForce (the game's AMD paths are the ones with problems)
    float lodBias     = 0.0f;
    int   frameLatency = 1;
    int   highPrioTimer = 1;
    int   steadyTime   = 1;    // give the game the frame period when frames come at a steady rate
    int   physSync     = 1;    // physics steps once per frame instead of at a fixed 60 Hz
    int   tickSync     = 1;    // the game's logic (moves, web swing, camera target) ticks once per frame instead of at a fixed 60 Hz
    int   smoothCutscenes = 1; // cutscenes move by the frame time, kept in step with their soundtrack
    int   lipSyncMs = 10;      // with smoothCutscenes: the picture this many ms behind the soundtrack's position (the sound that much ahead)
    int   aspectFix    = 1;    // give the game the picture's real shape (ultrawide and other shapes)
    int   firstRunDone = 0;
    // debugging switches ([Debug] in the ini)
    int   dbgNoInput = 0, dbgNoWindow = 0, dbgNoMisc = 0, dbgNoPatches = 0, dbgNoDiag = 0, dbgPassthrough = 0, dbgPresentEvery = 0, dbgNoXinput = 0, dbgXinputDelay = 0, dbgNoFovWatch = 0, dbgNoVeh = 0, dbgNoDiagHooks = 0, dbgFovAll = 0, dbgFovMode = 0, dbgFovWatch = 0, dbgSpeedProbe = 0, dbgGfxProbe = 0, dbgCutsceneProbe = 0, dbgTaaKeys = 0, dbgVirtualPad = 0, dbgStallDump = 0, dbgShaderDump = 0, dbgLoadProbe = 0, dbgFxKeys = 0, dbgSaveProbe = 0, dbgPadTest = 0, dbgPerf = 0;
    int   dbgLanguage = 0;         // the game's language (HKCU\Software\Activision\ASM\Install, Language, as the launcher
                                   // sets it): 1 English, 2 French, 3 Italian, 4 German, 5 Spanish, 7 Russian; -1 removes
                                   // the value; 0 leaves it
    int   dbgPadStyle = 0;         // button pictures forced: 1 Xbox, 2 PlayStation, 3 Nintendo; 0 the pad in use
};

extern Settings g_cfg;
void SettingsLoad();
void SettingsSave();
void SettingsApplyPreset(int preset);
void PostFxApplyPreset(int preset);
void RegistryApply();            // writes the engine's own settings
void RegistryImport(Settings& s); // reads them (first run)
void WriteDxvkConf();

// ---------------------------------------------------------------- hooks
bool  IatHook(HMODULE mod, const char* dll, const char* func, void* hook, void** orig);
void* VtableHook(void* obj, int index, void* hook);
bool  InGameCode(void* p);       // address inside Game.exe's image
bool  CodeHook(void* target, void* detour, void** orig, const char* what);
bool  ApiHook(const wchar_t* dll, const char* func, void* detour, void** orig);
bool  ApiUnhook(const wchar_t* dll, const char* func);
void  MiscFrame();
void  GfxProbeCompiler(HMODULE d3dcompiler);
void  MenuNote(const char* text);
void  GfxProbeDevice(IDirect3DDevice9* dev);
uint8_t* PatternScan(HMODULE mod, const char* pattern, uint8_t* start = nullptr);
bool  WriteMem(void* dst, const void* src, size_t len);
bool  SafeCopy(void* dst, const void* src, size_t n);   // copies memory that may be gone; false when it is

// ---------------------------------------------------------------- engine patches
void PatchesInstall();
void PatchesUpdate();            // live settings (fps cap, fov)
void PatchesFrame();             // once per presented frame: pacing, engine frame time, FOV watch
int  TargetFps();
int  AutoFps();
void PkzPatchApply();
void NativeMenuInstall(HMODULE gameLogic);
void CutsceneInstall(HMODULE gameLogic);
void SavesInstall(HMODULE gameLogic);
void PauseMenuInstall(HMODULE gameLogic);
extern volatile LONG g_padStyle;    // buttons of the pad the game reads: 0 Xbox, 1 PlayStation, 2 Nintendo
void ButtonsLoad();
bool ButtonsCandidate(IDirect3DTexture9* t);
void ButtonsFilled(IDirect3DTexture9* t, const void* bits, INT pitch);
void ButtonsTextureCreated(void* t);
IDirect3DBaseTexture9* ButtonsSwap(IDirect3DDevice9* d, IDirect3DBaseTexture9* t);
// Controller buttons (input.cpp): the nine buttons that can be given other jobs, in the order A, B, X, Y, LB, RB, LT,
// RT, Back. PadMap(out): for each of the game's buttons, the pad's button that does its job now (Swap A and B
// included). PadMapSet(game, pad): gives the game's button to that pad button (the button that had it takes
// the old one; see PadMapCommit). PadMapReset(): each button its own job.
enum { PAD_MAPPED = 9 };
void PadMap(int out[PAD_MAPPED]);
uint64_t PadMapKey();
void PadMapSet(int game, int pad);
void PadMapReset();
void PadMapCommit();
void SavesLogicTick();
void CutsceneFrame();
bool CutsceneActive();
bool LoadingScreenUp();
int GameShadowSize();
extern volatile bool g_dbgFreeze;   // debug (dbgFxKeys, F4): the game's clock stands still
float FovLastOut();
float FovLastIn();
extern bool g_nativeData;          // Common.pkz holds the settings menu's new rows
extern bool g_pauseData;           // BaseGameplay.pkz holds the pause menu's QUIT GAME row
void InputHeld(int* v, int* h);
bool IntroFilesApply(bool skip);
extern int g_renderW, g_renderH;   // the resolution the game was told to render at (render scale applied)
int  RunDisplayMode();       // the display mode of this session (render scale other than 100% needs borderless)
void RunDisplayModeLatch();
void ShadersInstall(IDirect3DDevice9* dev);
void ShadersFrame();
void ShadersPresent();
void IntroFilesFrame();
extern volatile LONG g_gamePolls;     // controller polls by the game loop (a heartbeat)
extern volatile DWORD g_gameThread;   // the game loop thread (polls the controller, runs the cameras)
float FovCurrentBaseH();         // standard camera's horizontal FOV at the current aspect (game value)
float FovSwingH(bool modded);    // web-swing camera's horizontal FOV, original or with the mod
float FovLastV();                // live vertical FOV the game asked for (degrees, before the mod)
float FovLiveH(bool modded);     // live horizontal FOV, original or as rendered
void  FovUseCurrentAsDefault();
void  FovResetDefault();
extern bool g_patchFps, g_patchFov;
extern float g_aspect;           // backbuffer aspect
extern int g_aspectApplied;      // the aspect choice the game was started with (registry written)
float CameraShape();             // the shape the game's cameras use (its aspect table)
float WantedShape();             // the shape the mod gives them (the picture's, or the ASPECT RATIO setting's)
extern int   g_bbW, g_bbH;        // backbuffer size
void PresentReturned();                // render thread: a Present has returned (speed probe)
// Debug only (dbgTaaKeys): F8 captures frames to ASMReborn\cap_*.raw.
void PostFxCaptureStart(bool plain = false);
void PostFxCapture(IDirect3DDevice9* dev);
// Anti-aliasing in the game's own FXAA pass (before the HUD): called by the draw hooks at the game's FXAA draw;
// true when the mod drew the pass itself (SMAA, or a plain copy with anti-aliasing off).
bool PostFxGameAa(IDirect3DDevice9* dev);
void PostFxAaBeforeUi(IDirect3DDevice9* dev);   // the first HUD or menu draw of a frame
void PostFxAaPresent(IDirect3DDevice9* dev);    // Present: a frame without one
void AaCaptureDepth(IDirect3DTexture9* t, UINT w, UINT h);   // gfxprobe: the game made its scene depth (INTZ)
bool AaJitter(float* jx, float* jy);               // Temporal SMAA: this frame's offset for world draws (clip space)
bool ShadersWorldCamera(float* vp16);              // the most-drawn world camera since the last call (rows c0..c3)
extern int g_tsDbg;                                // Temporal SMAA debug (F12): 1 moved view, 2 no history, 3 no offset, 4 no sharpening, 5 no 2x2 block, 6 history not held in
extern bool g_aaDone;
extern volatile bool g_modDraw;        // the mod draws its own pass in the game's frame: hooks pass calls on

// ---------------------------------------------------------------- d3d
IDirect3D9* WINAPI RealCreate9(UINT sdk);
void HookD3D9(IDirect3D9* d3d);
void RendererInit(IDirect3DDevice9* dev, HWND hwnd);
void RendererFrame(IDirect3DDevice9* dev);
void RendererLost();
void RendererReset(IDirect3DDevice9* dev);
extern HWND g_hwnd;
extern bool g_usingDxvk;
extern const char* g_rendererNote;

// ---------------------------------------------------------------- input
void InputInstall();             // IAT hooks (XInput via GetProcAddress, DirectInput)
bool InputPoll(XINPUT_STATE& st); // unified pad state for the menu (no game filtering)
void InputFrame();               // called once a frame from Present
extern volatile bool g_menuOpen;
void MenuToggle();
std::string InputDescribePads();
extern int g_mouseDX, g_mouseDY, g_mouseButtons; // DirectInput mouse deltas while menu open
// Which device the player used last (GetTickCount of the last real mouse movement, and of the last controller or
// keyboard input), from the game's own DirectInput and XInput reads: the Settings screen's hover behaviour is for
// the mouse only.
extern volatile DWORD g_lastMouseMove, g_lastPadKey;
extern volatile LONG g_gameWheel;  // mouse wheel the game read (DirectInput units, 120 a notch); taken by the Settings pages

// ---------------------------------------------------------------- window / misc
void WindowInstall();
void WindowApplyBorderless(HWND hw);
void ApplyCpuThreads();
void AutoLaa();
extern bool g_laaRestart;
void RestartGame();
void MiscInstall();
void DiagInstall();
bool LaaApplied();
void RestartGame();

// ---------------------------------------------------------------- menu
void MenuInit(IDirect3DDevice9* dev, HWND hwnd);
void MenuDraw(IDirect3DDevice9* dev);
void MenuLost();
void MenuReset();
LRESULT MenuWndProc(HWND, UINT, WPARAM, LPARAM, bool& handled);
extern bool g_restartPending;

// ---------------------------------------------------------------- post fx
bool PostFxRender(IDirect3DDevice9* dev);
void PostFxLost();
extern std::string g_pfxError;

// ---------------------------------------------------------------- perf probe (debug, dbgPerf=1; perf.cpp)
enum PerfCat { PF_DRAWMOD, PF_DRAW, PF_BIND, PF_TEXCREATE, PF_TEXHASH, PF_SHADER, PF_PRESENT, PF_FRAMEWORK, PF_BUFLOCK, PF_TEXLOCK,
               PF_BUFCREATE, PF_PACE, PF_VKLIB, PF_VKLINK, PF_VKFULL, PF_N };
extern volatile LONG g_perfOn;
int64_t PerfNow();
void PerfAdd(int cat, int64_t ticks, int64_t bytes = 0);
extern int g_perfCount[PF_BIND + 1];
struct PerfScope {
    int c; int64_t t0, b;
    // the draws and binds, tens of thousands a frame, are only timed at dbgPerf=3: reading the clock for each of them
    // takes as long as what it measures (at 1 they are counted)
    explicit PerfScope(int cat, int64_t bytes = 0) : c(cat), t0(g_perfOn > (cat <= PF_BIND ? 2 : 0) ? PerfNow() : 0), b(bytes) { if (cat <= PF_BIND && g_perfOn) ++g_perfCount[cat]; }
    ~PerfScope() { if (t0) PerfAdd(c, PerfNow() - t0, b); }
};
void PerfInit();
void PerfFrame();
void PerfHookDevice(IDirect3DDevice9* dev);
void PerfHookVulkan();
