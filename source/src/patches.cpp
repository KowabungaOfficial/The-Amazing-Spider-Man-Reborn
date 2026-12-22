// Engine patches: frame rate limiter and camera field of view.
#include "common.h"
#include <math.h>
#include <tlhelp32.h>
#include <algorithm>
#include <vector>

bool g_patchFps = false, g_patchFov = false;
float g_aspect = 16.f / 9.f;

static volatile float s_fovK = 1.f;      // tan scale applied to every perspective camera

// ------------------------------------------------------------------ frame rate
// Game.exe 0x430330 (retail layout): CFrameTimer::Tick, a method of the game's application object.
//   if (app->fixedStep) return app->frameTime;                 // the engine's "frameTime" option
//   if elapsed < 1/60: Sleep(...) ; dt = clamp(elapsed, 1/60, max)
// Nothing in Game.exe is changed (its Steam DRM checks the code while the game runs). Instead the mod
// turns on the engine's own fixed-frame-time mode and feeds it the real frame time measured at Present,
// where it also paces frames to the chosen rate.
static const char* kLimiterSig =
    "80 BE EB 03 00 00 00 74 09 D9 86 F0 03 00 00 5E 59 C3 57 8D BE B8 03 00 00 8B CF E8 ?? ?? ?? ?? "
    "D9 54 24 08 D9 EE F3 0F 10 0D";

static LARGE_INTEGER s_qpf;
static int64_t s_nextFrame = 0, s_lastFrame = 0;
static uint8_t* s_app = nullptr;          // the game's application object (main loop "this")
static float s_maxDt = 0.1f;

int TargetFps() {
    if (g_cfg.fpsCap > 0) return g_cfg.fpsCap;
    return AutoFps();
}

// "Match refresh rate": the display's rate (in exclusive fullscreen, the mode the game switches to).
int AutoFps() {
    static int desktopHz = 0, maxHz = 0;
    if (!desktopHz) {
        DEVMODEW dm = {}; dm.dmSize = sizeof(dm);
        EnumDisplaySettingsW(nullptr, ENUM_CURRENT_SETTINGS, &dm);
        desktopHz = dm.dmDisplayFrequency;
        int w = dm.dmPelsWidth, h = dm.dmPelsHeight;
        if (g_cfg.width > 0) { w = g_cfg.width; h = g_cfg.height; }
        for (DWORD i = 0; EnumDisplaySettingsW(nullptr, i, &dm); ++i)
            if ((int)dm.dmPelsWidth == w && (int)dm.dmPelsHeight == h && (int)dm.dmDisplayFrequency > maxHz) maxHz = dm.dmDisplayFrequency;
        if (desktopHz < 30) desktopHz = 60;
        if (maxHz < 30) maxHz = desktopHz;
    }
    int hz = desktopHz;
    if (RunDisplayMode() == DM_FULLSCREEN) hz = g_cfg.refresh > 0 ? g_cfg.refresh : maxHz;
    return hz < 30 ? 60 : hz;
}

int64_t g_waited = 0, g_waitGpu = 0;     // ticks spent waiting since the last frame: in the limiter, in Present (LodAuto)
static void PaceFrame() {
    LARGE_INTEGER now; QueryPerformanceCounter(&now);
    const int64_t entry = now.QuadPart;
    int64_t period = s_qpf.QuadPart / TargetFps();
    int64_t target = s_nextFrame + period;
    // A frame that is a little late goes out at once and the next ones make up for it. Later than half a period, the
    // schedule starts over from now, without a wait: until 1.14 a wait of a whole period came with it, so whenever
    // the PC was just short of the frame rate, one frame about every second took twice as long (a steady stutter).
    if (s_nextFrame == 0 || now.QuadPart - target > period / 2) target = now.QuadPart;
    for (;;) {
        QueryPerformanceCounter(&now);
        int64_t left = target - now.QuadPart;
        if (left <= 0) break;
        if (left > s_qpf.QuadPart / 500) Sleep(1);       // > 2 ms left: give the CPU away
        else if (left > s_qpf.QuadPart / 5000) Sleep(0); // > 0.2 ms
        else YieldProcessor();
    }
    s_nextFrame = target;
    g_waited += now.QuadPart - entry;
}

static bool Readable(const void* p, size_t n) {
    MEMORY_BASIC_INFORMATION mbi;
    if (!VirtualQuery(p, &mbi, sizeof(mbi)) || mbi.State != MEM_COMMIT || (mbi.Protect & (PAGE_GUARD | PAGE_NOACCESS))) return false;
    return (const uint8_t*)p + n <= (const uint8_t*)mbi.BaseAddress + mbi.RegionSize;
}

// Finds the application object: limiter <- "mov ecx,esi ; call limiter" in the main loop <- "mov ecx,<app> ; call mainloop".
static uint8_t* FindAppObject(uint8_t* limiter) {
    HMODULE exe = GetModuleHandleW(nullptr);
    auto base = (uint8_t*)exe;
    auto nt = (IMAGE_NT_HEADERS*)(base + ((IMAGE_DOS_HEADER*)base)->e_lfanew);
    auto sec = IMAGE_FIRST_SECTION(nt);
    for (int i = 0; i < nt->FileHeader.NumberOfSections; ++i, ++sec) {
        if (!(sec->Characteristics & IMAGE_SCN_MEM_EXECUTE)) continue;
        uint8_t* b = base + sec->VirtualAddress;
        uint8_t* e = b + sec->Misc.VirtualSize - 8;
        for (uint8_t* q = b; q < e; ++q) {
            if (q[0] != 0x8B || q[1] != 0xCE || q[2] != 0xE8) continue;           // mov ecx,esi ; call
            if (q + 7 + *(int32_t*)(q + 3) != limiter) continue;
            // walk back to the function start: 55 8B EC 83 E4 F8 (push ebp; mov ebp,esp; and esp,-8)
            uint8_t* f = nullptr;
            for (uint8_t* r = q; r > q - 0x800 && r > b; --r)
                if (r[0] == 0x55 && r[1] == 0x8B && r[2] == 0xEC && r[3] == 0x83 && r[4] == 0xE4 && r[-1] == 0xCC) { f = r; break; }
            if (!f) continue;
            for (uint8_t* c = b; c < e; ++c) {
                if (c[0] != 0xB9 || c[5] != 0xE8) continue;                      // mov ecx,imm32 ; call
                if (c + 10 + *(int32_t*)(c + 6) != f) continue;
                return *(uint8_t**)(c + 1);
            }
        }
    }
    return nullptr;
}

static void InstallFrameRate() {
    if (g_patchFps) return;
    HMODULE exe = GetModuleHandleW(nullptr);
    uint8_t* p = PatternScan(exe, kLimiterSig);
    if (!p || p[-4] != 0x51 || p[-3] != 0x56 || p[-2] != 0x8B || p[-1] != 0xF1) {
        Log("Frame limiter not found - frame rate stays at 60"); return;
    }
    uint8_t* limiter = p - 4;
    float** maxRef = (float**)(p + 0x94);                // movss xmm1,[max frame time] at limiter+0x94
    if (p[0x90] == 0xF3 && p[0x91] == 0x0F && p[0x92] == 0x10 && Readable(*maxRef, 4) && **maxRef > 0.02f && **maxRef < 2.f)
        s_maxDt = **maxRef;
    uint8_t* app = FindAppObject(limiter);
    if (!app || !Readable(app, 0x400)) { Log("Application object not found - frame rate stays at 60"); return; }
    s_app = app;
    g_patchFps = true;
    Log("Frame rate: engine timer at %p, application object %p, longest step %.3f s", limiter, app, s_maxDt);
}

// Steady frame time: frames shown at a steady rate (VSync, the limiter, or simply what the PC manages) are measured a
// few tenths of a millisecond apart from each other, and the game moves everything by the time it is given. It is given
// the frames' period instead: the frame rate setting's or the display's when they come at that rate, or else their
// running average. The difference to the clock is paid back a little at a time (1% of a frame; more when it grows), so
// the game always keeps real time. Frames that stand out from the others keep their measured time.
// Until 1.14 the period was always the setting's, and the 1% was all that was ever paid back: a PC (or a 120 Hz
// display) that gave 120 fps with the setting at 144 ran the whole game at 84% of its speed.
static float s_avgDt = 0.f;               // the frames' running average length
static float SteadyStep(float dt) {
    static float debt = 0.f, oddRate = 0.f; static int lastTarget = 0;
    float& avg = s_avgDt;
    const int target = TargetFps();
    const float set = 1.f / (float)target, disp = 1.f / (float)AutoFps();
    if (avg <= 0.f || target != lastTarget) { avg = set; debt = 0.f; lastTarget = target; }
    const bool odd = fabsf(dt - avg) > 0.25f * avg;
    avg += (dt - avg) * 0.05f;
    // Now and then: the frame's own time. When every few frames are like that (say, 80 fps on a 120 Hz display, shown for
    // one refresh and for two in turn) the average again: the game's logic runs on a thread of its own and picks the time
    // up when it gets there, now and then the same one twice and another never, and with short and long ones in turn
    // that made the world run up to 9% too fast.
    oddRate += ((odd ? 1.f : 0.f) - oddRate) * 0.04f;
    if (odd && oddRate < 0.15f) return dt;
    float period = fabsf(avg - set) < 0.015f * set ? set : fabsf(avg - disp) < 0.015f * disp ? disp : avg;
    debt += dt - period;
    const float lim = std::max(0.01f * period, fabsf(debt) > 0.25f * period ? 0.1f * fabsf(debt) : 0.f);
    const float c = std::min(std::max(debt, -lim), lim);
    debt -= c;
    return period + c;
}

// Once per presented frame: wait for the frame's time slot, then hand the real frame time to the engine.
void FovFrame();
static void PhysicsFrame(float dt);
static void TickFrame(float dt);
static void ProbePresent(float dtFed);
static void ProbeOpen();
// The renderer's RenderingFlags (Game.exe 0xa86288+0x94: 1 no depth of field, 2 no bloom, 4 no heat haze) are
// read by the post-processing setup (0x54b9f7) every frame, so the switches apply at once without a restart.
static void RenderFlagsFrame() {
    if (!g_isGame || g_cfg.dbgNoPatches) return;
    DWORD want = (g_cfg.dof ? 0 : 1) | (g_cfg.bloom ? 0 : 2) | (g_cfg.heat ? 0 : 4);
    volatile DWORD* f = (volatile DWORD*)0xa8631c;
    static bool logged = false;
    if ((*f & 7) != want) {
        if (!logged) { logged = true; Log("Rendering flags 0x%lX -> 0x%lX (depth of field, bloom, heat haze)", (DWORD)*f, want); }
        *f = (*f & ~7u) | want;
    }
}

// Screen shape. With a shape the game has no preset for (anything but 5:4, 4:3, 16:10 and 16:9) it takes the
// shape of its window as it was when the renderer started (renderer 0xa86288 +0xc, copied to +8 and to the
// cameras' table at 0xb6c6a0), which is not the final window: at 21:9 it used 0.889, so the world, the menus
// and the HUD (which the game draws as small 3D scenes) were all squeezed into the wrong shape and then
// stretched across the screen. The real shape of the picture is written there instead; the cameras read it
// every frame. HUD and menus then keep their proportions and sit in the middle of a wide screen.
// Aspect ratio 21:9 or 32:9 (settings): that shape instead of the picture's, for a screen of that shape whatever
// the resolution (64:27, as 2560x1080, for 21:9).
int g_aspectApplied = 4;
float CameraShape() { float a = *(volatile float*)0xb6c6a0; return a > 0.2f && a < 10.f ? a : g_aspect; }
float WantedShape() { return g_aspectApplied == 5 ? 64.f / 27.f : g_aspectApplied == 6 ? 32.f / 9.f : g_bbW > 0 && g_bbH > 0 ? (float)g_bbW / (float)g_bbH : g_aspect; }
static void AspectFix() {
    if (!g_cfg.aspectFix || g_bbW <= 0 || g_bbH <= 0 || g_cfg.dbgNoPatches) return;
    float a = WantedShape();
    volatile float* t = (volatile float*)0xb6c6a0;
    volatile uint8_t* r = (volatile uint8_t*)0xa86288;
    volatile float* r8 = (volatile float*)(r + 8);
    volatile float* rc = (volatile float*)(r + 0xc);
    if (fabsf(t[0] - a) < 0.01f * a && fabsf(*r8 - a) < 0.01f * a) return;
    if (!(t[0] > 0.2f && t[0] < 10.f)) return;          // not set up yet
    static int logged = 0;
    if (logged < 3) { ++logged; Log("Screen shape: the game had %.3f, the picture is %dx%d (%.3f)", (float)t[0], g_bbW, g_bbH, a); }
    t[0] = a; *r8 = a; *rc = a;
}

static void AspectDiag() {
    static DWORD last = 0; static int n = 0;
    if (!g_cfg.dbgGfxProbe || n >= 8 || GetTickCount() - last < 4000) return;
    last = GetTickCount(); ++n;
    const float* t = (const float*)0xb6c6a0;
    const uint8_t* r = (const uint8_t*)0xa86288;
    Log("Aspect: table %.3f %.3f %.3f %.3f, renderer +8 %.3f +c %.3f +10 %d, backbuffer %dx%d (%.3f)", t[0], t[1], t[2], t[3],
        *(const float*)(r + 8), *(const float*)(r + 0xc), *(const int*)(r + 0x10), g_bbW, g_bbH, g_aspect);
}

void CameraFrame();
static void LodFrame();
void SamplerFrame();
void PatchesFrame() {
    ShadersFrame();
    SamplerFrame();
    CameraFrame();
    CutsceneFrame();
    AspectFix();
    AspectDiag();
    FovFrame();
    RenderFlagsFrame();
    LodFrame();
    if (!s_app) return;
    // With VSync on and the frame rate at the display's (the default), VSync alone paces the frames. Timing them
    // with the limiter as well only adds a second clock that is never exactly the display's, whose wait could
    // make a frame miss its refresh now and then. Measured with VSync alone: every frame the game makes is shown
    // exactly once, 8.19 to 8.48 ms apart at 120 Hz (1st to 99th percentile).
    if (!(g_cfg.vsync && TargetFps() >= AutoFps())) { PerfScope pp(PF_PACE); PaceFrame(); }
    LARGE_INTEGER now; QueryPerformanceCounter(&now);
    float dt = s_lastFrame ? (float)((double)(now.QuadPart - s_lastFrame) / (double)s_qpf.QuadPart) : 1.f / TargetFps();
    s_lastFrame = now.QuadPart;
    if (dt < 0.001f) dt = 0.001f;
    if (dt > s_maxDt) dt = s_maxDt;
    if (g_cfg.steadyTime) dt = SteadyStep(dt); else s_avgDt = 0.f;
    if (g_dbgFreeze) dt = 1e-5f;               // debug: everything stands still, the picture keeps being drawn
    PhysicsFrame(dt);
    TickFrame(dt);
    *(volatile float*)(s_app + 0x3f0) = dt;    // frameTime option value
    *(volatile float*)(s_app + 0x1c) = dt;     // the timer's raw and clamped results, as Tick writes them
    *(volatile float*)(s_app + 0x20) = dt;
    *(volatile float*)(s_app + 0x24) = dt;
    *(volatile uint8_t*)(s_app + 0x3eb) = 1;   // frameTime option on
    ProbePresent(dt);
}

// ------------------------------------------------------------------ field of view
// Two places copy the camera's vertical FOV (camera+0x170, radians) into the projection:
//   A: Game.exe 0x60B362  movss xmm0,[ebx+0x170] ; fst [ebp+0x174]   (render view setup)
//   B: Game.exe 0x56E231  movss xmm0,[ebx+0x170] ; mov ecx,ebx ; movss [esp+0x54],xmm0
// Both load the FOV into xmm0 with the same 8-byte instruction.
static const char* kFovSigA = "F3 0F 10 83 70 01 00 00 D9 95 74 01 00 00";
static const char* kFovSigB = "F3 0F 10 83 70 01 00 00 8B CB F3 0F 11 44 24 54";

// The game's camera presets (BaseSpiderMan.pkz) give every gameplay camera a vertical FOV of 45 degrees
// (59 presets: walking, combat, perching, wall running, jumping...) and every web-swing camera 60 degrees.
// The slider is defined against the 45 degree standard camera, so it lines up from the first frame.
const float kGameFovV = 45.f;
const float kSwingFovV = 60.f;
static volatile float s_lastV = 0.f;     // live vertical FOV the game asked for (degrees, before the mod)
static volatile float s_lastOutV = 0.f;  // what we actually rendered

static float BaseV() { return g_cfg.fovBaseV > 1.f ? g_cfg.fovBaseV : kGameFovV; }

extern "C" void __cdecl AsmrAdjustFov(float* v) {
    float f = *v;
    if (!(f > 0.02f && f < 3.1f)) return;   // orthographic or invalid camera
    s_lastV = f * 57.2957795f;
    float k = s_fovK;
    if (g_cfg.fovLockCutscenes && CutsceneActive()) k = 1.f;   // story cutscenes keep the framing they were made with
    if (k != 1.f) {
        f = 2.f * atanf(tanf(f * 0.5f) * k);
        if (f > 2.95f) f = 2.95f;           // ~169 degrees vertical safety cap
        *v = f;
    }
    s_lastOutV = f * 57.2957795f;
}
float FovLastOut() { return s_lastOutV; }
float FovLastIn() { return s_lastV; }

// The two reads above are watched with the CPU's debug registers instead of being patched: when one
// runs, the handler below hands the instruction the adjusted FOV and skips it. Game.exe stays untouched.
static uint8_t* s_fovSite[2] = {};
static volatile LONG s_armed = 0;       // breakpoints currently set
static volatile LONG s_fovHits = 0;
static DWORD s_lastArm = 0;
static int s_armRounds = 0;

static __thread DWORD t_savedEbx = 0;
static __thread bool  t_restore = false;
static __thread float t_fake[0x180 / 4];

// Every camera that reaches the projection once, for the log (which cameras exist, and their settings).
static DWORD s_cams[48];
static float s_camNear[48], s_camFar[48];
static DWORD s_camW1[48];
static volatile LONG s_camCount = 0, s_camLogs = 0;
static void LogCamera(DWORD cam, char site) {
    const float* f = (const float*)(uintptr_t)cam;
    const DWORD* d = (const DWORD*)(uintptr_t)cam;
    LONG n = s_camCount, i = 0;
    for (; i < n; ++i) if (s_cams[i] == cam) break;
    if (i < n && s_camNear[i] == f[0x178 / 4] && s_camFar[i] == f[0x17c / 4] && s_camW1[i] == d[1]) return;
    if (i == n) { if (n >= 48) return; s_cams[n] = cam; s_camCount = n + 1; }
    s_camNear[i] = f[0x178 / 4]; s_camFar[i] = f[0x17c / 4]; s_camW1[i] = d[1];
    if (InterlockedIncrement(&s_camLogs) > 120) return;
    Log("Camera %08lX (%c): fov %.1f deg, aspect %.3f, near %.3f, far %.1f, vt %08lX type %lX, w[1..5] %lX %lX %lX %lX %lX, flags %lX %lX, idx %u",
        cam, site, f[0x170 / 4] * 57.29578f, f[0x174 / 4], f[0x178 / 4], f[0x17c / 4], d[0], d[0x18 / 4],
        d[1], d[2], d[3], d[4], d[5], d[0x1a8 / 4], d[0x1b8 / 4], ((const uint8_t*)d)[0x1f0]);
}

// The game draws its menus, loading screens and parts of the HUD as 3D scenes with their own perspective
// cameras. All of those carry object flag 0x02000000 (flags C7000081 main menu, C7000881 loading and HUD,
// C7000085 the 90 degree environment camera); the world and cutscene camera does not (C50000C1).
// The world camera object lives on after a visit to the main menu, and from then on it carries that flag too
// (C70000C1), so it is also told apart by flag 0x40, which only it has.
// Only these cameras get the custom field of view.
static bool IsWorldCamera(DWORD cam) {
    if (g_cfg.dbgFovAll) return true;
    DWORD flags = *(const DWORD*)(uintptr_t)(cam + 4);
    return !(flags & 0x02000000) || (flags & 0x40);
}

static LONG CALLBACK FovVeh(EXCEPTION_POINTERS* ep) {
    if (ep->ExceptionRecord->ExceptionCode != EXCEPTION_SINGLE_STEP) return EXCEPTION_CONTINUE_SEARCH;
    CONTEXT* c = ep->ContextRecord;
    if (t_restore) {                       // single step after the instruction ran on the copy
        t_restore = false;
        c->Ebx = t_savedEbx;
        c->EFlags &= ~0x100u;
        return EXCEPTION_CONTINUE_EXECUTION;
    }
    uint8_t* a = (uint8_t*)ep->ExceptionRecord->ExceptionAddress;
    if (a != s_fovSite[0] && a != s_fovSite[1]) return EXCEPTION_CONTINUE_SEARCH;
    LogCamera(c->Ebx, a == s_fovSite[0] ? 'A' : 'B');
    float v = *(float*)(c->Ebx + 0x170);
    if (IsWorldCamera(c->Ebx)) AsmrAdjustFov(&v);   // menus, HUD and loading screens keep theirs
    if (g_cfg.dbgFovMode == 1) {              // debug: let the instruction run unchanged
        c->EFlags |= 0x10000u;
        if (InterlockedIncrement(&s_fovHits) == 1) Log("FOV watch active (thread %lu, pass-through)", GetCurrentThreadId());
        return EXCEPTION_CONTINUE_EXECUTION;
    }
    bool xmm = g_cfg.dbgFovMode != 2 && (c->ContextFlags & CONTEXT_EXTENDED_REGISTERS) == CONTEXT_EXTENDED_REGISTERS;
    if (InterlockedIncrement(&s_fovHits) == 1)
        Log("FOV watch active (thread %lu, %s)", GetCurrentThreadId(), xmm ? "direct" : "single step");
    if (xmm) {                              // movss xmm0,[ebx+0x170]: xmm0 = {v, 0, 0, 0}, skip 8 bytes
        uint8_t* x = c->ExtendedRegisters + 160;
        memcpy(x, &v, 4); memset(x + 4, 0, 12);
        c->Eip += 8;
    } else {                                // run the instruction on a copy that holds the adjusted value
        t_fake[0x170 / 4] = v;
        t_savedEbx = c->Ebx;
        t_restore = true;
        c->Ebx = (DWORD)(uintptr_t)t_fake;
        c->EFlags |= 0x100u | 0x10000u;     // trap after one instruction; resume flag
    }
    return EXCEPTION_CONTINUE_EXECUTION;
}

static void SetThreadWatch(HANDLE th, bool on) {
    CONTEXT c = {}; c.ContextFlags = CONTEXT_DEBUG_REGISTERS;
    if (!GetThreadContext(th, &c)) return;
    if (on) {
        c.Dr0 = (DWORD)(uintptr_t)s_fovSite[0];
        c.Dr1 = (DWORD)(uintptr_t)s_fovSite[1];
        c.Dr7 = (c.Dr7 & ~0x00FF000Fu) | (s_fovSite[0] ? 1u : 0u) | (s_fovSite[1] ? 4u : 0u);
    } else {
        if (c.Dr0 == (DWORD)(uintptr_t)s_fovSite[0]) c.Dr0 = 0;
        if (c.Dr1 == (DWORD)(uintptr_t)s_fovSite[1]) c.Dr1 = 0;
        c.Dr7 &= ~0x00FF000Fu;
    }
    SetThreadContext(th, &c);
}

// Only the game's loop thread runs the camera code, so only that thread gets the debug registers.
// Every other thread (the DRM's, the render thread, DXVK's, the drivers') keeps its own untouched.
// The loop thread is the one that polls the controller every frame.
volatile DWORD g_gameThread = 0;
volatile LONG g_gamePolls = 0;
static DWORD s_mainThread = 0;
static DWORD WINAPI WatchAllThreads(LPVOID on) {
    DWORD self = GetCurrentThreadId(), pid = GetCurrentProcessId();
    HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPTHREAD, 0);
    if (snap == INVALID_HANDLE_VALUE) return 0;
    THREADENTRY32 te = {sizeof(te)};
    int n = 0;
    for (BOOL ok = Thread32First(snap, &te); ok; ok = Thread32Next(snap, &te)) {
        if (te.th32OwnerProcessID != pid || te.th32ThreadID == self) continue;
        if (s_mainThread && te.th32ThreadID != s_mainThread) continue;
        HANDLE th = OpenThread(THREAD_SUSPEND_RESUME | THREAD_GET_CONTEXT | THREAD_SET_CONTEXT, FALSE, te.th32ThreadID);
        if (!th) continue;
        if (SuspendThread(th) != (DWORD)-1) { SetThreadWatch(th, on != nullptr); ResumeThread(th); ++n; }
        CloseHandle(th);
    }
    CloseHandle(snap);
    return n;
}

static void FovWatch(bool on) {
    if (!s_fovSite[0] && !s_fovSite[1]) return;
    HANDLE h = CreateThread(nullptr, 0, WatchAllThreads, on ? (LPVOID)1 : nullptr, 0, nullptr);
    if (!h) return;
    WaitForSingleObject(h, 3000);
    DWORD n = 0; GetExitCodeThread(h, &n);
    CloseHandle(h);
    s_armed = on;
    s_lastArm = GetTickCount();
    if (s_armRounds++ < 3 || !on) Log("FOV watch %s on %lu thread(s)", on ? "set" : "cleared", n);
}

// Called every frame: watch while a custom FOV is set; new threads get the watch over the first minute.
static bool s_fovPatched;
static void FovPatch(bool on);
void FovFrame() {
    if (!g_cfg.dbgFovWatch) {
        bool want = g_patchFov && (s_fovK != 1.f || g_cfg.dbgSpeedProbe);
        if (want != s_fovPatched) FovPatch(want);
        return;
    }
    if (!s_mainThread) {
        if (!g_gameThread) return;          // not known yet (no controller poll so far)
        s_mainThread = g_gameThread;
        Log("Game loop thread %lu", s_mainThread);
    }
    bool want = g_patchFov && s_fovK != 1.f && g_cfg.dbgFovWatch;   // debug only: the game's protection reacts to debug registers
    if (want != (s_armed != 0)) FovWatch(want);

}

static uint8_t* FindSite(const char* sig) {
    uint8_t* p = PatternScan(GetModuleHandleW(nullptr), sig);
    if (p) Log("FOV read at %p", p);
    return p;
}

static void InstallFov() {
    if (g_patchFov) return;
    s_fovSite[0] = FindSite(kFovSigA);
    s_fovSite[1] = FindSite(kFovSigB);
    g_patchFov = s_fovSite[0] != nullptr;
    if (!g_patchFov) { Log("FOV code not found - FOV slider disabled"); return; }
    if (g_cfg.dbgFovWatch) AddVectoredExceptionHandler(1, FovVeh);
}

static float VToH(float v) { return 2.f * atanf(tanf(v * 0.00872664626f) * g_aspect) * 57.2957795f; }
float FovCurrentBaseH() { return VToH(BaseV()); }
float FovSwingH(bool modded) {
    float v = kSwingFovV;
    if (modded) v = 2.f * atanf(tanf(v * 0.00872664626f) * s_fovK) * 57.2957795f;
    return VToH(v);
}
float FovLastV() { return s_lastV; }
float FovLiveH(bool modded) { float v = modded ? s_lastOutV : s_lastV; return v > 0 ? VToH(v) : 0.f; }
void FovUseCurrentAsDefault() {
    if (s_lastV > 5.f) { g_cfg.fovBaseV = s_lastV; Log("FOV default set from the current view: %.2f deg vertical", s_lastV); }
    PatchesUpdate();
}
void FovResetDefault() { g_cfg.fovBaseV = 0.f; PatchesUpdate(); }

// ------------------------------------------------------------------ FOV by patching the two reads
// While a custom FOV is set, each 8-byte "movss xmm0,[ebx+0x170]" becomes "call AsmrFovStub ; nop x3".
// The stub loads the camera's FOV, adjusts it for world cameras only, and keeps every other register,
// the flags and the x87 stack. With the default FOV the original bytes are put back, so a game started
// with the default FOV runs with Game.exe's code exactly as shipped.
// ------------------------------------------------------------------ speed probe (debug)
// [Debug] dbgSpeedProbe=1 writes ASMReborn\speed.bin: one record per presented frame (render thread) and
// one per game frame for the world camera (game thread), to check game speed and smoothness offline.
#pragma pack(push, 1)
struct ProbeRec { uint8_t kind; uint8_t pad[3]; double t; uint32_t frame; float dt; float m[16]; };
#pragma pack(pop)
static FILE* s_probe = nullptr;
static CRITICAL_SECTION s_probeLock;
static void ProbeWrite(const ProbeRec& r) {
    EnterCriticalSection(&s_probeLock);
    if (s_probe) fwrite(&r, sizeof(r), 1, s_probe);
    LeaveCriticalSection(&s_probeLock);
}
static double ProbeNow() { LARGE_INTEGER n; QueryPerformanceCounter(&n); return (double)n.QuadPart / (double)s_qpf.QuadPart; }
static uint8_t ProbeThread() {               // a small number for each thread seen (1, 2, 3...)
    static volatile DWORD tids[8];
    DWORD t = GetCurrentThreadId();
    for (int i = 0; i < 8; ++i) {
        if (tids[i] == t) return (uint8_t)(i + 1);
        if (!tids[i] && InterlockedCompareExchange((volatile LONG*)&tids[i], (LONG)t, 0) == 0) { Log("Probe thread %d = %lu", i + 1, t); return (uint8_t)(i + 1); }
    }
    return 9;
}
void ProbeMark(int kind) {                   // kind 4: the game polled the controller
    if (!s_probe) return;
    ProbeRec r = {};
    r.kind = (uint8_t)kind; r.t = ProbeNow(); r.frame = s_app ? *(volatile uint32_t*)(s_app + 0x3f4) : 0; r.pad[2] = ProbeThread();
    ProbeWrite(r);
}
static volatile DWORD s_renderThread = 0;
static void ProbeCamera(DWORD cam, uint8_t site) {
    if (!s_probe || !s_app) return;
    uint32_t fr = *(volatile uint32_t*)(s_app + 0x3f4);
    DWORD tid = GetCurrentThreadId();
    ProbeRec r = {};
    r.kind = 1; r.t = ProbeNow(); r.frame = fr; r.dt = *(volatile float*)(s_app + 0x3f0);
    memcpy(r.m, (const void*)(uintptr_t)(cam + 0x30), 64);
    r.pad[0] = tid == g_gameThread ? 0 : tid == s_renderThread ? 1 : 2;
    r.pad[1] = site;
    ProbeWrite(r);
}
static void ProbePresent(float dtFed) {
    s_renderThread = GetCurrentThreadId();
    if (!s_probe) return;
    ProbeRec r = {};
    r.kind = 2; r.t = ProbeNow(); r.frame = s_app ? *(volatile uint32_t*)(s_app + 0x3f4) : 0; r.dt = dtFed; r.pad[2] = ProbeThread();
    ProbeWrite(r);
    static double lastFlush = 0;
    if (r.t - lastFlush > 1.0) { lastFlush = r.t; EnterCriticalSection(&s_probeLock); fflush(s_probe); LeaveCriticalSection(&s_probeLock); }
}
// kind 6 (render thread, once a frame): the character drawn nearest the camera (a skinned draw's world origin,
// m[0..2]) and the camera's position the draws were given (m[4..6]).
void ProbeChar(const float* pos, const float* eye) {
    if (!s_probe) return;
    ProbeRec r = {};
    r.kind = 6; r.t = ProbeNow(); r.frame = s_app ? *(volatile uint32_t*)(s_app + 0x3f4) : 0;
    memcpy(r.m, pos, 12); memcpy(r.m + 4, eye, 12);
    ProbeWrite(r);
}
static void ProbeOpen() {
    if (!g_cfg.dbgSpeedProbe || s_probe) return;
    InitializeCriticalSection(&s_probeLock);
    s_probe = _wfopen((g_modDir + L"speed.bin").c_str(), L"wb");
    Log("Speed probe %s", s_probe ? "recording to speed.bin" : "could not open speed.bin");
}

// ------------------------------------------------------------------ the sun's shadow distances (1.15)
// Every camera has a block of shadow settings at +0x390 (0x88 bytes, its size in the first word; Game.exe 0x4d3900
// fills the defaults, 0x596ef0 copies in what the level sets): +0x04 the furthest shadow, +0x10 how many cascades,
// then per cascade (0x14 bytes each) +0x1c near, +0x20 far, +0x24 / +0x28 / +0x2c the smallest things that cast a
// shadow in it, in metres. 0x4daa30 hands them to the
// renderer multiplied by tan(vertical field of view / 2), and each cascade's square of the shadow map covers a
// sphere around its part of the view, so a metre of shadow gets fewer texels the further a cascade reaches.
// Only these numbers are changed, and only when the game put new ones in (a level, a cutscene, an area).
struct ShadowBlock { uint32_t size; float maxDist, p08, p0c; uint32_t count, slots; uint8_t rest[0x70]; };
struct ShadowSeen { DWORD cam; uint8_t game[0x88], ours[0x88]; };
static ShadowSeen s_shSeen[16]; static int s_shSeenN = 0;
float g_shSplitDbg[4] = {};               // debug: far distances (m) in place of the setting's, 0 = off
static inline float& ShF(uint8_t* b, int off) { return *(float*)(b + off); }
// Debug (dbgPerf, F9 reads them): "offset=value" pairs written into the block (dbgShBlk) or the camera (dbgCam).
struct DbgPoke { int off; float v; };
static DbgPoke s_blkPoke[16], s_camPoke[16]; static int s_blkPokeN = 0, s_camPokeN = 0;
static int ParsePokes(const wchar_t* v, DbgPoke* out) {
    int n = 0;
    while (*v && n < 16) {
        wchar_t* e; int off = (int)wcstol(v, &e, 16);
        if (*e != L'=') break;
        float f = (float)wcstod(e + 1, &e);
        out[n].off = off; out[n++].v = f;
        while (*e == L';' || *e == L' ') ++e;
        v = e;
    }
    return n;
}
void DbgPokesRead() {
    wchar_t v[512]; std::wstring ini = g_modDir + L"ASMReborn.ini";
    GetPrivateProfileStringW(L"Debug", L"dbgShBlk", L"", v, 512, ini.c_str()); s_blkPokeN = ParsePokes(v, s_blkPoke);
    GetPrivateProfileStringW(L"Debug", L"dbgCam", L"", v, 512, ini.c_str()); s_camPokeN = ParsePokes(v, s_camPoke);
    Log("Debug values: %d in the shadow block, %d in the camera", s_blkPokeN, s_camPokeN);
}
static void ShadowWant2(const uint8_t* game, uint8_t* out);
static void ShadowWant(const uint8_t* game, uint8_t* out) {
    ShadowWant2(game, out);
    for (int i = 0; i < s_blkPokeN; ++i) if (s_blkPoke[i].off >= 4 && s_blkPoke[i].off < 0x88) ShF(out, s_blkPoke[i].off) = s_blkPoke[i].v;
}
static void ShadowWant2(const uint8_t* game, uint8_t* out) {
    memcpy(out, game, 0x88);
    const uint32_t n = *(const uint32_t*)(game + 0x10);
    // Smaller things cast no shadow in a cascade: under 4 m in the city's third, under 5 m in its fourth, so cars,
    // people, trees' trunks and everything on the roofs lost theirs 26 m away.
    static const float kMin[4] = {0.f, 0.f, 0.3f, 1.f};
    if (g_cfg.shadowRange) for (uint32_t i = 0; i < n && i < 4; ++i) for (int k = 0; k < 3; ++k) {
        float& v = ShF(out, 0x24 + i * 0x14 + k * 4);
        if (v > kMin[i]) v = kMin[i];
    }
    if (n != 4) return;
    float f[4], w[4];
    for (int i = 0; i < 4; ++i) w[i] = f[i] = *(const float*)(game + 0x20 + i * 0x14);
    const float maxd = *(const float*)(game + 4);
    if (!(f[0] > 0.f && f[1] > f[0] && f[2] > f[1] && f[3] > f[2])) return;
    if (g_shSplitDbg[3] > 0.f) for (int i = 0; i < 4; ++i) w[i] = g_shSplitDbg[i];
    else if (!g_cfg.shadowRange || f[3] < 100.f) return;    // indoors the game's own (short) distances stay
    else {
        // The city's cascades end at 1%, 5%, 35% and 90% of the range: the second to third is a step of 7, so
        // from the end of the second on shadows are coarse. Even steps give every distance the same detail.
        float end = f[3] * (g_cfg.shadowRange >= 2 ? 1.6f : 1.f), first = f[0] * 1.1f;
        float step = powf(end / first, 1.f / 3.f);
        w[0] = first; w[1] = first * step; w[2] = w[1] * step; w[3] = end;
    }
    for (int i = 0; i < 4; ++i) {
        uint8_t* e = out + 0x14 * i;
        float nearOld = *(const float*)(game + 0x1c + i * 0x14);
        // near: where the cascade before ends, less the same overlap the game had
        if (i && f[i - 1] > 0.f) ShF(e, 0x1c) = nearOld * (w[i - 1] / f[i - 1]);
        ShF(e, 0x20) = w[i];
    }
    if (w[3] > f[3] && maxd > 0.f) ShF(out, 4) = maxd * (w[3] / f[3]);
    if (w[3] > f[3] && *(const float*)(game + 0x70) > 0.f) ShF(out, 0x70) = *(const float*)(game + 0x70) * (w[3] / f[3]);
}
static void ShadowBlockLog(const char* what, DWORD cam, const uint8_t* b) {
    const float* f = (const float*)b; const uint32_t* u = (const uint32_t*)b;
    Log("Shadow distances (%s, camera %08lX): furthest %.5g m, %u cascades, slots %08X, +08 %.5g +0c %.5g +70 %.5g +74 %.5g +78 %.5g +7c %u %u %u", what, cam,
        f[1], u[4], u[5], f[2], f[3], f[0x70 / 4], f[0x74 / 4], f[0x78 / 4], u[0x7c / 4], u[0x80 / 4], u[0x84 / 4]);
    for (uint32_t i = 0; i < u[4] && i < 4; ++i)
        Log("  cascade %u: %.5g to %.5g m, smallest caster %.5g %.5g %.5g m", i, f[(0x1c + i * 0x14) / 4], f[(0x20 + i * 0x14) / 4], f[(0x24 + i * 0x14) / 4], f[(0x28 + i * 0x14) / 4], f[(0x2c + i * 0x14) / 4]);
}
static void ShadowRange(DWORD cam) {
    uint8_t* b = (uint8_t*)(uintptr_t)(cam + 0x390);
    if (*(uint32_t*)b != 0x88) return;
    ShadowSeen* e = nullptr;
    for (int i = 0; i < s_shSeenN; ++i) if (s_shSeen[i].cam == cam) e = &s_shSeen[i];
    bool fresh = false;
    if (!e) {
        e = &s_shSeen[s_shSeenN < 16 ? s_shSeenN++ : (int)(cam >> 4 & 15)];
        e->cam = cam; memset(e->ours, 0, 0x88); fresh = true;
    }
    if (fresh || memcmp(b, e->ours, 0x88)) { memcpy(e->game, b, 0x88); fresh = true; }   // the game's own values, new
    uint8_t want[0x88];
    ShadowWant(e->game, want);
    if (memcmp(b, want, 0x88)) memcpy(b, want, 0x88);
    if (memcmp(e->ours, want, 0x88)) {
        memcpy(e->ours, want, 0x88);
        static int logged = 0;
        if (logged < 24) { ++logged; if (fresh) ShadowBlockLog("the game's", cam, e->game); if (memcmp(e->game, want, 0x88)) ShadowBlockLog("changed to", cam, want); }
    }
}

// ------------------------------------------------------------------ level of detail distance (1.15)
// Everything the game draws picks its detail (four steps of simpler models, and in the city the flat far blocks) from
// its distance times one factor per view: tan(field of view / 2) times the number at 0xb6c5a4 (Game.exe 0x538d30).
// So a wider field of view brings the simpler models nearer (at 120 degrees almost twice as near), and that one
// number moves every step at once. Only it is changed; the game's value is kept and put back with lodDistance=0.
static float s_lodGame = 0.f, s_lodOurs = 0.f;
static bool s_bigLists = false;            // the renderer's lists have the room for it (InstallLists)
static void ListStats();
static float s_lodNow = 1.f;
// Automatic: as much detail as the PC has time for. Drawing more of the city costs the render thread most, so first
// comes the part of a frame it was busy (did not wait, for the limiter or in Present). Above 92% of the frame's time
// the distance shrinks at once, below 75% it grows by a fifth a second, between them it stays, so nothing swims while
// you stand. Frames that come late while the processor has time to spare are the graphics card's: then the distance
// comes down as well, faster the later they are, but no further than 1.5 times, and does not go back up to where that
// began for a while. How long Present waits is no sign of that: it also grows and shrinks with the limiter drifting
// against the display. Nor is a graphics card that is busy all frame long while nothing is late: it lowers its clock
// until it is.
static float LodAuto() {
    static int64_t last = 0;
    static float m = 1.5f, load = 0.5f, frame = 0.f, top = 4.f;
    LARGE_INTEGER now; QueryPerformanceCounter(&now);
    float dt = last ? (float)((double)(now.QuadPart - last) / (double)s_qpf.QuadPart) : 0.f;
    float limiter = (float)((double)g_waited / (double)s_qpf.QuadPart), present = (float)((double)g_waitGpu / (double)s_qpf.QuadPart);
    last = now.QuadPart; g_waited = g_waitGpu = 0;
    if (dt <= 0.f || dt > 0.1f) return m;              // loading
    const float period = 1.f / (float)TargetFps();
    frame = frame <= 0.f ? dt : frame + (dt - frame) * 0.1f;
    float l = std::max(dt - limiter - present, 0.f) / std::max(period, frame);
    load += (l - load) * (l > load ? 0.25f : 0.06f);
    const float behind = frame / period - 1.f;
    bool late = behind > 0.05f;
    // a jump in the work (the camera turns from a wall to the whole city): two frames in a row well over their time
    // take it down in one go, at most once in 60 ms so the next frames can show what it did
    static int over = 0; static float since = 1.f;
    over = l > 1.1f ? over + 1 : 0; since += dt;
    if (over >= 2 && since > 0.06f && m > 1.f) { m *= std::min(std::max(0.95f / l, 0.5f), 0.95f); since = 0.f; over = 0; load = 0.9f; }
    top = std::min(top * (1.f + 0.02f * dt), 4.f);
    if (load > 0.92f) m *= expf(-dt * (load > 1.05f || late ? 6.f : 2.f));
    else if (behind > 0.015f) { if (m > 1.5f) { m = std::max(m * expf(-dt * std::min(std::max(behind * 10.f, 0.35f), 4.f)), 1.5f); top = m; } }
    else if (load < 0.75f && behind < 0.01f) m *= 1.f + 0.2f * dt;
    m = std::min(std::max(m, 1.f), top);
    return m;
}
static void LodFrame() {
    if (!s_app) return;
    volatile float* g = (volatile float*)0xb6c5a4;
    float v = *g;
    if (!(v > 0.01f && v < 100.f)) return;
    if (v != s_lodOurs) { s_lodGame = v; static int n = 0; if (n < 8) { ++n; Log("Level of detail factor: the game's %.5g", v); } }
    float want = s_lodGame, k = 1.f;
    float automatic = LodAuto();
    if (s_bigLists) k = g_cfg.lodDistance <= 0 ? 1.f : g_cfg.lodDistance < 50 ? automatic : std::min(g_cfg.lodDistance, 1000) * 0.01f;
    want = s_lodGame / k;
    if (want != v) *g = want;
    static int logged = -1;
    if (logged != g_cfg.lodDistance) { logged = g_cfg.lodDistance; Log("Detail distance: %s%.0f%% of the game's (setting %d; the field of view alone shrinks it to %.0f%%)", g_cfg.lodDistance > 0 && g_cfg.lodDistance < 50 ? "automatic, now " : "", k * 100.f, logged, 100.f / std::max((float)s_fovK, 1.f)); }
    s_lodNow = k;
    s_lodOurs = want;
    ListStats();
}

// The renderer (Game.exe 0xb5c544) gathers what it draws in lists it takes from one block of 0x1c80 bytes each frame
// (0x4d1960): 288 slots for the city's detailed objects (+0xdc, count +0xe0), 512 for its far blocks (+0xe4, +0xe8),
// 128 for the rest (+0xec, +0xf0), counted over the picture and every shadow cascade. Nothing checks for the end:
// more detail in view than that writes over what comes after the block. Every append first counts up with InterlockedIncrement and then
// reads the list's address, so the import is replaced by one that points these three lists at large buffers of the
// mod's before it counts.
static const DWORD kRenderer = 0xb5c544;
static const int kListN = 32768;
static void* s_list[3][kListN];
static volatile LONG s_itemsMax = 0;
// Each view (the picture, every shadow cascade) also has lists for every loaded part of the city, with one slot per
// object (0x4bf7a0). The list of attached props (+0x70, count +0x74, filled at 0x621120) can get two or three entries
// per object, so with much detail in view it could run over into the next view's lists.
// It moves to a ring of the mod's with four slots per object the first time it is counted up in a frame. The other
// lists get one entry per object; how full they get is only watched (dbgPerf).
static const DWORD kRing = 12u << 20;
static uint8_t* s_ring = nullptr;
static volatile LONG s_ringAt = 0, s_ringTotal = 0;
struct ViewList { DWORD ret; int next, size; const char* name; };
static const ViewList kViewLists[7] = {       // the append's return address; the next list's address and an entry's size
    {0x5cae1e, 0x34 - 0x2c, 12, "far"}, {0x544d36, 0x40 - 0x38, 12, "far 2"}, {0x5c6411, 0x4c - 0x44, 12, "parts"}, {0x51ca21, 0x58 - 0x50, 12, "parts 2"},
    {0x433896, 0x64 - 0x5c, 16, "tiles"}, {0x4465a2, 0x70 - 0x68, 12, "singles"}, {0x621192, 0x7c - 0x74, 12, "props"}};
static volatile LONG s_viewFull[7];           // the fullest each kind of list has been, in % of the game's room
// Everything visible goes through one buffer a frame (0xa89c48 its address, 0xa89c4c how much is used, 0xa89c50 its
// size: 512 KB, 32768 items). A job that finds it full gives its piece back by subtracting it, but another job may
// have taken a piece behind it by then: the next piece then lies over that one, and the game reads coordinates where
// it wrote pointers (the crashes at 0x5f4fdf, 0x5f489b and 0x58170c, each as the camera jumped to a view with more in
// it). Before the first piece is taken in a frame the buffer is replaced by one of 4 MB.
static const DWORD kItemsRoom = 4u << 20;
static uint8_t* s_items = nullptr;
static inline void ItemsRoom() {
    DWORD volatile* v = (DWORD volatile*)0xa89c48;
    LONG used = (LONG)v[1];
    if (used > s_itemsMax) s_itemsMax = used;
    if (v[2] != 0x80000 || !s_items) return;     // another pass with its own small buffer, or already ours
    v[0] = (DWORD)(uintptr_t)s_items;            // the address first: a piece already taken fits either buffer
    v[2] = kItemsRoom;
}
static LONG WINAPI ListIncrement(LONG volatile* p) {
    DWORD o = (DWORD)(uintptr_t)p - (kRenderer + 0xe0);
    if (o <= 0x10 && !(o & 7)) {
        void* volatile* list = (void* volatile*)((uintptr_t)p - 4);
        if (*list != s_list[o >> 3]) *list = s_list[o >> 3];
        ItemsRoom();
        return InterlockedIncrement(p);
    }
    if (o + 0x30 < 0x30 && !(o & 7)) ItemsRoom();       // the six lists before those three
    DWORD ret = (DWORD)(uintptr_t)__builtin_return_address(0);
    if (ret == 0x621192 && s_ring) {
        void* volatile* list = (void* volatile*)((uintptr_t)p - 4);
        uint8_t* cur = (uint8_t*)*list;
        if ((DWORD)(cur - s_ring) >= kRing) {
            uint8_t* next = *(uint8_t* volatile*)((uintptr_t)p + (0x7c - 0x74));
            DWORD room = (DWORD)(next - cur);                      // the game's: one 12-byte entry per object
            if (cur && next > cur && room < 0x40000) {
                DWORD need = room * 4 + 64;
                LONG at;
                for (;;) {
                    at = s_ringAt;
                    LONG from = (DWORD)at + need > kRing ? 0 : at;
                    if (InterlockedCompareExchange(&s_ringAt, from + (LONG)need, at) == at) { at = from; break; }
                }
                InterlockedExchangeAdd(&s_ringTotal, (LONG)need);
                InterlockedCompareExchangePointer(list, s_ring + at, cur);   // a second thread here first: its place stays
            }
        }
    }
    LONG n = InterlockedIncrement(p);
    if (g_cfg.dbgPerf) for (int i = 0; i < 7; ++i) if (kViewLists[i].ret == ret) {
        // the props' own list is moved: its room is known from the list after it and the one before
        const uint8_t* b = *(const uint8_t* const*)((uintptr_t)p - 4); const uint8_t* e = *(const uint8_t* const*)((uintptr_t)p + kViewLists[i].next);
        if (i == 6) { b = *(const uint8_t* const*)((uintptr_t)p + (0x64 - 0x74)); e = nullptr; }
        LONG room = i == 6 ? 0 : (LONG)(e - b) / kViewLists[i].size;
        if (i == 6) { const uint8_t* c = *(const uint8_t* const*)((uintptr_t)p + (0x7c - 0x74)); room = (LONG)(c - b) / 24; }   // +0x64 and +0x70 have the same room
        if (room > 0 && room < 100000) { LONG f = n * 100 / room; if (f > s_viewFull[i]) s_viewFull[i] = f; }
        break;
    }
    return n;
}
static void InstallLists() {
    void** imp = (void**)0x7e10e0;
    void* real = (void*)GetProcAddress(GetModuleHandleA("kernel32.dll"), "InterlockedIncrement");
    // the renderer's block: push 0x1c80 at 0x4d19e9, the first append at 0x590e33 (add ecx,0xe0; push; mov; call import)
    static const uint8_t sig1[5] = {0x68, 0x80, 0x1C, 0x00, 0x00}, sig2[6] = {0x81, 0xC1, 0xE0, 0x00, 0x00, 0x00};
    if (!Readable(imp, 4) || !Readable((void*)0x4d19e9, 5) || !Readable((void*)0x590e33, 16) || memcmp((void*)0x4d19e9, sig1, 5) || memcmp((void*)0x590e33, sig2, 6)) {
        Log("Draw lists: code not as expected, left alone (the detail distance stays the game's)"); return;
    }
    if (*imp != real) { Log("Draw lists: the import is %p, not kernel32's %p, left alone (the detail distance stays the game's)", *imp, real); return; }
    s_ring = (uint8_t*)VirtualAlloc(nullptr, kRing, MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE);
    s_items = (uint8_t*)VirtualAlloc(nullptr, kItemsRoom + 0x1000, MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE);
    if (!s_ring || !s_items) { Log("Draw lists: no memory, left alone"); return; }
    void* h = (void*)&ListIncrement;
    s_bigLists = WriteMem(imp, &h, 4);
    Log("Draw lists: %s", s_bigLists ? "room for 32768 objects each instead of 288, 512 and 128" : "could not be changed");
}
static void ListStats() {
    if (!g_cfg.dbgPerf) return;
    static int mx[9] = {}, frames = 0; static DWORD t0 = 0;
    ++frames;
    for (int i = 0; i < 9; ++i) { int v = *(volatile int*)(uintptr_t)(kRenderer + 0xb0 + i * 8); if (v > mx[i]) mx[i] = v; }
    DWORD now = GetTickCount();
    if (now - t0 < 5000) return;
    if (t0) Log("Draw lists, most in 5 s: detailed %d (the game's room 288), far %d (512), other %d (128); culling %d %d %d %d %d (128 each) %d (256); items %ld of 32768", mx[6], mx[7], mx[8],
                mx[0], mx[1], mx[2], mx[3], mx[4], mx[5], InterlockedExchange(&s_itemsMax, 0) / 16);
    if (t0) {
        char b[256]; int w = 0;
        for (int i = 0; i < 7; ++i) w += snprintf(b + w, sizeof(b) - w, " %s %ld%%", kViewLists[i].name, InterlockedExchange(&s_viewFull[i], 0));
        Log("Draw lists of a view, fullest in 5 s:%s; detail distance %.0f%% now; moved %ld KB a frame", b, s_lodNow * 100.f, InterlockedExchange(&s_ringTotal, 0) / 1024 / std::max(frames, 1));
    }
    frames = 0;
    memset(mx, 0, sizeof(mx)); t0 = now;
}

static volatile DWORD s_worldView = 0, s_worldCam = 0;
volatile float g_camM[16];                  // the world camera's matrix (camera + 0x30), newest
volatile LONG g_camSeq = 0;
extern "C" void __cdecl AsmrFovForCamera(float* v, DWORD cam, DWORD ret, DWORD view) {
    LogCamera(cam, 'P');
    if (IsWorldCamera(cam) && ret - 5 == (DWORD)(uintptr_t)s_fovSite[0]) {
        if (cam != s_worldCam) {
            static int changes = 0;
            if (++changes <= 40) {
                const float* c = (const float*)(uintptr_t)cam;
                Log("World camera now %08lX: fov %.1f near %.3f far %.1f, vt %08lX type %lu, w4 %08lX %08lX flags %08lX", cam,
                    c[0x170 / 4] * 57.2957795f, c[0x178 / 4], c[0x17c / 4], *(const DWORD*)(uintptr_t)cam, *(const DWORD*)(uintptr_t)(cam + 0x18),
                    *(const DWORD*)(uintptr_t)(cam + 4), *(const DWORD*)(uintptr_t)(cam + 8), *(const DWORD*)(uintptr_t)(cam + 0x1b8));
            }
        }
        s_worldView = view; s_worldCam = cam;
        for (int i = 0; i < s_camPokeN; ++i) if (s_camPoke[i].off >= 0x10 && s_camPoke[i].off < 0x390) *(float*)(uintptr_t)(cam + s_camPoke[i].off) = s_camPoke[i].v;
        ShadowRange(cam);
        const float* m = (const float*)(uintptr_t)(cam + 0x30);
        for (int i = 0; i < 16; ++i) g_camM[i] = m[i];
        InterlockedIncrement(&g_camSeq);
    }
    if (IsWorldCamera(cam)) {
        ProbeCamera(cam, ret - 5 == (DWORD)(uintptr_t)s_fovSite[0] ? 1 : ret - 5 == (DWORD)(uintptr_t)s_fovSite[1] ? 2 : 0);
        AsmrAdjustFov(v);
    }
}
extern "C" void AsmrFovStub();
__asm__(
    ".intel_syntax noprefix\n"
    ".text\n"
    ".globl _AsmrFovStub\n"
    "_AsmrFovStub:\n"
    "    movss xmm0, dword ptr [ebx+0x170]\n"
    "    pushfd\n"
    "    pushad\n"
    "    sub esp, 124\n"                    // 108 bytes x87 state + 16 bytes for the value
    "    fnsave [esp+16]\n"                 // the game keeps a value on the x87 stack here (site A)
    "    movss dword ptr [esp], xmm0\n"
    "    mov eax, esp\n"
    "    push ebp\n"                       // site A: the render view being set up
    "    push dword ptr [esp+164]\n"       // the call's return address: which site this is
    "    push ebx\n"
    "    push eax\n"
    "    call _AsmrFovForCamera\n"
    "    add esp, 16\n"
    "    frstor [esp+16]\n"
    "    movss xmm0, dword ptr [esp]\n"
    "    add esp, 124\n"
    "    popad\n"
    "    popfd\n"
    "    ret\n"
    ".att_syntax prefix\n");

static const uint8_t kFovRead[8] = {0xF3, 0x0F, 0x10, 0x83, 0x70, 0x01, 0x00, 0x00};
static void FovPatch(bool on) {
    if (on == s_fovPatched) return;
    int n = 0;
    for (uint8_t* site : s_fovSite) {
        if (!site) continue;
        if (on) {
            if (memcmp(site, kFovRead, 8)) continue;
            uint8_t patch[8] = {0xE8, 0, 0, 0, 0, 0x90, 0x90, 0x90};
            int32_t rel = (int32_t)((uint8_t*)&AsmrFovStub - (site + 5));
            memcpy(patch + 1, &rel, 4);
            if (WriteMem(site, patch, 8)) ++n;
        } else {
            if (site[0] != 0xE8) continue;
            if (WriteMem(site, kFovRead, 8)) ++n;
        }
    }
    s_fovPatched = on;
    Log("FOV code %s at %d place(s)", on ? "patched" : "restored", n);
}

// ------------------------------------------------------------------ physics at the frame rate
// Game.exe 0x56c3d0 steps the physics world (Havok) in fixed 1/60 s steps from an accumulator, without
// interpolation: above 60 FPS whatever the physics moves only moves on some frames (at 120 FPS on every
// second frame, and irregularly when frame times vary), which shows as stutter. With "physics at frame rate"
// the step's four reads of the 1/60 constant (0x869ffc, also used elsewhere, so it is left alone) read
// s_physStep instead: a hair shorter than the frame time the game is given, so the accumulator steps once
// per frame; never longer than 1/60 s, so slow frames still step at 60 Hz as before. Only the four 4-byte
// addresses in the instructions change.
static float s_physStep = 1.f / 60.f;
static bool s_physPatched = false;
// How long the world's and the physics' steps are this frame: the whole frame, or for a frame that took much longer
// than the others (and at less than 60 fps) equal parts of it. The game was made for steps of one length (1/60 s):
// with one long step for every late frame, jumps came out up to 10% short when the frame times were very uneven.
static float StepOf(float dt) {
    int n = 1;
    if (s_avgDt > 0.f) n = (int)(dt / s_avgDt + 0.5f);
    n = std::max(n, (int)ceilf(dt * 60.f - 0.01f));
    return dt / (float)std::min(std::max(n, 1), 8);
}
static void PhysicsFrame(float dt) {
    if (s_physPatched) s_physStep = g_cfg.physSync ? std::min(StepOf(dt) * 0.99999f, 1.f / 60.f) : 1.f / 60.f;
}
static void InstallPhysics() {
    if (!g_cfg.physSync) return;
    static const uint32_t ops[4] = {0x56c3f2, 0x56c47a, 0x56c4c9, 0x56c4e8};
    uint8_t* f = (uint8_t*)0x56c3d0;
    if (!Readable(f, 0x120) || memcmp(f, "\x51\x53\x57\x8B\xF9\x33\xDB", 7)) { Log("Physics step: code not as expected, left alone"); return; }
    for (uint32_t a : ops) if (*(uint32_t*)(uintptr_t)a != 0x869ffc) { Log("Physics step: code not as expected at %08X, left alone", a); return; }
    s_physStep = 1.f / 60.f;
    uint32_t v = (uint32_t)(uintptr_t)&s_physStep;
    int n = 0;
    for (uint32_t a : ops) if (WriteMem((void*)(uintptr_t)a, &v, 4)) ++n;
    s_physPatched = n == 4;
    Log("Physics: one step per frame (%d of 4 places)", n);
}

// ------------------------------------------------------------------ game logic at the frame rate
// The game's logic (Spider-Man's moves, the web swing, enemies, the camera's target...) runs in fixed ticks: the
// game world (Game.exe 0xabc200) adds each frame's time to an accumulator (+0x79c) and runs a tick of +0x788 seconds
// (1/60, set when the world starts) for each whole tick in it (at most +0x78c = 6), then tells every entity how far
// it is into the next tick. At 120 FPS that is a tick every second frame: while swinging, Spider-Man (and the camera
// that follows him) moved only on every other frame, exactly still in between, which shows as stutter at any
// frame rate above 60 (measured with the speed probe: 0.26 m, 0, 0.23 m, 0, ...). With "game logic at the frame
// rate" the tick's length is the frame's time (a hair shorter, so the accumulator ticks once every frame), never
// longer than 1/60 s, so below 60 FPS nothing changes. Only the value at +0x788 changes (data). Two per-frame updates
// repeat their work once per tick with the 1/60 constant (0x435ec0 and 0x5c3bc0, four reads of 0x869ffc); moving
// those reads to the tick's length (tickSync=2, test only) changes code next to what Game.exe's protection checks,
// and it ended the game once (ExitProcess from 0x8000DEAD two minutes in), so the code is left as shipped.
static float s_tickStep = 1.f / 60.f;
static bool s_tickPatched = false;
static volatile float* const kTickLen = (volatile float*)0xabc988;
static void TickFrame(float dt) {
    if (s_tickPatched) {
        bool on = g_cfg.tickSync != 0;
        float want = on ? std::min(StepOf(dt) * 0.999999f, 1.f / 60.f) : 1.f / 60.f;   // a millionth short: a double tick every two hours at most
        float cur = *kTickLen;
        // only while the world's tick is the game's 1/60 or what the mod set last (the world sets it when it starts)
        if (cur == 1.f / 60.f || cur == s_tickStep) { s_tickStep = want; *kTickLen = want; }
    }
    if (s_probe && Readable((const void*)kTickLen, 0x20)) {   // speed probe, kind 7: the world's tick count, tick length and accumulator
        ProbeRec r = {};
        r.kind = 7; r.t = ProbeNow(); r.frame = *(volatile uint32_t*)0xabc994; r.dt = *kTickLen;
        r.m[0] = *(volatile float*)0xabc99c; r.m[1] = dt; r.m[2] = (float)*(volatile int*)0xabc990;
        ProbeWrite(r);
    }
}
static void InstallTickSync() {
    if (!Readable((const void*)kTickLen, 0x20)) { Log("Game logic ticks: the world object is not where expected, left alone"); return; }
    s_tickStep = 1.f / 60.f;
    s_tickPatched = true;              // a setting change applies at once (TickFrame)
    if (!g_cfg.tickSync) return;
    int n = 0;
    if (g_cfg.tickSync == 2) {   // test only: also the four 1/60 reads in Game.exe's code (its protection can end the game)
        static const uint32_t ops[4] = {0x435f87, 0x435fe4, 0x5c3bed, 0x5c3c17};   // the address in "fld dword ptr [0x869ffc]"
        bool ok = true;
        for (uint32_t a : ops)
            if (!Readable((void*)(uintptr_t)(a - 2), 6) || *(uint16_t*)(uintptr_t)(a - 2) != 0x05D9 || *(uint32_t*)(uintptr_t)a != 0x869ffc) ok = false;
        uint32_t v = (uint32_t)(uintptr_t)&s_tickStep;
        if (ok) for (uint32_t a : ops) if (WriteMem((void*)(uintptr_t)a, &v, 4)) ++n;
    }
    Log("Game logic: one tick per frame (the world's tick length; %d code reads moved)", n);
}

volatile bool g_dbgFreeze = false;
void ProbeMark(int kind);
void PresentReturned() { ProbeMark(5); }

// ------------------------------------------------------------------ FOV through the camera presets
// The camera presets come from BaseSpiderMan.pkz: parameter blocks (chunk 0x1391, version 6, 0x168 bytes)
// whose float at +0x138 is the preset's vertical FOV in degrees (45 for walking, combat, perching...,
// 60 for web-swinging). The game keeps these blocks in memory and its cameras read them, so scaling that
// one number per preset widens every gameplay camera the way the game itself would, culling included.
// Only data is changed: no code, no hooks, no debug registers.
struct Preset { float* fov; float orig; float written; };
static std::vector<Preset> s_presets;
static CRITICAL_SECTION s_presetLock;
static volatile float s_presetK = 1.f;
static volatile LONG s_scanWanted = 1;

static float ScaledDeg(float deg, float k) {
    if (k == 1.f) return deg;
    float r = 2.f * atanf(tanf(deg * 0.00872664626f) * k) * 57.2957795f;
    return r > 170.f ? 170.f : r;
}

static void ApplyPresets(float k) {
    EnterCriticalSection(&s_presetLock);
    for (auto& p : s_presets) {
        float cur;
        SIZE_T got = 0;
        if (!SafeCopy(&cur, p.fov, 4) || cur != p.written) { p.fov = nullptr; continue; }      // the block was freed or reused
        float v = ScaledDeg(p.orig, k);
        if (v == cur) continue;
        if (WriteProcessMemory(GetCurrentProcess(), p.fov, &v, 4, &got) && got == 4) p.written = v;
    }
    s_presets.erase(std::remove_if(s_presets.begin(), s_presets.end(), [](const Preset& p) { return !p.fov; }), s_presets.end());
    LeaveCriticalSection(&s_presetLock);
}

// Looks through the game's heap for preset blocks it has not seen yet (levels load more of them).
static int ScanPresets(float k) {
    static const uint8_t sig[12] = {0x91, 0x13, 0, 0, 0x06, 0, 0, 0, 0x68, 0x01, 0, 0};
    std::vector<uint8_t> buf;
    int found = 0;
    uint8_t* a = (uint8_t*)0x10000;
    MEMORY_BASIC_INFORMATION mbi;
    while ((uintptr_t)a < 0xFFFE0000 && VirtualQuery(a, &mbi, sizeof(mbi))) {
        uint8_t* next = (uint8_t*)mbi.BaseAddress + mbi.RegionSize;
        if (next <= a) break;
        bool ok = mbi.State == MEM_COMMIT && mbi.Type == MEM_PRIVATE && (mbi.Protect & (PAGE_READWRITE | PAGE_WRITECOPY)) &&
                  !(mbi.Protect & (PAGE_GUARD | PAGE_NOACCESS)) && mbi.RegionSize <= (256u << 20);
        if (ok) {
            // read in 1 MB pieces (overlapping by one block) so a freed region only fails one read
            const size_t kChunk = 1u << 20, kOver = 0x170;
            buf.resize(kChunk + kOver);
            for (size_t off = 0; off < mbi.RegionSize; off += kChunk) {
                size_t want = mbi.RegionSize - off;
                if (want > kChunk + kOver) want = kChunk + kOver;
                SIZE_T got = 0;
                uint8_t* src = (uint8_t*)mbi.BaseAddress + off;
                if (!ReadProcessMemory(GetCurrentProcess(), src, buf.data(), want, &got) || got < 0x170) continue;
                uint8_t* b = buf.data();
                size_t end = got - 0x13c;
                if (end > kChunk) end = kChunk;
                for (size_t i = 0; i < end; i += 4) {
                    if (b[i] != 0x91 || memcmp(b + i, sig, 12)) continue;
                    float v; memcpy(&v, b + i + 0x138, 4);
                    float* addr = (float*)(src + i + 0x138);
                    EnterCriticalSection(&s_presetLock);
                    bool known = false;
                    for (auto& p : s_presets) if (p.fov == addr) { known = true; break; }
                    if (!known && v >= 10.f && v <= 120.f) { s_presets.push_back({addr, v, v}); ++found; }
                    LeaveCriticalSection(&s_presetLock);
                }
            }
        }
        a = next;
    }
    if (found) ApplyPresets(k);
    return found;
}

static DWORD WINAPI PresetThread(LPVOID) {
    SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_BELOW_NORMAL);
    float applied = 1.f;
    DWORD lastScan = 0;
    for (;;) {
        Sleep(250);
        float k = s_presetK;
        DWORD now = GetTickCount();
        // look for new presets every few seconds while a custom FOV is set (and once to learn them)
        if (s_scanWanted || (k != 1.f && now - lastScan > 10000)) {
            s_scanWanted = 0;
            lastScan = now;
            DWORD t0 = GetTickCount();
            int n = ScanPresets(k);
            static int scans = 0;
            if (++scans <= 2) Log("Camera preset scan took %lu ms", GetTickCount() - t0);
            if (n) {
                EnterCriticalSection(&s_presetLock);
                size_t total = s_presets.size();
                LeaveCriticalSection(&s_presetLock);
                Log("Camera presets found: %d new, %u in total", n, (unsigned)total);
            }
            applied = k;
        }
        if (k != applied) { ApplyPresets(k); applied = k; }
    }
    return 0;
}

static void InstallPresetFov() {
    static bool done = false;
    if (done) return;
    done = true;
    InitializeCriticalSection(&s_presetLock);
    CreateThread(nullptr, 0, PresetThread, nullptr, 0, nullptr);
    g_patchFov = true;
}

void PatchesUpdate() {
    float k = 1.f;
    if (g_cfg.fov > 1.f) {
        float targetV = 2.f * atanf(tanf(g_cfg.fov * 0.00872664626f) / g_aspect);
        k = tanf(targetV * 0.5f) / tanf(BaseV() * 0.00872664626f);
        if (k < 0.3f) k = 0.3f;
        if (k > 4.f) k = 4.f;
    }
    s_fovK = k;
    s_presetK = k;
    s_scanWanted = 1;
}

// Shadow map size. The renderer picks it from the shadow quality when it starts and again when display
// settings are applied (Game.exe 0x412806 and 0x5b3ff6): 1024 for low and medium, 2048 for high, 4096 for
// very high. A chosen size replaces all three, before the renderer creates its shadow map.
// The shadow map size the renderer uses now (Game.exe 0xa014cc), 0 before the game is known.
int GameShadowSize() { return s_app ? *(volatile int*)0xa014cc : 0; }

// Each shadowed light (and each sun cascade) has a quarter of the shadow map. With "Sharp" shadow detail (the
// light boxes widened to their whole quarter) and shadowPerLight on, the shadow map is made twice the chosen
// size each way, so that every light's shadow is the chosen size itself (8192: a 16384 map, 1 GB of video memory).
static void InstallShadowSize() {
    int sz = g_cfg.shadowRes;
    if (sz != 1024 && sz != 2048 && sz != 4096 && sz != 8192) return;
    int chosen = sz;
    if (g_cfg.shadowFullBoxes && g_cfg.shadowPerLight) sz = std::min(sz * 2, 16384);
    struct Site { uint32_t at; uint8_t op; uint32_t was; };
    static const Site sites[6] = {{0x412806, 0xB8, 0x800}, {0x412817, 0xB8, 0x400}, {0x41281e, 0xB8, 0x1000},
                                  {0x5b3ff6, 0xB9, 0x800}, {0x5b4007, 0xB9, 0x400}, {0x5b400e, 0xB9, 0x1000}};
    for (auto& st : sites) {
        const uint8_t* p = (const uint8_t*)st.at;
        if (!Readable(p, 5) || p[0] != st.op || *(const uint32_t*)(p + 1) != st.was) { Log("Shadow map size: code not as expected at %08X, left alone", st.at); return; }
    }
    int n = 0;
    for (auto& st : sites) { uint32_t v = (uint32_t)sz; if (WriteMem((uint8_t*)st.at + 1, &v, 4)) ++n; }
    Log("Shadow map size: %d x %d (%d of 6 places), each light's shadow %d x %d", sz, sz, n, sz == chosen ? sz / 2 : chosen, sz == chosen ? sz / 2 : chosen);
}


// ------------------------------------------------------------------ cutscene clock
// Story cutscenes and scripted scenes with a soundtrack (the cutscene instance updates at Game.exe 0x502300 and
// 0x547090) do not move by the frame time: each frame they ask the soundtrack how far it has played. 0x51ac80
// reads the track's position (Wwise play position in whole milliseconds, extrapolated between audio frames, plus
// the track's start offset), keeps it from going backwards (track +0x78) and returns how far it moved. The steps
// come out uneven: whole milliseconds against an 8.3 ms frame, and when the extrapolated position falls back a
// little at the next audio frame the step is zero and the scene stands still for a frame (about 3 frames in 100
// at 120 FPS; at 60 FPS the steps are uneven in the same way).
// With "smooth cutscenes" the two calls to 0x51ac80 go to the mod, which calls it as before (so the soundtrack
// is read and its chunks loaded exactly as the game does) and then hands the scene the frame time instead,
// steered gently toward the soundtrack's position so picture and sound stay together. When the soundtrack stops
// moving (pause, waiting for data) the scene waits for it, and big jumps are followed at once. Only the two
// calls' 4-byte targets change.
typedef float (__fastcall* TrackDelta_t)(uint8_t* trk, void* edx, float t, int mode);
static TrackDelta_t s_trackDelta = nullptr;
struct TrackClock { uint8_t* trk; double S; float quiet; uint32_t frame; DWORD seen; };
static TrackClock s_tclk[16];
static float __fastcall Hk_TrackDelta(uint8_t* trk, void* edx, float t, int mode) {
    float raw = s_trackDelta(trk, edx, t, mode);
    if (g_dbgFreeze && raw >= 0.f) return 0.f;
    if (!g_cfg.smoothCutscenes || !s_app || !(raw >= 0.f) || trk[0x94]) return raw;   // -1: no soundtrack; paused
    float A = *(volatile float*)(trk + 0x78);                // the soundtrack's position after this call
    // Lip sync: the position Wwise reports is that of the sound it has mixed, which reaches the speakers later (its
    // DirectSound buffer of about four 21 ms audio frames, plus Windows' own mixing), so faces moved ahead of their
    // voices. The scene follows the soundtrack's position less lipSyncMs (10 ms by default).
    double L = std::min(std::max(g_cfg.lipSyncMs, -300), 500) / 1000.0;
    double At = A - L;
    uint32_t frame = *(volatile uint32_t*)(s_app + 0x3f4);
    DWORD now = GetTickCount();
    TrackClock* c = nullptr;
    for (auto& x : s_tclk) if (x.trk == trk) { c = &x; break; }
    bool fresh = !c || now - c->seen > 500;
    if (!c) {
        c = &s_tclk[0];
        for (auto& x : s_tclk) if (!x.trk || now - x.seen > now - c->seen) c = &x;
    }
    float step = raw;
    float dt = *(volatile float*)(s_app + 0x3f0);
    if (!(dt > 0.0005f && dt < 0.1f)) dt = 1.f / 60.f;
    double e = 0.0;
    if (fresh) {
        // the game's own step would put the scene at A; one L shorter (not below 0) puts it at A - L, or holds it
        step = (float)std::max(0.0, raw - L);
        c->trk = trk; c->S = (double)A - raw + step; c->quiet = 0.f; c->frame = frame;
    } else if (c->frame == frame) {
        // a second call in the same game frame (the scene was restarted or moved): as the game would
    } else {
        c->frame = frame;
        if (raw > 0.f) c->quiet = 0.f; else c->quiet += dt;
        e = At - (c->S + dt);                                // where the soundtrack is against where we would be
        double s;
        if (e > 0.15) s = At - c->S;                         // far behind (a jump or a long hitch): catch up at once
        else if (c->quiet > 0.05f) s = std::max(0.0, std::min((double)dt, (double)A - c->S));   // the soundtrack stopped: play up to its end, then wait
        else if (e < -0.15) s = 0.0;                         // ahead: wait for it
        else {
            // The soundtrack's position itself wobbles by up to about 15 ms (recorded at 120 FPS in the Oscorp lab:
            // its steps were 0 to 14 ms against 8.3 ms frames), so small differences are paid back over many
            // frames: the scene's steps then vary by about 0.1 ms and it stays on the soundtrack's average.
            double g = fabs(e) > 0.04 ? 0.15 : 0.03;
            s = dt + g * e;
            if (s < 0.0) s = 0.0;
            if (s > 2.0 * dt) s = 2.0 * dt;
        }
        c->S += s;
        step = (float)s;
    }
    c->seen = now;
    if (s_probe) {
        ProbeRec r = {};
        r.kind = 6; r.t = ProbeNow(); r.frame = frame; r.dt = raw; r.pad[2] = ProbeThread();
        r.m[0] = A; r.m[1] = (float)c->S; r.m[2] = step; r.m[3] = dt; r.m[4] = t; r.m[5] = (float)mode; r.m[6] = (float)e;
        r.m[7] = (float)(uintptr_t)trk;
        ProbeWrite(r);
    }
    return step;
}
static void InstallCutsceneClock() {
    static const uint32_t calls[2] = {0x502363, 0x54712d};
    const uint8_t* f = (const uint8_t*)0x51ac80;
    if (!Readable(f, 16) || memcmp(f, "\x56\x8B\xF1\x8B\x4E\x6C", 6)) { Log("Cutscene clock: code not as expected, left alone"); return; }
    for (uint32_t a : calls) {
        const uint8_t* p = (const uint8_t*)(uintptr_t)a;
        if (!Readable(p, 5) || p[0] != 0xE8 || (uint32_t)(a + 5 + *(const int32_t*)(p + 1)) != 0x51ac80) {
            Log("Cutscene clock: code not as expected at %08X, left alone", a); return;
        }
    }
    s_trackDelta = (TrackDelta_t)(uintptr_t)0x51ac80;
    int n = 0;
    for (uint32_t a : calls) {
        int32_t rel = (int32_t)((uint8_t*)&Hk_TrackDelta - (uint8_t*)(uintptr_t)(a + 5));
        if (WriteMem((uint8_t*)(uintptr_t)a + 1, &rel, 4)) ++n;
    }
    Log("Cutscene clock: the soundtrack step goes through the mod (%d of 2 places)", n);
}

void PatchesInstall() {
    QueryPerformanceFrequency(&s_qpf);
    InstallShadowSize();
    InstallPhysics();
    InstallLists();
    InstallTickSync();
    InstallFrameRate();
    InstallCutsceneClock();
    ProbeOpen();
    InstallFov();          // finds the two FOV reads
    PatchesUpdate();
}
