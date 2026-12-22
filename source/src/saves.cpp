// Saves (1.10): copies of the game's autosave, and LOAD GAME in the main menu to go back to one of them.
//
// The game keeps one save, asm_save.fpop, written by its SaveGameManager (GameLogic.dll) at checkpoints and when you
// quit to the main menu. Its save state (0x101bd780) fills a 0x10310-byte buffer (the manager's state object +0x24):
// a small header, with the time of the save at +0x0a (year, month, day, weekday, hour, minute, second, local time),
// then the story's progress; the engine writes that buffer after a header of its own. Reading goes the other way:
// the engine reads the file, and 0x101bc820 hands the buffer to 0x101607b0 (buffer in eax), which copies it into the
// game's progress. The main menu reads the save once, the first time it comes up.
//
// Copies: each time the game writes its save, the mod keeps the same buffer in ASMReborn\saves: current.asmrsave
// (the save as the game last wrote it) and previous-1 / previous-2.asmrsave (the two saves before it). Saves made
// less than two minutes apart replace the current copy instead of pushing the previous ones out, so a checkpoint
// followed by QUIT TO MAIN MENU doesn't use up a copy; the first save of each session always counts as a new one. When
// the main menu reads a save that is not the current copy (the save was changed outside the game), that save becomes
// the current copy.
//
// LOAD GAME: the main menu (HUDMainMenu, GameLogic 0x1040b1b0) has six rows: an entity and an action each, at
// +0x50 + 8 * row; its list state (update 0x1040c540) moves the selection and calls the selected row's action.
// The mod gives the rows other words and actions, for three pages:
//   main:  CONTINUE, LOAD GAME, NEW GAME, SETTINGS, MISC, QUIT GAME
//   MISC:  EXTRAS, CHALLENGES (when the game has them), BACK
//   LOAD GAME:  CURRENT AUTOSAVE, <date>, PREVIOUS AUTOSAVES, <date>, <date>, BACK
// Rows a page doesn't use are hidden the way the game hides CHALLENGES (alpha 0), the section titles and empty copies
// are dimmed (alpha 0.45), and the selection (keys, pad or mouse) steps over both; the dates are made here, in the
// short date and time of Windows' settings, and given to the engine's own text call for made-up text. Choosing a
// copy asks with the game's own YES / NO box (the one NEW GAME uses, event 0x49b34b5); YES has the save manager read
// the save the way the main menu does (event "Load"), the copy is put in the buffer it read before it is used, and
// then the main menu's own CONTINUE plays from it. The copy becomes the game's save at the game's next save.
// SETTINGS, EXTRAS and CHALLENGES keep the game's own actions; the main menu undoes their screens by the row number
// it knows them by, which it is given back for that. The star for new extras goes on EXTRAS and on MISC.
//
// Everything runs on GameLogic's own thread; nothing in Game.exe is touched. The words are in Data\Common.pkz's text
// (Common.asmrpatch), in the game's six languages; without them the main menu is left as it is.
#include "common.h"
#include "MinHook.h"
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

static const uint32_t kUi = 0x104e2420, kGfx = 0x104e23d8, kObj = 0x104e2428, kEv = 0x104e2434, kInput = 0x104e242c, kSnd = 0x104e240c;
static const uint32_t kName = 0x1047d62c;         // "asm_save.fpop"
static const uint32_t kSaveSize = 0x10310;
static const char kGameName[] = "asm_save.fpop";

// ------------------------------------------------------------------ engine calls
typedef int   (__cdecl* Lookup_t)(uint32_t handle, int zero);
typedef int   (__cdecl* GetString_t)(uint32_t hash);
typedef void  (__cdecl* SetText_t)(int ent, int zero, int child, int str);
typedef void  (__cdecl* PlayAnim_t)(int ent, int zero, int child, int anim, int a, int b, int c);
typedef void  (__cdecl* SetAlpha_t)(int ent, int zero, float a);
typedef bool  (__cdecl* Pressed_t)(int action, int dev);
typedef void  (__cdecl* Send_t)(int dest, int zero, uint32_t ev, void* data);
typedef int   (__cdecl* Player_t)();
typedef char  (__fastcall* ReqLoad_t)(int obj);

static int  Lookup(uint32_t h) { return ((Lookup_t)*(void**)(Table(kUi) + 0x4))(h, 0); }
static int  GetString(uint32_t h) { return ((GetString_t)*(void**)(Table(kObj) + 0x154))(h); }
static void SetText(int e, int c, int s) { if (e != -1 && c != -1 && s != -1) ((SetText_t)*(void**)(Table(kGfx) + 0x138))(e, 0, c, s); }
// text made here (the engine copies it; GameLogic 0x100afe0f uses it the same way, from its stack)
static void SetTextRaw(int e, int c, const wchar_t* s) { if (e != -1 && c != -1 && s) ((SetText_t)*(void**)(Table(kGfx) + 0x19c))(e, 0, c, (int)(uintptr_t)s); }
static void PlayAnim(int e, int c, int a) { if (e != -1 && c != -1 && a != -1) ((PlayAnim_t)*(void**)(Table(kGfx) + 0x17c))(e, 0, c, a, 0, -1, 0); }
static void SetAlpha(int e, float a) { if (e != -1) ((SetAlpha_t)*(void**)(Table(kGfx) + 0x78))(e, 0, a); }
static bool Pressed(int action, int dev) { return ((Pressed_t)*(void**)(Table(kInput) + 0x4))(action, dev); }
static void Send(int dest, uint32_t ev, void* data) { ((Send_t)*(void**)(Table(kEv) + 0x0))(dest, 0, ev, data); }
static int  Player() { return ((Player_t)GL(0x100088c0))(); }
static float Cooldown() { return *(float*)GL(0x104754d4); }       // input cool-down the menus use (0.2 s)
extern "C" void __cdecl AsmrPlayUiSound(int sound, void* play, void* get);      // nativemenu.cpp

// The engine's name hash (GameLogic 0x101ce3d0): CRC-32 of the upper-cased name, kept above 0x41a.
static uint32_t GHash(const char* s) {
    static uint32_t t[256];
    if (!t[1]) for (uint32_t i = 0; i < 256; ++i) { uint32_t c = i; for (int k = 0; k < 8; ++k) c = c & 1 ? (c >> 1) ^ 0xEDB88320u : c >> 1; t[i] = c; }
    uint32_t c = 0xFFFFFFFFu;
    for (; *s; ++s) { uint8_t ch = (uint8_t)*s; if (ch >= 'a' && ch <= 'z') ch -= 32; c = (c >> 8) ^ t[(c ^ ch) & 0xFF]; }
    c ^= 0xFFFFFFFFu;
    while (c <= 0x41a) c = (c >> 8) ^ t[(c ^ 0x2d) & 0xFF];
    return c;
}
static int Str(const char* key) { return GetString(GHash(key)); }

// ------------------------------------------------------------------ the copies (ASMReborn\saves)
struct Copy { bool valid = false; uint8_t* data = nullptr; SYSTEMTIME when = {}; };
static Copy s_copy[3];                     // 0 current, 1 the save before it, 2 the one before that
static const wchar_t* const kCopyFile[3] = {L"current.asmrsave", L"previous-1.asmrsave", L"previous-2.asmrsave"};
static const char kMagic[8] = {'A', 'S', 'M', 'R', 'S', 'A', 'V', 'E'};
static std::wstring CopyDir() { return g_modDir + (g_cfg.dbgSaveProbe ? L"saves-test\\" : L"saves\\"); }

// the time the game wrote into the save (local time), or false when it doesn't look like one
static bool SaveTime(const uint8_t* d, SYSTEMTIME* t) {
    memset(t, 0, sizeof(*t));
    t->wYear = *(const uint16_t*)(d + 0xa); t->wMonth = d[0xc]; t->wDay = d[0xd]; t->wDayOfWeek = d[0xe];
    t->wHour = d[0xf]; t->wMinute = d[0x10]; t->wSecond = d[0x11];
    return t->wYear >= 2012 && t->wYear < 2200 && t->wMonth >= 1 && t->wMonth <= 12 && t->wDay >= 1 && t->wDay <= 31 &&
           t->wHour < 24 && t->wMinute < 60 && t->wSecond < 61;
}
static bool LooksLikeSave(const uint8_t* d) { return *(const uint32_t*)(d + 4) == kSaveSize; }

static void ReadCopies() {
    for (int i = 0; i < 3; ++i) {
        Copy& c = s_copy[i];
        if (!c.data) c.data = (uint8_t*)malloc(kSaveSize);
        c.valid = false;
        std::wstring path = CopyDir() + kCopyFile[i];
        FILE* f = _wfopen(path.c_str(), L"rb");
        if (!f) continue;
        char hdr[16];
        bool ok = fread(hdr, 1, 16, f) == 16 && !memcmp(hdr, kMagic, 8) && *(uint32_t*)(hdr + 12) == kSaveSize &&
                  fread(c.data, 1, kSaveSize, f) == kSaveSize && LooksLikeSave(c.data);
        fclose(f);
        if (!ok) { Log("Saves: %ls isn't a save copy: left out", path.c_str()); continue; }
        c.valid = true;
        if (!SaveTime(c.data, &c.when)) {
            WIN32_FILE_ATTRIBUTE_DATA a; FILETIME lt;
            if (GetFileAttributesExW(path.c_str(), GetFileExInfoStandard, &a) && FileTimeToLocalFileTime(&a.ftLastWriteTime, &lt)) FileTimeToSystemTime(&lt, &c.when);
        }
    }
}

// The files are written on a thread of their own, from a snapshot, so the game never waits for the disk.
static CRITICAL_SECTION s_ioCs;
static HANDLE s_ioEvent = nullptr;
static uint8_t* s_ioSnap[3]; static bool s_ioValid[3]; static bool s_ioPending = false;
static DWORD WINAPI IoThread(void*) {
    uint8_t* buf[3];
    for (int i = 0; i < 3; ++i) buf[i] = (uint8_t*)malloc(kSaveSize);
    for (;;) {
        WaitForSingleObject(s_ioEvent, INFINITE);
        bool valid[3];
        EnterCriticalSection(&s_ioCs);
        bool go = s_ioPending; s_ioPending = false;
        if (go) for (int i = 0; i < 3; ++i) { valid[i] = s_ioValid[i]; if (valid[i]) memcpy(buf[i], s_ioSnap[i], kSaveSize); }
        LeaveCriticalSection(&s_ioCs);
        if (!go) continue;
        std::wstring dir = CopyDir();
        CreateDirectoryW(dir.c_str(), nullptr);
        for (int i = 0; i < 3; ++i) {
            std::wstring path = dir + kCopyFile[i];
            if (!valid[i]) { DeleteFileW(path.c_str()); continue; }
            // the same bytes already there: nothing to write
            FILE* r = _wfopen(path.c_str(), L"rb");
            if (r) {
                static uint8_t old[16 + kSaveSize];
                bool same = fread(old, 1, sizeof(old), r) == sizeof(old) && !memcmp(old, kMagic, 8) && !memcmp(old + 16, buf[i], kSaveSize);
                fclose(r);
                if (same) continue;
            }
            std::wstring tmp = path + L".tmp";
            FILE* f = _wfopen(tmp.c_str(), L"wb");
            if (!f) { Log("Saves: can't write %ls", tmp.c_str()); continue; }
            char hdr[16]; memcpy(hdr, kMagic, 8); *(uint32_t*)(hdr + 8) = 1; *(uint32_t*)(hdr + 12) = kSaveSize;
            bool ok = fwrite(hdr, 1, 16, f) == 16 && fwrite(buf[i], 1, kSaveSize, f) == kSaveSize;
            ok = fclose(f) == 0 && ok;
            if (!ok || !MoveFileExW(tmp.c_str(), path.c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)) {
                DeleteFileW(tmp.c_str());
                Log("Saves: couldn't write %ls", path.c_str());
            }
        }
    }
    return 0;
}
static void WriteCopies() {
    EnterCriticalSection(&s_ioCs);
    for (int i = 0; i < 3; ++i) { s_ioValid[i] = s_copy[i].valid; if (s_copy[i].valid) memcpy(s_ioSnap[i], s_copy[i].data, kSaveSize); }
    s_ioPending = true;
    LeaveCriticalSection(&s_ioCs);
    SetEvent(s_ioEvent);
}

static bool s_curThisSession = false;     // the current copy was made in this session
static DWORD s_curSince = 0;              // ... starting then (later saves within two minutes replace it)
static const DWORD kSameSaveMs = 120000;

static void LogTime(const char* what, const SYSTEMTIME& t) {
    Log("Saves: %s (saved %04d-%02d-%02d %02d:%02d:%02d)", what, t.wYear, t.wMonth, t.wDay, t.wHour, t.wMinute, t.wSecond);
}
// A save the game wrote (or read, when it isn't the current copy): it becomes the current copy.
static void Keep(const uint8_t* buf, bool read) {
    if (!LooksLikeSave(buf)) return;
    if (s_copy[0].valid && !memcmp(s_copy[0].data, buf, kSaveSize)) return;
    DWORD now = GetTickCount();
    bool push = s_copy[0].valid && (read || !s_curThisSession || now - s_curSince >= kSameSaveMs);
    if (push) {
        uint8_t* last = s_copy[2].data;
        s_copy[2] = s_copy[1]; s_copy[1] = s_copy[0];
        s_copy[0].data = last;
    }
    memcpy(s_copy[0].data, buf, kSaveSize);
    s_copy[0].valid = true;
    if (!SaveTime(buf, &s_copy[0].when)) GetLocalTime(&s_copy[0].when);
    if (!read && (push || !s_curThisSession)) { s_curThisSession = true; s_curSince = now; }
    LogTime(read ? (push ? "the save the main menu read is new: now the current copy" : "the save the main menu read is now the current copy")
                 : (push ? "the game saved: a new current copy, the others moved down" : "the game saved: current copy updated"),
            s_copy[0].when);
    WriteCopies();
}

// ------------------------------------------------------------------ the save manager
static void* volatile s_mgr = nullptr;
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

typedef int (__fastcall* Event_t)(void* self, void* edx, uint32_t ev, void* data);
typedef void (__fastcall* Write_t)(void* self, void* edx, int arg);
static Event_t o_MgrEvent;
static Write_t o_Write;

static int __fastcall Hk_MgrEvent(void* self, void* edx, uint32_t ev, void* data) {
    s_mgr = self;
    return o_MgrEvent(self, edx, ev, data);
}
// the save state: when it has filled a new buffer (and handed it to the engine), that buffer is the save
static void __fastcall Hk_Write(void* self, void* edx, int arg) {
    uint8_t* before = *(uint8_t**)((uint8_t*)self + 0x24);
    o_Write(self, edx, arg);
    uint8_t* buf = *(uint8_t**)((uint8_t*)self + 0x24);
    if (g_cfg.dbgSaveProbe) Log("Saves probe: write %d, buffer %p (was %p), name %s", arg, buf, before, (const char*)GL(kName));
    if (buf && buf != before && Readable(buf, kSaveSize)) Keep(buf, false);
}

// Reading: GameLogic 0x101607b0 gets the buffer the engine read in eax (from 0x101bc879, after its checks of the
// first two numbers), with the size the engine gave in the caller's frame.
static uint8_t* s_loadBuf = nullptr;       // the copy being loaded
static volatile LONG s_loadArmed = 0;      // the next read gets it
static volatile LONG s_loadResult = 0;     // 1 it was put in, -1 it didn't fit
extern "C" { void* g_saveReadOrig; void AsmrSaveReadThunk(); void __cdecl AsmrOnSaveRead(uint8_t* buf, uint32_t size, void* ret); }
__asm__(".intel_syntax noprefix\n.text\n"
        ".globl _AsmrSaveReadThunk\n_AsmrSaveReadThunk:\n"
        " pushad\n"
        " push dword ptr [esp+32]\n"       // where it was called from
        " push dword ptr [esp+48]\n"       // the size, 12 bytes above the return address
        " push eax\n"                      // the buffer
        " call _AsmrOnSaveRead\n"
        " add esp, 12\n"
        " popad\n"
        " jmp dword ptr [_g_saveReadOrig]\n"
        ".att_syntax prefix\n");
extern "C" void __cdecl AsmrOnSaveRead(uint8_t* buf, uint32_t size, void* ret) {
    if (ret != GL(0x101bc880) || !Readable(buf, kSaveSize)) return;
    if (g_cfg.dbgSaveProbe) Log("Saves probe: read %p, size %u, ours %d", buf, size, (int)s_loadArmed);
    if (InterlockedExchange(&s_loadArmed, 0)) {
        // the copy goes in only where it fits what the game checked: the same first two numbers
        bool fits = s_loadBuf && size >= kSaveSize && !memcmp(s_loadBuf, buf, 8);
        if (fits) memcpy(buf, s_loadBuf, kSaveSize);
        else Log("Saves: the copy doesn't fit the save the game read (size %u, %08X/%08X against %08X/%08X): not loaded", size,
                 ((uint32_t*)buf)[0], ((uint32_t*)buf)[1], s_loadBuf ? ((uint32_t*)s_loadBuf)[0] : 0, s_loadBuf ? ((uint32_t*)s_loadBuf)[1] : 0);
        InterlockedExchange(&s_loadResult, fits ? 1 : -1);
        return;
    }
    if (size >= kSaveSize) Keep(buf, true);
}

// ------------------------------------------------------------------ the main menu
static void* volatile s_menu = nullptr;    // the main menu (HUDMainMenu, vtable 0x1048386c) while it exists
static Event_t o_MenuEvent;
typedef void* (__fastcall* Dtor_t)(void* self, void* edx, int flags);
static Dtor_t o_MenuDtor;
typedef void (__fastcall* Update_t)(void* self, void* edx, int arg);
static Update_t o_MainUpdate;
typedef void (__fastcall* Action_t)(void* self, void* edx);
static Update_t o_MenuStart;

static inline int&   MI(void* m, int off) { return *(int*)((uint8_t*)m + off); }
static inline uint8_t& MB(void* m, int off) { return *((uint8_t*)m + off); }
static inline float& MF(void* m, int off) { return *(float*)((uint8_t*)m + off); }
static inline int RowEnt(void* m, int r) { return MI(m, 0x50 + 8 * r); }
static inline void*& RowAct(void* m, int r) { return *(void**)((uint8_t*)m + 0x54 + 8 * r); }

// the game's own row actions, in its row order: CONTINUE, NEW GAME, SETTINGS, EXTRAS, CHALLENGES, QUIT GAME
static const uint32_t kActs[6] = {0x1040d390, 0x1040d490, 0x1040d590, 0x1040d520, 0x1040d690, 0x1040d6a0};
static void* Act(int i) { return GL(kActs[i]); }
enum { kMain, kMisc, kLoad };
struct RowDef { int text; const wchar_t* raw; void* act; bool shown, dim, pick; };
static RowDef s_rows[6];
static int s_page = kMain;
static void* s_pageMenu = nullptr;          // the main menu the pages are set up on
static bool s_hasSave = false;              // the game's save is there (the menu's +0x160, as its setup set it)
static wchar_t s_dateText[3][64];
static volatile LONG s_confirm = 0;          // the YES / NO box is up for copy (value - 1)
static volatile LONG s_loadWant = -1;        // YES: copy to load
static DWORD s_loadWantTick = 0;
static volatile LONG s_continue = 0;         // loaded: CONTINUE from the main menu's update (half a second later)
static DWORD s_continueTick = 0;

static void __fastcall ActLoadGame(void* m, void*);
static void __fastcall ActMisc(void* m, void*);
static void __fastcall ActBack(void* m, void*);
static void __fastcall ActPick(void* m, void*);
static void __fastcall ActSettings(void* m, void*);
static void __fastcall ActExtras(void* m, void*);
static void __fastcall ActChallenges(void* m, void*);
// SETTINGS, EXTRAS and CHALLENGES open screens of their own; coming back (event 0xdf193fc3) the main menu picks
// what to undo by the selected row, in its own order (2, 3, 4: 0x1040d8f0, 0x1040d9c0, 0x1040dac0)
static int s_leftVia = -1, s_returnRow = -1, s_returnPage = 0;
static DWORD s_returnTick = 0;

static bool AnyCopy() { return s_copy[0].valid || s_copy[1].valid || s_copy[2].valid; }
static const wchar_t* DateText(int i) {
    wchar_t d[32] = L"", t[32] = L"";
    GetDateFormatEx(LOCALE_NAME_USER_DEFAULT, DATE_SHORTDATE, &s_copy[i].when, nullptr, d, 32, nullptr);
    GetTimeFormatEx(LOCALE_NAME_USER_DEFAULT, TIME_NOSECONDS, &s_copy[i].when, nullptr, t, 32);
    if (wcslen(t) > 5)                                     // "12/22/2026  11:33 AM" is wider than the row and went onto a second line
        for (wchar_t* c = d; c[0] && c[1] && c[2] && c[3]; ++c)
            if (iswdigit(c[0]) && iswdigit(c[1]) && iswdigit(c[2]) && iswdigit(c[3])) { wmemmove(c, c + 2, wcslen(c + 2) + 1); break; }
    _snwprintf(s_dateText[i], 64, L"%ls  %ls", d, t);
    s_dateText[i][63] = 0;
    CharUpperW(s_dateText[i]);
    return s_dateText[i];
}
// The pages. A row is shown or hidden (alpha 0, the way the game hides CHALLENGES when there are none), dimmed when it
// can't be chosen (alpha 0.45: the section titles, EMPTY, LOAD GAME without copies), and chosen or stepped over.
// Without a save the game takes CONTINUE's row out altogether ([kUi]+0x74, which can't be undone on the same menu),
// so then the pages leave row 0 empty, as the game's own main menu does.
static void BuildPage(int page) {
    for (auto& r : s_rows) r = RowDef{-1, nullptr, (void*)&ActBack, false, false, false};
    auto set = [](int i, int text, void* act, bool pick) { s_rows[i] = RowDef{text, nullptr, act, true, !pick, pick}; };
    auto copyRow = [](int i, int k) {
        if (s_copy[k].valid) s_rows[i] = RowDef{-1, DateText(k), (void*)&ActPick, true, false, true};
        else s_rows[i] = RowDef{Str("ASMR_EMPTY"), nullptr, (void*)&ActBack, true, true, false};
    };
    if (page == kMain) {
        set(0, GetString(0x896bc8a0), Act(0), s_hasSave);                              // CONTINUE
        s_rows[0].shown = s_hasSave; s_rows[0].dim = false;                            // (hidden without a save, as the game does)
        set(1, Str("ASMR_LOAD_GAME"), (void*)&ActLoadGame, s_hasSave && AnyCopy());
        set(2, GetString(0x6411a027), Act(1), true);                                   // NEW GAME
        set(3, GetString(0x9aaf2b8c), (void*)&ActSettings, true);                      // SETTINGS
        set(4, Str("ASMR_MISC"), (void*)&ActMisc, true);
        set(5, GetString(0x56962bce), Act(5), true);                                   // QUIT GAME
    } else if (page == kMisc) {
        int n = s_hasSave ? 0 : 1;              // row 0 is CONTINUE's, which the game takes out without a save
        set(n++, GetString(0xc7172320), (void*)&ActExtras, true);                      // EXTRAS
        if (*(uint32_t*)GL(0x1049455c)) set(n++, GetString(0x809e4a12), (void*)&ActChallenges, true);   // CHALLENGES (as 0x1040dbb0 decides)
        set(n++, Str("ASMR_BACK"), (void*)&ActBack, true);
    } else {
        set(0, Str("ASMR_CURRENT_AUTOSAVE"), (void*)&ActBack, false);
        copyRow(1, 0);
        set(2, Str("ASMR_PREVIOUS_AUTOSAVES"), (void*)&ActBack, false);
        copyRow(3, 1);
        copyRow(4, 2);
        set(5, Str("ASMR_BACK"), (void*)&ActBack, true);
    }
}
// highlight: the row's text child and its bar, each with an "on" and an "off" animation (as 0x1040c540 plays them)
static void Highlight(void* m, int row, bool on) {
    if (row < 0 || row > 5) return;
    PlayAnim(RowEnt(m, row), MI(m, 0xb0), MI(m, on ? 0xb4 : 0xb8));
    PlayAnim(RowEnt(m, row), MI(m, 0xbc), MI(m, on ? 0xc0 : 0xc4));
}
static void Select(void* m, int row) {
    int cur = MI(m, 0xd0);
    if (cur != row) Highlight(m, cur, false);
    MI(m, 0xd0) = row;
    Highlight(m, row, true);
}
static int FirstPick(int from) {
    for (int k = 0; k < 6; ++k) { int i = (from + k) % 6; if (s_rows[i].pick) return i; }
    return 0;
}
static const float kDim = 0.45f;
typedef void (__cdecl* SetIcon_t)(int ent, int zero, int slot, int what);
typedef bool (__cdecl* NewExtras_t)();
// The star for new extras: the game shows it on EXTRAS's row (0x1040c440, 0x1040d9c0: [kGfx]+0x12c(row, 0, mark,
// star) where the mark is child +0xc8 and the star child +0xcc; (mark, mark) is the plain mark). Here it goes on EXTRAS
// and on MISC, which leads there.
static void ApplyIcons(void* m) {
    bool newExtras = ((NewExtras_t)GL(0x10145e00))();
    int mark = MI(m, 0xc8), starIcon = MI(m, 0xcc);
    if (mark == -1 || starIcon == -1) return;
    for (int i = 0; i < 6; ++i) {
        bool star = newExtras && s_rows[i].shown && (s_rows[i].act == (void*)&ActExtras || s_rows[i].act == (void*)&ActMisc);
        ((SetIcon_t)*(void**)(Table(kGfx) + 0x12c))(RowEnt(m, i), 0, mark, star ? starIcon : mark);
    }
}
static void ApplyPage(void* m, int page, int want) {
    s_page = page; s_pageMenu = m;
    BuildPage(page);
    for (int i = 0; i < 6; ++i) {
        const RowDef& r = s_rows[i];
        int e = RowEnt(m, i);
        if (r.raw) SetTextRaw(e, MI(m, 0xb0), r.raw);
        else if (r.text != -1) SetText(e, MI(m, 0xb0), r.text);
        SetAlpha(e, !r.shown ? 0.f : r.dim ? kDim : 1.f);
        // the star for new extras (0x1040c440 puts it on EXTRAS): on EXTRAS and on MISC, which leads there
        RowAct(m, i) = r.act;
    }
    // the list's own steps leave out row 0 without a save and row 4 without CHALLENGES: here the pages decide
    MB(m, 0x160) = page == kMain ? (s_hasSave ? 1 : 0) : 1;
    MB(m, 0x163) = 1;
    ApplyIcons(m);
    int sel = s_rows[want].pick ? want : FirstPick(want);
    Select(m, sel);
    // text made here starts in the selected look: the others get the plain look the game's rows have
    for (int i = 0; i < 6; ++i) if (i != sel && s_rows[i].raw) Highlight(m, i, false);
}
static bool s_menuHooked = false;
// the pages go on a main menu whose rows are the game's own (or already ours), when the words are there
static bool PagesReady(void* m) {
    if (!s_menuHooked || Str("ASMR_LOAD_GAME") == -1 || Str("ASMR_BACK") == -1) return false;
    if (s_pageMenu == m) return true;
    for (int i = 0; i < 6; ++i) if (RowAct(m, i) != Act(i)) return false;
    return true;
}
static void PlayMenuSound(void* m, int off) {
    int set = MI(m, 0x4c);
    if (!set || !Readable((void*)(uintptr_t)set, off + 4)) return;
    AsmrPlayUiSound(*(int*)(uintptr_t)(set + off), GL(0x1001fa20), *(void**)(Table(kSnd) + 0x14));
}
static void GoMain(void* m, int fromPage) { ApplyPage(m, kMain, fromPage == kLoad ? 1 : fromPage == kMisc ? 4 : 0); }

static void __fastcall ActLoadGame(void* m, void*) { ApplyPage(m, kLoad, 1); }
static void __fastcall ActMisc(void* m, void*) { ApplyPage(m, kMisc, 0); }
static void __fastcall ActBack(void* m, void*) { GoMain(m, s_page); }
static void Leave(void* m, int via) {
    s_leftVia = via; s_returnRow = MI(m, 0xd0); s_returnPage = s_page; s_returnTick = GetTickCount();
    ((Action_t)Act(via))(m, nullptr);
}
static void __fastcall ActSettings(void* m, void*) { Leave(m, 2); }
static void __fastcall ActExtras(void* m, void*) { Leave(m, 3); }
static void __fastcall ActChallenges(void* m, void*) { Leave(m, 4); }
// a copy: ask first, with the game's YES / NO box (as NEW GAME does at 0x1040cdb1)
static void __fastcall ActPick(void* m, void*) {
    int row = MI(m, 0xd0);
    int k = row == 1 ? 0 : row == 3 ? 1 : row == 4 ? 2 : -1;
    if (k < 0 || !s_copy[k].valid) return;
    struct { int self, title, text, yes, no; uint8_t b0, b1, b2, pad; } msg = {};
    msg.self = Lookup(0x80000001);
    msg.title = Str("ASMR_LOAD_GAME");
    msg.text = Str(k == 0 ? "ASMR_LOAD_CURRENT_Q" : "ASMR_LOAD_PREVIOUS_Q");
    msg.yes = GetString(0x85181865); msg.no = GetString(0xc94021db);
    msg.b0 = 0; msg.b1 = 1; msg.b2 = 0;
    InterlockedExchange(&s_confirm, k + 1);
    Send(MI(m, 0x20), 0x49b34b5, &msg);
    if (g_cfg.dbgSaveProbe) Log("Saves probe: asking about copy %d", k);
}

// another window over the menu takes the input (the list checks the same before it reads any: 0x1040c5a1)
static bool InputTaken() {
    uint32_t n = *(uint32_t*)GL(0x10494004);
    for (uint32_t i = 0; i < n && i < 64; ++i) if (*(uint32_t*)GL(0x10493f08 + i * 8) & 0x200) return true;
    return false;
}
static bool Busy() { return s_confirm || s_loadWant >= 0 || s_continue; }

static void __fastcall Hk_MainUpdate(void* m, void* edx, int arg) {
    if (s_pageMenu != m) { o_MainUpdate(m, edx, arg); return; }
    if (s_continue && GetTickCount() - s_continueTick >= 500) {
        InterlockedExchange(&s_continue, 0);
        Log("Saves: playing from the copy (CONTINUE)");
        ((Action_t)Act(0))(m, nullptr);
        return;
    }
    // rows the page hides or dims stay that way (coming back from EXTRAS, the game shows CHALLENGES's row again)
    for (int i = 0; i < 6; ++i) if (!s_rows[i].shown || s_rows[i].dim) SetAlpha(RowEnt(m, i), s_rows[i].shown ? kDim : 0.f);
    if (Busy()) return;                        // the YES / NO box is up, or the copy is being read
    // something set the list up again (0x1040dbb0 hides CHALLENGES): the page again
    if (MB(m, 0x163) != 1) ApplyPage(m, s_page, MI(m, 0xd0));
    if (s_page != kMain && MF(m, 0xd4) <= 0.f && MB(m, 0x162) && !InputTaken() && Pressed(0x3c, 4)) {
        PlayMenuSound(m, 0x24);
        GoMain(m, s_page);
        MF(m, 0xd4) = Cooldown();
        return;
    }
    int before = MI(m, 0xd0);
    o_MainUpdate(m, edx, arg);
    if (s_pageMenu != m) return;              // an action left the list
    int after = MI(m, 0xd0);
    if (after != before && after >= 0 && after < 6 && !s_rows[after].pick) {
        int dir = ((after - before + 6) % 6) <= 3 ? 1 : -1;
        int n = after;
        for (int k = 0; k < 6; ++k) { n = (n + dir + 6) % 6; if (s_rows[n].pick) break; }
        Highlight(m, after, false);
        MI(m, 0xd0) = n;
        Highlight(m, n, true);
    }
}

// 0x1040c440 (the main menu's first state) puts the star on EXTRAS's row and hides CHALLENGES's when there are none
static void __fastcall Hk_MenuStart(void* m, void* edx, int arg) {
    o_MenuStart(m, edx, arg);
    if (s_pageMenu != m) return;
    for (int i = 0; i < 6; ++i) SetAlpha(RowEnt(m, i), !s_rows[i].shown ? 0.f : s_rows[i].dim ? kDim : 1.f);
    MB(m, 0x163) = 1;
    ApplyIcons(m);
}
static int __fastcall Hk_MenuEvent(void* self, void* edx, uint32_t ev, void* data) {
    if (s_menu != self && *(uint32_t*)self == (uint32_t)(uintptr_t)GL(0x1048386c)) s_menu = self;
    if (s_menu != self) return o_MenuEvent(self, edx, ev, data);
    // the YES / NO box's answer (data[0]: 0 the first button, YES)
    if (ev == 0x5a923663 && s_confirm) {
        int k = InterlockedExchange(&s_confirm, 0) - 1;
        bool yes = data && Readable(data, 4) && *(int*)data == 0;
        MF(self, 0xd4) = Cooldown();
        if (yes) { s_loadWantTick = GetTickCount(); InterlockedExchange(&s_loadWant, k); Log("Saves: loading the %s copy", k == 0 ? "current" : k == 1 ? "previous" : "second previous"); }
        return 1;
    }
    // the mouse over a row (event 0xa8, data[1] the entity: 0x1040ddc7): rows that can't be chosen are not there for it
    if (ev == 0xa8 && data && s_pageMenu == self && Readable(data, 0x14)) {
        int e = ((int*)data)[1], row = -1;
        for (int i = 0; i < 6; ++i) if (RowEnt(self, i) == e) row = i;
        if (Busy() || (row >= 0 && !s_rows[row].pick)) {
            int copy[8] = {};
            memcpy(copy, data, 0x14);
            copy[1] = -1;
            return o_MenuEvent(self, edx, ev, copy);
        }
    }
    // back from SETTINGS, EXTRAS or CHALLENGES: the game's row number for what was left, then the page again
    if (ev == 0xdf193fc3 && s_pageMenu == self && s_leftVia >= 0) {
        int via = s_leftVia; s_leftVia = -1;
        MI(self, 0xd0) = via;
        int r = o_MenuEvent(self, edx, ev, data);
        ApplyPage(self, s_returnPage, s_returnRow >= 0 ? s_returnRow : 0);
        return r;
    }
    int r = o_MenuEvent(self, edx, ev, data);
    // 0x705598e1: the list was set up (0x1040bf40: words, CONTINUE without a save, the selection): the page again
    if (ev == 0x705598e1 && PagesReady(self)) {
        s_hasSave = MB(self, 0x160) != 0;
        int page = s_pageMenu == self ? s_page : kMain;
        if (page == kLoad) page = kMain;
        bool back = s_pageMenu == self && s_returnRow >= 0 && GetTickCount() - s_returnTick < 600000;
        ApplyPage(self, page, back ? s_returnRow : page == kMain ? (s_hasSave ? 0 : 2) : 0);
        s_returnRow = -1;
    }
    return r;
}
static void* __fastcall Hk_MenuDtor(void* self, void* edx, int flags) {
    if (s_menu == self) s_menu = nullptr;
    if (s_pageMenu == self) { s_pageMenu = nullptr; s_page = kMain; s_leftVia = -1; s_returnRow = -1; }
    return o_MenuDtor(self, edx, flags);
}

// ------------------------------------------------------------------ loading, on GameLogic's thread
static int s_reading = -1;                 // the copy being read
static DWORD s_readSince = 0;
static bool s_sawBusy = false;
static void LoadFailed(const char* why) {
    Log("Saves: the copy couldn't be loaded: %s", why);
    MenuNote("The autosave copy couldn't be loaded (see ASMReborn.log)");
    InterlockedExchange(&s_loadArmed, 0);
    InterlockedExchange(&s_loadWant, -1);
    s_reading = -1;
}
static int GameObj() { return Lookup(0x80000001); }

void SavesLogicTick() {
    if (!s_gl) return;
    static DWORD lastRun = 0;
    DWORD now = GetTickCount();
    if (s_loadWant < 0 && s_reading < 0 && now - lastRun < 10) return;
    lastRun = now;
    if (s_reading >= 0) {
        bool idle = MgrIdle();
        if (!idle) s_sawBusy = true;
        DWORD age = now - s_readSince;
        if ((s_sawBusy && idle) || (!s_sawBusy && age > 1500) || age > 20000) {
            LONG res = InterlockedExchange(&s_loadResult, 0);
            if (res == 1) {
                Log("Saves: the copy is loaded");
                s_reading = -1;
                s_curThisSession = false;          // the next save is a new one, whenever it comes
                InterlockedExchange(&s_loadWant, -1);
                s_continueTick = now;
                InterlockedExchange(&s_continue, 1);
            } else LoadFailed(res == -1 ? "it doesn't fit the game's save" : s_sawBusy ? "the game read its save but didn't use it" : "the game didn't read its save");
        }
        return;
    }
    int k = s_loadWant;
    if (k < 0) return;
    if (!s_menu || Player() != -1) { LoadFailed("the main menu is gone"); return; }
    if (!s_copy[k].valid) { LoadFailed("the copy is gone"); return; }
    if (!s_mgr || !MgrIdle()) {
        if (now - s_loadWantTick > 10000) LoadFailed("the game is busy with its save");
        return;
    }
    memcpy(s_loadBuf, s_copy[k].data, kSaveSize);
    InterlockedExchange(&s_loadResult, 0);
    InterlockedExchange(&s_loadArmed, 1);
    char ok = ((ReqLoad_t)GL(0x10402300))(GameObj());
    if (!ok) { LoadFailed("the game refused to read its save now"); return; }
    s_reading = k; s_readSince = now; s_sawBusy = !MgrIdle();
}

void SavesInstall(HMODULE gameLogic) {
    if (s_gl || !gameLogic) return;
    s_gl = (uint8_t*)gameLogic;
    static const uint8_t ev[] = {0x8B, 0x44, 0x24, 0x04, 0x56, 0x3D, 0x1D, 0xB5, 0xD0, 0x4B};
    static const uint8_t wr[] = {0xA1};
    static const uint8_t rd[] = {0x8A, 0x48, 0x08, 0x88, 0x0D};
    static const uint8_t rc[] = {0x8B, 0xC1, 0xE8};                       // 0x101bc879: mov eax, ecx; call 0x101607b0
    static const uint8_t rl[] = {0x33, 0xC0, 0x83, 0xEC, 0x0C, 0x38, 0x05};
    static const uint8_t pl[] = {0xA1};   // 0x100088c0: mov eax, [the player's handle]
    bool known = Expect(0x10160d00, ev, sizeof(ev)) && Expect(0x101bd780, wr, sizeof(wr)) && Expect(0x101607b0, rd, sizeof(rd)) &&
                 Expect(0x101bc879, rc, sizeof(rc)) && *(int32_t*)GL(0x101bc87c) == (int32_t)(0x101607b0 - 0x101bc880) &&
                 Expect(0x10402300, rl, sizeof(rl)) && Expect(0x100088c0, pl, sizeof(pl)) && !memcmp(GL(kName), kGameName, 14) &&
                 *(uint32_t*)(GL(0x100088c0) + 1) == (uint32_t)(uintptr_t)GL(0x104f7af8);
    if (!known) { s_gl = nullptr; Log("Saves: this GameLogic.dll is not the known version: no autosave copies"); return; }
    InitializeCriticalSection(&s_ioCs);
    s_ioEvent = CreateEventW(nullptr, FALSE, FALSE, nullptr);
    for (int i = 0; i < 3; ++i) s_ioSnap[i] = (uint8_t*)malloc(kSaveSize);
    s_loadBuf = (uint8_t*)malloc(kSaveSize);
    ReadCopies();
    HANDLE t = CreateThread(nullptr, 0, IoThread, nullptr, 0, nullptr);
    if (t) CloseHandle(t);
    bool ok = CodeHook(GL(0x10160d00), (void*)&Hk_MgrEvent, (void**)&o_MgrEvent, "save manager events") &&
              CodeHook(GL(0x101bd780), (void*)&Hk_Write, (void**)&o_Write, "save writing") &&
              CodeHook(GL(0x101607b0), (void*)&AsmrSaveReadThunk, &g_saveReadOrig, "save reading");
    if (!ok) { s_gl = nullptr; Log("Saves: hooking failed"); return; }
    for (int i = 0; i < 3; ++i) if (s_copy[i].valid) LogTime(i == 0 ? "current copy" : i == 1 ? "previous copy" : "second previous copy", s_copy[i].when);
    // the main menu's pages
    static const uint8_t me[] = {0x55, 0x8B, 0xEC, 0x83, 0xE4, 0xF8, 0x83, 0xEC, 0x54, 0x53, 0x56, 0x8B};
    static const uint8_t md[] = {0x56, 0x8B, 0xF1, 0xC7, 0x06};
    static const uint8_t mu[] = {0x83, 0xEC, 0x0C, 0xA1};
    static const uint8_t ms[] = {0x56, 0x8B, 0xF1, 0xC6, 0x05};          // 0x1040c440: push esi; mov esi, ecx; mov byte [..], 0
    static const uint8_t ma[] = {0x8B, 0x54, 0xC3, 0x54, 0x8B, 0xCB, 0xFF, 0xD2};   // 0x1040c631: call [menu + row * 8 + 0x54]
    static const uint8_t a0[] = {0x0F, 0xB6, 0x51, 0x0F}, a1[] = {0x53, 0x8B, 0xD9}, a2[] = {0x83, 0xEC, 0x40}, a3[] = {0x56, 0x8B, 0xF1},
                         a4[] = {0x8B, 0xC1, 0xE9}, a5[] = {0xA1};
    bool menu = Expect(0x1040dce0, me, sizeof(me)) && Expect(0x1040b6d0, md, sizeof(md)) && Expect(0x1040c540, mu, sizeof(mu)) && Expect(0x1040c440, ms, sizeof(ms)) &&
                Expect(0x1040c631, ma, sizeof(ma)) && Expect(kActs[0], a0, 4) && Expect(kActs[1], a1, 3) && Expect(kActs[2], a2, 3) &&
                Expect(kActs[3], a3, 3) && Expect(kActs[4], a4, 3) && Expect(kActs[5], a5, 1);
    if (menu) menu = CodeHook(GL(0x1040dce0), (void*)&Hk_MenuEvent, (void**)&o_MenuEvent, "main menu events") &&
                     CodeHook(GL(0x1040b6d0), (void*)&Hk_MenuDtor, (void**)&o_MenuDtor, "main menu end") &&
                     CodeHook(GL(0x1040c540), (void*)&Hk_MainUpdate, (void**)&o_MainUpdate, "main menu list") &&
                     CodeHook(GL(0x1040c440), (void*)&Hk_MenuStart, (void**)&o_MenuStart, "main menu start");
    s_menuHooked = menu;
    Log(menu ? "Saves ready: autosave copies, LOAD GAME in the main menu" : "Saves ready: autosave copies (the main menu isn't the known one: no LOAD GAME)");
}
