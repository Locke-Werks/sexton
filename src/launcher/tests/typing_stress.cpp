// SPDX-License-Identifier: GPL-3.0-or-later
// Phase check: 100 runs of a synthetic Win press followed by 20 characters
// typed at full speed (~1 ms apart) and Enter, against sexton-launcher-demo
// in --test-log mode. Every run must arrive whole and in order.
//
// This drives the REAL keyboard input stream with SendInput. Do not type or
// press keys while it runs; if the demo fails to take focus, the characters
// land in whatever window has it.
//
// Usage: launcher_typing_stress <path to sexton-launcher-demo.exe> [runs]
// Exit 0 when every run matched; prints one line per run and a summary.
#include "crt_quiet.h"

#include <windows.h>
#include <timeapi.h>

#include <chrono>
#include <cstdio>
#include <fstream>
#include <random>
#include <string>
#include <thread>
#include <vector>

namespace {

void Key(WORD vk, bool up)
{
    INPUT in{};
    in.type = INPUT_KEYBOARD;
    in.ki.wVk = vk;
    in.ki.wScan = static_cast<WORD>(MapVirtualKeyW(vk, MAPVK_VK_TO_VSC));
    in.ki.dwFlags = up ? KEYEVENTF_KEYUP : 0;
    if (vk == VK_LWIN) {
        in.ki.dwFlags |= KEYEVENTF_EXTENDEDKEY;
    }
    SendInput(1, &in, sizeof(in));
}

std::vector<std::string> ReadLines(const std::wstring& path)
{
    std::vector<std::string> out;
    std::ifstream f(path);
    std::string line;
    while (std::getline(f, line)) {
        out.push_back(line);
    }
    return out;
}

bool WaitLines(const std::wstring& path, size_t n, int ms)
{
    const auto end = std::chrono::steady_clock::now() + std::chrono::milliseconds(ms);
    while (std::chrono::steady_clock::now() < end) {
        if (ReadLines(path).size() >= n) {
            return true;
        }
        Sleep(10);
    }
    return false;
}

}  // namespace

int wmain(int argc, wchar_t** argv)
{
    if (argc < 2) {
        std::fprintf(stderr, "usage: launcher_typing_stress <demo.exe> [runs]\n");
        return 2;
    }
    const int runs = argc > 2 ? _wtoi(argv[2]) : 100;
    wchar_t tmp[MAX_PATH];
    GetTempPathW(MAX_PATH, tmp);
    const std::wstring log = std::wstring(tmp) + L"sexton_launcher_stress.log";
    DeleteFileW(log.c_str());

    std::wstring cmd = L"\"" + std::wstring(argv[1]) + L"\" --test-log \"" + log + L"\"";
    STARTUPINFOW si{sizeof(si)};
    PROCESS_INFORMATION pi{};
    if (!CreateProcessW(nullptr, cmd.data(), nullptr, nullptr, FALSE, 0, nullptr, nullptr, &si, &pi)) {
        std::fprintf(stderr, "could not start demo (%lu)\n", GetLastError());
        return 2;
    }
    if (!WaitLines(log, 1, 10000) || ReadLines(log)[0] != "ready") {
        std::fprintf(stderr, "demo did not report ready\n");
        TerminateProcess(pi.hProcess, 1);
        return 2;
    }
    Sleep(500);  // the catalog and first window creation settle

    timeBeginPeriod(1);
    std::mt19937 rng(12345);
    const char alphabet[] = "abcdefghijklmnopqrstuvwxyz0123456789";
    int failures = 0;
    for (int run = 0; run < runs; ++run) {
        std::string expect;
        for (int i = 0; i < 20; ++i) {
            expect.push_back(alphabet[rng() % (sizeof(alphabet) - 1)]);
        }
        Key(VK_LWIN, false);
        Key(VK_LWIN, true);
        for (char c : expect) {
            const WORD vk = LOBYTE(VkKeyScanW(static_cast<wchar_t>(c)));
            Key(vk, false);
            Key(vk, true);
            Sleep(1);
        }
        Key(VK_RETURN, false);
        Key(VK_RETURN, true);
        std::string got = "<nothing>";
        if (WaitLines(log, size_t(run) + 2, 5000)) {
            got = ReadLines(log)[size_t(run) + 1];
        }
        const bool ok = got == expect;
        failures += ok ? 0 : 1;
        std::printf("run %3d %s expected=%s got=%s\n", run + 1, ok ? "ok  " : "FAIL", expect.c_str(), got.c_str());
        std::fflush(stdout);
        if (!ok && got == "<nothing>") {
            // Resynchronise: the log is now behind by one line.
            Key(VK_ESCAPE, false);
            Key(VK_ESCAPE, true);
            Sleep(300);
            break;
        }
        Sleep(150);  // the window hides before the next Win
    }
    timeEndPeriod(1);
    TerminateProcess(pi.hProcess, 0);
    CloseHandle(pi.hProcess);
    CloseHandle(pi.hThread);
    std::printf("summary: %d runs, %d failed\n", runs, failures);
    return failures == 0 ? 0 : 1;
}
