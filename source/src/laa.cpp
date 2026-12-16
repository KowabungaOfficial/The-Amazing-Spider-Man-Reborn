// Automatic 4GB patch: sets the "large address aware" flag on Game.exe so the 32-bit game can use 4 GB
// of memory instead of 2 GB (PCGamingWiki: fewer out-of-memory crashes). Done once, from DllMain, on the
// file only (the running game's memory is not touched). A running .exe cannot be overwritten but it can
// be renamed, so the patched copy takes Game.exe's name and the game restarts into it.
#include "common.h"
#include <vector>

bool g_laaRestart = false;

static std::wstring ExePath() {
    wchar_t p[MAX_PATH];
    GetModuleFileNameW(nullptr, p, MAX_PATH);
    return p;
}

static bool ReadAll(const std::wstring& path, std::vector<uint8_t>& out) {
    HANDLE f = CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING, 0, nullptr);
    if (f == INVALID_HANDLE_VALUE) return false;
    LARGE_INTEGER sz; GetFileSizeEx(f, &sz);
    bool ok = sz.QuadPart > 0 && sz.QuadPart < (256ll << 20);
    if (ok) {
        out.resize((size_t)sz.QuadPart);
        DWORD rd = 0;
        ok = ReadFile(f, out.data(), (DWORD)out.size(), &rd, nullptr) && rd == out.size();
    }
    CloseHandle(f);
    return ok;
}

static bool WriteAll(const std::wstring& path, const std::vector<uint8_t>& data) {
    HANDLE f = CreateFileW(path.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (f == INVALID_HANDLE_VALUE) return false;
    DWORD wr = 0;
    bool ok = WriteFile(f, data.data(), (DWORD)data.size(), &wr, nullptr) && wr == data.size();
    ok = FlushFileBuffers(f) && ok;
    CloseHandle(f);
    if (!ok) DeleteFileW(path.c_str());
    return ok;
}

// Called from DllMain in the game process, before anything else touches the game.
void AutoLaa() {
    std::wstring exe = ExePath();
    std::wstring old = exe + L".asmr-old", tmp = exe + L".asmr-new", bak = exe + L".4gb-backup";
    DeleteFileW(old.c_str());   // left over from the last patch, no longer in use
    if (LaaApplied()) return;
    if (!g_cfg.autoLaa) { Log("Note: Game.exe is not large-address-aware (automatic 4GB patch is off)"); return; }

    std::vector<uint8_t> img;
    if (!ReadAll(exe, img) || img.size() < 0x400) { Log("4GB patch: could not read Game.exe"); return; }
    auto dos = (IMAGE_DOS_HEADER*)img.data();
    if (dos->e_magic != IMAGE_DOS_SIGNATURE || (size_t)dos->e_lfanew + sizeof(IMAGE_NT_HEADERS32) > img.size()) return;
    auto nt = (IMAGE_NT_HEADERS32*)(img.data() + dos->e_lfanew);
    if (nt->Signature != IMAGE_NT_SIGNATURE || nt->FileHeader.Machine != IMAGE_FILE_MACHINE_I386) return;
    if (nt->FileHeader.Characteristics & IMAGE_FILE_LARGE_ADDRESS_AWARE) {
        Log("4GB patch: Game.exe on disk is already patched; it applies from the next start");
        return;
    }
    if (!CopyFileW(exe.c_str(), bak.c_str(), TRUE) && GetLastError() != ERROR_FILE_EXISTS) {
        Log("4GB patch: could not write the backup (error %lu); Game.exe left as it is", GetLastError());
        return;
    }
    nt->FileHeader.Characteristics |= IMAGE_FILE_LARGE_ADDRESS_AWARE;
    if (!WriteAll(tmp, img)) { Log("4GB patch: could not write the patched copy (error %lu)", GetLastError()); return; }
    if (!MoveFileExW(exe.c_str(), old.c_str(), MOVEFILE_REPLACE_EXISTING)) {
        Log("4GB patch: could not rename Game.exe (error %lu); folder may be read-only", GetLastError());
        DeleteFileW(tmp.c_str());
        return;
    }
    if (!MoveFileExW(tmp.c_str(), exe.c_str(), 0)) {
        Log("4GB patch: could not put the patched copy in place (error %lu); original restored", GetLastError());
        MoveFileExW(old.c_str(), exe.c_str(), 0);
        DeleteFileW(tmp.c_str());
        return;
    }
    Log("4GB patch applied to Game.exe (backup: Game.exe.4gb-backup); restarting into it");
    g_laaRestart = true;
}
