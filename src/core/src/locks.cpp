// SPDX-License-Identifier: GPL-3.0-or-later
#include "sexton/core.h"
#include "win.h"

#include <QDir>
#include <QFileInfo>

#include <restartmanager.h>
#include <shellapi.h>

#include <chrono>
#include <thread>

namespace sexton::core {

namespace {

quint64 Ticks(const FILETIME& ft)
{
    return (static_cast<quint64>(ft.dwHighDateTime) << 32) | ft.dwLowDateTime;
}

bool TokenInfo(HANDLE process, bool* elevated, std::vector<unsigned char>* user)
{
    HANDLE token = nullptr;
    if (!OpenProcessToken(process, TOKEN_QUERY, &token)) {
        return false;
    }
    TOKEN_ELEVATION e{};
    DWORD got = 0;
    *elevated = GetTokenInformation(token, TokenElevation, &e, sizeof(e), &got) && e.TokenIsElevated;
    GetTokenInformation(token, TokenUser, nullptr, 0, &got);
    user->resize(got);
    const bool ok = got && GetTokenInformation(token, TokenUser, user->data(), got, &got);
    CloseHandle(token);
    return ok;
}

// Whether ending `pid` needs the elevated helper: we cannot open it to
// terminate, or it runs elevated or as someone else while we do not.
bool NeedsElevation(DWORD pid)
{
    HANDLE p = OpenProcess(PROCESS_TERMINATE | PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid);
    if (!p) {
        return true;
    }
    bool their_elev = false;
    std::vector<unsigned char> their_user;
    const bool have_theirs = TokenInfo(p, &their_elev, &their_user);
    CloseHandle(p);
    bool our_elev = false;
    std::vector<unsigned char> our_user;
    TokenInfo(GetCurrentProcess(), &our_elev, &our_user);
    if (!have_theirs) {
        return !our_elev;
    }
    if (their_elev && !our_elev) {
        return true;
    }
    const auto* a = reinterpret_cast<const TOKEN_USER*>(their_user.data());
    const auto* b = reinterpret_cast<const TOKEN_USER*>(our_user.data());
    return !(a && b && EqualSid(a->User.Sid, b->User.Sid)) && !our_elev;
}

QString ImageName(DWORD pid, const QString& fallback)
{
    HANDLE p = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid);
    if (p) {
        wchar_t buf[MAX_PATH * 2];
        DWORD n = static_cast<DWORD>(std::size(buf));
        const BOOL ok = QueryFullProcessImageNameW(p, 0, buf, &n);
        CloseHandle(p);
        if (ok) {
            return QFileInfo(QString::fromWCharArray(buf, static_cast<int>(n))).fileName().toLower();
        }
    }
    return fallback;
}

std::vector<LockHolder> Query(const QStringList& files)
{
    std::vector<LockHolder> out;
    DWORD session = 0;
    WCHAR key[CCH_RM_SESSION_KEY + 1] = {};
    if (RmStartSession(&session, 0, key) != ERROR_SUCCESS) {
        return out;
    }
    std::vector<std::wstring> owned;
    owned.reserve(files.size());
    std::vector<LPCWSTR> names;
    for (const QString& f : files) {
        owned.push_back(f.toStdWString());
        names.push_back(owned.back().c_str());
    }
    if (RmRegisterResources(session, static_cast<UINT>(names.size()), names.data(), 0, nullptr, 0, nullptr)
        == ERROR_SUCCESS) {
        std::vector<RM_PROCESS_INFO> infos(8);
        UINT needed = 0;
        UINT count = static_cast<UINT>(infos.size());
        DWORD reasons = 0;
        DWORD rc = RmGetList(session, &needed, &count, infos.data(), &reasons);
        if (rc == ERROR_MORE_DATA) {
            infos.resize(needed);
            count = needed;
            rc = RmGetList(session, &needed, &count, infos.data(), &reasons);
        }
        if (rc == ERROR_SUCCESS) {
            const DWORD self = GetCurrentProcessId();
            for (UINT i = 0; i < count; ++i) {
                const auto& pi = infos[i];
                if (pi.Process.dwProcessId == self) {
                    continue;
                }
                LockHolder h;
                h.pid = pi.Process.dwProcessId;
                h.startTime = Ticks(pi.Process.ProcessStartTime);
                h.appName = QString::fromWCharArray(pi.strAppName);
                h.name = ImageName(h.pid, h.appName);
                h.needsElevation = NeedsElevation(h.pid);
                out.push_back(h);
            }
        }
    }
    RmEndSession(session);
    return out;
}

}  // namespace

std::vector<LockHolder> findLockHolders(const QStringList& files)
{
    // Restart Manager answers per session, not per file, so a batch with a
    // hit is asked again one file at a time by the planner when it matters.
    std::vector<LockHolder> out;
    constexpr int kBatch = 512;
    for (int i = 0; i < files.size(); i += kBatch) {
        for (auto& h : Query(files.mid(i, kBatch))) {
            bool dup = false;
            for (const auto& o : out) {
                dup = dup || o.pid == h.pid;
            }
            if (!dup) {
                out.push_back(std::move(h));
            }
        }
    }
    return out;
}

QString elevateHelperPath()
{
    wchar_t buf[MAX_PATH * 2];
    const DWORD n = GetModuleFileNameW(nullptr, buf, static_cast<DWORD>(std::size(buf)));
    return QFileInfo(QString::fromWCharArray(buf, static_cast<int>(n))).absolutePath()
        + QStringLiteral("/sexton-elevate.exe");
}

EndResult endProcess(const LockHolder& holder, QString* error)
{
    HANDLE p = OpenProcess(PROCESS_TERMINATE | PROCESS_QUERY_LIMITED_INFORMATION | SYNCHRONIZE, FALSE, holder.pid);
    if (p) {
        FILETIME c{}, e{}, k{}, u{};
        if (GetProcessTimes(p, &c, &e, &k, &u) && holder.startTime && Ticks(c) != holder.startTime) {
            CloseHandle(p);
            return EndResult::NotRunning;  // the pid now belongs to someone else
        }
        const BOOL ok = TerminateProcess(p, 1);
        if (ok) {
            WaitForSingleObject(p, 5000);
        }
        const DWORD code = GetLastError();
        CloseHandle(p);
        if (ok) {
            return EndResult::Ended;
        }
        if (code != ERROR_ACCESS_DENIED) {
            SetError(error, holder.name, code);
            return EndResult::Failed;
        }
    } else if (GetLastError() == ERROR_INVALID_PARAMETER) {
        return EndResult::NotRunning;
    }

    // One action, one UAC prompt, then the helper exits. The main window
    // stays unelevated.
    const QString helper = elevateHelperPath();
    const QString args = QStringLiteral("end-process %1 %2").arg(holder.pid).arg(holder.startTime);
    SHELLEXECUTEINFOW sei{};
    sei.cbSize = sizeof(sei);
    sei.fMask = SEE_MASK_NOCLOSEPROCESS | SEE_MASK_NOASYNC | SEE_MASK_FLAG_NO_UI;
    sei.lpVerb = L"runas";
    const std::wstring file = QDir::toNativeSeparators(helper).toStdWString();
    const std::wstring params = args.toStdWString();
    sei.lpFile = file.c_str();
    sei.lpParameters = params.c_str();
    sei.nShow = SW_HIDE;
    if (!ShellExecuteExW(&sei)) {
        const DWORD code = GetLastError();
        if (code == ERROR_CANCELLED) {
            return EndResult::Declined;
        }
        SetError(error, helper, code);
        return EndResult::Failed;
    }
    WaitForSingleObject(sei.hProcess, 30000);
    DWORD exit_code = 1;
    GetExitCodeProcess(sei.hProcess, &exit_code);
    CloseHandle(sei.hProcess);
    // Exit codes: see src/elevate/main.cpp.
    switch (exit_code) {
    case 0:
        return EndResult::Ended;
    case 3:
        return EndResult::NotRunning;
    default:
        if (error) {
            *error = QStringLiteral("sexton-elevate exited with %1").arg(exit_code);
        }
        return EndResult::Failed;
    }
}

bool waitForRelease(const QString& file, const std::function<bool()>& cancelled, int pollMs, int timeoutMs,
                    FileSystem& fs)
{
    const auto start = std::chrono::steady_clock::now();
    for (;;) {
        if (fs.lockHolders({file}).empty()) {
            return true;
        }
        if (cancelled && cancelled()) {
            return false;
        }
        if (timeoutMs >= 0
            && std::chrono::steady_clock::now() - start > std::chrono::milliseconds(timeoutMs)) {
            return false;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(pollMs));
    }
}

}  // namespace sexton::core
