// Diagnostics written to ASMReborn.log: crashes, early exits, error boxes, DLLs the game loads.
#include "common.h"
#include <psapi.h>

static int s_exceptions = 0;

static void DescribeAddress(void* a, char* out, size_t n) {
    HMODULE m = nullptr;
    if (GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT, (LPCWSTR)a, &m) && m) {
        char name[MAX_PATH]; GetModuleFileNameA(m, name, MAX_PATH);
        const char* b = strrchr(name, '\\');
        snprintf(out, n, "%s+0x%X", b ? b + 1 : name, (unsigned)((uint8_t*)a - (uint8_t*)m));
    } else snprintf(out, n, "%p", a);
}

static LONG CALLBACK VectoredHandler(EXCEPTION_POINTERS* ep) {
    DWORD code = ep->ExceptionRecord->ExceptionCode;
    // only real faults; ignore C++ exceptions, debugger messages and thread naming
    if (code != EXCEPTION_ACCESS_VIOLATION && code != EXCEPTION_ILLEGAL_INSTRUCTION && code != EXCEPTION_STACK_OVERFLOW &&
        code != EXCEPTION_INT_DIVIDE_BY_ZERO && code != EXCEPTION_PRIV_INSTRUCTION && code != 0xC0000409 /*stack buffer overrun*/)
        return EXCEPTION_CONTINUE_SEARCH;
    if (s_exceptions++ >= 12) return EXCEPTION_CONTINUE_SEARCH;
    char where[300]; DescribeAddress(ep->ExceptionRecord->ExceptionAddress, where, sizeof(where));
    CONTEXT* c = ep->ContextRecord;
    Log("EXCEPTION 0x%08lX at %s (info %p %p) eax=%08lX ebx=%08lX ecx=%08lX edx=%08lX esi=%08lX edi=%08lX ebp=%08lX esp=%08lX",
        code, where,
        ep->ExceptionRecord->NumberParameters > 0 ? (void*)ep->ExceptionRecord->ExceptionInformation[0] : nullptr,
        ep->ExceptionRecord->NumberParameters > 1 ? (void*)ep->ExceptionRecord->ExceptionInformation[1] : nullptr,
        c->Eax, c->Ebx, c->Ecx, c->Edx, c->Esi, c->Edi, c->Ebp, c->Esp);
    // a few return addresses from the stack
    DWORD* sp = (DWORD*)c->Esp;
    int shown = 0;
    for (int i = 0; i < 256 && shown < 8; ++i) {
        MEMORY_BASIC_INFORMATION mbi;
        if (!VirtualQuery(sp + i, &mbi, sizeof(mbi)) || mbi.State != MEM_COMMIT) break;
        DWORD v = sp[i];
        MEMORY_BASIC_INFORMATION mi;
        if (VirtualQuery((void*)v, &mi, sizeof(mi)) && (mi.Protect & (PAGE_EXECUTE | PAGE_EXECUTE_READ | PAGE_EXECUTE_READWRITE))) {
            char w[300]; DescribeAddress((void*)v, w, sizeof(w));
            Log("    stack: %s", w);
            ++shown;
        }
    }
    return EXCEPTION_CONTINUE_SEARCH;
}

typedef void (WINAPI* ExitProcess_t)(UINT);
typedef BOOL (WINAPI* TerminateProcess_t)(HANDLE, UINT);
typedef int  (WINAPI* MessageBoxA_t)(HWND, LPCSTR, LPCSTR, UINT);
typedef HMODULE (WINAPI* LoadLibraryW_t)(LPCWSTR);
static ExitProcess_t o_ExitProcess;
static TerminateProcess_t o_TerminateProcess;
static MessageBoxA_t o_MessageBoxA;
static LoadLibraryW_t o_LoadLibraryW;

static void WINAPI Hk_ExitProcess(UINT code) {
    char w[300]; DescribeAddress(__builtin_return_address(0), w, sizeof(w));
    Log("Game called ExitProcess(%u) from %s", code, w);
    o_ExitProcess(code);
}
static BOOL WINAPI Hk_TerminateProcess(HANDLE h, UINT code) {
    if (h == GetCurrentProcess() || GetProcessId(h) == GetCurrentProcessId()) {
        char w[300]; DescribeAddress(__builtin_return_address(0), w, sizeof(w));
        Log("Game called TerminateProcess(self, %u) from %s", code, w);
    }
    return o_TerminateProcess(h, code);
}
static void LogStack(DWORD* sp, int max) {
    int shown = 0;
    for (int i = 0; i < 1024 && shown < max; ++i) {
        MEMORY_BASIC_INFORMATION mbi;
        if (!VirtualQuery(sp + i, &mbi, sizeof(mbi)) || mbi.State != MEM_COMMIT) break;
        DWORD v = sp[i];
        MEMORY_BASIC_INFORMATION mi;
        if (VirtualQuery((void*)v, &mi, sizeof(mi)) && (mi.Protect & (PAGE_EXECUTE | PAGE_EXECUTE_READ | PAGE_EXECUTE_READWRITE))) {
            char w[300]; DescribeAddress((void*)v, w, sizeof(w));
            Log("    stack: %s", w);
            ++shown;
        }
    }
}

static int WINAPI Hk_MessageBoxA(HWND w, LPCSTR text, LPCSTR cap, UINT t) {
    Log("Game message box (thread %lu): [%s] %s", GetCurrentThreadId(), cap ? cap : "", text ? text : "");
    LogStack((DWORD*)__builtin_frame_address(0), 24);
    return o_MessageBoxA(w, text, cap, t);
}
static HMODULE WINAPI Hk_LoadLibraryW(LPCWSTR n) {
    void* from = __builtin_return_address(0);
    HMODULE m = o_LoadLibraryW(n);
    if (InGameCode(from)) Log("LoadLibraryW(%ls) -> %p", n ? n : L"", m);
    return m;
}

void DiagInstall() {
    static bool done = false;
    if (done) return;
    done = true;
    if (!g_cfg.dbgNoVeh) AddVectoredExceptionHandler(1, VectoredHandler);
    if (g_cfg.dbgNoDiagHooks) { Log("Diagnostics installed (exception log only)"); return; }
    ApiHook(L"kernel32.dll", "ExitProcess", (void*)&Hk_ExitProcess, (void**)&o_ExitProcess);
    ApiHook(L"kernel32.dll", "TerminateProcess", (void*)&Hk_TerminateProcess, (void**)&o_TerminateProcess);
    ApiHook(L"user32.dll", "MessageBoxA", (void*)&Hk_MessageBoxA, (void**)&o_MessageBoxA);
    ApiHook(L"kernel32.dll", "LoadLibraryW", (void*)&Hk_LoadLibraryW, (void**)&o_LoadLibraryW);
    Log("Diagnostics installed");
}
