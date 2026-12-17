// Saves (1.10): save right where you are, and choose whether CONTINUE loads the game's own autosave or your save.
//
// The game keeps one save, asm_save.fpop, written by its SaveGameManager (GameLogic.dll) whenever something asks
// for a save: checkpoints and the like call GameLogic 0x1007abb0, the manager's event handler (0x10160d00) takes
// the request (event 0x63f3d76a, the engine's hash of "Save") and its save state writes the file through the
// engine (0x101bd780). The file holds the story's progress, not where Spider-Man stands: the game always starts
// you at the checkpoint the progress names. It is read each time the main menu comes up (event 0x139309a9,
// "Load", asked for by GameLogic 0x10402300 from 0x10403010) the first time the main menu comes up; CONTINUE
// plays from what was read, and QUIT TO MAIN MENU saves and keeps the progress as it is; RESTART goes back to the
// checkpoint without reading anything. NEW GAME clears the progress (event 0xbc0c941a, "SaveGameReset").
//
// Your save is the same save under a second name, asm_slot.fpop, written by the game itself: for the time the
// manager writes it (or reads it, for CONTINUE), the name GameLogic gives the engine (14 bytes of its data at
// 0x1047d62c, read in four places) says asm_slot.fpop instead of asm_save.fpop. So it goes wherever the game keeps
// its save (Steam's folder for the game, Steam Cloud included), in the game's own format.
// Choosing your save while the main menu is up reads it there (the same request the main menu makes when it first
// comes up), so CONTINUE plays from it; choosing the autosave again reads the game's own file back.
// Where you stood is kept beside it in ASMReborn\saves\yoursave.txt: Spider-Man's place and facing, as the
// engine gives them ([0x104e2420]+0x38 for the player, whose handle GameLogic keeps at 0x104f7af8). When play
// starts from your save and the loading screen is gone, Spider-Man is moved there with the game's own
// "TeleportHero" event (0xde9bd958, which the game's scripts use the same way), if the game put him within 300 m
// of it (so another mode's map never gets it). If he then drops far below that spot (the ground there not
// loaded), he goes back to where the game had put him.
//
// Everything runs on GameLogic's own thread (from the camera manager's and the loading screen's events, which
// come every frame); nothing in Game.exe is touched.
#include "common.h"
#include "MinHook.h"
#include <math.h>
#include <string>

static uint8_t* s_gl = nullptr;
static inline uint8_t* GL(uint32_t va) { return s_gl + (va - 0x10000000u); }
static inline uint8_t* Table(uint32_t va) { return *(uint8_t**)GL(va); }

static bool Readable(const void* p, size_t n) {
    MEMORY_BASIC_INFORMATION mbi;
    if (!p || !VirtualQuery(p, &mbi, sizeof(mbi)) || mbi.State != MEM_COMMIT) return false;
    if (mbi.Protect & (PAGE_NOACCESS | PAGE_GUARD)) return false;
    return (const uint8_t*)p + n <= (const uint8_t*)mbi.BaseAddress + mbi.RegionSize;
}
static bool Expect(uint32_t va, const uint8_t* b, int n) { return !memcmp(GL(va), b, n); }

static const uint32_t kUi = 0x104e2420, kEv = 0x104e2434, kFiles = 0x104e2440;
static const uint32_t kName = 0x1047d62c;         // "asm_save.fpop"
static const uint32_t kEvSave = 0x63f3d76a, kEvLoad = 0x139309a9, kEvTeleport = 0xde9bd958, kEvReset = 0xbc0c941a, kEvReset2 = 0x4110ea6f;
static const char kGameName[] = "asm_save.fpop";
// your save's name (with dbgSaveProbe a test name, so tests leave the player's own save alone)
static const char* SlotName() { return g_cfg.dbgSaveProbe ? "asm_test.fpop" : "asm_slot.fpop"; }

typedef int (__fastcall* Event_t)(void* self, void* edx, uint32_t ev, void* data);
typedef void (__fastcall* Write_t)(void* self, void* edx, int arg);
typedef char (__cdecl* ReqSave_t)(int obj);
typedef char (__fastcall* ReqLoad_t)(int obj);
typedef int (__cdecl* Lookup_t)(uint32_t handle, int zero);
typedef int (__cdecl* Player_t)();
typedef void (__cdecl* Xform_t)(int h, int zero, float* r0, float* r1, float* r2, float* pos);
typedef void (__cdecl* Post_t)(int dest, int zero, uint32_t ev, void* msg, int size, int when);
typedef int (__cdecl* Count_t)();
typedef const char* (__cdecl* FileName_t)(int i);

static Event_t o_MgrEvent;
static Write_t o_Write;
static ReqLoad_t o_ReqLoad;
static void* volatile s_mgr = nullptr;
static void* volatile s_menu;           // the main menu (HUDMainMenu, vtable 0x1048386c) while it exists
static Event_t o_MenuEvent;
typedef void* (__fastcall* Dtor_t)(void* self, void* edx, int flags);
static Dtor_t o_MenuDtor;

static int GameObj() { return ((Lookup_t)*(void**)(Table(kUi) + 0x4))(0x80000001, 0); }
static int Player() { return ((Player_t)GL(0x100088c0))(); }
// Spider-Man's place and facing as a 4x4 matrix (rows: three axes, then the place), the way TeleportHero takes it
static bool PlayerMatrix(float m[16]) {
    int p = Player();
    if (p == -1) return false;
    memset(m, 0, 64); m[15] = 1.f;
    ((Xform_t)*(void**)(Table(kUi) + 0x38))(p, 0, m, m + 4, m + 8, m + 12);
    for (int i = 0; i < 16; ++i) if (!isfinite(m[i])) return false;
    return true;
}
static void Teleport(const float m[16]) {
    int p = Player();
    if (p == -1) return;
    float msg[16]; memcpy(msg, m, 64);
    ((Post_t)*(void**)(Table(kEv) + 0x24))(p, 0, kEvTeleport, msg, 0x40, -1);
}

// A state record of the engine's state machines (GameLogic 0x101c77c0 and its neighbours): 12 bytes, inside the
// object at +0x10 when +0x0e is 1, otherwise in an array at [+0x10] indexed by +0x0f. byte 0 state, byte 1 next
// state, +4 the sub-machine, +8 a value the manager checks.
static const uint8_t* Rec(const void* o) {
    const uint8_t* b = (const uint8_t*)o;
    if (!Readable(b, 0x18)) return nullptr;
    if (b[0xe] == 1) return b + 0x10;
    const uint8_t* arr = *(const uint8_t* const*)(b + 0x10);
    const uint8_t* r = arr + b[0xf] * 12;
    return Readable(r, 12) ? r : nullptr;
}
// The manager takes a request only when this holds (as its handlers 0x10160ad0 / 0x10160c10 check).
static bool MgrIdle() {
    void* m = s_mgr;
    const uint8_t* r = m ? Rec(m) : nullptr;
    if (!r) return false;
    if (r[0] != 0xff) return false;
    const void* sub = *(void* const*)(r + 4);
    if (!sub) return true;
    const uint8_t* rs = Rec(sub);
    if (!rs) return false;
    return rs[1] == 0xff && *(const uint32_t*)(rs + 8) == 0;
}

static bool SetName(bool slot) {
    char* p = (char*)GL(kName);
    const char* want = slot ? SlotName() : kGameName;
    if (!memcmp(p, want, 14)) return true;
    DWORD old;
    if (!VirtualProtect(p, 14, PAGE_READWRITE, &old)) return false;
    memcpy(p, want, 14);
    VirtualProtect(p, 14, old, &old);
    if (g_cfg.dbgSaveProbe) Log("Saves: file name now %s", want);
    return true;
}
// does the game's storage hold your save (the engine's list of the game's files, as 0x101bc440 looks)
static bool SlotInStorage() {
    int n = ((Count_t)*(void**)(Table(kFiles) + 0xc))();
    for (int i = 0; i < n && i < 64; ++i) {
        const char* f = ((FileName_t)*(void**)(Table(kFiles) + 0x10))(i);
        if (f && !_stricmp(f, SlotName())) return true;
    }
    return false;
}

// ------------------------------------------------------------------ your save's spot (ASMReborn\saves\yoursave.txt)
struct Spot { bool valid = false, hasPlace = false; float m[16] = {}; char when[32] = ""; };
static Spot s_spot;
static std::wstring SpotPath() { return g_modDir + (g_cfg.dbgSaveProbe ? L"saves\\test-yoursave.txt" : L"saves\\yoursave.txt"); }
static void SpotLoad() {
    s_spot = Spot();
    FILE* f = _wfopen(SpotPath().c_str(), L"r");
    if (!f) return;
    char line[512];
    while (fgets(line, sizeof(line), f)) {
        if (!strncmp(line, "saved=", 6)) { snprintf(s_spot.when, sizeof(s_spot.when), "%s", line + 6); s_spot.when[strcspn(s_spot.when, "\r\n")] = 0; s_spot.valid = true; }
        if (!strncmp(line, "place=", 6)) {
            float* m = s_spot.m;
            int n = sscanf(line + 6, "%f %f %f %f %f %f %f %f %f %f %f %f %f %f %f %f", m, m + 1, m + 2, m + 3, m + 4, m + 5, m + 6, m + 7,
                           m + 8, m + 9, m + 10, m + 11, m + 12, m + 13, m + 14, m + 15);
            s_spot.hasPlace = n == 16;
        }
    }
    fclose(f);
}
static void SpotSave(const float* m) {
    CreateDirectoryW((g_modDir + L"saves").c_str(), nullptr);
    SYSTEMTIME t; GetLocalTime(&t);
    Spot s; s.valid = true;
    snprintf(s.when, sizeof(s.when), "%04d-%02d-%02d %02d:%02d", t.wYear, t.wMonth, t.wDay, t.wHour, t.wMinute);
    if (m) { memcpy(s.m, m, 64); s.hasPlace = true; }
    std::wstring path = SpotPath(), tmp = path + L".tmp";
    FILE* f = _wfopen(tmp.c_str(), L"w");
    if (!f) return;
    fprintf(f, "; The ASMReborn save's details. The save itself is the game's asm_slot.fpop, beside asm_save.fpop.\nsaved=%s\n", s.when);
    if (m) {
        fprintf(f, "place=");
        for (int i = 0; i < 16; ++i) fprintf(f, "%.6g%s", m[i], i < 15 ? " " : "\n");
    }
    bool ok = fclose(f) == 0;
    if (ok && MoveFileExW(tmp.c_str(), path.c_str(), MOVEFILE_REPLACE_EXISTING)) s_spot = s;
    else DeleteFileW(tmp.c_str());
}

// ------------------------------------------------------------------ state shared with the menu (render thread)
static volatile LONG s_wantSave = 0;      // the menu or the key asked for a save
static volatile LONG s_fromSlot = 0;      // the next CONTINUE plays from your save (chosen in the menu)
static int s_progress = 0;                // what the game last read: 0 its autosave, 1 your save
static volatile LONG s_slotKnown = -1;    // your save is in the game's storage: -1 not looked yet, 0 no, 1 yes
static volatile LONG s_inGame = 0;        // Spider-Man is in the world and no loading screen is up
static char s_status[160] = "";
static DWORD s_statusTick = 0;
static void Status(const char* msg, bool note) {
    snprintf(s_status, sizeof(s_status), "%s", msg);
    s_statusTick = GetTickCount();
    Log("Saves: %s", msg);
    if (note) MenuNote(msg);
}

// ------------------------------------------------------------------ the work, on GameLogic's thread
enum { kIdle, kSaving, kLoading };
static int s_busy = kIdle;
static bool s_loadSlot = false;           // the load running reads your save
static DWORD s_busySince = 0;
static bool s_sawBusy = false;
static float s_saveM[16]; static bool s_saveHasM = false;
// the move to your spot after CONTINUE: 1 waiting for the world, 2 moved (watching), 0 nothing
static int s_tp = 0;
static DWORD s_tpTick = 0, s_tpSeen = 0;
static float s_tpFrom[16];
static int s_upAxis = 1;

static void Finish(bool ok) {
    if (s_busy == kSaving) {
        SetName(false);
        if (ok) {
            SpotSave(s_saveHasM ? s_saveM : nullptr);
            InterlockedExchange(&s_slotKnown, 1);
            Status(s_saveHasM ? "Game saved: your save, right where you are" : "Game saved: your save", true);
        } else Status("The game didn't save (try again in a moment)", true);
    } else if (s_busy == kLoading) {
        SetName(false);
        if (ok) {
            s_progress = s_loadSlot ? 1 : 0;
            Log("Saves: read %s", s_loadSlot ? "your save" : "the game's autosave");
            s_tp = 0;
            if (s_loadSlot && s_spot.hasPlace && g_cfg.saveSpot) { s_tp = 1; s_tpTick = GetTickCount(); s_tpSeen = 0; }
            if (s_loadSlot) Status("Your save is loaded: CONTINUE plays from it", true);
        } else Status("The save couldn't be read", true);
    }
    s_busy = kIdle;
}

static void TeleportTick() {
    DWORD now = GetTickCount();
    if (s_tp == 1) {
        if (Player() == -1 || s_menu || LoadingScreenUp() || CutsceneActive()) { s_tpSeen = 0; return; }
        if (!s_tpSeen) { s_tpSeen = now; return; }
        if (now - s_tpSeen < 500) return;
        if (!PlayerMatrix(s_tpFrom)) return;
        // the world's up: the axis Spider-Man's standing frame (its second row) points along
        const float* up = s_spot.m + 4;
        s_upAxis = fabsf(up[1]) >= fabsf(up[2]) ? (fabsf(up[1]) >= fabsf(up[0]) ? 1 : 0) : (fabsf(up[2]) >= fabsf(up[0]) ? 2 : 0);
        float d[3] = {s_spot.m[12] - s_tpFrom[12], s_spot.m[13] - s_tpFrom[13], s_spot.m[14] - s_tpFrom[14]};
        float dist = sqrtf(d[0] * d[0] + d[1] * d[1] + d[2] * d[2]);
        if (dist > 300.f) {
            Log("Saves: the game put Spider-Man %.0f m from your spot: not moving him (another place or mode)", dist);
            s_tp = 0;
            return;
        }
        Log("Saves: moving Spider-Man %.1f m from where the game put him (%.2f %.2f %.2f) to your spot (%.2f %.2f %.2f)",
            dist, s_tpFrom[12], s_tpFrom[13], s_tpFrom[14], s_spot.m[12], s_spot.m[13], s_spot.m[14]);
        Teleport(s_spot.m);
        s_tp = 2; s_tpTick = now;
        return;
    }
    if (s_tp == 2) {
        float m[16];
        if (!PlayerMatrix(m)) return;
        DWORD age = now - s_tpTick;
        float drop = s_spot.m[12 + s_upAxis] - m[12 + s_upAxis];
        if (drop > 20.f) {
            Log("Saves: Spider-Man fell %.1f m below your spot: back to the checkpoint", drop);
            Teleport(s_tpFrom);
            Status("Your spot couldn't be reached: you're where the game put you", true);
            s_tp = 0;
            return;
        }
        static bool told = false;
        if (age < 1000) told = false;
        else if (!told) {
            told = true;
            float d[3] = {s_spot.m[12] - m[12], s_spot.m[13] - m[13], s_spot.m[14] - m[14]};
            Log("Saves: 1 s after the move, %.2f m from your spot", sqrtf(d[0] * d[0] + d[1] * d[1] + d[2] * d[2]));
        }
        if (age > 5000) { s_tp = 0; Status("Your save loaded, right where you saved", true); }
    }
}

void SavesLogicTick() {
    if (!s_gl) return;
    // the camera manager's and the loading screen's events come several times a frame: a look every 10 ms is plenty
    static DWORD lastLook = 0, lastRun = 0;
    DWORD now = GetTickCount();
    if (now - lastRun < 10 && !s_wantSave) return;
    lastRun = now;
    int player = Player();
    bool inGame = player != -1 && !s_menu && !LoadingScreenUp();
    InterlockedExchange(&s_inGame, inGame ? 1 : 0);
    // play started from what the main menu read: from then on the progress is the game's own again (it saves it
    // as you go and when you quit to the main menu), so the choice has been used
    static bool wasPlaying = false;
    bool playing = player != -1 && !s_menu;
    if (playing && !wasPlaying && s_progress == 1) {
        s_progress = 0;
        InterlockedExchange(&s_fromSlot, 0);
        Log("Saves: playing from your save");
    }
    wasPlaying = playing;
    if (now - lastLook > 3000 || s_slotKnown < 0) { lastLook = now; InterlockedExchange(&s_slotKnown, SlotInStorage() ? 1 : 0); }
    if (s_tp) TeleportTick();
    if (g_cfg.dbgSaveProbe) {
        static int lastP = -2; static void* lastM = (void*)1;
        static int lastL = -1;
        int p = Player(), l = LoadingScreenUp() ? 1 : 0;
        if ((p != -1) != (lastP != -1) || s_menu != lastM || l != lastL) { Log("Saves probe: player %08X, main menu %p, loading %d", p, s_menu, l); lastP = p; lastM = s_menu; lastL = l; }
    }
    if (s_busy) {
        bool idle = MgrIdle();
        if (!idle) s_sawBusy = true;
        DWORD age = now - s_busySince;
        if (s_sawBusy && idle) Finish(true);
        else if (!s_sawBusy && age > 1500) Finish(false);        // never taken: the name goes back at once
        else if (age > 20000) Finish(false);
        return;
    }
    // in the main menu, the progress follows the choice: your save, or the game's autosave back
    // (once the main menu has been up for 1.5 s, so it has finished setting itself up)
    static void* menuSeen = nullptr; static DWORD menuSince = 0;
    if (s_menu != menuSeen) { menuSeen = s_menu; menuSince = now; }
    bool atMenu = s_menu && player == -1 && now - menuSince > 1500;
    int want = s_fromSlot && s_slotKnown == 1 ? 1 : 0;
    if (atMenu && want != s_progress && s_mgr && MgrIdle()) {
        static DWORD lastTry = 0;
        if (now - lastTry > 3000) {
            lastTry = now;
            if (!want || SetName(true)) {
                char ok = o_ReqLoad(GameObj());
                if (!ok) { SetName(false); Log("Saves: the main menu's read was refused"); }
                else { s_busy = kLoading; s_loadSlot = want != 0; s_busySince = now; s_sawBusy = !MgrIdle(); Log("Saves: reading %s for CONTINUE", want ? "your save" : "the game's autosave"); }
                return;
            }
        }
    }
    if (!InterlockedExchange(&s_wantSave, 0)) return;
    if (!inGame || CutsceneActive()) { Status("Saving works while you play (not in menus, loading or cutscenes)", true); return; }
    if (!s_mgr || !MgrIdle()) { Status("The game is saving: try again in a moment", true); return; }
    s_saveHasM = g_cfg.saveSpot && PlayerMatrix(s_saveM);
    if (!SetName(true)) { Status("Couldn't save (the save's name can't be changed)", true); return; }
    char ok = ((ReqSave_t)GL(0x1007abb0))(GameObj());
    if (!ok) { SetName(false); Status("The game can't save right now", true); return; }
    s_busy = kSaving; s_busySince = now; s_sawBusy = false;
}

// ------------------------------------------------------------------ hooks
static int __fastcall Hk_MgrEvent(void* self, void* edx, uint32_t ev, void* data) {
    s_mgr = self;
    if (g_cfg.dbgSaveProbe && (ev == kEvSave || ev == kEvLoad)) {
        const int* d = (const int*)data;
        Log("Saves probe: manager %p event %s (%08X) name %s, idle %d", self, ev == kEvSave ? "save" : "load", d ? d[0] : 0, (const char*)GL(kName), MgrIdle() ? 1 : 0);
    }
    // The progress is cleared as the main menu comes up (before it reads the save) and for NEW GAME (chosen in the
    // main menu, so while it is there): then nothing of your save applies any more.
    if (ev == kEvReset || ev == kEvReset2) {
        s_progress = 0; s_tp = 0;
        if (s_menu && s_fromSlot) { InterlockedExchange(&s_fromSlot, 0); Log("Saves: NEW GAME: CONTINUE goes back to the game's autosave"); }
    }
    return o_MgrEvent(self, edx, ev, data);
}
static int __fastcall Hk_MenuEvent(void* self, void* edx, uint32_t ev, void* data) {
    if (s_menu != self && *(uint32_t*)self == (uint32_t)(uintptr_t)GL(0x1048386c)) s_menu = self;
    return o_MenuEvent(self, edx, ev, data);
}
static void* __fastcall Hk_MenuDtor(void* self, void* edx, int flags) {
    if (s_menu == self) s_menu = nullptr;
    return o_MenuDtor(self, edx, flags);
}
static void __fastcall Hk_Write(void* self, void* edx, int arg) {
    if (g_cfg.dbgSaveProbe) Log("Saves probe: write starts (%d), name %s", arg, (const char*)GL(kName));
    o_Write(self, edx, arg);
}
// The main menu asks the manager to read the save as it comes up: your save, when chosen, is read instead.
static char __fastcall Hk_ReqLoad(int obj) {
    bool slot = s_fromSlot && s_slotKnown == 1 && s_busy == kIdle;
    if (g_cfg.dbgSaveProbe) Log("Saves probe: load asked by %p, your save %d", __builtin_return_address(0), slot ? 1 : 0);
    if (s_busy != kIdle) return o_ReqLoad(obj);
    if (slot && !SetName(true)) slot = false;
    char r = o_ReqLoad(obj);
    if (!r) { if (slot) SetName(false); return r; }
    s_busy = kLoading; s_loadSlot = slot; s_busySince = GetTickCount(); s_sawBusy = !s_mgr || !MgrIdle();
    if (slot) Log("Saves: the main menu reads your save (saved %s)", s_spot.when);
    return r;
}

// ------------------------------------------------------------------ for the menu (render thread)
bool SavesReady() { return s_gl != nullptr; }
bool SavesInGame() { return s_inGame != 0; }
int  SavesSlotKnown() { return s_slotKnown; }
const char* SavesWhen() { return s_spot.valid ? s_spot.when : nullptr; }
bool SavesHasPlace() { return s_spot.valid && s_spot.hasPlace; }
bool SavesFromSlot() { return s_fromSlot != 0; }
void SavesSetFromSlot(bool on) { InterlockedExchange(&s_fromSlot, on ? 1 : 0); Log("Saves: next CONTINUE reads %s", on ? "your save" : "the game's autosave"); }
void SavesRequestSave() { InterlockedExchange(&s_wantSave, 1); }
const char* SavesStatus() { return GetTickCount() - s_statusTick < 15000 ? s_status : ""; }

void SavesFrame() {
    if (!s_gl) return;
    // quick save key (F5), when the game's window has the keyboard and the menu is closed
    static bool prev = false;
    bool k = g_cfg.quickSaveKey && GetForegroundWindow() == g_hwnd && !g_menuOpen && (GetAsyncKeyState(VK_F5) & 0x8000) &&
             !(GetAsyncKeyState(VK_CONTROL) & 0x8000) && !(GetAsyncKeyState(VK_SHIFT) & 0x8000);
    if (k && !prev) SavesRequestSave();
    prev = k;
    if (g_cfg.dbgSaveProbe) {                       // debug: Ctrl+F11 switches what CONTINUE plays from
        static bool p11 = false;
        bool k11 = (GetAsyncKeyState(VK_CONTROL) & 0x8000) && (GetAsyncKeyState(VK_F11) & 0x8000);
        if (k11 && !p11) { SavesSetFromSlot(!s_fromSlot); MenuNote(s_fromSlot ? "CONTINUE: your save" : "CONTINUE: the game's autosave"); }
        p11 = k11;
    }
}

void SavesInstall(HMODULE gameLogic) {
    if (s_gl || !gameLogic) return;
    s_gl = (uint8_t*)gameLogic;
    static const uint8_t ev[] = {0x8B, 0x44, 0x24, 0x04, 0x56, 0x3D, 0x1D, 0xB5, 0xD0, 0x4B};
    static const uint8_t wr[] = {0xA1};
    static const uint8_t rs[] = {0x83, 0xEC, 0x0C, 0x80, 0x3D};
    static const uint8_t rl[] = {0x33, 0xC0, 0x83, 0xEC, 0x0C, 0x38, 0x05};
    static const uint8_t pl[] = {0xA1};   // 0x100088c0: mov eax, [the player's handle]
    bool known = Expect(0x10160d00, ev, sizeof(ev)) && Expect(0x101bd780, wr, sizeof(wr)) && Expect(0x1007abb0, rs, sizeof(rs)) &&
                 Expect(0x10402300, rl, sizeof(rl)) && Expect(0x100088c0, pl, sizeof(pl)) && !memcmp(GL(kName), kGameName, 14) &&
                 *(uint32_t*)(GL(0x100088c0) + 1) == (uint32_t)(uintptr_t)GL(0x104f7af8);
    if (!known) { s_gl = nullptr; Log("Saves: this GameLogic.dll is not the known version: no saving from the mod"); return; }
    SpotLoad();
    static const uint8_t me[] = {0x55, 0x8B, 0xEC, 0x83, 0xE4, 0xF8, 0x83, 0xEC, 0x54, 0x53, 0x56, 0x8B};
    static const uint8_t md[] = {0x56, 0x8B, 0xF1, 0xC7, 0x06};
    bool ok = Expect(0x1040dce0, me, sizeof(me)) && Expect(0x1040b6d0, md, sizeof(md)) &&
              CodeHook(GL(0x10160d00), (void*)&Hk_MgrEvent, (void**)&o_MgrEvent, "save manager events") &&
              CodeHook(GL(0x10402300), (void*)&Hk_ReqLoad, (void**)&o_ReqLoad, "save loading") &&
              CodeHook(GL(0x1040dce0), (void*)&Hk_MenuEvent, (void**)&o_MenuEvent, "main menu events") &&
              CodeHook(GL(0x1040b6d0), (void*)&Hk_MenuDtor, (void**)&o_MenuDtor, "main menu end");
    if (ok && g_cfg.dbgSaveProbe) CodeHook(GL(0x101bd780), (void*)&Hk_Write, (void**)&o_Write, "save writing (probe)");
    if (!ok) { s_gl = nullptr; Log("Saves: hooking failed"); return; }
    Log("Saves ready");
    if (s_spot.valid) Log("Saves: your save is from %s%s", s_spot.when, s_spot.hasPlace ? ", with where you stood" : "");
}
