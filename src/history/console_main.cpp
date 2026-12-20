// SPDX-License-Identifier: GPL-3.0-or-later
// sexton-history --console            trace and print every recorded change until ctrl+c
// sexton-history --writers <file>     print the recorded writers of a file
// sexton-history --timeline <folder> [days]
// Optional --root <dir> before the command overrides the store location.
#include "sexton/history.h"

#include <windows.h>

#include <cstdio>
#include <cwchar>
#include <string>

using namespace sexton::history;

namespace {
HANDLE g_quit = nullptr;

BOOL WINAPI onCtrl(DWORD) {
    SetEvent(g_quit);
    return TRUE;
}

std::wstring fmt(std::uint64_t ft) {
    FILETIME f{DWORD(ft), DWORD(ft >> 32)}, lf;
    SYSTEMTIME st;
    FileTimeToLocalFileTime(&f, &lf);
    FileTimeToSystemTime(&lf, &st);
    wchar_t b[64];
    swprintf(b, 64, L"%04u-%02u-%02u %02u:%02u:%02u.%03u", st.wYear, st.wMonth, st.wDay, st.wHour, st.wMinute,
             st.wSecond, st.wMilliseconds);
    return b;
}

void print(const Change& c, void*) {
    wprintf(L"%s  %-6s  %6lu  %s  %s%s%s\n", fmt(c.time).c_str(), opName(c.op), c.pid, c.image.c_str(),
            c.path.c_str(), c.newPath.empty() ? L"" : L" -> ", c.newPath.c_str());
    fflush(stdout);
}
} // namespace

int wmain(int argc, wchar_t** argv) {
    int i = 1;
    std::wstring root = Store::defaultRoot();
    if (i + 1 < argc && std::wcscmp(argv[i], L"--root") == 0) { root = argv[i + 1]; i += 2; }
    if (i >= argc) {
        fwprintf(stderr, L"usage: sexton-history [--root dir] --console | --writers <file> | --timeline <folder> [days]\n");
        return 2;
    }
    Store store(root);
    const std::wstring cmd = argv[i];

    if (cmd == L"--writers" && i + 1 < argc) {
        for (const auto& c : store.lastWriters(argv[i + 1])) print(c, nullptr);
        return 0;
    }
    if (cmd == L"--timeline" && i + 1 < argc) {
        const int days = i + 2 < argc ? _wtoi(argv[i + 2]) : 7;
        for (const auto& c : store.folderTimeline(argv[i + 1], nowFileTime() - std::uint64_t(days) * 864000000000ull))
            print(c, nullptr);
        return 0;
    }
    if (cmd != L"--console") return 2;

    g_quit = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    SetConsoleCtrlHandler(onCtrl, TRUE);
    Tracer tracer(store);
    tracer.setSink(&print, nullptr);
    std::wstring err;
    if (!tracer.start(&err)) {
        fwprintf(stderr, L"sexton-history: %s (run elevated)\n", err.c_str());
        return 1;
    }
    fwprintf(stderr, L"tracing into %s, ctrl+c to stop\n", root.c_str());
    WaitForSingleObject(g_quit, INFINITE);
    tracer.stop();
    fwprintf(stderr, L"%llu events seen\n", tracer.eventsSeen());
    return 0;
}
