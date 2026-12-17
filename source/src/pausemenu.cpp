// Pause menu (1.10): QUIT GAME below QUIT TO MAIN MENU, as in the main menu.
//
// The pause menu (GameLogic: vtable 0x1047829c, setup 0x1007b020, list state enter 0x1007b8e0, update 0x1007bb80,
// events 0x1007c4d0) has five rows {entity, action} at +0x2c + 8 * row: RESUME, RESTART, QUIT CHAPTER / RETURN TO
// CITY (shown only where it applies), SETTINGS, QUIT TO MAIN MENU. Selected row +0xbc, input cool-down +0xc0,
// active +0xc4; text child +0x74 (on / off animations +0x78 / +0x7c), bar child +0x80 (+0x84 / +0x88); sounds at
// [+0x28] (+0x0c down, +0x10 up, +0x18 accept).
// The sixth row is an entity of its own in BaseGameplay.pkz (ASMReborn_Pause_QuitGame, a copy of HUDPauseMenu_Quit
// hanging from it; BaseGameplay.asmrpatch). The menu's object has room for five rows, so the sixth is kept here:
// while it is chosen the menu's own selection stays on QUIT TO MAIN MENU without its highlight, the update's step
// from QUIT TO MAIN MENU down (to RESUME) or from RESUME up (to QUIT TO MAIN MENU) lands on it, a step from it goes
// to RESUME or back to QUIT TO MAIN MENU, and accept, the mouse and the highlight are handled here. Choosing it does
// what the main menu's QUIT GAME does (0x1040d6a0): the game's own "Do you want to quit?" box.
#include "common.h"
#include "MinHook.h"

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

static const uint32_t kUi = 0x104e2420, kGfx = 0x104e23d8, kObj = 0x104e2428, kEv = 0x104e2434, kInput = 0x104e242c, kSnd = 0x104e240c;
typedef int  (__cdecl* GetUi_t)(int type, uint32_t hash);
typedef void (__cdecl* Reg_t)(int ent, int a, int b);
typedef int  (__cdecl* GetString_t)(uint32_t hash);
typedef void (__cdecl* SetText_t)(int ent, int zero, int child, int str);
typedef void (__cdecl* PlayAnim_t)(int ent, int zero, int child, int anim, int a, int b, int c);
typedef bool (__cdecl* Pressed_t)(int action, int dev);
typedef void (__cdecl* Send_t)(int dest, int zero, uint32_t ev, void* data);
static int  GetUi(int type, uint32_t h) { return ((GetUi_t)*(void**)(Table(kUi) + 0xc8))(type, h); }
static void Register(int e) { ((Reg_t)*(void**)(Table(kUi) + 0xfc))(e, 0, 0); }
static int  GetString(uint32_t h) { return ((GetString_t)*(void**)(Table(kObj) + 0x154))(h); }
static void SetText(int e, int c, int s) { if (e != -1 && c != -1 && s != -1) ((SetText_t)*(void**)(Table(kGfx) + 0x138))(e, 0, c, s); }
static void PlayAnim(int e, int c, int a) { if (e != -1 && c != -1 && a != -1) ((PlayAnim_t)*(void**)(Table(kGfx) + 0x17c))(e, 0, c, a, 0, -1, 0); }
static bool Pressed(int action, int dev) { return ((Pressed_t)*(void**)(Table(kInput) + 0x4))(action, dev); }
static void Send(int dest, uint32_t ev, void* data) { ((Send_t)*(void**)(Table(kEv) + 0x0))(dest, 0, ev, data); }
static float Cooldown() { return *(float*)GL(0x104754d4); }
extern "C" void __cdecl AsmrPlayUiSound(int sound, void* play, void* get);      // nativemenu.cpp

static uint32_t GHash(const char* s) {
    static uint32_t t[256];
    if (!t[1]) for (uint32_t i = 0; i < 256; ++i) { uint32_t c = i; for (int k = 0; k < 8; ++k) c = c & 1 ? (c >> 1) ^ 0xEDB88320u : c >> 1; t[i] = c; }
    uint32_t c = 0xFFFFFFFFu;
    for (; *s; ++s) { uint8_t ch = (uint8_t)*s; if (ch >= 'a' && ch <= 'z') ch -= 32; c = (c >> 8) ^ t[(c ^ ch) & 0xFF]; }
    c ^= 0xFFFFFFFFu;
    while (c <= 0x41a) c = (c >> 8) ^ t[(c ^ 0x2d) & 0xFF];
    return c;
}

static inline int&     MI(void* m, int off) { return *(int*)((uint8_t*)m + off); }
static inline uint8_t& MB(void* m, int off) { return *((uint8_t*)m + off); }
static inline float&   MF(void* m, int off) { return *(float*)((uint8_t*)m + off); }
static inline int RowEnt(void* m, int r) { return MI(m, 0x2c + 8 * r); }

static void* volatile s_pause = nullptr;   // the pause menu
static int s_row = -1;                     // QUIT GAME's entity
static bool s_sel = false;                 // QUIT GAME is the chosen row

static void Highlight(void* m, int ent, bool on) {
    PlayAnim(ent, MI(m, 0x74), MI(m, on ? 0x78 : 0x7c));
    PlayAnim(ent, MI(m, 0x80), MI(m, on ? 0x84 : 0x88));
}
static void Sound(void* m, int off) {
    int set = MI(m, 0x28);
    if (!set || !Readable((void*)(uintptr_t)set, off + 4)) return;
    AsmrPlayUiSound(*(int*)(uintptr_t)(set + off), GL(0x1001fa20), *(void**)(Table(kSnd) + 0x14));
}
// another window over the menu takes the input (the list checks the same: 0x1007bc0e)
static bool InputTaken() {
    uint32_t n = *(uint32_t*)GL(0x10494004);
    for (uint32_t i = 0; i < n && i < 64; ++i) if (*(uint32_t*)GL(0x10493f08 + i * 8) & 0x200) return true;
    return false;
}
// what the main menu's QUIT GAME does (0x1040d6a0): the game's "Do you want to quit?" box
static void QuitGame() {
    Log("Pause menu: QUIT GAME");
    Send(GetUi(0x101, 0x1d4ac6aa), 0x87f99e29, nullptr);
}
// QUIT GAME chosen (true) or left (false); the menu's own selection stays on QUIT TO MAIN MENU meanwhile
static void Choose(void* m, bool on) {
    if (on == s_sel) return;
    s_sel = on;
    Highlight(m, s_row, on);
}

typedef void (__fastcall* Setup_t)(void* self, void* edx);
typedef void (__fastcall* Update_t)(void* self, void* edx, int arg);
typedef int  (__fastcall* Event_t)(void* self, void* edx, uint32_t ev, void* data);
static Setup_t o_Setup;
static Update_t o_Enter, o_Update;
static Event_t o_Event;

static void __fastcall Hk_Setup(void* m, void* edx) {
    o_Setup(m, edx);
    s_pause = m;
    s_sel = false;
    s_row = GetUi(0x102, GHash("ASMReborn_Pause_QuitGame"));
    if (s_row != -1) Register(s_row);
    static bool once = false;
    if (!once) { once = true; Log(s_row != -1 ? "Pause menu: QUIT GAME row found" : "Pause menu: no QUIT GAME row (BaseGameplay.pkz without the mod's data)"); }
}
// the list's words are set each time it opens (0x1007b8e0): QUIT GAME's too, in the plain look
static void __fastcall Hk_Enter(void* m, void* edx, int arg) {
    o_Enter(m, edx, arg);
    if (m != s_pause || s_row == -1) return;
    int text = GetString(GHash("ASMR_QUIT_GAME"));
    if (text == -1) text = GetString(0x56962bce);      // the main menu's own, where it is loaded
    SetText(s_row, MI(m, 0x74), text);
    s_sel = false;
    Highlight(m, s_row, false);
}
static void __fastcall Hk_Update(void* m, void* edx, int arg) {
    if (m != s_pause || s_row == -1) { o_Update(m, edx, arg); return; }
    if (s_sel && MF(m, 0xc0) <= 0.f && MB(m, 0xc4) && !InputTaken() && Pressed(0x3b, 4)) {
        Sound(m, 0x18);
        MF(m, 0xc0) = Cooldown();
        QuitGame();
        return;
    }
    int before = MI(m, 0xbc);
    o_Update(m, edx, arg);
    if (m != s_pause) return;
    int after = MI(m, 0xbc);
    if (after == before || after < 0 || after > 4) return;
    if (s_sel) {
        Choose(m, false);
        if (after != 0) {                                   // up from QUIT GAME: QUIT TO MAIN MENU
            Highlight(m, RowEnt(m, after), false);
            MI(m, 0xbc) = 4;
            Highlight(m, RowEnt(m, 4), true);
        }
    } else if ((before == 4 && after == 0) || (before == 0 && after == 4)) {
        // down from QUIT TO MAIN MENU or up from RESUME: QUIT GAME, the last row
        Highlight(m, RowEnt(m, after), false);
        MI(m, 0xbc) = 4;
        Choose(m, true);
    }
}
// the mouse over a row (event 0xa8; data[1] the entity under the cursor, data[2] the part of it: 0x1007c754). As
// with the game's rows, QUIT GAME is chosen when the mouse comes onto it, not while it rests there (+0xd4); a click
// on it chooses and accepts it.
static bool s_hoverRow = false;            // the mouse was over QUIT GAME at the last event
static int __fastcall Hk_Event(void* m, void* edx, uint32_t ev, void* data) {
    if (ev == 0xa8 && m == s_pause && s_row != -1 && data && Readable(data, 0x14)) {
        int e = ((int*)data)[1];
        bool ready = MF(m, 0xc0) <= 0.f;
        if (e == s_row) {
            bool click = MB(m, 0xc4) && !InputTaken() && Pressed(2, -1);
            if (!s_sel && (click || (ready && !s_hoverRow))) {
                Highlight(m, RowEnt(m, MI(m, 0xbc)), false);
                MI(m, 0xbc) = 4;
                Choose(m, true);
                if (!click) Sound(m, 0x10);
                MF(m, 0xc0) = Cooldown();
            }
            if (s_sel && click) {               // a click on it: chosen and accepted, even with a resting mouse
                Sound(m, 0x18);
                QuitGame();
            }
            if (ready) s_hoverRow = true;
            int copy[8] = {};
            memcpy(copy, data, 0x14);
            copy[1] = -1;
            return o_Event(m, edx, ev, copy);
        }
        if (ready) {
            s_hoverRow = false;
            // the mouse comes onto one of the game's rows: that row is chosen (the menu does it; for QUIT TO MAIN
            // MENU, its own selection all along, it sees no change, so the highlight is put back here)
            if (s_sel) for (int i = 0; i < 5; ++i) if (RowEnt(m, i) == e && i != MI(m, 0xd4)) {
                Choose(m, false);
                if (i == MI(m, 0xbc)) Highlight(m, RowEnt(m, i), true);
            }
        }
    }
    return o_Event(m, edx, ev, data);
}
typedef void* (__fastcall* Dtor_t)(void* self, void* edx, int flags);
static Dtor_t o_Dtor;
static void* __fastcall Hk_Dtor(void* m, void* edx, int flags) {
    if (m == s_pause) { s_pause = nullptr; s_row = -1; s_sel = false; s_hoverRow = false; }
    return o_Dtor(m, edx, flags);
}

void PauseMenuInstall(HMODULE gameLogic) {
    if (s_gl || !gameLogic) return;
    s_gl = (uint8_t*)gameLogic;
    if (!g_pauseData) { Log("Pause menu: BaseGameplay.pkz has no QUIT GAME row; pause menu left as it is"); return; }
    static const uint8_t su[] = {0xA1};                                   // 0x1007b020: mov eax, [0x104e2424]
    static const uint8_t en[] = {0x83, 0xEC, 0x08, 0x8B, 0x15};           // 0x1007b8e0: sub esp, 8; mov edx, [..]
    static const uint8_t up[] = {0x55, 0x8B, 0xEC, 0x83, 0xE4, 0xF8};    // 0x1007bb80
    static const uint8_t ev[] = {0x55, 0x8B, 0xEC, 0x83, 0xE4, 0xF8};    // 0x1007c4d0
    static const uint8_t ac[] = {0x8B, 0x44, 0xD3, 0x30, 0x8B, 0xCB, 0xFF, 0xD0};   // 0x1007bcd2: call [menu + row * 8 + 0x30]
    bool known = Expect(0x1007b020, su, sizeof(su)) && Expect(0x1007b8e0, en, sizeof(en)) && Expect(0x1007bb80, up, sizeof(up)) &&
                 Expect(0x1007c4d0, ev, sizeof(ev)) && Expect(0x1007bcd2, ac, sizeof(ac)) &&
                 *(uint32_t*)(GL(0x1047829c) + 8) == (uint32_t)(uintptr_t)GL(0x1007b020) &&
                 *(uint32_t*)(GL(0x1047829c) + 0x14) == (uint32_t)(uintptr_t)GL(0x1007c4d0);
    if (!known) { s_gl = nullptr; Log("Pause menu: this GameLogic.dll is not the known version; no QUIT GAME row"); return; }
    bool ok = CodeHook(GL(0x1007b020), (void*)&Hk_Setup, (void**)&o_Setup, "pause menu setup") &&
              CodeHook(GL(0x1007b8e0), (void*)&Hk_Enter, (void**)&o_Enter, "pause menu list") &&
              CodeHook(GL(0x1007bb80), (void*)&Hk_Update, (void**)&o_Update, "pause menu update") &&
              CodeHook(GL(0x1007c4d0), (void*)&Hk_Event, (void**)&o_Event, "pause menu events") &&
              CodeHook(GL(0x1007af20), (void*)&Hk_Dtor, (void**)&o_Dtor, "pause menu end");
    Log(ok ? "Pause menu: QUIT GAME below QUIT TO MAIN MENU" : "Pause menu: hooking failed");
}
