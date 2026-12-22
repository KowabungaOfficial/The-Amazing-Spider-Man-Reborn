// Camera options: auto-centering on foot (off, half the game's speed, the game's speed), auto-centering in fights,
// and the camera's distance when Spider-Man stands still.
// Each gameplay camera has a parameter block in the game's data (BaseSpiderMan.pkz, chunk 0x1391 version 6). The
// game keeps these blocks in memory as loaded and its cameras read them when they are switched to (after a jump, a
// landing, a fight), so a value changed there is what the camera uses from then on; the camera in use gets the
// change at once as well (below, "the camera in use"). Found by trying them in game (the camera's turn per second
// measured from its matrix):
//   payload +0x74   distance while standing (CameraGround 1, CameraGroundHunter 2);
//   payload +0x168  distance while walking and running (2.2 and 3; the camera eases between the two, which is the
//                   zoom in when Spider-Man stops);
//   payload +0x98   how fast the camera turns back behind Spider-Man, in degrees per second (90; 0: it never does);
//   payload +0x80   pitch (10 degrees).
// Only data is changed: no code, no hooks.
#include "common.h"
#include <vector>
#include <math.h>

static bool ReadMem(const void* p, void* out, size_t n) {
    return SafeCopy(out, p, n);
}
static bool WriteMemF(void* p, float v) {
    SIZE_T got = 0;
    return WriteProcessMemory(GetCurrentProcess(), p, &v, 4, &got) && got == 4;
}

// The game keeps the data blocks it loads from chunks in a table (Game.exe 0xAE31A4: buckets, bucket count,
// count; an entry is {data, references, id, next}), filled for camera blocks by the loader for chunk 0x1391
// (Game.exe 0x55AAC0). An entry's id is the block's first value and its data is the rest of the block, so a
// field at payload +N is at data + N - 4. The cameras are found by their ids (BaseSpiderMan.pkz):
//   CameraGround 0xD086C7DD, CameraGroundHunter 0x38C201D4 (walking, running and standing on foot),
//   CameraCombat 0x498F7284 (fights).
static const uintptr_t kCamTable = 0xAE31A4;
struct CamId { uint32_t id; const char* name; int kind; };   // kind 0 on foot, 1 fights
static const CamId kCamIds[] = {{0xD086C7DD, "CameraGround", 0}, {0x38C201D4, "CameraGroundHunter", 0}, {0x498F7284, "CameraCombat", 1}};
static bool s_tableOk = false, s_tableChecked = false;
// Camera shake. The shakes are short animations added to the camera (Common.pkz, CAM_Mov_CameraShake_Additives: Tiny,
// Small, Medium ... MegaRumbleOfDeath, and NoShake). A block in the same table says which one belongs to each of the ten
// strengths the game asks for: ten entries of 0x18 bytes from data + 0x18 {0x18, 0x7F324668, 0, strength, animation it
// starts with, animation it repeats}. Switched off, every entry names NoShake.
static const uint32_t kShakeId = 0xAE307987, kNoShake = 0x48E4B7E2, kShakeMark = 0x7F324668;
static const int kShakeN = 10;

// Is this the Game.exe the address is for? Its loader passes the table's address in ecx (mov ecx,0xAE31A4).
static bool TableKnown() {
    if (s_tableChecked) return s_tableOk;
    s_tableChecked = true;
    static const uint8_t kMov[5] = {0xB9, 0xA4, 0x31, 0xAE, 0x00};
    uint8_t a[5] = {}, b[5] = {};
    s_tableOk = ReadMem((void*)0x419c0a, a, 5) && ReadMem((void*)0x41b72e, b, 5) && !memcmp(a, kMov, 5) && !memcmp(b, kMov, 5);
    if (!s_tableOk) Log("Camera: the camera table is not where this Game.exe version keeps it; camera settings stay off");
    return s_tableOk;
}

// Blocks in the table now: data pointers and ids (only the ids asked for when want is set).
struct TBlock { uint8_t* data; uint32_t id; };
static int TableBlocks(TBlock* out, int max, bool want) {
    uint32_t hdr[3] = {};
    if (!ReadMem((void*)kCamTable, hdr, 12) || !hdr[0] || !hdr[1] || hdr[1] > 65536) return 0;
    int n = 0, guard = 0;
    for (uint32_t i = 0; i < hdr[1] && n < max; ++i) {
        uint32_t e = 0;
        if (!ReadMem((void*)(uintptr_t)(hdr[0] + i * 4), &e, 4)) return n;
        while (e && n < max && ++guard < 65536) {
            uint32_t ent[4];
            if (!ReadMem((void*)(uintptr_t)e, ent, 16)) break;
            bool take = ent[0] != 0;
            if (take && want) {
                take = false;
                for (const CamId& c : kCamIds) if (c.id == ent[2]) take = true;
                if (ent[2] == kShakeId) take = true;
            }
            if (take) { out[n].data = (uint8_t*)(uintptr_t)ent[0]; out[n].id = ent[2]; ++n; }
            e = ent[3];
        }
    }
    return n;
}

// One known block: where it is, its kind and the game's values of the fields this file changes.
struct CamKnown { uint8_t* data; uint32_t id; int kind; float dist, distMove, speed; float setDist, setSpeed; };
static std::vector<CamKnown> s_known;
static const uint32_t kOffDist = 0x70, kOffSpeed = 0x94, kOffDistMove = 0x164;   // data offsets (payload - 4)

// A camera block holds the standard 45 degree field of view and the near distance 15 at +0x128 / +0x124.
static bool LooksLikeCamera(const uint8_t* d) {
    float fov = 0, nearv = 0;
    return ReadMem(d + 0x128, &fov, 4) && ReadMem(d + 0x124, &nearv, 4) && nearv == 15.f && fov > 10.f && fov < 120.f;
}

static float WantSpeed(const CamKnown& c) {
    if (c.kind == 1) return g_cfg.camCombatCenter ? c.speed : 0.f;
    return g_cfg.camCenter <= 0 ? 0.f : g_cfg.camCenter == 1 ? c.speed * 0.5f : c.speed;
}
static float WantDist(const CamKnown& c) {
    return c.kind == 0 && !g_cfg.camStandZoom ? c.distMove : c.dist;
}

// ------------------------------------------------------------------ the camera in use
// A camera turns its block into values of its own when it is switched to, so a block changed later waits for the
// next jump or landing. Found with a marker value in the standing distance (dbgFxKeys, Ctrl+Shift+F6 / F7): the
// camera in use keeps, in the game's heap,
//   X + 0x000   the standing distance (block data +0x70), followed by its other converted values (X + 0x00C is
//               block data +0x78; X + 0x050 the auto-centering speed in radians per second, block data +0x94);
//   X + 0x198   a table of distance / height / depth / pitch for each way of moving: standing first (the standing
//               distance, block data +0x74, +0x78, the pitch in radians), then walking (block data +0x164, ...).
// When a setting changes, the memory is searched for these (every value checked against the block) and the
// standing distance and turn speed are changed there too, so the change shows at once. The search runs in a
// thread of its own (about 0.2 s).
static const uint32_t kLiveTable = 0x198, kLiveSpeed = 0x50;
struct LiveJob { float dist, distMove, speed, newDist, newSpeed; uint32_t b74, b78, b164; };
static CRITICAL_SECTION s_liveLock;
static std::vector<LiveJob> s_liveJobs;
static HANDLE s_liveEvent = nullptr;

static inline uint32_t Bits(float f) { uint32_t u; memcpy(&u, &f, 4); return u; }
static inline float Rad(float deg) { return deg * 0.017453292f; }
static void LiveApply(const std::vector<LiveJob>& jobs) {
    static std::vector<uint8_t> buf((1 << 20) + 0x200);
    const size_t kChunk = 1 << 20, kNeed = kLiveTable + 0x14;
    int places = 0;
    DWORD t0 = GetTickCount();
    MEMORY_BASIC_INFORMATION mbi;
    for (uintptr_t a = 0x10000; a < 0xFFFF0000u && VirtualQuery((void*)a, &mbi, sizeof(mbi)); ) {
        uintptr_t base = (uintptr_t)mbi.BaseAddress;
        size_t size = (size_t)mbi.RegionSize;
        if (base + size <= a) break;
        bool take = mbi.State == MEM_COMMIT && mbi.Type == MEM_PRIVATE && (mbi.Protect & (PAGE_READWRITE | PAGE_EXECUTE_READWRITE)) &&
                    !(mbi.Protect & (PAGE_GUARD | PAGE_NOACCESS | PAGE_NOCACHE | PAGE_WRITECOMBINE)) &&
                    base != (uintptr_t)buf.data() && size >= kNeed;
        for (size_t off = 0; take && off + kNeed <= size; off += kChunk) {
            size_t n = size - off < buf.size() ? size - off : buf.size();
            SIZE_T got = 0;
            if (!ReadProcessMemory(GetCurrentProcess(), (void*)(base + off), buf.data(), n, &got) || got < kNeed) continue;
            size_t last = (got - kNeed) / 4, stop = kChunk / 4;
            const uint32_t* w = (const uint32_t*)buf.data();
            for (size_t i = 0; i <= last && i < stop; ++i) {
                uint32_t v = w[i];
                for (const LiveJob& j : jobs) {
                    if (v != Bits(j.dist) && v != Bits(j.distMove)) continue;
                    const uint32_t* t = w + i + kLiveTable / 4;
                    if (w[i + 3] != j.b78 || t[0] != v || t[1] != j.b74 || t[2] != j.b78 || t[4] != j.b164) continue;
                    uint8_t* at = (uint8_t*)(base + off + i * 4);
                    if (v != Bits(j.newDist)) { WriteMemF(at, j.newDist); WriteMemF(at + kLiveTable, j.newDist); }
                    float sp; memcpy(&sp, &w[i + kLiveSpeed / 4], 4);
                    bool spOk = fabsf(sp - Rad(j.speed)) < 1e-4f || fabsf(sp - Rad(j.speed * 0.5f)) < 1e-4f || fabsf(sp) < 1e-6f;
                    if (spOk && fabsf(sp - Rad(j.newSpeed)) > 1e-6f) WriteMemF(at + kLiveSpeed, Rad(j.newSpeed));
                    ++places;
                    if (g_cfg.dbgFxKeys) Log("Camera debug: camera in use at %p: distance %g -> %g, turn %g -> %g%s", at, *(float*)&v, j.newDist,
                                             sp, Rad(j.newSpeed), spOk ? "" : " (turn speed not recognised, left)");
                    break;
                }
            }
        }
        a = base + size;
        if (a < base) break;
    }
    static int logs = 0;
    if (++logs <= 30) Log("Camera: the setting applied to %d camera%s in use (%lu ms)", places, places == 1 ? "" : "s", GetTickCount() - t0);
}
static DWORD WINAPI LiveThread(void*) {
    for (;;) {
        WaitForSingleObject(s_liveEvent, INFINITE);
        std::vector<LiveJob> jobs;
        EnterCriticalSection(&s_liveLock);
        jobs.swap(s_liveJobs);
        LeaveCriticalSection(&s_liveLock);
        if (!jobs.empty()) LiveApply(jobs);
    }
}
static void LiveQueue(const std::vector<LiveJob>& jobs) {
    static bool started = false;
    if (!started) {
        started = true;
        InitializeCriticalSection(&s_liveLock);
        s_liveEvent = CreateEventW(nullptr, FALSE, FALSE, nullptr);
        HANDLE t = s_liveEvent ? CreateThread(nullptr, 0, LiveThread, nullptr, 0, nullptr) : nullptr;
        if (t) CloseHandle(t);
        else { if (s_liveEvent) CloseHandle(s_liveEvent); s_liveEvent = nullptr; Log("Camera: no thread; camera settings apply at the next jump or landing"); }
    }
    if (!s_liveEvent) return;
    EnterCriticalSection(&s_liveLock);
    s_liveJobs = jobs;
    LeaveCriticalSection(&s_liveLock);
    SetEvent(s_liveEvent);
}

static void ShakeApply(uint8_t* d) {
    static uint32_t game[kShakeN][2]; static bool have = false; static int logged = -1;
    uint32_t b[(0x18 + kShakeN * 0x18) / 4];
    if (!ReadMem(d, b, sizeof(b))) return;
    for (int i = 0; i < kShakeN; ++i) if (b[6 + i * 6] != 0x18 || b[7 + i * 6] != kShakeMark) {
        static bool said = false;
        if (!said) { said = true; Log("Camera: the shake table is not as expected, camera shake is left alone"); }
        return;
    }
    extern int g_dbgShake;                              // debug: every shake is this animation
    const uint32_t all = g_dbgShake ? 0x76E804AE : kNoShake;
    const bool change = !g_cfg.cameraShake || g_dbgShake;
    int n = 0;
    for (int i = 0; i < kShakeN; ++i) for (int k = 0; k < 2; ++k) {
        uint32_t v = b[10 + i * 6 + k];
        if (v != kNoShake && v != 0x76E804AE) { game[i][k] = v; have = true; }      // the game's own (just loaded)
        else if (!have) game[i][k] = v;
        uint32_t want = change ? all : game[i][k];
        if (want != v && want) { SIZE_T got = 0; WriteProcessMemory(GetCurrentProcess(), d + (10 + i * 6 + k) * 4, &want, 4, &got); ++n; }
    }
    if (n && logged != g_cfg.cameraShake) { logged = g_cfg.cameraShake; Log("Camera shake %s (%d entries changed at %p)", g_cfg.cameraShake ? "on" : "off", n, d); }
}
int g_dbgShake = 0;

// Every quarter second: new blocks get their values, changed settings are written, and blocks the game has let
// go of are forgotten. A block is only written while it is still in the table and still holds what was written.
static void CamApply(bool force) {
    static DWORD last = 0;
    DWORD now = GetTickCount();
    if (!force && now - last < 250) return;
    last = now;
    if (!TableKnown()) return;
    TBlock blocks[64];
    int n = TableBlocks(blocks, 64, true);
    std::vector<CamKnown> keep;
    keep.reserve(n);
    std::vector<LiveJob> live;
    for (int i = 0; i < n; ++i) {
        uint8_t* d = blocks[i].data;
        if (blocks[i].id == kShakeId) { ShakeApply(d); continue; }
        const CamId* ci = nullptr;
        for (const CamId& c : kCamIds) if (c.id == blocks[i].id) ci = &c;
        if (!ci) continue;
        CamKnown* k = nullptr;
        for (auto& c : s_known) if (c.data == d && c.id == blocks[i].id) { k = &c; break; }
        CamKnown c;
        if (k) {
            float dv = 0, sv = 0;
            if (!ReadMem(d + kOffDist, &dv, 4) || !ReadMem(d + kOffSpeed, &sv, 4)) continue;
            if (dv != k->setDist || sv != k->setSpeed) k = nullptr;   // loaded again in the same place
            else c = *k;
        }
        if (!k) {
            if (!LooksLikeCamera(d)) continue;
            c.data = d; c.id = ci->id; c.kind = ci->kind;
            ReadMem(d + kOffDist, &c.dist, 4); ReadMem(d + kOffSpeed, &c.speed, 4);
            c.distMove = c.dist;
            if (c.kind == 0) ReadMem(d + kOffDistMove, &c.distMove, 4);
            if (!(c.distMove >= c.dist && c.distMove < 20.f)) c.distMove = c.dist;
            c.setDist = c.dist; c.setSpeed = c.speed;
            static int logs = 0;
            if (++logs <= 40) Log("Camera: %s at %p (distance %g, walking and running %g, turn speed %g)", ci->name, d, c.dist, c.distMove, c.speed);
        }
        float ws = WantSpeed(c), wd = WantDist(c);
        bool changed = false;
        if (ws != c.setSpeed && WriteMemF(d + kOffSpeed, ws)) { c.setSpeed = ws; changed = true; }
        if (wd != c.setDist && WriteMemF(d + kOffDist, wd)) { c.setDist = wd; changed = true; }
        if (changed && k) {          // a setting changed (not a block just loaded): the camera in use too
            LiveJob j = {c.dist, c.distMove, c.speed, wd, ws, 0, 0, 0};
            if (ReadMem(d + 0x74, &j.b74, 4) && ReadMem(d + 0x78, &j.b78, 4) && ReadMem(d + kOffDistMove, &j.b164, 4)) live.push_back(j);
        }
        keep.push_back(c);
    }
    s_known.swap(keep);
    if (!live.empty()) LiveQueue(live);
}

// ------------------------------------------------------------------ debug (dbgFxKeys)
// Shift+F2 list every camera block in the table, Shift+F3 / F4 the field before / after, Shift+F5 set it to 0,
// F6 halve it, F7 double it, F9 multiply by 4, Shift+F11 put every field back, Shift+F10 camera log on/off
// (position, rows and FOV every quarter second). Payload offsets, as in the chunk; ground fields first.
static const uint32_t kCandG[] = {0x74, 0x78, 0x7c, 0x80, 0x98, 0xa0, 0xa4, 0xcc, 0x160, 0x168, 0x16c, 0x170, 0x174, 0x178,
                                  0x17c, 0x180, 0x184, 0x188, 0x18c, 0x190, 0x194};
static const uint32_t kCandC[] = {0x74, 0x80, 0x98, 0xa0, 0xa4, 0xcc, 0x168, 0x16c, 0x170, 0x17c, 0x184, 0x188, 0x18c, 0x190,
                                  0x19c, 0x1a0, 0x1a4, 0x1c8, 0x1cc};
static int s_cand = 0;
static const int kNG = (int)(sizeof(kCandG) / 4), kNC = (int)(sizeof(kCandC) / 4);
struct DbgWrite { uint8_t* p; float orig; };
static std::vector<DbgWrite> s_dbgWrites;
static void CandInfo(int* kind, uint32_t* off) {
    if (s_cand < kNG) { *kind = 0; *off = kCandG[s_cand]; } else { *kind = 1; *off = kCandC[s_cand - kNG]; }
}
static void ApplyCand(int op) {   // 0 zero, 1 half, 2 double, 4 times four
    int kind; uint32_t off; CandInfo(&kind, &off);
    int n = 0;
    for (auto& c : s_known) {
        if (c.kind != kind) continue;
        uint8_t* p = c.data + off - 4;
        float v = 0;
        if (!ReadMem(p, &v, 4)) continue;
        float nv = op == 0 ? 0.f : op == 1 ? v * 0.5f : op == 4 ? v * 4.f : v * 2.f;
        bool seen = false;
        for (auto& w : s_dbgWrites) if (w.p == p) seen = true;
        if (!seen) s_dbgWrites.push_back({p, v});
        if (WriteMemF(p, nv)) ++n;
        Log("Camera debug: %s +%03X %g -> %g (block %p)", kind ? "combat" : "ground", off, v, nv, c.data);
        if (off - 4 == kOffSpeed) c.setSpeed = nv;
        if (off - 4 == kOffDist) c.setDist = nv;
    }
    if (!n) Log("Camera debug: no %s camera block", kind ? "combat" : "ground");
}
static void RestoreAll() {
    for (auto& w : s_dbgWrites) WriteMemF(w.p, w.orig);
    s_dbgWrites.clear();
    for (auto& c : s_known) { c.setDist = c.dist; c.setSpeed = c.speed; WriteMemF(c.data + kOffDist, c.dist); WriteMemF(c.data + kOffSpeed, c.speed); }
    Log("Camera debug: every field put back (the settings apply again in a quarter second)");
}
static void ListTable() {
    static TBlock blocks[8192];
    int n = TableBlocks(blocks, 8192, false);
    uint32_t hdr[3] = {};
    ReadMem((void*)kCamTable, hdr, 12);
    Log("Camera debug: table %08X, %u buckets, %u entries, %d blocks read, %zu known", hdr[0], hdr[1], hdr[2], n, s_known.size());
    int cams = 0;
    for (int i = 0; i < n; ++i) {
        if (!LooksLikeCamera(blocks[i].data)) continue;
        ++cams;
        float f[12] = {};
        ReadMem(blocks[i].data + 0x70, f, 48);
        Log("  camera %08X at %p: +74 %g %g %g %g | %g %g %g %g | +94 %g %g %g %g", blocks[i].id, blocks[i].data, f[0], f[1], f[2], f[3],
            f[4], f[5], f[6], f[7], f[8], f[9], f[10], f[11]);
    }
    Log("Camera debug: %d camera blocks", cams);
    for (auto& c : s_known) Log("  known %08X kind %d at %p: distance %g (set %g), running %g, speed %g (set %g)", c.id, c.kind, c.data, c.dist, c.setDist, c.distMove, c.speed, c.setSpeed);
}

// Ctrl+Shift+F6: the on-foot blocks' standing distance set to marker values (CameraGround 1.0001234, CameraGroundHunter
// 2.0001234); Ctrl+Shift+F7: every place in memory holding a marker, with what is around it (to find where a camera
// keeps the distance it uses).
static const float kMarkG = 1.0001234f, kMarkH = 2.0001234f;
static void MarkDist() {
    for (auto& c : s_known) {
        if (c.kind != 0) continue;
        uint8_t* p = c.data + kOffDist;
        float v = 0;
        if (!ReadMem(p, &v, 4)) continue;
        bool seen = false;
        for (auto& w : s_dbgWrites) if (w.p == p) seen = true;
        if (!seen) s_dbgWrites.push_back({p, v});
        float m = c.id == 0xD086C7DD ? kMarkG : kMarkH;
        WriteMemF(p, m);
        c.setDist = m;
        Log("Camera debug: block %p standing distance %g -> marker %.7f", c.data, v, m);
    }
}
static void FindMarks() {
    uint32_t mg, mh; memcpy(&mg, &kMarkG, 4); memcpy(&mh, &kMarkH, 4);
    static std::vector<uint8_t> buf(1 << 20);
    MEMORY_BASIC_INFORMATION mbi;
    int hits = 0;
    DWORD t0 = GetTickCount();
    for (uintptr_t a = 0x10000; a < 0xFFFF0000u && VirtualQuery((void*)a, &mbi, sizeof(mbi)); ) {
        uintptr_t base = (uintptr_t)mbi.BaseAddress;
        size_t size = (size_t)mbi.RegionSize;
        if (base + size <= a) break;
        bool take = mbi.State == MEM_COMMIT && (mbi.Type == MEM_PRIVATE || mbi.Type == MEM_IMAGE) &&
                    (mbi.Protect & (PAGE_READWRITE | PAGE_EXECUTE_READWRITE | PAGE_WRITECOPY)) &&
                    !(mbi.Protect & (PAGE_GUARD | PAGE_NOACCESS | PAGE_NOCACHE | PAGE_WRITECOMBINE));
        for (size_t off = 0; take && off < size; off += buf.size()) {
            size_t n = size - off < buf.size() ? size - off : buf.size();
            SIZE_T got = 0;
            if (!ReadProcessMemory(GetCurrentProcess(), (void*)(base + off), buf.data(), n, &got) || got < 4) continue;
            const uint32_t* w = (const uint32_t*)buf.data();
            for (size_t i = 0; i < got / 4; ++i) {
                if (w[i] != mg && w[i] != mh) continue;
                uint8_t* at = (uint8_t*)(base + off + i * 4);
                bool isBlock = false;
                for (auto& c : s_known) if (at == c.data + kOffDist) isBlock = true;
                if (++hits > 60) continue;
                Log("Camera debug: marker %s at %p%s (region %p, %u KB, allocated at %p, type %lx)", w[i] == mg ? "ground" : "hunter", at,
                    isBlock ? " = the block" : "", mbi.BaseAddress, (unsigned)(mbi.RegionSize >> 10), mbi.AllocationBase, mbi.Type);
                if (isBlock) continue;
                uint32_t d[64] = {};
                ReadMem(at - 0x80, d, sizeof(d));
                for (int r = 0; r < 64; r += 8)
                    Log("    %+05X: %08X %08X %08X %08X %08X %08X %08X %08X", r * 4 - 0x80, d[r], d[r + 1], d[r + 2], d[r + 3], d[r + 4],
                        d[r + 5], d[r + 6], d[r + 7]);
            }
        }
        a = base + size;
        if (a < base) break;
    }
    Log("Camera debug: %d markers in memory (%lu ms)", hits, GetTickCount() - t0);
}

extern volatile float g_camM[16];
extern volatile LONG g_camSeq;
static bool s_camLog = false;
static void CamDebugFrame() {
    if (!g_cfg.dbgFxKeys) return;
    static bool prev[10] = {};
    static const int kKey[10] = {VK_F2, VK_F3, VK_F9, VK_F4, VK_F10, VK_F11, 0, VK_F5, VK_F6, VK_F7};
    bool shift = (GetAsyncKeyState(VK_SHIFT) & 0x8000) != 0, ctrl = (GetAsyncKeyState(VK_CONTROL) & 0x8000) != 0;
    for (int k = 0; k < 10; ++k) {
        bool down = shift && !ctrl && kKey[k] && (GetAsyncKeyState(kKey[k]) & 0x8000) != 0;
        if (down && !prev[k]) {
            int kind; uint32_t off;
            switch (k) {
            case 0: CamApply(true); ListTable(); break;
            case 1: case 3:
                s_cand = (s_cand + (k == 3 ? 1 : kNG + kNC - 1)) % (kNG + kNC);
                CandInfo(&kind, &off);
                Log("Camera debug: field %s +%03X", kind ? "combat" : "ground", off);
                break;
            case 7: ApplyCand(0); break;
            case 8: ApplyCand(1); break;
            case 9: ApplyCand(2); break;
            case 2: ApplyCand(4); break;
            case 5: RestoreAll(); break;
            case 4: s_camLog = !s_camLog; Log("Camera debug: log %s", s_camLog ? "on" : "off"); break;
            }
        }
        prev[k] = down;
    }
    static bool prevM[2] = {};
    bool cs = shift && (GetAsyncKeyState(VK_CONTROL) & 0x8000);
    bool m6 = cs && (GetAsyncKeyState(VK_F6) & 0x8000), m7 = cs && (GetAsyncKeyState(VK_F7) & 0x8000);
    if (m6 && !prevM[0]) MarkDist();
    if (m7 && !prevM[1]) FindMarks();
    prevM[0] = m6; prevM[1] = m7;
    static DWORD last = 0;
    if (s_camLog && GetTickCount() - last >= 250) {
        last = GetTickCount();
        float m[16]; for (int i = 0; i < 16; ++i) m[i] = g_camM[i];
        Log("Cam pos %8.3f %8.3f %8.3f r0 %6.3f %6.3f %6.3f r1 %6.3f %6.3f %6.3f r2 %6.3f %6.3f %6.3f fov %.2f", m[12], m[13], m[14],
            m[0], m[1], m[2], m[4], m[5], m[6], m[8], m[9], m[10], FovLastIn());
    }
}

// Debug (dbgPerf, Ctrl+Shift+F8): asks for a camera shake the way the game does (GameLogic 0x1008e430: event 0x201bb48
// to the camera with a strength), strengths 1 to 8 in turn.
static void ShakeTest() {
    static bool was = false; static int level = 0;
    bool k = g_cfg.dbgPerf && (GetAsyncKeyState(VK_CONTROL) & 0x8000) && (GetAsyncKeyState(VK_SHIFT) & 0x8000) && (GetAsyncKeyState(VK_F8) & 0x8000);
    if (k && !was) {
        uint8_t* gl = (uint8_t*)GetModuleHandleW(L"GameLogic.dll");
        static const uint8_t sig[] = {0x8B, 0x81, 0xC4, 0x02, 0x00, 0x00, 0x83, 0xEC, 0x10, 0x83, 0xF8, 0x0E};
        if (gl && !memcmp(gl + 0x8e430, sig, sizeof(sig))) {
            level = level % 8 + 1;
            typedef int (__cdecl* GetUi_t)(int, uint32_t);
            typedef int (__cdecl* Post_t)(uint32_t, int, uint32_t, void*);
            int ent = ((GetUi_t)*(void**)(*(uint8_t**)(gl + 0x4e2420) + 0xc8))(0x105, 0xdb19a4c0);
            struct { void* vt; int zero, level, ent; } m = {gl + 0x47878c, 0, level, ent};
            ((Post_t)**(void***)(gl + 0x4e2434))(*(uint32_t*)(gl + 0x491b64), 0, 0x201bb48, &m);
            Log("Camera debug: shake of strength %d asked for (camera shake %s)", level, g_cfg.cameraShake ? "on" : "off");
        }
    }
    was = k;
}

// Called every frame (game thread).
void CameraFrame() {
    ShakeTest();
    if (!s_dbgWrites.empty()) { CamDebugFrame(); return; }   // debug values stand until Shift+F11
    CamApply(false);
    CamDebugFrame();
}
