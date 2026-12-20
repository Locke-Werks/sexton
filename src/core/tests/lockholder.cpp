// SPDX-License-Identifier: GPL-3.0-or-later
// Test helper: opens argv[1] with no sharing, prints "ready", and holds it
// until its stdin closes or it is ended.
#include "crt_quiet.h"

#include <windows.h>

#include <cstdio>

int wmain(int argc, wchar_t** argv)
{
    if (argc != 2) {
        return 2;
    }
    HANDLE h = CreateFileW(argv[1], GENERIC_READ | GENERIC_WRITE, 0, nullptr, OPEN_ALWAYS, 0, nullptr);
    if (h == INVALID_HANDLE_VALUE) {
        return 3;
    }
    std::puts("ready");
    std::fflush(stdout);
    char c;
    DWORD got;
    while (ReadFile(GetStdHandle(STD_INPUT_HANDLE), &c, 1, &got, nullptr) && got) {
    }
    CloseHandle(h);
    return 0;
}
