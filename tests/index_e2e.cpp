// SPDX-License-Identifier: GPL-3.0-or-later
// End to end against the installed sexton-indexd service: the same client
// sexton.exe uses, with the session 0 check on. Creates one file in %TEMP%,
// then polls until the journal follow has it in search results.
//
// Labelled live: it needs the service installed and running.
// Exit 0 pass, 1 fail, 77 service not reachable.
#include "crt_quiet.h"

#include "sexton/index_client.h"

#include <windows.h>

#include <chrono>
#include <cstdio>
#include <string>
#include <thread>

int wmain()
{
    using clock = std::chrono::steady_clock;
    sexton::index::IndexClient client;
    if (!client.connect(2000, true)) {
        const DWORD err = GetLastError();
        sexton::index::IndexClient loose;
        std::wprintf(L"SKIP service not reachable (error %lu; without the session check: %ls)\n", err,
                     loose.connect(500, false) ? L"connects" : L"fails too");
        return 77;
    }
    if (auto st = client.status()) {
        std::wprintf(L"status: %ls\n", st->c_str());
    }

    wchar_t tmp[MAX_PATH] = {};
    GetTempPathW(MAX_PATH, tmp);
    const std::wstring name = L"sexton-e2e-" + std::to_wstring(GetTickCount64()) + L".txt";
    const std::wstring path = std::wstring(tmp) + name;
    HANDLE h = CreateFileW(path.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_NEW, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (h == INVALID_HANDLE_VALUE) {
        std::wprintf(L"FAIL cannot create %ls\n", path.c_str());
        return 1;
    }
    DWORD written = 0;
    WriteFile(h, "bones", 5, &written, nullptr);
    CloseHandle(h);
    const auto t0 = clock::now();

    bool found = false;
    double ms = 0;
    while (clock::now() - t0 < std::chrono::seconds(5)) {
        if (auto rows = client.search(name, 10)) {
            for (const auto& r : *rows) {
                if (_wcsicmp(r.path.c_str(), path.c_str()) == 0) {
                    found = true;
                }
            }
        }
        if (found) {
            ms = std::chrono::duration<double, std::milli>(clock::now() - t0).count();
            break;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(20));
    }
    bool landed = false;
    if (auto rows = client.justLanded(50)) {
        for (const auto& r : *rows) {
            landed |= _wcsicmp(r.path.c_str(), path.c_str()) == 0;
        }
    }
    auto size = client.folderSize(tmp);
    DeleteFileW(path.c_str());

    std::wprintf(L"%ls new file in search after %.0f ms\n", found ? L"PASS" : L"FAIL", ms);
    std::wprintf(L"%ls new file in just landed\n", landed ? L"PASS" : L"FAIL");
    std::wprintf(L"%ls folder size of %%TEMP%%: %llu bytes\n", size ? L"PASS" : L"FAIL",
                 size ? static_cast<unsigned long long>(*size) : 0ull);
    return found && ms <= 1000 && landed && size ? 0 : 1;
}
