// Small hooking helpers: import table hooks, vtable hooks, signature scans
#include "common.h"
#include <ctype.h>
#include <MinHook.h>

bool WriteMem(void* dst, const void* src, size_t len) {
    DWORD old;
    if (!VirtualProtect(dst, len, PAGE_EXECUTE_READWRITE, &old)) return false;
    memcpy(dst, src, len);
    VirtualProtect(dst, len, old, &old);
    FlushInstructionCache(GetCurrentProcess(), dst, len);
    return true;
}

// Copies from memory that may have been freed, for the checks made every frame on the game's objects. Asking Windows
// about an address first (VirtualQuery) costs some microseconds each time, and with a hundred of them a frame that
// was half a millisecond. This just copies; when the address is bad, the exception handler below sends the copy to
// its "return false" end.
extern "C" int AsmrCopy(void* dst, const void* src, size_t n);
extern "C" char AsmrCopyAt[], AsmrCopyBad[];
__asm__(".text\n.globl _AsmrCopy\n.globl _AsmrCopyAt\n.globl _AsmrCopyBad\n.p2align 4\n"
        "_AsmrCopy:\n\tpushl %esi\n\tpushl %edi\n\tmovl 12(%esp), %edi\n\tmovl 16(%esp), %esi\n\tmovl 20(%esp), %ecx\n\tcld\n"
        "_AsmrCopyAt:\n\trep movsb\n\tmovl $1, %eax\n\tpopl %edi\n\tpopl %esi\n\tret\n"
        "_AsmrCopyBad:\n\txorl %eax, %eax\n\tpopl %edi\n\tpopl %esi\n\tret\n");
static LONG CALLBACK CopyFault(EXCEPTION_POINTERS* e) {
    if (e->ContextRecord->Eip != (DWORD)(uintptr_t)AsmrCopyAt) return EXCEPTION_CONTINUE_SEARCH;
    DWORD c = e->ExceptionRecord->ExceptionCode;
    if (c != EXCEPTION_ACCESS_VIOLATION && c != EXCEPTION_IN_PAGE_ERROR && c != EXCEPTION_GUARD_PAGE) return EXCEPTION_CONTINUE_SEARCH;
    e->ContextRecord->Eip = (DWORD)(uintptr_t)AsmrCopyBad;
    return EXCEPTION_CONTINUE_EXECUTION;
}
bool SafeCopy(void* dst, const void* src, size_t n) {
    static void* handler = AddVectoredExceptionHandler(1, CopyFault);   // before the log's own handler
    if (!handler) { SIZE_T got = 0; return ReadProcessMemory(GetCurrentProcess(), src, dst, n, &got) && got == n; }
    if ((uintptr_t)src < 0x10000) return false;
    return AsmrCopy(dst, src, n) != 0;
}

bool IatHook(HMODULE mod, const char* dll, const char* func, void* hook, void** orig) {
    if (!mod) return false;
    auto base = (uint8_t*)mod;
    auto nt = (IMAGE_NT_HEADERS*)(base + ((IMAGE_DOS_HEADER*)base)->e_lfanew);
    auto& dir = nt->OptionalHeader.DataDirectory[IMAGE_DIRECTORY_ENTRY_IMPORT];
    if (!dir.VirtualAddress) return false;
    for (auto imp = (IMAGE_IMPORT_DESCRIPTOR*)(base + dir.VirtualAddress); imp->Name; ++imp) {
        if (_stricmp((const char*)(base + imp->Name), dll)) continue;
        auto thunk = (IMAGE_THUNK_DATA*)(base + imp->FirstThunk);
        auto name = (IMAGE_THUNK_DATA*)(base + (imp->OriginalFirstThunk ? imp->OriginalFirstThunk : imp->FirstThunk));
        for (; name->u1.AddressOfData; ++name, ++thunk) {
            if (IMAGE_SNAP_BY_ORDINAL(name->u1.Ordinal)) continue;
            auto ibn = (IMAGE_IMPORT_BY_NAME*)(base + name->u1.AddressOfData);
            if (strcmp((const char*)ibn->Name, func)) continue;
            void* cur = (void*)thunk->u1.Function;
            if (cur == hook) return true;          // already installed
            if (orig) *orig = cur;
            uintptr_t v = (uintptr_t)hook;
            return WriteMem(&thunk->u1.Function, &v, sizeof(v));
        }
    }
    return false;
}

void* VtableHook(void* obj, int index, void* hook) {
    void** vt = *(void***)obj;
    void* orig = vt[index];
    if (orig == hook) return nullptr;
    WriteMem(&vt[index], &hook, sizeof(void*));
    return orig;
}

// "AA BB ?? CC" style pattern, searched in the executable sections of a module.
uint8_t* PatternScan(HMODULE mod, const char* pattern, uint8_t* start) {
    std::vector<int> pat;
    for (const char* p = pattern; *p;) {
        if (*p == ' ') { ++p; continue; }
        if (*p == '?') { pat.push_back(-1); while (*p == '?') ++p; continue; }
        pat.push_back((int)strtoul(p, nullptr, 16));
        p += 2;
    }
    auto base = (uint8_t*)mod;
    auto nt = (IMAGE_NT_HEADERS*)(base + ((IMAGE_DOS_HEADER*)base)->e_lfanew);
    auto sec = IMAGE_FIRST_SECTION(nt);
    for (int i = 0; i < nt->FileHeader.NumberOfSections; ++i, ++sec) {
        if (!(sec->Characteristics & IMAGE_SCN_MEM_EXECUTE)) continue;
        uint8_t* b = base + sec->VirtualAddress;
        uint8_t* e = b + sec->Misc.VirtualSize - pat.size();
        uint8_t* s = (start && start >= b && start < e) ? start : (start && start >= e ? e : b);
        for (uint8_t* q = s; q < e; ++q) {
            size_t k = 0;
            for (; k < pat.size(); ++k) if (pat[k] >= 0 && q[k] != pat[k]) break;
            if (k == pat.size()) return q;
        }
    }
    return nullptr;
}

// ------------------------------------------------------------------ hooks outside Game.exe
// The game's Steam DRM checks Game.exe's own code and import table while it runs (a check about 90 s in
// reads hashed ranges and crashes when they changed). So nothing in Game.exe's image is ever changed:
// system functions are hooked inside the system DLLs themselves, which the DRM does not look at.
static bool InGameImage(void* p) {
    auto base = (uint8_t*)GetModuleHandleW(nullptr);
    auto nt = (IMAGE_NT_HEADERS*)(base + ((IMAGE_DOS_HEADER*)base)->e_lfanew);
    return (uint8_t*)p >= base && (uint8_t*)p < base + nt->OptionalHeader.SizeOfImage;
}

bool InGameCode(void* p) { return InGameImage(p); }

static bool MhReady() {
    static int state = 0;   // 0 not tried, 1 ok, -1 failed
    if (!state) state = MH_Initialize() == MH_OK ? 1 : -1;
    return state > 0;
}

bool CodeHook(void* target, void* detour, void** orig, const char* what) {
    if (!target || !MhReady()) return false;
    if (InGameImage(target)) { Log("Refusing to hook %s inside Game.exe", what); return false; }
    MH_STATUS st = MH_CreateHook(target, detour, orig);
    if (st == MH_ERROR_ALREADY_CREATED) return true;
    if (st == MH_OK) st = MH_EnableHook(target);
    if (st != MH_OK) { Log("Could not hook %s (%s)", what, MH_StatusToString(st)); return false; }
    return true;
}

bool ApiHook(const wchar_t* dll, const char* func, void* detour, void** orig) {
    HMODULE m = GetModuleHandleW(dll);
    if (!m) m = LoadLibraryW(dll);
    void* p = m ? (void*)GetProcAddress(m, func) : nullptr;
    if (!p) { Log("%ls!%s not found", dll, func); return false; }
    return CodeHook(p, detour, orig, func);
}

bool ApiUnhook(const wchar_t* dll, const char* func) {
    HMODULE m = GetModuleHandleW(dll);
    void* p = m ? (void*)GetProcAddress(m, func) : nullptr;
    return p && MH_DisableHook(p) == MH_OK;
}
