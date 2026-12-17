// Data patches: Data\Common.pkz (the settings menu's new rows and the mod's words) and Data\BaseGameplay.pkz (the
// pause menu's QUIT GAME row, 1.10), each from ASMReborn\data\<name>.asmrpatch.
//
// The package is a chunk tree packed in 32 KB zlib blocks. The mod's data (ASMReborn\data\Common.asmrpatch,
// made by tools/build_patch.py) adds two new sections at the end of the root chunk: a text section with an
// "ASMReborn_Text" table for each of the six languages, and an entity section with the new rows, copied from
// the game's own IN-WORLD MARKERS row. Nothing of the original data moves, so applying it only rewrites the
// package header (64 KB), the first block (it holds the root chunk's size) and appends the new blocks.
// The original header and first block are kept in ASMReborn\backup\, so the change can be undone exactly.
#include "common.h"
#include <vector>

bool g_nativeData = false;   // Common.pkz holds the new rows (the native menu code may use them)
bool g_pauseData = false;    // BaseGameplay.pkz holds the pause menu's QUIT GAME row

static uint32_t Crc32(const uint8_t* p, size_t n) {
    static uint32_t t[256];
    if (!t[1]) for (uint32_t i = 0; i < 256; ++i) { uint32_t c = i; for (int k = 0; k < 8; ++k) c = c & 1 ? (c >> 1) ^ 0xEDB88320u : c >> 1; t[i] = c; }
    uint32_t c = 0xFFFFFFFFu;
    while (n--) c = (c >> 8) ^ t[(c ^ *p++) & 0xFF];
    return c ^ 0xFFFFFFFFu;
}

static bool ReadFileAll(const std::wstring& path, std::vector<uint8_t>& out) {
    HANDLE f = CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING, 0, nullptr);
    if (f == INVALID_HANDLE_VALUE) return false;
    LARGE_INTEGER sz; GetFileSizeEx(f, &sz);
    bool ok = sz.QuadPart > 0 && sz.QuadPart < (64ll << 20);
    DWORD rd = 0;
    if (ok) { out.resize((size_t)sz.QuadPart); ok = ReadFile(f, out.data(), (DWORD)out.size(), &rd, nullptr) && rd == out.size(); }
    CloseHandle(f);
    return ok;
}

struct PatchFile {
    uint32_t origSize, origCrc, newSize, newCrc, headLen;
    struct Write { uint32_t off, len; const uint8_t* data; };
    std::vector<Write> writes;
    std::vector<uint8_t> raw;
    bool Load(const std::wstring& path) {
        if (!ReadFileAll(path, raw) || raw.size() < 32 || memcmp(raw.data(), "APKZ", 4)) return false;
        const uint32_t* h = (const uint32_t*)(raw.data() + 4);
        if (h[0] != 1) return false;
        origSize = h[1]; origCrc = h[2]; newSize = h[3]; newCrc = h[4]; headLen = h[5];
        uint32_t n = h[6];
        size_t p = 32;
        for (uint32_t i = 0; i < n; ++i) {
            if (p + 8 > raw.size()) return false;
            Write w; memcpy(&w.off, &raw[p], 4); memcpy(&w.len, &raw[p + 4], 4); p += 8;
            if (p + w.len > raw.size()) return false;
            w.data = &raw[p]; p += w.len;
            writes.push_back(w);
        }
        return headLen > 0 && headLen < (16u << 20);
    }
};

static bool ReadAt(HANDLE f, uint64_t off, void* buf, DWORD n) {
    LARGE_INTEGER li; li.QuadPart = (LONGLONG)off;
    DWORD rd = 0;
    return SetFilePointerEx(f, li, nullptr, FILE_BEGIN) && ReadFile(f, buf, n, &rd, nullptr) && rd == n;
}
static bool WriteAt(HANDLE f, uint64_t off, const void* buf, DWORD n) {
    LARGE_INTEGER li; li.QuadPart = (LONGLONG)off;
    DWORD wr = 0;
    return SetFilePointerEx(f, li, nullptr, FILE_BEGIN) && WriteFile(f, buf, n, &wr, nullptr) && wr == n;
}
static bool Truncate(HANDLE f, uint64_t size) {
    LARGE_INTEGER li; li.QuadPart = (LONGLONG)size;
    return SetFilePointerEx(f, li, nullptr, FILE_BEGIN) && SetEndOfFile(f);
}

// One package: Data\<name>.pkz with ASMReborn\data\<name>.asmrpatch; what tells what the patch adds, for the log.
// True when the package holds the patch afterwards.
static bool ApplyOne(const wchar_t* name, const char* what) {
    std::wstring n = name;
    std::wstring pkz = g_gameDir + L"Data\\" + n + L".pkz";
    std::wstring patchPath = g_modDir + L"data\\" + n + L".asmrpatch";
    std::wstring backupDir = g_modDir + L"backup";
    std::wstring backup = backupDir + L"\\" + n + L".pkz.head";

    PatchFile P;
    bool havePatch = P.Load(patchPath);
    if (!havePatch) { Log("Menu data: ASMReborn\\data\\%ls.asmrpatch missing; %ls.pkz left as it is", name, name); return false; }
    HANDLE f = CreateFileW(pkz.c_str(), GENERIC_READ | GENERIC_WRITE, FILE_SHARE_READ, nullptr, OPEN_EXISTING, 0, nullptr);
    bool writable = f != INVALID_HANDLE_VALUE;
    if (!writable) f = CreateFileW(pkz.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING, 0, nullptr);
    if (f == INVALID_HANDLE_VALUE) { Log("Menu data: cannot open Data\\%ls.pkz (error %lu)", name, GetLastError()); return false; }
    LARGE_INTEGER sz; GetFileSizeEx(f, &sz);
    uint32_t headLen = havePatch ? P.headLen : 0x18000;
    std::vector<uint8_t> head(headLen);
    bool readOk = sz.QuadPart >= headLen && ReadAt(f, 0, head.data(), headLen);
    uint32_t crc = readOk ? Crc32(head.data(), headLen) : 0;

    bool isNew = havePatch && readOk && (uint64_t)sz.QuadPart == P.newSize && crc == P.newCrc;
    bool isOrig = havePatch && readOk && (uint64_t)sz.QuadPart == P.origSize && crc == P.origCrc;
    bool want = g_cfg.nativeRows && havePatch;

    if (isNew && want) { CloseHandle(f); Log("Menu data: %ls.pkz has %s", name, what); return true; }
    if (isOrig && !want) { CloseHandle(f); return false; }
    if (!writable) {
        CloseHandle(f);
        Log("Menu data: Data\\%ls.pkz is read-only here; %s stay off", name, what);
        return false;
    }

    // Anything other than the original or the current patch: an older version of this patch, or the setting
    // was turned off. Go back to the original first, from the saved header.
    if (!isOrig) {
        std::vector<uint8_t> orig;
        if (!ReadFileAll(backup, orig) || orig.size() < 64) {
            CloseHandle(f);
            Log("Menu data: %ls.pkz is not the version this mod knows (size %lld) and there is no backup; left alone", name, sz.QuadPart);
            return false;
        }
        uint32_t origSize; memcpy(&origSize, orig.data(), 4);
        const uint8_t* oh = orig.data() + 4;
        DWORD ohLen = (DWORD)orig.size() - 4;
        if (!WriteAt(f, 0, oh, ohLen) || !Truncate(f, origSize)) {
            CloseHandle(f);
            Log("Menu data: could not restore %ls.pkz from the backup (error %lu)", name, GetLastError());
            return false;
        }
        FlushFileBuffers(f);
        Log("Menu data: %ls.pkz restored to the original", name);
        if (!want) { CloseHandle(f); return false; }
        GetFileSizeEx(f, &sz);
        readOk = ReadAt(f, 0, head.data(), headLen);
        crc = readOk ? Crc32(head.data(), headLen) : 0;
        if (!(readOk && (uint64_t)sz.QuadPart == P.origSize && crc == P.origCrc)) {
            CloseHandle(f);
            Log("Menu data: the restored %ls.pkz is not the version this patch is for; %s stay off", name, what);
            return false;
        }
    }
    if (!want) { CloseHandle(f); return false; }

    // Save the original bytes this patch replaces (with the original size in front). The file was just checked
    // to be the original, so the backup is always rewritten: it then covers exactly what this version changes.
    CreateDirectoryW(backupDir.c_str(), nullptr);
    {
        std::wstring tmp = backup + L".new";
        HANDLE b = CreateFileW(tmp.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
        DWORD wr = 0;
        uint32_t os = P.origSize;
        bool ok = b != INVALID_HANDLE_VALUE && WriteFile(b, &os, 4, &wr, nullptr) && WriteFile(b, head.data(), headLen, &wr, nullptr) && wr == headLen;
        if (b != INVALID_HANDLE_VALUE) { ok = FlushFileBuffers(b) && ok; CloseHandle(b); }
        if (!ok || !MoveFileExW(tmp.c_str(), backup.c_str(), MOVEFILE_REPLACE_EXISTING)) {
            DeleteFileW(tmp.c_str()); CloseHandle(f);
            Log("Menu data: could not write the backup; %ls.pkz left alone", name);
            return false;
        }
    }
    // New blocks first, then the header and first block that make them part of the package.
    bool ok = true;
    for (auto& w : P.writes) if (w.off >= headLen) ok = ok && WriteAt(f, w.off, w.data, w.len);
    if (ok) for (auto& w : P.writes) if (w.off < headLen) ok = ok && WriteAt(f, w.off, w.data, w.len);
    ok = ok && FlushFileBuffers(f);
    GetFileSizeEx(f, &sz);
    readOk = ok && ReadAt(f, 0, head.data(), headLen);
    bool good = readOk && (uint64_t)sz.QuadPart == P.newSize && Crc32(head.data(), headLen) == P.newCrc;
    if (!good) {
        // put the original back
        Log("Menu data: the patched %ls.pkz did not check out; restoring it", name);
        std::vector<uint8_t> orig;
        if (ReadFileAll(backup, orig) && orig.size() > 4) { WriteAt(f, 0, orig.data() + 4, (DWORD)orig.size() - 4); Truncate(f, P.origSize); }
        CloseHandle(f);
        Log("Menu data: writing %ls.pkz failed (error %lu); original kept", name, GetLastError());
        return false;
    }
    CloseHandle(f);
    Log("Menu data: added %s to %ls.pkz (original header saved in ASMReborn\\backup)", what, name);
    return true;
}

// Called from DllMain, before the game opens its data.
void PkzPatchApply() {
    g_nativeData = ApplyOne(L"Common", "the new settings rows and main menu words");
    g_pauseData = ApplyOne(L"BaseGameplay", "the pause menu's QUIT GAME row");
}
