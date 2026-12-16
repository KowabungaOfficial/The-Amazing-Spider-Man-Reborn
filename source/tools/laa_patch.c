// Sets the "large address aware" flag on Game.exe so the 32-bit game can use 4 GB of memory.
// Keeps a backup as Game.exe.4gb-backup. Run once from the game folder (or drop Game.exe on it).
#include <windows.h>
#include <stdio.h>
#include <stddef.h>

int wmain(int argc, wchar_t** argv) {
    wchar_t path[MAX_PATH];
    if (argc > 1) wcsncpy(path, argv[1], MAX_PATH);
    else {
        GetModuleFileNameW(NULL, path, MAX_PATH);
        wchar_t* s = wcsrchr(path, L'\\'); if (s) *s = 0;
        s = wcsrchr(path, L'\\');                               // tool lives in <game>\ASMReborn
        if (s && !_wcsicmp(s + 1, L"ASMReborn")) *s = 0;
        wcscat(path, L"\\Game.exe");
    }
    HANDLE f = CreateFileW(path, GENERIC_READ | GENERIC_WRITE, 0, NULL, OPEN_EXISTING, 0, NULL);
    if (f == INVALID_HANDLE_VALUE) {
        wprintf(L"Could not open %ls (error %lu). Close the game and try again.\n", path, GetLastError());
        getchar(); return 1;
    }
    IMAGE_DOS_HEADER dos; IMAGE_NT_HEADERS32 nt; DWORD rd;
    ReadFile(f, &dos, sizeof(dos), &rd, NULL);
    SetFilePointer(f, dos.e_lfanew, NULL, FILE_BEGIN);
    ReadFile(f, &nt, sizeof(nt), &rd, NULL);
    if (dos.e_magic != IMAGE_DOS_SIGNATURE || nt.Signature != IMAGE_NT_SIGNATURE || nt.FileHeader.Machine != IMAGE_FILE_MACHINE_I386) {
        wprintf(L"%ls is not a 32-bit Windows program.\n", path); CloseHandle(f); getchar(); return 1;
    }
    if (nt.FileHeader.Characteristics & IMAGE_FILE_LARGE_ADDRESS_AWARE) {
        wprintf(L"Already patched: %ls can use 4 GB of memory.\n", path); CloseHandle(f); getchar(); return 0;
    }
    CloseHandle(f);
    wchar_t bak[MAX_PATH]; swprintf(bak, MAX_PATH, L"%ls.4gb-backup", path);
    if (!CopyFileW(path, bak, TRUE) && GetLastError() != ERROR_FILE_EXISTS) {
        wprintf(L"Could not write the backup %ls (error %lu).\n", bak, GetLastError()); getchar(); return 1;
    }
    f = CreateFileW(path, GENERIC_READ | GENERIC_WRITE, 0, NULL, OPEN_EXISTING, 0, NULL);
    nt.FileHeader.Characteristics |= IMAGE_FILE_LARGE_ADDRESS_AWARE;
    LONG off = dos.e_lfanew + 4 + offsetof(IMAGE_FILE_HEADER, Characteristics);
    SetFilePointer(f, off, NULL, FILE_BEGIN);
    WriteFile(f, &nt.FileHeader.Characteristics, 2, &rd, NULL);
    CloseHandle(f);
    wprintf(L"Done: %ls can now use 4 GB of memory.\nBackup: %ls\n", path, bak);
    getchar();
    return 0;
}
