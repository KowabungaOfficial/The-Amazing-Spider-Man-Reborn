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
static float s_timeDebt = 0.f;            // real time minus the time given to the game (steady frame time)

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

static void PaceFrame() {
    LARGE_INTEGER now; QueryPerformanceCounter(&now);
    int64_t period = s_qpf.QuadPart / TargetFps();
    if (s_nextFrame == 0 || now.QuadPart - s_nextFrame > period * 2) s_nextFrame = now.QuadPart;
    int64_t target = s_nextFrame + period;
    for (;;) {
        QueryPerformanceCounter(&now);
        int64_t left = target - now.QuadPart;
        if (left <= 0) break;
        if (left > s_qpf.QuadPart / 500) Sleep(1);       // > 2 ms left: give the CPU away
        else if (left > s_qpf.QuadPart / 5000) Sleep(0); // > 0.2 ms
        else YieldProcessor();
    }
    s_nextFrame = target;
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

// Once per presented frame: wait for the frame's time slot, then hand the real frame time to the engine.
void FovFrame();
static void JitterFrame();
static void PhysicsFrame(float dt);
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
static void AspectFix() {
    if (!g_cfg.aspectFix || g_bbW <= 0 || g_bbH <= 0 || g_cfg.dbgNoPatches) return;
    float a = g_aspectApplied == 5 ? 64.f / 27.f : g_aspectApplied == 6 ? 32.f / 9.f : (float)g_bbW / (float)g_bbH;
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

void PatchesFrame() {
    ShadersFrame();
    CutsceneFrame();
    AspectFix();
    AspectDiag();
    FovFrame();
    JitterFrame();
    RenderFlagsFrame();
    if (!s_app) return;
    // With VSync on and the frame rate at the display's (the default), VSync alone paces the frames. Timing them
    // with the limiter as well only adds a second clock that is never exactly the display's, whose wait could
    // make a frame miss its refresh now and then. Measured with VSync alone: every frame the game makes is shown
    // exactly once, 8.19 to 8.48 ms apart at 120 Hz (1st to 99th percentile).
    if (!(g_cfg.vsync && TargetFps() >= AutoFps())) PaceFrame();
    LARGE_INTEGER now; QueryPerformanceCounter(&now);
    float dt = s_lastFrame ? (float)((double)(now.QuadPart - s_lastFrame) / (double)s_qpf.QuadPart) : 1.f / TargetFps();
    s_lastFrame = now.QuadPart;
    if (dt < 0.001f) dt = 0.001f;
    if (dt > s_maxDt) dt = s_maxDt;
    // Steady frame time: frames shown at a steady rate (VSync or the limiter) are measured a few tenths of a
    // millisecond apart from each other, and the game moves everything by the time it is given. It is given
    // the frame period instead, with the measured difference paid back by at most 1% a frame so the game
    // never drifts from real time. Frames that really are late keep their measured time.
    float period = 1.f / (float)TargetFps();
    if (g_cfg.steadyTime && fabsf(dt - period) < 0.25f * period) {
        s_timeDebt += dt - period;
        float c = s_timeDebt;
        if (c > 0.01f * period) c = 0.01f * period;
        if (c < -0.01f * period) c = -0.01f * period;
        s_timeDebt -= c;
        dt = period + c;
    } else {
        s_timeDebt = 0.f;
    }
    if (g_dbgFreeze) dt = 1e-5f;               // debug: everything stands still, the picture keeps being drawn
    PhysicsFrame(dt);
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
// Only cameras without that flag get the custom field of view.
static bool IsWorldCamera(DWORD cam) {
    if (g_cfg.dbgFovAll) return true;
    DWORD flags = *(const DWORD*)(uintptr_t)(cam + 4);
    return !(flags & 0x02000000);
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
        bool want = g_patchFov && (s_fovK != 1.f || g_cfg.dbgSpeedProbe || g_cfg.taa);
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
static void ProbeOpen() {
    if (!g_cfg.dbgSpeedProbe || s_probe) return;
    InitializeCriticalSection(&s_probeLock);
    s_probe = _wfopen((g_modDir + L"speed.bin").c_str(), L"wb");
    Log("Speed probe %s", s_probe ? "recording to speed.bin" : "could not open speed.bin");
}

static volatile DWORD s_taaView = 0, s_taaCam = 0;
extern "C" void __cdecl AsmrFovForCamera(float* v, DWORD cam, DWORD ret, DWORD view) {
    LogCamera(cam, 'P');
    if (IsWorldCamera(cam) && ret - 5 == (DWORD)(uintptr_t)s_fovSite[0]) {
        if (cam != s_taaCam) {
            static int changes = 0;
            if (++changes <= 40) {
                const float* c = (const float*)(uintptr_t)cam;
                Log("World camera now %08lX: fov %.1f near %.3f far %.1f, vt %08lX type %lu, w4 %08lX %08lX flags %08lX", cam,
                    c[0x170 / 4] * 57.2957795f, c[0x178 / 4], c[0x17c / 4], *(const DWORD*)(uintptr_t)cam, *(const DWORD*)(uintptr_t)(cam + 0x18),
                    *(const DWORD*)(uintptr_t)(cam + 4), *(const DWORD*)(uintptr_t)(cam + 8), *(const DWORD*)(uintptr_t)(cam + 0x1b8));
            }
        }
        s_taaView = view; s_taaCam = cam;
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
static void PhysicsFrame(float dt) {
    if (s_physPatched) s_physStep = g_cfg.physSync ? std::min(dt * 0.99999f, 1.f / 60.f) : 1.f / 60.f;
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

// ------------------------------------------------------------------ TAA: sub-pixel camera jitter
// The render view setup (Game.exe 0x60b4fc..) builds the perspective projection on the stack and copies it to
// the render view (+0x58, D3D row-vector layout) at 0x60b5d7, before the frustum is built from it (0x43fd50).
// With TAA on, the two instructions after the copy ("fstp [esp+4]; fld [esp+0x28]", 8 bytes at 0x60b5d9)
// become "call AsmrJitterStub; nop x3": the stub runs them, then offsets the world camera's projection by
// less than a pixel (a different offset each frame), which TAA turns into extra detail over time.
// The game thread sets up each frame's camera while the render thread is still drawing and presenting the one
// before, so the setup for the next frame can land a fraction of a millisecond before or after the render
// thread reaches Present. Reading "the newest camera" at Present therefore picked the wrong frame's camera
// and sub-pixel offset now and then (in bursts, as the two threads drift in and out of step). Each setup goes
// into a small ring with the time it was made; at Present the camera used is the newest one set up before the
// render thread began this frame (when its previous Present returned).
static TaaFrame s_taaRing[8];
static volatile LONG s_taaHead = -1;
static uint32_t s_taaSeq = 0;
static int64_t s_frameStart = 0;                // render thread: when the previous Present returned
int g_taaTest = 0;
volatile bool g_dbgFreeze = false;
void ProbeMark(int kind);

void TaaPresentReturned() {
    LARGE_INTEGER n; QueryPerformanceCounter(&n); s_frameStart = n.QuadPart;
    ProbeMark(5);
}

bool TaaFrameForPresent(TaaFrame* out, TaaFrame* newest) {
    LONG h = s_taaHead;
    if (h < 0) return false;
    if (newest) *newest = s_taaRing[h & 7];
    for (int i = 0; i < 6; ++i) {
        const TaaFrame& f = s_taaRing[(h - i) & 7];
        if (f.seq == 0) break;
        if (s_frameStart == 0 || f.t < s_frameStart) { *out = f; return true; }
    }
    *out = s_taaRing[h & 7];                    // the game ran far ahead (should not happen): take the newest
    return true;
}
static uint8_t* s_jitterSite = nullptr;
static bool s_jitterPatched = false;
static const uint8_t kJitterOrig[8] = {0xD9, 0x5C, 0x24, 0x04, 0xD9, 0x44, 0x24, 0x28};
static double Halton(int i, int b) { double f = 1, r = 0; while (i > 0) { f /= b; r += f * (i % b); i /= b; } return r; }

extern "C" void __cdecl AsmrJitter(uint8_t* view) {
    if ((DWORD)(uintptr_t)view != s_taaView || !g_cfg.taa || g_bbW <= 0 || g_bbH <= 0) return;
    float* P = (float*)(view + 0x58);
    float* W = (float*)(view + 0x18);           // the camera's world matrix (row 3: its position)
    LONG slot = (s_taaHead + 1) & 7;
    TaaFrame& f = s_taaRing[slot];
    for (int i = 0; i < 16; ++i) { f.P[i] = P[i]; f.V[i] = W[i]; }
    if (s_probe) {                              // speed probe: the camera's real world matrix for this frame
        ProbeRec r = {};
        r.kind = 3; r.t = ProbeNow(); r.frame = s_app ? *(volatile uint32_t*)(s_app + 0x3f4) : 0; r.pad[2] = ProbeThread();
        r.dt = s_app ? *(volatile float*)(s_app + 0x3f0) : 0.f;
        memcpy(r.m, W, 64);
        ProbeWrite(r);
    }
    int k = (int)(s_taaSeq % 8) + 1;
    float ox = (float)Halton(k, 2) - 0.5f, oy = (float)Halton(k, 3) - 0.5f;
    if (g_taaTest == 2 || g_taaTest == 3) ox = oy = 0.f;
    if (g_taaTest == 4) { ox = (s_taaSeq & 1) ? 8.f : -8.f; oy = 0.f; }    // debug: which frame is which
    if (g_taaTest == 5) { ox = 0.f; oy = (s_taaSeq & 1) ? 8.f : -8.f; }
    P[8] += 2.f * ox / (float)g_bbW;            // row 2 (multiplied by view z, which is w): a constant
    P[9] += 2.f * oy / (float)g_bbH;            // offset in normalized device coordinates
    f.jx = ox; f.jy = oy; f.viewKind = 1;
    f.seq = ++s_taaSeq;
    LARGE_INTEGER now; QueryPerformanceCounter(&now); f.t = now.QuadPart;
    MemoryBarrier();
    InterlockedExchange(&s_taaHead, slot);
    static int dumped = 0;
    if (g_cfg.dbgGfxProbe && dumped < 2 && s_taaSeq > 300u + (uint32_t)dumped * 60u) {
        ++dumped;
        const float* v = (const float*)view;
        Log("TAA view %p cam %08lX dump:", view, s_taaCam);
        for (int r = 0; r < 108; r += 8)
            Log("  +%03X %10.4f %10.4f %10.4f %10.4f %10.4f %10.4f %10.4f %10.4f", r * 4, v[r], v[r + 1], v[r + 2], v[r + 3], v[r + 4], v[r + 5], v[r + 6], v[r + 7]);
        if (s_taaCam) { const float* c = (const float*)(uintptr_t)(s_taaCam + 0x30);
            for (int r = 0; r < 16; r += 4) Log("  cam+%02X %10.4f %10.4f %10.4f %10.4f", 0x30 + r * 4, c[r], c[r + 1], c[r + 2], c[r + 3]); }
    }
}
extern "C" void AsmrJitterStub();
__asm__(
    ".intel_syntax noprefix\n"
    ".text\n"
    ".globl _AsmrJitterStub\n"
    "_AsmrJitterStub:\n"
    "    fstp dword ptr [esp+8]\n"           // the two instructions this call replaced, one slot deeper
    "    fld dword ptr [esp+0x2c]\n"
    "    pushfd\n"
    "    pushad\n"
    "    sub esp, 108\n"
    "    fnsave [esp]\n"
    "    push ebp\n"
    "    call _AsmrJitter\n"
    "    add esp, 4\n"
    "    frstor [esp]\n"
    "    add esp, 108\n"
    "    popad\n"
    "    popfd\n"
    "    ret\n"
    ".att_syntax prefix\n");

static void JitterFrame() {
    if (!s_jitterSite) return;
    bool want = g_cfg.taa && g_patchFov && !g_cfg.dbgNoPatches;
    if (want == s_jitterPatched) return;
    if (want) {
        if (memcmp(s_jitterSite, kJitterOrig, 8)) return;
        uint8_t patch[8] = {0xE8, 0, 0, 0, 0, 0x90, 0x90, 0x90};
        int32_t rel = (int32_t)((uint8_t*)&AsmrJitterStub - (s_jitterSite + 5));
        memcpy(patch + 1, &rel, 4);
        if (!WriteMem(s_jitterSite, patch, 8)) return;
    } else {
        if (s_jitterSite[0] != 0xE8 || !WriteMem(s_jitterSite, kJitterOrig, 8)) return;
    }
    s_jitterPatched = want;
    Log("TAA camera jitter %s", want ? "on" : "off");
}
static void InstallJitter() {
    uint8_t* p = (uint8_t*)0x60b5d9;
    if (Readable(p, 8) && !memcmp(p, kJitterOrig, 8) && !memcmp(p - 2, "\xF3\xA5", 2)) s_jitterSite = p;
    else Log("TAA: projection code not as expected, no camera jitter");
}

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
        if (!ReadProcessMemory(GetCurrentProcess(), p.fov, &cur, 4, &got) || got != 4) { p.fov = nullptr; continue; }
        if (cur != p.written) { p.fov = nullptr; continue; }      // the block was freed or reused
        float v = ScaledDeg(p.orig, k);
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
    // voices. The scene follows the soundtrack's position less lipSyncMs (100 ms by default).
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
    InstallJitter();
    InstallPhysics();
    InstallFrameRate();
    InstallCutsceneClock();
    ProbeOpen();
    InstallFov();          // finds the two FOV reads
    PatchesUpdate();
}
