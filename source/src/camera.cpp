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
//   payload +0x80   pitch (10 degrees);
//   payload +0x8C, +0x90  how fast the camera turns sideways and up / down with the stick all the way, in degrees per
//                   second (180 in most, 100 to 130 in a few). CAMERA SPEED above 100% raises these.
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
// Small, Medium ... MegaRumbleOfDeath, and one named NoShake). Each is loaded as a clip object {0x88A594, its name's
// hash, ...} whose keys hang at +0x5C (an array of one, which +0x64 points to; the count is at +0x68). Switched off,
// every one of them points at NoShake's keys. (A block in the table above says which clip belongs to each strength,
// but the game has read it by the time anything could be changed there; it only tells that the clips are loaded.)
static const uint32_t kShakeId = 0xAE307987, kNoShake = 0x48E4B7E2, kClipClass = 0x88A594;
static const uint32_t kShakes[] = {0x958FD2DE, 0x15454745, 0xF776ADD6, 0x67699A34, 0x23A4461C, 0xD8F43709, 0x76E804AE, 0x1A228B6A, 0xA199B039,
                                   0xFDE1685E, 0x46813880, 0xCC178220, 0xE69B9010, 0xA00117FF, 0xC1B447B0, 0x0EF0F34E};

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
//               block data +0x78; X + 0x050 the auto-centering speed in radians per second, block data +0x94;
//               X + 0x03C and +0x040 the stick's turn speeds, block data +0x88 / +0x8C, and +0x044 / +0x048 five times
//               those: how fast the turn gets there);
//   X + 0x198   a table of distance / height / depth / pitch for each way of moving: standing first (the standing
//               distance, block data +0x74, +0x78, the pitch in radians), then walking (block data +0x164, ...).
// When a setting changes, the memory is searched for these (every value checked against the block) and the
// standing distance and turn speed are changed there too, so the change shows at once. The search runs in a
// thread of its own (about 0.2 s).
static const uint32_t kLiveTable = 0x198, kLiveSpeed = 0x50, kLiveStick = 0x3C, kLiveStickAcc = 0x44;
struct LiveJob { float dist, distMove, speed, newDist, newSpeed; uint32_t b74, b78, b164; float stick[2], newStick[2]; };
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
                    for (int k = 0; k < 2; ++k) {
                        float now; memcpy(&now, &w[i + kLiveStick / 4 + k], 4);
                        // what it can be: the game's speed, or that times what the setting was
                        if (j.stick[k] > 1.f && now >= Rad(j.stick[k]) * 0.999f && now <= Rad(j.stick[k]) * 4.01f && fabsf(now - Rad(j.newStick[k])) > 1e-5f) {
                            float acc; memcpy(&acc, &w[i + kLiveStickAcc / 4 + k], 4);
                            WriteMemF(at + kLiveStick + 4 * k, Rad(j.newStick[k]));
                            if (fabsf(acc - 5.f * now) < 0.01f * now) WriteMemF(at + kLiveStickAcc + 4 * k, 5.f * Rad(j.newStick[k]));
                        }
                    }
                    if (g_cfg.dbgPerf) { const float* f = (const float*)&w[i]; for (int r = 0; r < 0x60 / 4; r += 8) Log("Camera in use %p +%03X: %g %g %g %g %g %g %g %g", at, r * 4, f[r], f[r + 1], f[r + 2], f[r + 3], f[r + 4], f[r + 5], f[r + 6], f[r + 7]); }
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

struct ShakeClip { uint32_t at, hash, keys; };
static std::vector<ShakeClip> s_shakes;            // only used by the thread below
static uint32_t s_noShakeKeys = 0;
static volatile LONG s_shakeWant = 1, s_shakeScan = 0;
static HANDLE s_shakeEvent = nullptr;
static bool ShakeClipAt(uint32_t at, uint32_t* hash, uint32_t* keys) {
    uint32_t o[0x1B];
    if (!SafeCopy(o, (const void*)(uintptr_t)at, sizeof(o)) || o[0] != kClipClass || o[0x1A] != 1 || o[0x19] != at + 0x5C) return false;
    *hash = o[1]; *keys = o[0x17];
    return true;
}
static void ShakeScan() {
    static std::vector<uint8_t> buf((1 << 20) + 16);
    std::vector<ShakeClip> found; uint32_t none = 0;
    MEMORY_BASIC_INFORMATION mbi;
    for (uintptr_t a = 0x10000; a < 0xFFFF0000u && VirtualQuery((void*)a, &mbi, sizeof(mbi)); ) {
        uintptr_t base = (uintptr_t)mbi.BaseAddress; size_t size = mbi.RegionSize;
        if (base + size <= a) break;
        bool take = mbi.State == MEM_COMMIT && mbi.Type == MEM_PRIVATE && (mbi.Protect & (PAGE_READWRITE | PAGE_EXECUTE_READWRITE)) &&
                    !(mbi.Protect & (PAGE_GUARD | PAGE_NOCACHE | PAGE_WRITECOMBINE));
        for (size_t off = 0; take && off < size; off += 1 << 20) {
            size_t n = std::min(size - off, buf.size()); SIZE_T got = 0;
            if (!ReadProcessMemory(GetCurrentProcess(), (void*)(base + off), buf.data(), n, &got)) continue;
            const uint32_t* w = (const uint32_t*)buf.data();
            for (size_t i = 0; i + 1 < got / 4 && i < (1 << 18); ++i) {
                if (w[i] != kClipClass) continue;
                uint32_t h, k, at = (uint32_t)(base + off + i * 4);
                if (!ShakeClipAt(at, &h, &k)) continue;
                if (h == kNoShake) none = k;
                for (uint32_t s : kShakes) if (h == s) found.push_back({at, h, k});
            }
        }
        a = base + size; if (a < base) break;
    }
    for (auto& f : found) if (f.keys == s_noShakeKeys || f.keys == none)      // changed before: its own keys are the ones kept
        for (auto& s : s_shakes) if (s.at == f.at && s.hash == f.hash) f.keys = s.keys;
    s_shakes.swap(found); s_noShakeKeys = none;
    Log("Camera shake: %d of %d shake animations found%s", (int)s_shakes.size(), (int)(sizeof(kShakes) / 4), none ? "" : ", but not the still one");
}
static DWORD WINAPI ShakeThread(void*) {
    LONG applied = 1;
    for (;;) {
        WaitForSingleObject(s_shakeEvent, INFINITE);
        LONG want = s_shakeWant;
        if (InterlockedExchange(&s_shakeScan, 0) || (!want && s_shakes.empty())) { ShakeScan(); applied = -1; }
        if (want == applied || !s_noShakeKeys) continue;
        int n = 0;
        for (auto& s : s_shakes) {
            uint32_t h, k, v = want ? s.keys : s_noShakeKeys; SIZE_T got = 0;
            if (ShakeClipAt(s.at, &h, &k) && h == s.hash && k != v && WriteProcessMemory(GetCurrentProcess(), (void*)(uintptr_t)(s.at + 0x5C), &v, 4, &got)) ++n;
        }
        applied = want;
        Log("Camera shake %s (%d animations changed)", want ? "on" : "off", n);
    }
}
// block: the shake block, as long as it is loaded. Nothing is done until the setting is off for the first time.
static void ShakeApply(uint8_t* block) {
    static uint8_t* seen = nullptr; static int last = 1;
    const int want = g_cfg.cameraShake ? 1 : 0;
    if (want == last && (block == seen || last)) { seen = block; return; }
    if (!s_shakeEvent) {
        s_shakeEvent = CreateEventW(nullptr, FALSE, FALSE, nullptr);
        HANDLE t = s_shakeEvent ? CreateThread(nullptr, 0, ShakeThread, nullptr, 0, nullptr) : nullptr;
        if (!t) { Log("Camera shake: no thread, left alone"); last = want; return; }
        CloseHandle(t);
    }
    if (block != seen) InterlockedExchange(&s_shakeScan, 1);
    seen = block; last = want;
    InterlockedExchange(&s_shakeWant, want);
    SetEvent(s_shakeEvent);
}

// CAMERA SPEED X / Y above 100%: the stick is at its end at 100%, so the cameras' own speeds are raised. Every camera
// block takes part (swinging, crawling, fights...). Once a second, and only while a speed is above 100% or was.
static const uint32_t kOffStick = 0x88;                          // data offset of the two speeds
struct StickSpeed { uint8_t* data; uint32_t id; float game[2], set[2]; };
static std::vector<StickSpeed> s_stick;
extern volatile DWORD g_lastMouseMove, g_lastStick;
// The factor for one axis: 1 up to 100% (the stick itself is scaled then) and while the mouse is what turns the camera.
static float StickFactor(int axis) {
    float k = axis ? g_cfg.camSensY : g_cfg.camSensX;
    const DWORD m = g_lastMouseMove, st = g_lastStick;
    if (k <= 1.f || (m && (int)(m - st) > 0)) return 1.f;
    return std::min(k, 4.f);
}
static float StickWant(float game, int axis) { return game > 1.f ? game * StickFactor(axis) : game; }
static void StickApply() {
    static DWORD last = 0; static float lx = 1.f, ly = 1.f; static bool on = false;
    const float fx = StickFactor(0), fy = StickFactor(1);
    const bool want = fx > 1.f || fy > 1.f, changed = lx != fx || ly != fy;
    DWORD now = GetTickCount();
    if ((!want && !on) || (!changed && now - last < 1000)) return;
    last = now; lx = fx; ly = fy; on = want;
    static TBlock blocks[8192];
    int n = TableBlocks(blocks, 8192, false);
    std::vector<StickSpeed> keep;
    for (int i = 0; i < n; ++i) {
        uint8_t* d = blocks[i].data;
        if (!LooksLikeCamera(d)) continue;
        float cur[2];
        if (!ReadMem(d + kOffStick, cur, 8) || !(cur[0] >= 0.f && cur[0] < 3000.f && cur[1] >= 0.f && cur[1] < 3000.f)) continue;
        StickSpeed e = {d, blocks[i].id, {cur[0], cur[1]}, {cur[0], cur[1]}};
        for (auto& o : s_stick) if (o.data == d && o.id == e.id && o.set[0] == cur[0] && o.set[1] == cur[1]) e = o;
        for (int k = 0; k < 2; ++k) { float v = StickWant(e.game[k], k); if (v != e.set[k] && WriteMemF(d + kOffStick + 4 * k, v)) e.set[k] = v; }
        keep.push_back(e);
    }
    if (keep.size() != s_stick.size() || changed) { static int logs = 0; if (++logs <= 40) Log("Camera turn speed %.0f%% / %.0f%% (%d cameras)", fx * 100.f, fy * 100.f, (int)keep.size()); }
    s_stick.swap(keep);
}

// Every quarter second: new blocks get their values, changed settings are written, and blocks the game has let
// go of are forgotten. A block is only written while it is still in the table and still holds what was written.
static void CamApply(bool force) {
    static DWORD last = 0;
    DWORD now = GetTickCount();
    if (!force && now - last < 250) return;
    last = now;
    if (!TableKnown()) return;
    static float sx = 1.f, sy = 1.f;
    const float fx = StickFactor(0), fy = StickFactor(1);
    const bool stickChanged = sx != fx || sy != fy;
    sx = fx; sy = fy;
    StickApply();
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
        if (stickChanged) changed = true;
        if (changed && k) {          // a setting changed (not a block just loaded): the camera in use too
            LiveJob j = {c.dist, c.distMove, c.speed, wd, ws, 0, 0, 0, {0, 0}, {0, 0}};
            float st[2];
            if (ReadMem(d + kOffStick, st, 8)) for (int q = 0; q < 2; ++q) j.stick[q] = j.newStick[q] = st[q];
            for (auto& o : s_stick) if (o.data == d && o.id == c.id) for (int q = 0; q < 2; ++q) { j.stick[q] = o.game[q]; j.newStick[q] = o.set[q]; }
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

// Called every frame (game thread).
void CameraFrame() {
    if (!s_dbgWrites.empty()) { CamDebugFrame(); return; }   // debug values stand until Shift+F11
    CamApply(false);
    CamDebugFrame();
}
