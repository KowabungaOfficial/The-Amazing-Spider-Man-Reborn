// Debug (dbgPerf=1, Ctrl+F11): where the CPU's time goes. For eight seconds a thread stops the thread that presents
// frames about once a millisecond, notes where it is, and lets it go on; then the log gets the CPU time of every busy
// thread, the presenting thread's share per module and the busiest places in it.
#include "common.h"
#include <mmsystem.h>
#include <tlhelp32.h>
#include <psapi.h>
#include <map>
#include <vector>
#include <algorithm>

static DWORD s_presentTid = 0;
static volatile LONG s_busy = 0;

static std::string ModuleOf(DWORD a, DWORD* base) {
    HMODULE m = nullptr; char n[MAX_PATH] = "?";
    if (GetModuleHandleExA(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT, (LPCSTR)(uintptr_t)a, &m) && m) {
        GetModuleFileNameA(m, n, sizeof(n)); *base = (DWORD)(uintptr_t)m;
        const char* s = strrchr(n, '\\'); s = s ? s + 1 : n;
        HMODULE me = nullptr; GetModuleHandleExA(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT, (LPCSTR)&s_presentTid, &me);
        return m == me ? "the mod" : !_stricmp(s, "d3d9.dll") ? "DXVK" : s;
    }
    *base = 0; return "(no module)";
}
// The exported function an address in a system DLL belongs to (the nearest export before it).
static std::string ExportNear(DWORD base, DWORD a) {
    auto b = (const uint8_t*)(uintptr_t)base;
    auto nt = (const IMAGE_NT_HEADERS*)(b + ((const IMAGE_DOS_HEADER*)b)->e_lfanew);
    auto& dir = nt->OptionalHeader.DataDirectory[IMAGE_DIRECTORY_ENTRY_EXPORT];
    if (!dir.VirtualAddress) return "";
    auto e = (const IMAGE_EXPORT_DIRECTORY*)(b + dir.VirtualAddress);
    auto fn = (const DWORD*)(b + e->AddressOfFunctions); auto nm = (const DWORD*)(b + e->AddressOfNames); auto od = (const WORD*)(b + e->AddressOfNameOrdinals);
    DWORD best = 0; const char* name = "";
    for (DWORD i = 0; i < e->NumberOfNames; ++i) { DWORD r = fn[od[i]]; if (r <= a - base && r > best) { best = r; name = (const char*)(b + nm[i]); } }
    return name;
}
static uint64_t ThreadCpu(HANDLE t) {
    FILETIME c, e, k, u; if (!GetThreadTimes(t, &c, &e, &k, &u)) return 0;
    return ((uint64_t)k.dwHighDateTime << 32 | k.dwLowDateTime) + ((uint64_t)u.dwHighDateTime << 32 | u.dwLowDateTime);
}
static DWORD WINAPI SampleThread(void*) {
    DWORD tid = s_presentTid;
    struct T { DWORD id; HANDLE h; uint64_t t0; };
    std::vector<T> all;
    HANDLE sn = CreateToolhelp32Snapshot(TH32CS_SNAPTHREAD, 0);
    THREADENTRY32 te; te.dwSize = sizeof(te);
    if (sn != INVALID_HANDLE_VALUE) {
        for (BOOL ok = Thread32First(sn, &te); ok; ok = Thread32Next(sn, &te))
            if (te.th32OwnerProcessID == GetCurrentProcessId() && te.th32ThreadID != GetCurrentThreadId())
                if (HANDLE h = OpenThread(THREAD_QUERY_INFORMATION, FALSE, te.th32ThreadID)) all.push_back({te.th32ThreadID, h, ThreadCpu(h)});
        CloseHandle(sn);
    }
    HANDLE t = OpenThread(THREAD_SUSPEND_RESUME | THREAD_GET_CONTEXT, FALSE, tid);
    std::vector<DWORD> hits; hits.reserve(16000);
    DWORD start = GetTickCount();
    timeBeginPeriod(1);
    while (t && GetTickCount() - start < 8000 && hits.size() < 16000) {
        Sleep(1);
        CONTEXT c; c.ContextFlags = CONTEXT_CONTROL;
        if (SuspendThread(t) == (DWORD)-1) break;
        BOOL ok = GetThreadContext(t, &c);
        ResumeThread(t);
        if (ok) hits.push_back(c.Eip);
    }
    timeEndPeriod(1);
    double secs = (GetTickCount() - start) / 1000.0;
    std::sort(all.begin(), all.end(), [](const T& a, const T& b) { return a.id < b.id; });
    std::vector<std::pair<double, DWORD>> busy;
    for (auto& a : all) { double ms = (ThreadCpu(a.h) - a.t0) / 10000.0; if (ms > 20) busy.push_back({ms, a.id}); CloseHandle(a.h); }
    std::sort(busy.rbegin(), busy.rend());
    Log("CPU sample: %u samples in %.1f s; threads by CPU time:", (unsigned)hits.size(), secs);
    for (size_t i = 0; i < busy.size() && i < 14; ++i) Log("  thread %lu%s: %.0f%% of a core", busy[i].second, busy[i].second == tid ? " (presents)" : "", busy[i].first / secs / 10.0);
    std::map<std::string, int> mods, sys; std::map<DWORD, int> at; std::map<DWORD, std::pair<std::string, DWORD>> name;
    for (DWORD a : hits) {
        DWORD base; std::string m = ModuleOf(a, &base);
        // the mod and Game.exe in 32-byte steps, the rest by module
        ++mods[m]; ++at[a & ~31u]; name[a & ~31u] = {m, base};
        if (base && m != "the mod" && m != "DXVK" && _stricmp(m.c_str(), "Game.exe")) ++sys[m + " " + ExportNear(base, a)];
    }
    std::vector<std::pair<int, std::string>> mv; for (auto& m : mods) mv.push_back({m.second, m.first});
    std::sort(mv.rbegin(), mv.rend());
    for (size_t i = 0; i < mv.size() && i < 14; ++i) Log("  %5.1f%% %s", 100.0 * mv[i].first / std::max<size_t>(hits.size(), 1), mv[i].second.c_str());
    std::vector<std::pair<int, std::string>> sv; for (auto& m : sys) sv.push_back({m.second, m.first});
    std::sort(sv.rbegin(), sv.rend());
    for (size_t i = 0; i < sv.size() && i < 14; ++i) Log("  %5.1f%% in %s", 100.0 * sv[i].first / std::max<size_t>(hits.size(), 1), sv[i].second.c_str());
    std::vector<std::pair<int, DWORD>> av; for (auto& a : at) av.push_back({a.second, a.first});
    std::sort(av.rbegin(), av.rend());
    for (size_t i = 0; i < av.size() && i < 90; ++i) Log("  %4.1f%% %s+%lx", 100.0 * av[i].first / std::max<size_t>(hits.size(), 1), name[av[i].second].first.c_str(), av[i].second - name[av[i].second].second);
    // every place in the mod, compactly (offset:samples), for a script that adds them up per function
    { std::string row; int n = 0;
      for (auto& a : at) if (name[a.first].first == "the mod") {
          char b[40]; snprintf(b, sizeof(b), " %lx:%d", a.first - name[a.first].second, a.second); row += b;
          if (++n % 24 == 0) { Log("  mod%s", row.c_str()); row.clear(); }
      }
      if (!row.empty()) Log("  mod%s", row.c_str()); }
    if (t) CloseHandle(t);
    InterlockedExchange(&s_busy, 0);
    return 0;
}
void SamplerFrame() {
    if (!g_cfg.dbgPerf) return;
    s_presentTid = GetCurrentThreadId();
    static bool was = false;
    bool k = (GetAsyncKeyState(VK_CONTROL) & 0x8000) && (GetAsyncKeyState(VK_F11) & 0x8000);
    if (k && !was && !InterlockedExchange(&s_busy, 1)) { Log("CPU sample started"); CreateThread(nullptr, 0, SampleThread, nullptr, 0, nullptr); }
    was = k;
}
