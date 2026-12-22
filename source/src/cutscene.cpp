// Knowing when a story cutscene has the camera, for "Lock FOV in cutscenes".
//
// Two things in GameLogic.dll are read, nothing in Game.exe is touched:
//  - its CutscenePlayer objects (class factory at 0x10120f70, constructor 0x10120fc0, vtable 0x1047b8c4). Each
//    runs a small state machine; its state is a byte in a 12-byte record, inside the object (+0x10, when +0x0e
//    is 1) or in an array at [+0x10] indexed by +0x0f; state 3 is playing. Bit 0 of +0x30 marks a cutscene that
//    takes the camera (the player then tells the camera manager, event 0xa7c97dfd). The objects are found as
//    they receive their first event (handler 0x10124210) and forgotten when destroyed (0x10121640);
//  - the camera manager (vtable 0x1047cd7c, found through its event handler 0x101877d0): the kind of camera
//    in control, +0x3f8, is 2 while the cinematic camera drives the view.
// A cutscene is on when both say so.
#include "common.h"
#include "MinHook.h"

static uint8_t* s_gl = nullptr;
static inline uint8_t* GL(uint32_t va) { return s_gl + (va - 0x10000000u); }

static const int kMax = 48;
static void* volatile s_obj[kMax];
static uint8_t s_lastState[kMax], s_lastFlags[kMax], s_lastFlags2[kMax];
static volatile LONG s_active = 0;             // players currently in a playing state (updated once per frame)
static volatile LONG s_known = 0;

static bool Readable(const void* p, size_t n) {
    MEMORY_BASIC_INFORMATION mbi;
    if (!p || !VirtualQuery(p, &mbi, sizeof(mbi)) || mbi.State != MEM_COMMIT) return false;
    if (mbi.Protect & (PAGE_NOACCESS | PAGE_GUARD)) return false;
    return (const uint8_t*)p + n <= (const uint8_t*)mbi.BaseAddress + mbi.RegionSize;
}

static void Remember(void* o) {
    for (int i = 0; i < kMax; ++i) if (s_obj[i] == o) return;
    for (int i = 0; i < kMax; ++i)
        if (InterlockedCompareExchangePointer((void* volatile*)&s_obj[i], o, nullptr) == nullptr) {
            s_lastState[i] = 0xff; s_lastFlags[i] = 0; s_lastFlags2[i] = 0;
            InterlockedIncrement(&s_known);
            return;
        }
}
static void Forget(void* o) {
    for (int i = 0; i < kMax; ++i)
        if (s_obj[i] == o && InterlockedCompareExchangePointer((void* volatile*)&s_obj[i], nullptr, o) == o && g_cfg.dbgCutsceneProbe) {
            static int n = 0;
            if (++n <= 200) Log("Cutscene player %p gone", o);
        }
}

// -1 when the object is gone or not a CutscenePlayer any more
static int StateOf(void* obj, uint8_t* flags, uint8_t* flags2, uint32_t* takes) {
    alignas(4) uint8_t o[0xd0], st[12];
    if (!SafeCopy(o, obj, sizeof(o)) || *(uint32_t*)o != (uint32_t)(uintptr_t)GL(0x1047b8c4)) return -1;
    if (o[0xe] == 1) memcpy(st, o + 0x10, 12);
    else if (!SafeCopy(st, *(uint8_t**)(o + 0x10) + o[0xf] * 12, 12)) return -1;
    *flags = o[0xc8]; *flags2 = o[0xc9]; *takes = *(uint32_t*)(o + 0x30) & 1;
    return st[1];
}

typedef int (__fastcall* Event_t)(void* self, void* edx, uint32_t ev, void* data);
typedef void* (__fastcall* Dtor_t)(void* self, void* edx, int flags);
static Event_t o_Event;
static Dtor_t o_Dtor;
static int __fastcall Hk_Event(void* self, void* edx, uint32_t ev, void* data) {
    Remember(self);
    return o_Event(self, edx, ev, data);
}
static void* __fastcall Hk_Dtor(void* self, void* edx, int flags) {
    Forget(self);
    return o_Dtor(self, edx, flags);
}

// The camera manager (GameLogic CameraManager, vtable 0x1047cd7c, events 0x101877d0). With dbgCutsceneProbe its
// fields that change rarely are logged, with how often four of its functions run.
static void* volatile s_cm = nullptr;
static Event_t o_CmEvent;
static int __fastcall Hk_CmEvent(void* self, void* edx, uint32_t ev, void* data) {
    s_cm = self;
    SavesLogicTick();
    return o_CmEvent(self, edx, ev, data);
}
extern "C" { volatile LONG g_cmCalls[4]; void* g_cmOrig[4]; void AsmrCmThunk0(); void AsmrCmThunk1(); void AsmrCmThunk2(); void AsmrCmThunk3(); }
__asm__(".intel_syntax noprefix\n.text\n"
        ".globl _AsmrCmThunk0\n_AsmrCmThunk0:\n lock inc dword ptr [_g_cmCalls]\n jmp dword ptr [_g_cmOrig]\n"
        ".globl _AsmrCmThunk1\n_AsmrCmThunk1:\n lock inc dword ptr [_g_cmCalls+4]\n jmp dword ptr [_g_cmOrig+4]\n"
        ".globl _AsmrCmThunk2\n_AsmrCmThunk2:\n lock inc dword ptr [_g_cmCalls+8]\n jmp dword ptr [_g_cmOrig+8]\n"
        ".globl _AsmrCmThunk3\n_AsmrCmThunk3:\n lock inc dword ptr [_g_cmCalls+12]\n jmp dword ptr [_g_cmOrig+12]\n"
        ".att_syntax prefix\n");
static int s_cmRegion[3];
static const int kCmSize = 0x12e0;
static uint32_t s_cmShadow[kCmSize / 4];
static uint8_t s_cmChanges[kCmSize / 4];
static void* s_cmSeen = nullptr;
static void CmProbe() {
    void* cm = s_cm;
    if (!cm || !Readable(cm, kCmSize) || *(uint32_t*)cm != (uint32_t)(uintptr_t)GL(0x1047cd7c)) return;
    const uint32_t* d = (const uint32_t*)cm;
    static int logs = 0;
    if (cm != s_cmSeen) {
        memcpy(s_cmShadow, d, kCmSize); memset(s_cmChanges, 0, sizeof(s_cmChanges));
        s_cmSeen = cm; Log("Camera manager %p", cm);
        return;
    }
    for (int i = 1; i < kCmSize / 4; ++i) {
        if (d[i] == s_cmShadow[i]) continue;
        int off = i * 4;
        ++s_cmRegion[off >= 0x1c && off < 0x88 ? 0 : off >= 0x1024 && off < 0x1054 ? 1 : 2];
        if (s_cmChanges[i] < 255) ++s_cmChanges[i];
        if (s_cmChanges[i] <= 8 && logs < 3000) { ++logs; Log("CM +%03X %08X -> %08X (#%d)", i * 4, s_cmShadow[i], d[i], s_cmChanges[i]); }
        s_cmShadow[i] = d[i];
    }
}

static bool Expect(uint32_t va, const uint8_t* b, int n) { return !memcmp(GL(va), b, n); }

// The loading screen (GameLogic HUDLoadingScreen: factory 0x1014c700, constructor 0x1014c750, vtable 0x1047c044,
// events 0x10150820, destructor 0x1014cb40). Its objects are found as they receive events and forgotten when
// destroyed. [Debug] dbgLoadProbe=1 logs the events they receive and which of their fields change.
static const int kLsMax = 8, kLsSize = 0x828;
static void* volatile s_ls[kLsMax];
static uint32_t* s_lsShadow[kLsMax];
static uint8_t* s_lsChanges[kLsMax];
static Event_t o_LsEvent;
static Dtor_t o_LsDtor;
static int s_lsLogs = 0;
static int __fastcall Hk_LsEvent(void* self, void* edx, uint32_t ev, void* data) {
    SavesLogicTick();
    bool known = false;
    for (int i = 0; i < kLsMax; ++i) if (s_ls[i] == self) { known = true; break; }
    if (!known)
        for (int i = 0; i < kLsMax; ++i)
            if (InterlockedCompareExchangePointer((void* volatile*)&s_ls[i], self, nullptr) == nullptr) {
                if (g_cfg.dbgLoadProbe) Log("Loading screen %p found", self);
                break;
            }
    if (g_cfg.dbgLoadProbe && s_lsLogs < 1500) { ++s_lsLogs; Log("Loading screen %p event %08lX", self, (unsigned long)ev); }
    return o_LsEvent(self, edx, ev, data);
}
static void* __fastcall Hk_LsDtor(void* self, void* edx, int flags) {
    for (int i = 0; i < kLsMax; ++i)
        if (s_ls[i] == self && InterlockedCompareExchangePointer((void* volatile*)&s_ls[i], nullptr, self) == self) {
            if (g_cfg.dbgLoadProbe) Log("Loading screen %p gone", self);
            if (s_lsShadow[i]) { free(s_lsShadow[i]); s_lsShadow[i] = nullptr; }
        }
    return o_LsDtor(self, edx, flags);
}
// Is a loading screen up: its state (the byte at +0x11 of its state record, as for the cutscene player) is
// 2 when a load starts, 3 while loading and on "Press Start", 4 while it closes; its screen element (+0x64)
// is valid only while it is shown (recorded with dbgLoadProbe when continuing a game).
bool LoadingScreenUp() {
    if (!s_gl) return false;
    for (int i = 0; i < kLsMax; ++i) {
        alignas(4) uint8_t o[0x70];
        if (!s_ls[i] || !SafeCopy(o, (const void*)s_ls[i], sizeof(o)) || *(const uint32_t*)o != (uint32_t)(uintptr_t)GL(0x1047c044)) continue;
        uint8_t st = o[0xe] == 1 ? o[0x11] : 0xff;
        if (st >= 2 && st <= 4 && *(const uint32_t*)(o + 0x64) != 0xffffffffu) return true;
    }
    return false;
}

static void LoadProbe() {
    for (int i = 0; i < kLsMax; ++i) {
        void* o = s_ls[i];
        if (!o || !Readable(o, kLsSize) || *(uint32_t*)o != (uint32_t)(uintptr_t)GL(0x1047c044)) continue;
        const uint32_t* d = (const uint32_t*)o;
        if (!s_lsShadow[i]) {
            s_lsShadow[i] = (uint32_t*)malloc(kLsSize); s_lsChanges[i] = (uint8_t*)calloc(kLsSize / 4, 1);
            if (!s_lsShadow[i] || !s_lsChanges[i]) return;
            memcpy(s_lsShadow[i], d, kLsSize);
            continue;
        }
        for (int k = 1; k < kLsSize / 4; ++k) {
            if (d[k] == s_lsShadow[i][k]) continue;
            if (s_lsChanges[i][k] < 255) ++s_lsChanges[i][k];
            if (s_lsChanges[i][k] <= 6 && s_lsLogs < 4000) { ++s_lsLogs; Log("LS %p +%03X %08X -> %08X (#%d)", o, k * 4, s_lsShadow[i][k], d[k], s_lsChanges[i][k]); }
            s_lsShadow[i][k] = d[k];
        }
    }
}

void CutsceneInstall(HMODULE gameLogic) {
    if (s_gl || !gameLogic) return;
    s_gl = (uint8_t*)gameLogic;
    static const uint8_t ev[] = {0x55, 0x8B, 0xEC, 0x83, 0xE4, 0xF8, 0x51, 0x8B, 0x45, 0x08, 0x53};
    static const uint8_t dt[] = {0x56, 0x8B, 0xF1, 0xE8};
    static const uint8_t vt[] = {0x40, 0x16, 0x12, 0x10};   // vtable[0] = 0x10121640 (before relocation)
    // the vtable holds relocated addresses: compare the low half only
    bool known = Expect(0x10124210, ev, sizeof(ev)) && Expect(0x10121640, dt, sizeof(dt)) &&
                 *(uint16_t*)GL(0x1047b8c4) == *(const uint16_t*)vt;
    if (!known) { Log("Cutscene detection: this GameLogic.dll is not the known version"); return; }
    bool ok = CodeHook(GL(0x10124210), (void*)&Hk_Event, (void**)&o_Event, "cutscene player events") &&
              CodeHook(GL(0x10121640), (void*)&Hk_Dtor, (void**)&o_Dtor, "cutscene player end");
    static const uint8_t cmev[] = {0x55, 0x8B, 0xEC, 0x83, 0xE4, 0xF8, 0x83, 0xEC, 0x0C, 0x8B, 0x45, 0x08};
    ok = ok && Expect(0x101877d0, cmev, sizeof(cmev)) &&
         CodeHook(GL(0x101877d0), (void*)&Hk_CmEvent, (void**)&o_CmEvent, "camera manager events");
    if (ok && g_cfg.dbgCutsceneProbe) {
        CodeHook(GL(0x10186460), (void*)&AsmrCmThunk0, &g_cmOrig[0], "camera manager 9 (probe)");
        CodeHook(GL(0x10186180), (void*)&AsmrCmThunk1, &g_cmOrig[1], "camera manager 1 (probe)");
        CodeHook(GL(0x10186ee0), (void*)&AsmrCmThunk2, &g_cmOrig[2], "camera manager 11 (probe)");
        CodeHook(GL(0x10186ac0), (void*)&AsmrCmThunk3, &g_cmOrig[3], "camera manager 10 (probe)");
    }
    Log(ok ? "Cutscene detection ready" : "Cutscene detection: hooking failed");
    static const uint8_t lsev[] = {0x8B, 0x44, 0x24, 0x04, 0x83, 0xEC, 0x34};
    static const uint8_t lsdt[] = {0x56, 0x8B, 0xF1, 0x8B, 0xC6, 0xE8};
    bool ls = Expect(0x10150820, lsev, sizeof(lsev)) && Expect(0x1014cb40, lsdt, sizeof(lsdt)) &&
              CodeHook(GL(0x10150820), (void*)&Hk_LsEvent, (void**)&o_LsEvent, "loading screen events") &&
              CodeHook(GL(0x1014cb40), (void*)&Hk_LsDtor, (void**)&o_LsDtor, "loading screen end");
    Log(ls ? "Loading screen detection ready" : "Loading screen detection: not available");
}

// Once per frame: is a cutscene that drives the camera playing.
void CutsceneFrame() {
    if (!s_gl) return;
    if (g_cfg.dbgCutsceneProbe) CmProbe();
    if (g_cfg.dbgLoadProbe) LoadProbe();
    LONG players = 0;
    for (int i = 0; i < kMax; ++i) {
        void* o = s_obj[i];
        if (!o) continue;
        uint8_t f = 0, f2 = 0; uint32_t takes = 0;
        int s = StateOf(o, &f, &f2, &takes);
        if (s < 0) { Forget(o); continue; }
        // playing (state 3) a cutscene that takes the camera (+0x30 bit 0: the player tells the camera manager,
        // event 0xa7c97dfd, when it starts); scenery animations that play during gameplay leave that bit clear
        if (s == 3 && takes) ++players;
        if (g_cfg.dbgCutsceneProbe && (s != s_lastState[i] || f != s_lastFlags[i] || f2 != s_lastFlags2[i])) {
            static int n = 0;
            const uint8_t* ob = (const uint8_t*)o;
            const uint8_t* tp = *(uint8_t* const*)(ob + 4);
            uint32_t t60 = 0, t88 = 0, t1c = 0, t18 = 0;
            if (Readable(tp, 0x90)) { t18 = *(const uint32_t*)(tp + 0x18); t1c = *(const uint32_t*)(tp + 0x1c); t60 = *(const uint32_t*)(tp + 0x60); t88 = *(const uint32_t*)(tp + 0x88); }
            if (++n <= 400) Log("Cutscene player %p: state %d, flags %02X %02X, +30 %08X +b8 %08X +bc %08X, data %08X %08X %08X %08X (world FOV in use %.1f)",
                                o, s, f, f2, *(const uint32_t*)(ob + 0x30), *(const uint32_t*)(ob + 0xb8), *(const uint32_t*)(ob + 0xbc), t18, t1c, t60, t88, FovLastOut());
        }
        s_lastState[i] = (uint8_t)s; s_lastFlags[i] = f; s_lastFlags2[i] = f2;
    }
    // The camera manager's current camera request (+0x3d0, its kind at +0x3f8): kind 2 while the cinematic
    // camera is in control (story cutscenes and the scripted walks that go with them), 0 for the gameplay
    // cameras, 3 before a level has a camera.
    int camKind = -1;
    void* cm = s_cm;
    uint32_t cmVt = 0, cmKind = 0;
    if (cm && SafeCopy(&cmVt, cm, 4) && cmVt == (uint32_t)(uintptr_t)GL(0x1047cd7c) && SafeCopy(&cmKind, (const uint8_t*)cm + 0x3f8, 4)) camKind = (int)cmKind;
    LONG active = players > 0 && camKind == 2;
    if (g_cfg.dbgCutsceneProbe) {
        static int lastKind = -2;
        if (camKind != lastKind) { Log("Camera kind %d (camera %08X)", camKind, cm ? *(const uint32_t*)((const uint8_t*)cm + 0x3d0) : 0); lastKind = camKind; }
    }
    if (g_cfg.dbgCutsceneProbe) {
        static DWORD last = 0; static int frames = 0; ++frames;
        DWORD now = GetTickCount();
        if (now - last >= 1000) {
            int p3 = 0;
            for (int i = 0; i < kMax; ++i) if (s_obj[i] && s_lastState[i] == 3) ++p3;
            static int n = 0;
            if (++n <= 1500)
                Log("Probe: frames %d, CM calls %ld %ld %ld %ld, CM changes %d %d %d, players in 3: %d, FOV in %.2f out %.2f",
                    frames, g_cmCalls[0], g_cmCalls[1], g_cmCalls[2], g_cmCalls[3], s_cmRegion[0], s_cmRegion[1], s_cmRegion[2], p3, FovLastIn(), FovLastOut());
            for (int i = 0; i < 4; ++i) g_cmCalls[i] = 0;
            s_cmRegion[0] = s_cmRegion[1] = s_cmRegion[2] = 0; frames = 0; last = now;
        }
    }
    if (active != s_active) {
        static int n = 0;
        if (++n <= 200) Log(active ? "Cutscene camera in control" : "Gameplay camera in control");
        s_active = active;
    }
}

bool CutsceneActive() { return s_active > 0; }
