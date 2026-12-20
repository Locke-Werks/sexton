// SPDX-License-Identifier: GPL-3.0-or-later
// The known process for the attribution test: writes <dir>\a.txt, renames it to
// b.txt, deletes b.txt, with gaps so each step has a distinct timestamp.
#include <windows.h>

#include <string>

int wmain(int argc, wchar_t** argv) {
    if (argc < 2) return 2;
    const std::wstring dir = argv[1];
    const std::wstring a = dir + L"\\a.txt", b = dir + L"\\b.txt";

    HANDLE h = CreateFileW(a.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (h == INVALID_HANDLE_VALUE) return 3;
    const char text[] = "written by the sexton history test helper\n";
    DWORD wrote = 0;
    if (!WriteFile(h, text, sizeof text - 1, &wrote, nullptr)) return 4;
    FlushFileBuffers(h);
    CloseHandle(h);
    Sleep(300);
    if (!MoveFileExW(a.c_str(), b.c_str(), MOVEFILE_REPLACE_EXISTING)) return 5;
    Sleep(300);
    if (!DeleteFileW(b.c_str())) return 6;
    return 0;
}
