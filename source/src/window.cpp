// Window handling (borderless) and small compatibility fixes
#include "common.h"
#include <mmsystem.h>
#include <wchar.h>

static HWND s_main = nullptr;

static RECT MonitorRect() {
    RECT r = {0, 0, GetSystemMetrics(SM_CXSCREEN), GetSystemMetrics(SM_CYSCREEN)};
    HMONITOR m = MonitorFromPoint(POINT{0, 0}, MONITOR_DEFAULTTOPRIMARY);
    MONITORINFO mi = {sizeof(mi)};
    if (m && GetMonitorInfoW(m, &mi)) r = mi.rcMonitor;
    return r;
}
static bool Borderless() { return RunDisplayMode() == DM_BORDERLESS; }

typedef HWND (WINAPI* CreateWindowExA_t)(DWORD, LPCSTR, LPCSTR, DWORD, int, int, int, int, HWND, HMENU, HINSTANCE, LPVOID);
typedef LONG (WINAPI* SetWindowLong_t)(HWND, int, LONG);
typedef BOOL (WINAPI* SetWindowPos_t)(HWND, HWND, int, int, int, int, UINT);
typedef BOOL (WINAPI* AdjustWindowRectEx_t)(LPRECT, DWORD, BOOL, DWORD);
static CreateWindowExA_t   o_CreateWindowExA;
static SetWindowLong_t     o_SetWindowLongA, o_SetWindowLongW;
static SetWindowPos_t      o_SetWindowPos;
static AdjustWindowRectEx_t o_AdjustWindowRectEx;

static HWND WINAPI Hk_CreateWindowExA(DWORD ex, LPCSTR cls, LPCSTR name, DWORD style, int x, int y, int w, int h,
                                      HWND parent, HMENU menu, HINSTANCE inst, LPVOID param) {
    bool top = !parent && !(style & WS_CHILD) && InGameCode(__builtin_return_address(0));
    if (top && Borderless()) {
        RECT r = MonitorRect();
        style = WS_POPUP | (style & WS_VISIBLE);
        ex &= ~(WS_EX_WINDOWEDGE | WS_EX_CLIENTEDGE | WS_EX_DLGMODALFRAME);
        x = r.left; y = r.top; w = r.right - r.left; h = r.bottom - r.top;
    }
    HWND hw = o_CreateWindowExA(ex, cls, name, style, x, y, w, h, parent, menu, inst, param);
    if (top && !s_main) {
        s_main = hw;
        Log("Game window %p created %dx%d%s", hw, w, h, Borderless() ? " (borderless)" : "");
    }
    return hw;
}

static LONG FixStyle(HWND hw, int idx, LONG v) {
    if (hw != s_main || !Borderless()) return v;
    if (idx == GWL_STYLE) return (v & WS_VISIBLE) | WS_POPUP;
    if (idx == GWL_EXSTYLE) return v & ~(WS_EX_WINDOWEDGE | WS_EX_CLIENTEDGE | WS_EX_DLGMODALFRAME | WS_EX_TOPMOST);
    return v;
}
// These hooks sit in user32 and see every caller; only the game's own calls are changed.
#define FROM_GAME InGameCode(__builtin_return_address(0))
static LONG WINAPI Hk_SetWindowLongA(HWND hw, int idx, LONG v) { return o_SetWindowLongA(hw, idx, FROM_GAME ? FixStyle(hw, idx, v) : v); }
static LONG WINAPI Hk_SetWindowLongW(HWND hw, int idx, LONG v) { return o_SetWindowLongW(hw, idx, FROM_GAME ? FixStyle(hw, idx, v) : v); }

static BOOL WINAPI Hk_SetWindowPos(HWND hw, HWND after, int x, int y, int w, int h, UINT flags) {
    if (hw == s_main && Borderless() && FROM_GAME) {
        RECT r = MonitorRect();
        x = r.left; y = r.top; w = r.right - r.left; h = r.bottom - r.top;
        flags &= ~(SWP_NOMOVE | SWP_NOSIZE);
        if (after == HWND_TOPMOST) after = HWND_TOP;
    }
    return o_SetWindowPos(hw, after, x, y, w, h, flags);
}

// Render scale: the game turns the mouse position into a share of its picture by dividing the window position
// by its own resolution; with a picture larger (or smaller) than the window, the position is scaled to match.
typedef BOOL (WINAPI* ScreenToClient_t)(HWND, LPPOINT);
static ScreenToClient_t o_ScreenToClient;
static BOOL WINAPI Hk_ScreenToClient(HWND hw, LPPOINT p) {
    BOOL r = o_ScreenToClient(hw, p);
    if (r && p && hw == s_main && g_cfg.renderScale != 100 && g_renderW > 0 && FROM_GAME) {
        RECT c;
        if (GetClientRect(hw, &c) && c.right > 0 && c.bottom > 0) {
            p->x = (LONG)((long long)p->x * g_renderW / c.right);
            p->y = (LONG)((long long)p->y * g_renderH / c.bottom);
        }
    }
    return r;
}

static BOOL WINAPI Hk_AdjustWindowRectEx(LPRECT r, DWORD style, BOOL menu, DWORD ex) {
    if (Borderless() && FROM_GAME) return TRUE; // popup window: client area == window area
    return o_AdjustWindowRectEx(r, style, menu, ex);
}

// Called when the device is created: the window already exists by then.
void WindowApplyBorderless(HWND hw) {
    if (!hw || !Borderless()) return;
    s_main = hw;
    RECT r = MonitorRect();
    LONG st = GetWindowLongW(hw, GWL_STYLE);
    LONG ex = GetWindowLongW(hw, GWL_EXSTYLE);
    st = (st & WS_VISIBLE) | WS_POPUP;
    ex &= ~(WS_EX_WINDOWEDGE | WS_EX_CLIENTEDGE | WS_EX_DLGMODALFRAME | WS_EX_TOPMOST);
    SetWindowLongW(hw, GWL_STYLE, st);
    SetWindowLongW(hw, GWL_EXSTYLE, ex);
    SetWindowPos(hw, HWND_TOP, r.left, r.top, r.right - r.left, r.bottom - r.top, SWP_FRAMECHANGED | SWP_SHOWWINDOW);
    Log("Borderless window %ldx%ld", r.right - r.left, r.bottom - r.top);
}

void WindowInstall() {
    ApiHook(L"user32.dll", "CreateWindowExA", (void*)&Hk_CreateWindowExA, (void**)&o_CreateWindowExA);
    ApiHook(L"user32.dll", "SetWindowLongA", (void*)&Hk_SetWindowLongA, (void**)&o_SetWindowLongA);
    ApiHook(L"user32.dll", "SetWindowLongW", (void*)&Hk_SetWindowLongW, (void**)&o_SetWindowLongW);
    ApiHook(L"user32.dll", "SetWindowPos", (void*)&Hk_SetWindowPos, (void**)&o_SetWindowPos);
    ApiHook(L"user32.dll", "AdjustWindowRectEx", (void*)&Hk_AdjustWindowRectEx, (void**)&o_AdjustWindowRectEx);
    if (g_cfg.renderScale != 100) ApiHook(L"user32.dll", "ScreenToClient", (void*)&Hk_ScreenToClient, (void**)&o_ScreenToClient);
}

// ------------------------------------------------------------------ misc fixes
typedef HANDLE (WINAPI* CreateFileA_t)(LPCSTR, DWORD, DWORD, LPSECURITY_ATTRIBUTES, DWORD, DWORD, HANDLE);
typedef HANDLE (WINAPI* CreateFileW_t)(LPCWSTR, DWORD, DWORD, LPSECURITY_ATTRIBUTES, DWORD, DWORD, HANDLE);
static CreateFileA_t o_CreateFileA;
static CreateFileW_t o_CreateFileW;

// The start-up movies (PCGamingWiki: Video\LogosIntros). The four logo files are always skipped.
// Intro.usm in the same folder is the Oscorp story intro: it is skipped at start-up only, because the
// main menu plays it again after about 90 s of idling, and refusing it there makes the movie player crash.
static DWORD s_miscInstalled = 0;
static bool s_introRenamed = false;   // the movie files were renamed (see IntroFilesApply)
static bool IsLogoMovie(const wchar_t* p) {
    if (!g_cfg.skipIntros || s_introRenamed || !p) return false;
    std::wstring s(p);
    for (auto& ch : s) ch = towlower(ch);
    if (s.find(L"logosintros") == std::wstring::npos) return false;
    static const wchar_t kIntro[] = L"intro.usm";
    size_t ni = wcslen(kIntro);
    if (s.size() > ni && s.compare(s.size() - ni, ni, kIntro) == 0 && (s[s.size() - ni - 1] == L'\\' || s[s.size() - ni - 1] == L'/'))
        return GetTickCount() - s_miscInstalled < 30000;
    static const wchar_t* logos[] = {L"activisionintro.usm", L"beenoxintro.usm", L"columbiaintro.usm", L"marvelintro.usm"};
    for (auto l : logos) {
        size_t n = wcslen(l);
        if (s.size() >= n && s.compare(s.size() - n, n, l) == 0 && (s.size() == n || s[s.size() - n - 1] == L'\\' || s[s.size() - n - 1] == L'/'))
            return true;
    }
    return false;
}
// The file hook is only needed for the first seconds: it is taken out again once Intro.usm was skipped
// (or after 20 s), so the game runs with untouched file functions afterwards.
static volatile bool s_introDone = false;
static bool s_fileHooked = false;
static void NoteSkip(const wchar_t* p) {
    size_t n = wcslen(p);
    if (n >= 10 && !_wcsicmp(p + n - 10, L"\\intro.usm")) s_introDone = true;
}
void MiscFrame() {
    IntroFilesFrame();
    if (!s_fileHooked) return;
    if (!s_introDone && GetTickCount() - s_miscInstalled < 20000) return;
    ApiUnhook(L"kernel32.dll", "CreateFileW");
    ApiUnhook(L"kernel32.dll", "CreateFileA");
    s_fileHooked = false;
    Log("Start-up movie check removed");
}

static HANDLE WINAPI Hk_CreateFileW(LPCWSTR n, DWORD a, DWORD sh, LPSECURITY_ATTRIBUTES sa, DWORD cd, DWORD fl, HANDLE t) {
    if (IsLogoMovie(n)) { NoteSkip(n); Log("Skipped start-up movie %ls", n); SetLastError(ERROR_FILE_NOT_FOUND); return INVALID_HANDLE_VALUE; }
    return o_CreateFileW(n, a, sh, sa, cd, fl, t);
}
static HANDLE WINAPI Hk_CreateFileA(LPCSTR n, DWORD a, DWORD sh, LPSECURITY_ATTRIBUTES sa, DWORD cd, DWORD fl, HANDLE t) {
    if (n) {
        wchar_t w[MAX_PATH * 2];
        if (MultiByteToWideChar(CP_ACP, 0, n, -1, w, MAX_PATH * 2) && IsLogoMovie(w)) {
            NoteSkip(w);
            Log("Skipped start-up movie %s", n);
            SetLastError(ERROR_FILE_NOT_FOUND); return INVALID_HANDLE_VALUE;
        }
    }
    return o_CreateFileA(n, a, sh, sa, cd, fl, t);
}

// Optional: keep the whole process on the first N CPU threads. Set in DllMain, before the engine sizes
// its job system; it only changes the process affinity, never the game's memory.
void ApplyCpuThreads() {
    if (g_cfg.cpuThreads <= 0) return;
    DWORD_PTR proc = 0, sys = 0;
    if (!GetProcessAffinityMask(GetCurrentProcess(), &proc, &sys)) return;
    DWORD_PTR m = 0; int n = 0;
    for (int b = 0; b < 32 && n < g_cfg.cpuThreads; ++b) if (proc & ((DWORD_PTR)1 << b)) { m |= (DWORD_PTR)1 << b; ++n; }
    if (m && m != proc && SetProcessAffinityMask(GetCurrentProcess(), m)) Log("Game kept on %d CPU threads", n);
}

// Start-up movies, the PCGamingWiki way: the five files in Video\LogosIntros are renamed (".asmr-off" added) while
// the option is on, and renamed back when it is turned off. The file hook above is only the fallback for a
// folder the game may not write to.
static const wchar_t* kIntroFiles[] = {L"ActivisionIntro.usm", L"BeenoxIntro.usm", L"ColumbiaIntro.usm", L"Intro.usm", L"MarvelIntro.usm"};
static int s_introApplied = -1;
bool IntroFilesApply(bool skip) {
    std::wstring dir = g_gameDir + L"Video\\LogosIntros\\";
    int ok = 0, moved = 0;
    for (auto f : kIntroFiles) {
        std::wstring on = dir + f, off = on + L".asmr-off";
        bool hasOn = GetFileAttributesW(on.c_str()) != INVALID_FILE_ATTRIBUTES, hasOff = GetFileAttributesW(off.c_str()) != INVALID_FILE_ATTRIBUTES;
        if (skip) {
            if (!hasOn) { ++ok; continue; }
            if (hasOff) { ++ok; continue; }                     // both there: leave the user's copy alone
            if (MoveFileExW(on.c_str(), off.c_str(), 0)) { ++ok; ++moved; }
            else Log("Start-up movies: could not rename %ls (error %lu)", f, GetLastError());
        } else {
            if (hasOn || !hasOff) { ++ok; continue; }
            if (MoveFileExW(off.c_str(), on.c_str(), 0)) { ++ok; ++moved; }
            else Log("Start-up movies: could not rename %ls back (error %lu)", f, GetLastError());
        }
    }
    if (moved) Log("Start-up movies: %d file(s) %s", moved, skip ? "renamed to .asmr-off (skipped)" : "given back their names (shown again)");
    s_introApplied = skip ? 1 : 0;
    s_introRenamed = skip && ok == 5;
    return ok == 5;
}
void IntroFilesFrame() {   // the option changed in the menu: rename now, the movies follow on the next start
    if (s_introApplied != -1 && s_introApplied != (g_cfg.skipIntros ? 1 : 0)) IntroFilesApply(g_cfg.skipIntros != 0);
}

void MiscInstall() {
    if (!s_miscInstalled) s_miscInstalled = GetTickCount();
    if (g_cfg.skipIntros && !s_introRenamed && !s_fileHooked) {
        bool a = ApiHook(L"kernel32.dll", "CreateFileW", (void*)&Hk_CreateFileW, (void**)&o_CreateFileW);
        bool b = ApiHook(L"kernel32.dll", "CreateFileA", (void*)&Hk_CreateFileA, (void**)&o_CreateFileA);
        s_fileHooked = a || b;
    }
    static bool timer = false;
    if (!timer && g_cfg.highPrioTimer) { timer = true; timeBeginPeriod(1); }
}

bool LaaApplied() {
    auto base = (uint8_t*)GetModuleHandleW(nullptr);
    auto nt = (IMAGE_NT_HEADERS*)(base + ((IMAGE_DOS_HEADER*)base)->e_lfanew);
    return (nt->FileHeader.Characteristics & IMAGE_FILE_LARGE_ADDRESS_AWARE) != 0;
}

void RestartGame() {
    SettingsSave();
    wchar_t exe[MAX_PATH];
    GetModuleFileNameW(nullptr, exe, MAX_PATH);
    wchar_t pid[32];
    swprintf(pid, 32, L"%lu", GetCurrentProcessId());
    SetEnvironmentVariableW(L"ASMR_WAIT_PID", pid);
    STARTUPINFOW si = {sizeof(si)};
    PROCESS_INFORMATION pi = {};
    std::wstring cmd = GetCommandLineW();
    if (CreateProcessW(exe, &cmd[0], nullptr, nullptr, FALSE, 0, nullptr, g_gameDir.c_str(), &si, &pi)) {
        CloseHandle(pi.hThread); CloseHandle(pi.hProcess);
        Log("Restarting the game to apply settings");
        HKEY k;
        if (RegCreateKeyExW(HKEY_CURRENT_USER, L"Software\\Activision\\ASM\\Settings\\Game", 0, nullptr, 0, KEY_WRITE, nullptr, &k, nullptr) == ERROR_SUCCESS) {
            DWORD one = 1; RegSetValueExW(k, L"CleanQuit", 0, REG_DWORD, (BYTE*)&one, 4); RegCloseKey(k);
        }
        TerminateProcess(GetCurrentProcess(), 0);
    } else {
        Log("Restart failed: CreateProcess error %lu", GetLastError());
        SetEnvironmentVariableW(L"ASMR_WAIT_PID", nullptr);
    }
}
