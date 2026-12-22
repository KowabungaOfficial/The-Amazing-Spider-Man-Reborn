// Amazing Spider-Man Reborn - d3d9.dll proxy entry point
#include "common.h"
#include <stdio.h>
#include <stdarg.h>

std::wstring g_gameDir, g_modDir;
bool g_isGame = false;
bool g_usingDxvk = false;
const char* g_rendererNote = "";

static HMODULE s_self = nullptr;
static bool g_passthrough = false;
static HMODULE s_real = nullptr;
static CRITICAL_SECTION s_logLock;
static FILE* s_log = nullptr;

void Log(const char* fmt, ...) {
    if (!s_log) return;
    EnterCriticalSection(&s_logLock);
    SYSTEMTIME t; GetLocalTime(&t);
    fprintf(s_log, "[%02d:%02d:%02d.%03d] ", t.wHour, t.wMinute, t.wSecond, t.wMilliseconds);
    va_list ap; va_start(ap, fmt); vfprintf(s_log, fmt, ap); va_end(ap);
    fputc('\n', s_log);
    fflush(s_log);
    LeaveCriticalSection(&s_logLock);
}

// The launcher's VideoDetection.dll also imports d3d9.dll. Only the game itself
// (the native exe that imports DirectInput) gets the mod; anything else is passed through.
static bool DetectGame() {
    HMODULE exe = GetModuleHandleW(nullptr);
    auto dos = (IMAGE_DOS_HEADER*)exe;
    auto nt = (IMAGE_NT_HEADERS*)((uint8_t*)exe + dos->e_lfanew);
    auto& dir = nt->OptionalHeader.DataDirectory[IMAGE_DIRECTORY_ENTRY_IMPORT];
    if (!dir.VirtualAddress) return false;
    auto imp = (IMAGE_IMPORT_DESCRIPTOR*)((uint8_t*)exe + dir.VirtualAddress);
    bool dinput = false, steam = false;
    for (; imp->Name; ++imp) {
        const char* n = (const char*)exe + imp->Name;
        if (!_stricmp(n, "dinput8.dll")) dinput = true;
        if (!_stricmp(n, "steam_api.dll")) steam = true;
    }
    if (dinput && steam) return true;
    // fall back on the frame limiter signature
    return PatternScan(exe, "80 BE EB 03 00 00 00 74 09 D9 86 F0 03 00 00") != nullptr;
}

static void LoadReal() {
    if (s_real) return;
    if (g_isGame && g_cfg.renderer == R_VULKAN) {
        WriteDxvkConf();
        std::wstring conf = g_modDir + L"dxvk.conf";
        std::wstring logs = g_modDir + L"logs";
        CreateDirectoryW(logs.c_str(), nullptr);
        SetEnvironmentVariableW(L"DXVK_CONFIG_FILE", conf.c_str());
        SetEnvironmentVariableW(L"DXVK_LOG_PATH", logs.c_str());
        SetEnvironmentVariableW(L"DXVK_LOG_LEVEL", g_cfg.dbgPerf ? L"info" : L"warn");   // info: what DXVK found (debug)
        if (g_cfg.dxvkHud) SetEnvironmentVariableW(L"DXVK_HUD", g_cfg.dxvkHud == 2 ? L"fps,frametimes,gpuload,memory,allocations,drawcalls,submissions,pipelines,compiler"
                                                                              : L"devinfo,fps,frametimes,gpuload,memory,api");
        std::wstring p = g_modDir + L"dxvk\\d3d9.dll";
        PerfHookVulkan();
        s_real = LoadLibraryW(p.c_str());
        if (s_real) {
            g_usingDxvk = true;
            g_rendererNote = "Vulkan (DXVK)";
            Log("Loaded DXVK from %ls", p.c_str());
        } else {
            Log("DXVK could not be loaded (error %lu), falling back to DirectX 9", GetLastError());
            g_rendererNote = "DirectX 9 (DXVK failed to load)";
        }
    }
    if (!s_real) {
        wchar_t sys[MAX_PATH]; GetSystemDirectoryW(sys, MAX_PATH);
        std::wstring p = std::wstring(sys) + L"\\d3d9.dll";
        s_real = LoadLibraryW(p.c_str());
        g_usingDxvk = false;
        if (!*g_rendererNote) g_rendererNote = "DirectX 9";
        Log("Loaded system d3d9: %ls (%p)", p.c_str(), s_real);
    }
}

static FARPROC Real(const char* name) {
    LoadReal();
    return s_real ? GetProcAddress(s_real, name) : nullptr;
}

IDirect3D9* WINAPI RealCreate9(UINT sdk) {
    typedef IDirect3D9* (WINAPI* fn)(UINT);
    auto f = (fn)Real("Direct3DCreate9");
    IDirect3D9* d = f ? f(sdk) : nullptr;
    if (!d && g_usingDxvk) {
        // No Vulkan driver: switch to the system DirectX 9 runtime for this session.
        Log("DXVK Direct3DCreate9 failed (no Vulkan 1.3 driver?), falling back to DirectX 9");
        s_real = nullptr; g_usingDxvk = false; g_rendererNote = "DirectX 9 (no Vulkan driver)";
        int keep = g_cfg.renderer; g_cfg.renderer = R_D3D9; LoadReal(); g_cfg.renderer = keep;
        f = (fn)Real("Direct3DCreate9");
        d = f ? f(sdk) : nullptr;
    }
    return d;
}

static void InstallAll() {
    Log("Installing hooks and patches (xinput1_3 %s, dinput8 %s)",
        GetModuleHandleW(L"xinput1_3.dll") ? "already loaded" : "not loaded yet",
        GetModuleHandleW(L"dinput8.dll") ? "loaded" : "not loaded");
    if (!g_cfg.dbgNoDiag) DiagInstall();
    if (!g_cfg.dbgNoPatches) PatchesInstall();
    if (!g_cfg.dbgNoInput)   InputInstall();
    if (!g_cfg.dbgNoWindow)  WindowInstall();
    if (!g_cfg.dbgNoMisc)    MiscInstall();
}

// ------------------------------------------------------------------ exports
extern "C" {
// The original launcher (ASMLauncher.exe) loads VideoDetection.dll, which creates a D3D9 object to
// measure video memory. Its settings now live in the game, so we start Game.exe right away instead.
static void SkipLauncher() {
    wchar_t exe[MAX_PATH]; GetModuleFileNameW(nullptr, exe, MAX_PATH);
    const wchar_t* name = wcsrchr(exe, L'\\'); name = name ? name + 1 : exe;
    if (_wcsicmp(name, L"ASMLauncher.exe")) return;
    std::wstring ini = g_modDir + L"ASMReborn.ini";
    if (!GetPrivateProfileIntW(L"Fixes", L"skipLauncher", 1, ini.c_str())) return;
    if (GetAsyncKeyState(VK_SHIFT) & 0x8000) return;              // hold Shift to see the old launcher
    std::wstring game = g_gameDir + L"Game.exe";
    if (GetFileAttributesW(game.c_str()) == INVALID_FILE_ATTRIBUTES) return;
    STARTUPINFOW si = {sizeof(si)}; PROCESS_INFORMATION pi = {};
    std::wstring cmd = L"\"" + game + L"\"";
    if (CreateProcessW(game.c_str(), &cmd[0], nullptr, nullptr, FALSE, 0, nullptr, g_gameDir.c_str(), &si, &pi)) {
        CloseHandle(pi.hThread); CloseHandle(pi.hProcess);
        TerminateProcess(GetCurrentProcess(), 0);
    }
}

IDirect3D9* WINAPI Proxy_Direct3DCreate9(UINT sdk) {
    if (!g_isGame) {
        if (g_passthrough) { Log("Pass-through: the game created Direct3D"); return RealCreate9(sdk); }
        SkipLauncher(); return RealCreate9(sdk);
    }
    static bool once = false;
    if (g_laaRestart) RestartGame();   // Game.exe was just 4GB-patched: start the patched copy
    if (!once) { once = true; InstallAll(); }
    IDirect3D9* d = RealCreate9(sdk);
    Log("Direct3DCreate9(%u) -> %p via %s", sdk, d, g_rendererNote);
    if (d) HookD3D9(d);
    return d;
}
HRESULT WINAPI Proxy_Direct3DCreate9Ex(UINT sdk, IDirect3D9Ex** out) {
    typedef HRESULT (WINAPI* fn)(UINT, IDirect3D9Ex**);
    auto f = (fn)Real("Direct3DCreate9Ex");
    return f ? f(sdk, out) : D3DERR_NOTAVAILABLE;
}
int WINAPI Proxy_D3DPERF_BeginEvent(D3DCOLOR c, LPCWSTR n) {
    typedef int (WINAPI* fn)(D3DCOLOR, LPCWSTR); static auto f = (fn)Real("D3DPERF_BeginEvent"); return f ? f(c, n) : 0; }
int WINAPI Proxy_D3DPERF_EndEvent() {
    typedef int (WINAPI* fn)(); static auto f = (fn)Real("D3DPERF_EndEvent"); return f ? f() : 0; }
DWORD WINAPI Proxy_D3DPERF_GetStatus() {
    typedef DWORD (WINAPI* fn)(); static auto f = (fn)Real("D3DPERF_GetStatus"); return f ? f() : 0; }
BOOL WINAPI Proxy_D3DPERF_QueryRepeatFrame() {
    typedef BOOL (WINAPI* fn)(); static auto f = (fn)Real("D3DPERF_QueryRepeatFrame"); return f ? f() : FALSE; }
void WINAPI Proxy_D3DPERF_SetMarker(D3DCOLOR c, LPCWSTR n) {
    typedef void (WINAPI* fn)(D3DCOLOR, LPCWSTR); static auto f = (fn)Real("D3DPERF_SetMarker"); if (f) f(c, n); }
void WINAPI Proxy_D3DPERF_SetOptions(DWORD o) {
    typedef void (WINAPI* fn)(DWORD); static auto f = (fn)Real("D3DPERF_SetOptions"); if (f) f(o); }
void WINAPI Proxy_D3DPERF_SetRegion(D3DCOLOR c, LPCWSTR n) {
    typedef void (WINAPI* fn)(D3DCOLOR, LPCWSTR); static auto f = (fn)Real("D3DPERF_SetRegion"); if (f) f(c, n); }
void* WINAPI Proxy_Direct3DShaderValidatorCreate9() {
    typedef void* (WINAPI* fn)(); auto f = (fn)Real("Direct3DShaderValidatorCreate9"); return f ? f() : nullptr; }
void WINAPI Proxy_Direct3D9EnableMaximizedWindowedModeShim(UINT a) {
    typedef void (WINAPI* fn)(UINT); auto f = (fn)Real("Direct3D9EnableMaximizedWindowedModeShim"); if (f) f(a); }
}

// A restart started from the in-game menu waits here for the old process to close,
// because the game only allows one running instance.
static BOOL CALLBACK CountWindows(HWND w, LPARAM p) {
    DWORD pid = 0; GetWindowThreadProcessId(w, &pid);
    if (pid == GetCurrentProcessId() && IsWindowVisible(w)) {
        char t[128] = {}; GetWindowTextA(w, t, sizeof(t));
        RECT r; GetWindowRect(w, &r);
        Log("    window %p \"%s\" %ldx%ld", w, t, r.right - r.left, r.bottom - r.top);
        ++*(int*)p;
    }
    return TRUE;
}

// Debug pass-through only: reports every few seconds that the game is still running and which
// windows it has, without hooking or patching anything.
static DWORD WINAPI Heartbeat(LPVOID p) {
    int seconds = (int)(INT_PTR)p;
    for (int t = 5; t <= seconds; t += 5) {
        Sleep(5000);
        Log("Still running after %d s", t);
        if (t <= 10 || t % 60 == 0) { int n = 0; EnumWindows(CountWindows, (LPARAM)&n); }
    }
    return 0;
}

// The game is a 32-bit program: with the 4GB flag it gets 4 GB of address space, without it 2 GB. This logs
// how much of it is in use (every 30 s and whenever a new peak is reached), to see how close 4K gets.
static DWORD WINAPI MemoryWatch(LPVOID) {
    uint64_t peak = 0; DWORD last = 0;
    for (;;) {
        Sleep(5000);
        MEMORYSTATUSEX ms = {}; ms.dwLength = sizeof(ms);
        if (!GlobalMemoryStatusEx(&ms)) continue;
        uint64_t used = ms.ullTotalVirtual - ms.ullAvailVirtual;
        // largest free block: what a big allocation (a texture, a level) can still get
        uint64_t largest = 0;
        MEMORY_BASIC_INFORMATION mbi;
        for (uint8_t* p = nullptr; VirtualQuery(p, &mbi, sizeof(mbi)); p = (uint8_t*)mbi.BaseAddress + mbi.RegionSize) {
            if (mbi.State == MEM_FREE && mbi.RegionSize > largest) largest = mbi.RegionSize;
            if ((uintptr_t)p + mbi.RegionSize < (uintptr_t)p) break;
        }
        bool newPeak = used > peak + (64ull << 20);
        if (used > peak) peak = used;
        DWORD now = GetTickCount();
        if (newPeak || now - last > 30000) {
            last = now;
            Log("Memory: %llu MB of %llu MB address space in use (peak %llu MB), largest free block %llu MB",
                used >> 20, ms.ullTotalVirtual >> 20, peak >> 20, largest >> 20);
        }
    }
}

// Debug (dbgStallDump=1): when the game loop stops polling the controller for 6 s, its thread is paused for a
// moment and where it stands (the instruction and the code addresses on its stack) goes to the log.
static void DescribeAddr(DWORD a, char* out, size_t n) {
    HMODULE m = nullptr; wchar_t path[MAX_PATH];
    MEMORY_BASIC_INFORMATION mbi;
    if (!VirtualQuery((void*)(uintptr_t)a, &mbi, sizeof(mbi)) || !(mbi.Protect & (PAGE_EXECUTE | PAGE_EXECUTE_READ | PAGE_EXECUTE_READWRITE))) { out[0] = 0; return; }
    if (!GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT, (LPCWSTR)(uintptr_t)a, &m) || !m ||
        !GetModuleFileNameW(m, path, MAX_PATH)) { snprintf(out, n, "%08lX", a); return; }
    const wchar_t* nm = wcsrchr(path, L'\\'); nm = nm ? nm + 1 : path;
    snprintf(out, n, "%ls+%lX", nm, a - (DWORD)(uintptr_t)m);
}
static DWORD WINAPI StallWatch(LPVOID) {
    LONG last = -1; int still = 0; bool reported = false;
    for (;;) {
        Sleep(1000);
        LONG p = g_gamePolls;
        if (!g_gameThread || p != last) { last = p; still = 0; reported = false; continue; }
        if (++still < 6 || reported) continue;
        reported = true;
        HANDLE t = OpenThread(THREAD_SUSPEND_RESUME | THREAD_GET_CONTEXT | THREAD_QUERY_INFORMATION, FALSE, g_gameThread);
        if (!t) continue;
        CONTEXT c = {}; c.ContextFlags = CONTEXT_CONTROL | CONTEXT_INTEGER;
        DWORD stack[160] = {}; SIZE_T got = 0;
        if (SuspendThread(t) != (DWORD)-1) {
            if (GetThreadContext(t, &c)) ReadProcessMemory(GetCurrentProcess(), (void*)(uintptr_t)c.Esp, stack, sizeof(stack), &got);
            ResumeThread(t);
        }
        CloseHandle(t);
        char d[160]; DescribeAddr(c.Eip, d, sizeof(d));
        Log("Stall: the game loop has not polled the controller for 6 s; it is at %s (eax %08lX ecx %08lX esi %08lX edi %08lX)", d[0] ? d : "?", c.Eax, c.Ecx, c.Esi, c.Edi);
        std::string calls;
        for (SIZE_T i = 0; i < got / 4; ++i) {
            DescribeAddr(stack[i], d, sizeof(d));
            if (d[0]) { calls += " "; calls += d; }
        }
        Log("Stall: code addresses on its stack:%s", calls.c_str());
    }
}

static void WaitForPreviousInstance() {
    wchar_t buf[32];
    if (!GetEnvironmentVariableW(L"ASMR_WAIT_PID", buf, 32)) return;
    SetEnvironmentVariableW(L"ASMR_WAIT_PID", nullptr);
    DWORD pid = wcstoul(buf, nullptr, 10);
    HANDLE h = OpenProcess(SYNCHRONIZE, FALSE, pid);
    if (h) { WaitForSingleObject(h, 15000); CloseHandle(h); }
}

// The frame captures (cap_*.raw, F8), the light dump's textures (ld_*.raw, F3), the speed recording (speed.bin) and the shader dump (shaders.txt and the
// shaders folder) are only for debugging and can take hundreds of megabytes: they are removed at start once
// their debug options are off.
static int DeleteMatching(const std::wstring& dir, const wchar_t* pattern) {
    int n = 0;
    WIN32_FIND_DATAW fd;
    HANDLE h = FindFirstFileW((dir + pattern).c_str(), &fd);
    if (h == INVALID_HANDLE_VALUE) return 0;
    do {
        if (!(fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) && DeleteFileW((dir + fd.cFileName).c_str())) ++n;
    } while (FindNextFileW(h, &fd));
    FindClose(h);
    return n;
}
static void RemoveDebugFiles() {
    int n = 0;
    if (!g_cfg.dbgTaaKeys) n += DeleteMatching(g_modDir, L"cap_*.raw");
    if (!g_cfg.dbgFxKeys) n += DeleteMatching(g_modDir, L"ld_*.raw");
    if (!g_cfg.dbgSpeedProbe && DeleteFileW((g_modDir + L"speed.bin").c_str())) ++n;
    if (!g_cfg.dbgShaderDump) {
        if (DeleteFileW((g_modDir + L"shaders.txt").c_str())) ++n;
        std::wstring sd = g_modDir + L"shaders\\";
        n += DeleteMatching(sd, L"*.bin");
        RemoveDirectoryW(sd.c_str());
    }
    if (n) Log("Removed %d debug file(s) left from earlier testing", n);
}

BOOL WINAPI DllMain(HINSTANCE inst, DWORD reason, LPVOID) {
    if (reason != DLL_PROCESS_ATTACH) return TRUE;
    s_self = inst;
    DisableThreadLibraryCalls(inst);
    InitializeCriticalSection(&s_logLock);

    wchar_t path[MAX_PATH];
    GetModuleFileNameW(nullptr, path, MAX_PATH);
    g_gameDir = path;
    g_gameDir = g_gameDir.substr(0, g_gameDir.find_last_of(L"\\/") + 1);
    g_modDir = g_gameDir + L"ASMReborn\\";

    g_isGame = DetectGame();
    if (!g_isGame) return TRUE; // launcher or other tool: plain pass-through

    WaitForPreviousInstance();
    CreateDirectoryW(g_modDir.c_str(), nullptr);
    std::wstring logPath = g_modDir + L"ASMReborn.log";
    s_log = _wfopen(logPath.c_str(), L"w");
    Log("%s %s starting in %ls", ASMR_NAME, ASMR_VERSION, path);

    {
        std::wstring ini = g_modDir + L"ASMReborn.ini";
        if (GetPrivateProfileIntW(L"Debug", L"dbgPassthrough", 0, ini.c_str())) {
            Log("Debug pass-through: the mod is inactive (no hooks, no patches)");
            g_isGame = false;
            g_passthrough = true;
            int hbp = GetPrivateProfileIntW(L"Debug", L"dbgHeartbeat", 240, ini.c_str());
            CreateThread(nullptr, 0, Heartbeat, (LPVOID)(INT_PTR)hbp, 0, nullptr);
            return TRUE;
        }
        int hb = GetPrivateProfileIntW(L"Debug", L"dbgHeartbeat", 0, ini.c_str());
        if (hb > 0) CreateThread(nullptr, 0, Heartbeat, (LPVOID)(INT_PTR)hb, 0, nullptr);
    }
    SettingsLoad();
    RunDisplayModeLatch();
    RemoveDebugFiles();
    IntroFilesApply(g_cfg.skipIntros != 0);
    PerfInit();
    RegistryApply();        // must happen before the engine reads HKCU\Software\Activision\ASM
    Log("Settings: %dx%d @%dHz mode=%d vsync=%d renderer=%s fpsCap=%d fov=%.1f",
        g_cfg.width, g_cfg.height, g_cfg.refresh, g_cfg.displayMode, g_cfg.vsync,
        g_cfg.renderer == R_VULKAN ? "vulkan" : "d3d9", g_cfg.fpsCap, g_cfg.fov);
    AutoLaa();
    PkzPatchApply();
    CreateThread(nullptr, 0, MemoryWatch, nullptr, 0, nullptr);
    if (g_cfg.dbgStallDump) CreateThread(nullptr, 0, StallWatch, nullptr, 0, nullptr);
    ApplyCpuThreads();

    // Nothing in the game's memory is touched here. The game's Steam DRM checks the executable during
    // its first ~0.3 s and quits (ExitProcess 0x8000DEAD) when it finds patched code or import entries,
    // so every hook and patch waits for the game's first Direct3DCreate9 call, which comes after that check.
    Log("Waiting for Direct3DCreate9 before patching (DRM start-up check)");
    return TRUE;
}
