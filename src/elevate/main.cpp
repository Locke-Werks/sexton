// SPDX-License-Identifier: GPL-3.0-or-later
//
// sexton-elevate.exe: runs elevated (requireAdministrator), performs exactly
// one action named on its command line, and exits. sexton.exe never elevates;
// it starts this through ShellExecuteEx "runas" when an action needs rights
// it does not have.
//
//   sexton-elevate.exe end-process <pid> <start-time>
//
// <start-time> is the process creation FILETIME as decimal 100 ns ticks, as
// Restart Manager reported it. A pid alone could be reused by the time the
// user answers UAC; pid plus creation time names one process for ever.
//
// Exit codes: 0 ended, 2 bad arguments, 3 no such process (or a different
// one now has that pid), 4 refused (protected or critical process),
// 5 terminate failed.
//
// Win32 only, static CRT: nothing in this process comes from beside it.

#include <windows.h>

#include <shellapi.h>

#include <cwchar>
#include <cwctype>

namespace {

constexpr int kEnded = 0;
constexpr int kBadArgs = 2;
constexpr int kNotRunning = 3;
constexpr int kRefused = 4;
constexpr int kFailed = 5;

// Strict decimal: digits only, no sign, no spaces, no overflow.
bool ParseU64(const wchar_t* s, unsigned long long max, unsigned long long* out)
{
    if (!s || !*s || std::wcslen(s) > 20) {
        return false;
    }
    unsigned long long v = 0;
    for (const wchar_t* p = s; *p; ++p) {
        if (*p < L'0' || *p > L'9') {
            return false;
        }
        const unsigned d = static_cast<unsigned>(*p - L'0');
        if (v > (max - d) / 10) {
            return false;
        }
        v = v * 10 + d;
    }
    *out = v;
    return true;
}

int EndProcess(DWORD pid, unsigned long long start)
{
    // 0 is the idle process, 4 the kernel's System process.
    if (pid == 0 || pid == 4 || pid == GetCurrentProcessId()) {
        return kRefused;
    }
    HANDLE p = OpenProcess(PROCESS_TERMINATE | PROCESS_QUERY_LIMITED_INFORMATION | SYNCHRONIZE, FALSE, pid);
    if (!p) {
        return GetLastError() == ERROR_INVALID_PARAMETER ? kNotRunning : kRefused;
    }
    FILETIME c{}, e{}, k{}, u{};
    if (!GetProcessTimes(p, &c, &e, &k, &u)
        || ((static_cast<unsigned long long>(c.dwHighDateTime) << 32) | c.dwLowDateTime) != start) {
        CloseHandle(p);
        return kNotRunning;
    }
    // Ending a critical process bugchecks the machine.
    BOOL critical = FALSE;
    if (!IsProcessCritical(p, &critical) || critical) {
        CloseHandle(p);
        return kRefused;
    }
    const BOOL ok = TerminateProcess(p, 1);
    if (ok) {
        WaitForSingleObject(p, 5000);
    }
    CloseHandle(p);
    return ok ? kEnded : kFailed;
}

}  // namespace

int WINAPI wWinMain(HINSTANCE, HINSTANCE, PWSTR, int)
{
    SetErrorMode(SEM_FAILCRITICALERRORS | SEM_NOGPFAULTERRORBOX);
    int argc = 0;
    wchar_t** argv = CommandLineToArgvW(GetCommandLineW(), &argc);
    if (!argv) {
        return kBadArgs;
    }
    int rc = kBadArgs;
    if (argc == 4 && std::wcscmp(argv[1], L"end-process") == 0) {
        unsigned long long pid = 0;
        unsigned long long start = 0;
        if (ParseU64(argv[2], 0xFFFFFFFFull, &pid) && ParseU64(argv[3], ~0ull, &start) && start != 0) {
            rc = EndProcess(static_cast<DWORD>(pid), start);
        }
    }
    LocalFree(argv);
    return rc;
}
