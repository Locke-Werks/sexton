// SPDX-License-Identifier: GPL-3.0-or-later
// sexton-indexd: LocalSystem service that owns the file index and serves it
// over \\.\pipe\sexton-index. See docs/threat-model.md for the M-numbers.
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>

#include <aclapi.h>
#include <sddl.h>
#include <wtsapi32.h>
#include <tlhelp32.h>

#include <atomic>
#include <chrono>
#include <cstdio>
#include <string>
#include <thread>
#include <vector>

#include "../src/handler.h"
#include "../src/protocol.h"
#include "sexton/history.h"
#include "sexton/index.h"
#include "sexton/index_client.h"

using namespace sexton::index;

namespace {

constexpr wchar_t kServiceName[] = L"SextonIndex";
constexpr DWORD kMaxInstances = 8;  // M9
constexpr DWORD kPipeAccess = 0x120183;  // read/write data and attributes, sync, read control; no FILE_CREATE_PIPE_INSTANCE

HANDLE gStop = nullptr;
SERVICE_STATUS_HANDLE gStatusHandle = nullptr;
SERVICE_STATUS gStatus{};
bool gConsole = false;

void log(const std::wstring& s) {
    if (gConsole) fwprintf(stderr, L"%ls\n", s.c_str());
    else OutputDebugStringW((L"sexton-indexd: " + s + L"\n").c_str());
}

std::wstring tokenUserSid(HANDLE token) {
    BYTE buf[256];
    DWORD len = 0;
    if (!GetTokenInformation(token, TokenUser, buf, sizeof buf, &len)) return {};
    LPWSTR s = nullptr;
    if (!ConvertSidToStringSidW(((TOKEN_USER*)buf)->User.Sid, &s)) return {};
    std::wstring out(s);
    LocalFree(s);
    return out;
}

// The interactive console user. In --console runs, the user running us.
std::wstring allowedUserSid() {
    HANDLE token = nullptr;
    if (gConsole) {
        if (!OpenProcessToken(GetCurrentProcess(), TOKEN_QUERY, &token)) return {};
    } else {
        DWORD session = WTSGetActiveConsoleSessionId();
        if (session == 0xFFFFFFFF || !WTSQueryUserToken(session, &token)) return {};
    }
    std::wstring sid = tokenUserSid(token);
    CloseHandle(token);
    return sid;
}

std::wstring dataDir() {
    wchar_t buf[MAX_PATH];
    DWORD n = GetEnvironmentVariableW(L"ProgramData", buf, MAX_PATH);
    std::wstring base = (n && n < MAX_PATH) ? std::wstring(buf, n) : L"C:\\ProgramData";
    return base + L"\\Sexton\\index";
}

// M16: SYSTEM and Administrators only, inheritance from ProgramData cut.
bool ensureDataDir(const std::wstring& dir) {
    PSECURITY_DESCRIPTOR sd = nullptr;
    if (!ConvertStringSecurityDescriptorToSecurityDescriptorW(L"D:P(A;OICI;FA;;;SY)(A;OICI;FA;;;BA)", SDDL_REVISION_1,
                                                              &sd, nullptr))
        return false;
    std::wstring parent = dir.substr(0, dir.rfind(L'\\'));
    CreateDirectoryW(parent.c_str(), nullptr);
    SECURITY_ATTRIBUTES sa{sizeof sa, sd, FALSE};
    if (!CreateDirectoryW(dir.c_str(), &sa) && GetLastError() == ERROR_ALREADY_EXISTS) {
        BOOL present = FALSE, defaulted = FALSE;
        PACL dacl = nullptr;
        GetSecurityDescriptorDacl(sd, &present, &dacl, &defaulted);
        SetNamedSecurityInfoW(const_cast<LPWSTR>(dir.c_str()), SE_FILE_OBJECT,
                              DACL_SECURITY_INFORMATION | PROTECTED_DACL_SECURITY_INFORMATION, nullptr, nullptr, dacl,
                              nullptr);
    }
    LocalFree(sd);
    return GetFileAttributesW(dir.c_str()) != INVALID_FILE_ATTRIBUTES;
}

std::wstring snapPath(const std::wstring& dir, wchar_t letter) {
    wchar_t root[] = L"X:\\";
    root[0] = letter;
    DWORD serial = 0;
    GetVolumeInformationW(root, nullptr, 0, &serial, nullptr, nullptr, nullptr, 0);
    wchar_t name[32];
    swprintf(name, 32, L"\\%08X.snap", serial);
    return dir + name;
}

// ---------------------------------------------------------------- pipe server

bool overlappedIo(HANDLE pipe, bool write, void* buf, DWORD len, DWORD& got, DWORD& err) {
    OVERLAPPED ov{};
    ov.hEvent = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    BOOL ok = write ? WriteFile(pipe, buf, len, nullptr, &ov) : ReadFile(pipe, buf, len, nullptr, &ov);
    err = ok ? 0 : GetLastError();
    if (!ok && err == ERROR_IO_PENDING) {
        HANDLE hs[2] = {ov.hEvent, gStop};
        if (WaitForMultipleObjects(2, hs, FALSE, INFINITE) != WAIT_OBJECT_0) {
            CancelIoEx(pipe, &ov);
        }
        ok = GetOverlappedResult(pipe, &ov, &got, TRUE);
        err = ok ? 0 : GetLastError();
    } else if (ok) {
        GetOverlappedResult(pipe, &ov, &got, FALSE);
    }
    CloseHandle(ov.hEvent);
    return ok != FALSE;
}

std::atomic<int> gActive{0};

void serveConnection(Index& index, HANDLE pipe, std::wstring allowedSid) {
    std::vector<uint8_t> buf(proto::kMaxPayload + 8);
    std::unique_ptr<AccessContext> access;
    for (;;) {
        DWORD got = 0, err = 0;
        if (!overlappedIo(pipe, false, buf.data(), DWORD(buf.size()), got, err)) break;  // ERROR_MORE_DATA: oversized, drop (M6)
        if (!access) {
            // Impersonation needs a message read first. Take the token, revert at once (M19).
            HANDLE token = nullptr;
            if (!ImpersonateNamedPipeClient(pipe)) break;
            BOOL ok = OpenThreadToken(GetCurrentThread(), TOKEN_QUERY | TOKEN_DUPLICATE | TOKEN_IMPERSONATE, TRUE, &token);
            RevertToSelf();
            if (!ok) break;
            std::wstring sid = tokenUserSid(token);
            // M2: the DACL may predate a session switch; re-check who this is.
            if (sid.empty() || (sid != allowedSid && sid != L"S-1-5-18")) {
                CloseHandle(token);
                break;
            }
            access = std::make_unique<AccessContext>(token);
        }
        auto reply = handleRequest(index, access.get(), buf.data(), got);
        DWORD w = 0;
        if (!overlappedIo(pipe, true, reply.data(), DWORD(reply.size()), w, err)) break;
        if (reply.size() >= 4 && reply[0] == proto::stBadRequest) break;
    }
    FlushFileBuffers(pipe);
    DisconnectNamedPipe(pipe);
    CloseHandle(pipe);
    --gActive;
}

bool runPipeServer(Index& index) {
    bool first = true;
    while (WaitForSingleObject(gStop, 0) != WAIT_OBJECT_0) {
        std::wstring sid = allowedUserSid();
        std::wstring sddl = L"D:P(A;;GA;;;SY)";
        if (!sid.empty()) sddl += L"(A;;0x120183;;;" + sid + L")";  // M1
        PSECURITY_DESCRIPTOR sd = nullptr;
        if (!ConvertStringSecurityDescriptorToSecurityDescriptorW(sddl.c_str(), SDDL_REVISION_1, &sd, nullptr))
            return false;
        SECURITY_ATTRIBUTES sa{sizeof sa, sd, FALSE};
        HANDLE pipe = CreateNamedPipeW(
            kPipeName, PIPE_ACCESS_DUPLEX | FILE_FLAG_OVERLAPPED | (first ? FILE_FLAG_FIRST_PIPE_INSTANCE : 0),
            PIPE_TYPE_MESSAGE | PIPE_READMODE_MESSAGE | PIPE_WAIT | PIPE_REJECT_REMOTE_CLIENTS,  // M3
            kMaxInstances, proto::kMaxReply, proto::kMaxPayload + 8, 0, &sa);
        LocalFree(sd);
        if (pipe == INVALID_HANDLE_VALUE) {
            if (first) {
                log(L"cannot create the first pipe instance (squatted?), error " + std::to_wstring(GetLastError()));
                return false;  // M4
            }
            WaitForSingleObject(gStop, 100);
            continue;
        }
        first = false;
        OVERLAPPED ov{};
        ov.hEvent = CreateEventW(nullptr, TRUE, FALSE, nullptr);
        BOOL connected = ConnectNamedPipe(pipe, &ov);
        DWORD e = connected ? ERROR_PIPE_CONNECTED : GetLastError();
        if (e == ERROR_IO_PENDING) {
            HANDLE hs[2] = {ov.hEvent, gStop};
            if (WaitForMultipleObjects(2, hs, FALSE, INFINITE) == WAIT_OBJECT_0) {
                DWORD x;
                e = GetOverlappedResult(pipe, &ov, &x, FALSE) ? ERROR_PIPE_CONNECTED : GetLastError();
            } else {
                CancelIoEx(pipe, &ov);
                e = ERROR_OPERATION_ABORTED;
            }
        }
        CloseHandle(ov.hEvent);
        if (e != ERROR_PIPE_CONNECTED) {
            CloseHandle(pipe);
            continue;
        }
        ++gActive;
        std::thread(serveConnection, std::ref(index), pipe, sid).detach();
    }
    return true;
}

// ---------------------------------------------------------------- main loop

void loadVolumes(Index& index, const std::wstring& dir) {
    std::vector<std::thread> ts;
    for (wchar_t l : localNtfsVolumes()) {
        ts.emplace_back([&, l] {
            std::wstring file = snapPath(dir, l), err;
            auto t0 = std::chrono::steady_clock::now();
            bool loaded = index.loadSnapshot(l, file, &err);
            if (loaded) loaded = index.catchUp(l, &err);
            if (!loaded) {
                log(std::wstring(1, l) + L": full scan (" + err + L")");
                if (!index.scanVolume(l, &err)) {
                    log(std::wstring(1, l) + L": scan failed: " + err);
                    return;
                }
                index.saveSnapshot(l, file, &err);
            }
            auto ms = std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - t0).count();
            log(std::wstring(1, l) + L": ready in " + std::to_wstring(ms) + L" ms");
        });
    }
    for (auto& t : ts) t.join();
}

int runService() {
    std::wstring dir = dataDir();
    if (!ensureDataDir(dir)) {
        log(L"cannot create " + dir);
        return 1;
    }
    // File provenance rides along in this process: it already runs as LocalSystem,
    // which the kernel ETW session needs. A tracer failure costs history only, never
    // the index, so it is logged and the service carries on.
    const std::wstring historyRoot = sexton::history::Store::defaultRoot();
    CreateDirectoryW(historyRoot.substr(0, historyRoot.rfind(L'\\')).c_str(), nullptr);
    CreateDirectoryW(historyRoot.c_str(), nullptr);
    sexton::history::Store historyStore(historyRoot);
    sexton::history::Tracer tracer(historyStore);
    if (std::wstring herr; !tracer.start(&herr)) log(L"history tracer not started: " + herr);
    else log(L"history tracer writing to " + historyRoot);

    Index index;
    std::thread pipeThread([&] {
        if (!runPipeServer(index)) SetEvent(gStop);
    });
    loadVolumes(index, dir);
    std::vector<std::thread> followers;
    for (auto& s : index.status()) followers.emplace_back([&index, l = s.letter] { index.follow(l); });
    // Meaning search: the model ships beside the exe. Built off the main path;
    // rebuilt when the entry count moved or every six hours, so new and
    // renamed files join the vocabulary without a restart.
    std::thread semantic([&index] {
        wchar_t exe[MAX_PATH];
        DWORD n = GetModuleFileNameW(nullptr, exe, MAX_PATH);
        std::wstring model(exe, n);
        model = model.substr(0, model.rfind(L'\\') + 1) + L"sexton-names.sxm";
        std::wstring err;
        if (!index.loadModel(model, &err)) {
            log(L"meaning search off: " + err);
            return;
        }
        uint64_t builtAt = 0;
        auto lastBuild = std::chrono::steady_clock::now();
        do {
            uint64_t now = index.entryCount();
            bool stale = builtAt == 0 || (now > builtAt ? now - builtAt : builtAt - now) * 100 > builtAt ||
                         std::chrono::steady_clock::now() - lastBuild > std::chrono::hours(6);
            if (!stale) continue;
            index.buildVocabulary();
            builtAt = now;
            lastBuild = std::chrono::steady_clock::now();
            auto st = index.semanticStatus();
            log(L"meaning vocabulary: " + std::to_wstring(st.words) + L" words, " + std::to_wstring(st.postings) +
                L" postings, " + std::to_wstring(st.bytes >> 20) + L" MB, " + std::to_wstring(int(st.buildMs)) + L" ms");
        } while (WaitForSingleObject(gStop, 30 * 60 * 1000) == WAIT_TIMEOUT);
    });
    // Snapshot writes are batched: at most one every 30 s, only when something changed.
    while (WaitForSingleObject(gStop, 30000) == WAIT_TIMEOUT) {
        if (!index.takeDirty()) continue;
        for (auto& s : index.status()) index.saveSnapshot(s.letter, snapPath(dir, s.letter));
    }
    tracer.stop();
    index.stop();
    for (auto& t : followers) t.join();
    semantic.join();
    pipeThread.join();
    for (auto& s : index.status()) index.saveSnapshot(s.letter, snapPath(dir, s.letter));
    while (gActive > 0) Sleep(10);
    return 0;
}

void setStatus(DWORD state) {
    gStatus.dwServiceType = SERVICE_WIN32_OWN_PROCESS;
    gStatus.dwCurrentState = state;
    gStatus.dwControlsAccepted = state == SERVICE_RUNNING ? SERVICE_ACCEPT_STOP | SERVICE_ACCEPT_SHUTDOWN : 0;
    SetServiceStatus(gStatusHandle, &gStatus);
}

DWORD WINAPI ctrl(DWORD code, DWORD, LPVOID, LPVOID) {
    if (code == SERVICE_CONTROL_STOP || code == SERVICE_CONTROL_SHUTDOWN) {
        setStatus(SERVICE_STOP_PENDING);
        SetEvent(gStop);
    }
    return NO_ERROR;
}

void WINAPI serviceMain(DWORD, LPWSTR*) {
    gStatusHandle = RegisterServiceCtrlHandlerExW(kServiceName, ctrl, nullptr);
    setStatus(SERVICE_RUNNING);
    gStatus.dwWin32ExitCode = runService();
    setStatus(SERVICE_STOPPED);
}

int install() {
    wchar_t exe[MAX_PATH];
    GetModuleFileNameW(nullptr, exe, MAX_PATH);
    std::wstring cmd = L"\"" + std::wstring(exe) + L"\"";
    SC_HANDLE scm = OpenSCManagerW(nullptr, nullptr, SC_MANAGER_CREATE_SERVICE);
    if (!scm) return fwprintf(stderr, L"OpenSCManager failed: %lu\n", GetLastError()), 1;
    SC_HANDLE svc = CreateServiceW(scm, kServiceName, L"sexton index", SERVICE_ALL_ACCESS, SERVICE_WIN32_OWN_PROCESS,
                                   SERVICE_AUTO_START, SERVICE_ERROR_NORMAL, cmd.c_str(), nullptr, nullptr, nullptr,
                                   nullptr, nullptr);
    if (!svc && GetLastError() == ERROR_SERVICE_EXISTS) {
        // Reinstall over an existing registration: make sure it still auto-starts
        // and points at this binary.
        svc = OpenServiceW(scm, kServiceName, SERVICE_ALL_ACCESS);
        if (svc && !ChangeServiceConfigW(svc, SERVICE_WIN32_OWN_PROCESS, SERVICE_AUTO_START, SERVICE_ERROR_NORMAL,
                                         cmd.c_str(), nullptr, nullptr, nullptr, nullptr, nullptr, nullptr))
            fwprintf(stderr, L"ChangeServiceConfig failed: %lu\n", GetLastError());
    }
    if (!svc) {
        fwprintf(stderr, L"CreateService failed: %lu\n", GetLastError());
        CloseServiceHandle(scm);
        return 1;
    }
    SERVICE_DESCRIPTIONW desc{const_cast<LPWSTR>(L"file name index for sexton")};
    ChangeServiceConfig2W(svc, SERVICE_CONFIG_DESCRIPTION, &desc);
    StartServiceW(svc, 0, nullptr);
    CloseServiceHandle(svc);
    CloseServiceHandle(scm);
    wprintf(L"installed and started %ls\n", kServiceName);
    return 0;
}

int uninstall() {
    SC_HANDLE scm = OpenSCManagerW(nullptr, nullptr, SC_MANAGER_CONNECT);
    SC_HANDLE svc = scm ? OpenServiceW(scm, kServiceName, SERVICE_STOP | DELETE | SERVICE_QUERY_STATUS) : nullptr;
    if (!svc) return fwprintf(stderr, L"service not found: %lu\n", GetLastError()), 1;
    // Stop first and wait for it, so the snapshot flush and tracer teardown finish
    // before the registration goes away.
    SERVICE_STATUS st{};
    if (ControlService(svc, SERVICE_CONTROL_STOP, &st) || GetLastError() != ERROR_SERVICE_NOT_ACTIVE) {
        for (int i = 0; i < 300 && QueryServiceStatus(svc, &st) && st.dwCurrentState != SERVICE_STOPPED; ++i)
            Sleep(100);
        if (st.dwCurrentState != SERVICE_STOPPED) fwprintf(stderr, L"service did not stop within 30 s\n");
    }
    BOOL ok = DeleteService(svc);
    CloseServiceHandle(svc);
    CloseServiceHandle(scm);
    wprintf(ok ? L"removed %ls\n" : L"delete failed\n", kServiceName);
    return ok ? 0 : 1;
}

// Installer pre_install / pre_uninstall: the service stopped and every
// sexton.exe gone, so the files can be replaced. Exit 0 when nothing ran.
int stopAll() {
    if (SC_HANDLE scm = OpenSCManagerW(nullptr, nullptr, SC_MANAGER_CONNECT)) {
        if (SC_HANDLE svc = OpenServiceW(scm, kServiceName, SERVICE_STOP | SERVICE_QUERY_STATUS)) {
            SERVICE_STATUS st{};
            if (ControlService(svc, SERVICE_CONTROL_STOP, &st) || GetLastError() != ERROR_SERVICE_NOT_ACTIVE) {
                for (int i = 0; i < 300 && QueryServiceStatus(svc, &st) && st.dwCurrentState != SERVICE_STOPPED; ++i)
                    Sleep(100);
            }
            CloseServiceHandle(svc);
        }
        CloseServiceHandle(scm);
    }
    // sexton.exe keeps the launcher alive with no window, so closing windows
    // is not enough: ask politely, then end what is left.
    std::vector<DWORD> pids;
    HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
    if (snap != INVALID_HANDLE_VALUE) {
        PROCESSENTRY32W pe{sizeof(pe)};
        for (BOOL more = Process32FirstW(snap, &pe); more; more = Process32NextW(snap, &pe))
            if (_wcsicmp(pe.szExeFile, L"sexton.exe") == 0) pids.push_back(pe.th32ProcessID);
        CloseHandle(snap);
    }
    for (DWORD pid : pids) {
        EnumWindows([](HWND w, LPARAM lp) -> BOOL {
            DWORD owner = 0;
            GetWindowThreadProcessId(w, &owner);
            if (owner == static_cast<DWORD>(lp)) PostMessageW(w, WM_CLOSE, 0, 0);
            return TRUE;
        }, static_cast<LPARAM>(pid));
    }
    for (DWORD pid : pids) {
        if (HANDLE h = OpenProcess(SYNCHRONIZE | PROCESS_TERMINATE, FALSE, pid)) {
            if (WaitForSingleObject(h, 3000) == WAIT_TIMEOUT) TerminateProcess(h, 0);
            WaitForSingleObject(h, 5000);
            CloseHandle(h);
        }
    }
    wprintf(L"stopped %ls and %zu sexton.exe\n", kServiceName, pids.size());
    return 0;
}

// Installer post_install: %ProgramData%\Sexton\history, written by the service
// (SYSTEM), readable by every user so the history tab can show it.
int prepareData() {
    wchar_t base[MAX_PATH] = {};
    if (!GetEnvironmentVariableW(L"ProgramData", base, MAX_PATH)) return 1;
    const std::wstring root = std::wstring(base) + L"\\Sexton";
    const std::wstring hist = root + L"\\history";
    CreateDirectoryW(root.c_str(), nullptr);
    CreateDirectoryW(hist.c_str(), nullptr);
    PSECURITY_DESCRIPTOR sd = nullptr;
    if (!ConvertStringSecurityDescriptorToSecurityDescriptorW(
            L"D:PAI(A;OICI;FA;;;SY)(A;OICI;FA;;;BA)(A;OICI;0x1200a9;;;BU)", SDDL_REVISION_1, &sd, nullptr))
        return 1;
    BOOL present = FALSE, defaulted = FALSE;
    PACL dacl = nullptr;
    GetSecurityDescriptorDacl(sd, &present, &dacl, &defaulted);
    int rc = 0;
    for (const std::wstring& dir : {root, hist}) {
        DWORD e = SetNamedSecurityInfoW(const_cast<LPWSTR>(dir.c_str()), SE_FILE_OBJECT,
                                        DACL_SECURITY_INFORMATION | PROTECTED_DACL_SECURITY_INFORMATION,
                                        nullptr, nullptr, dacl, nullptr);
        wprintf(L"%ls: %ls\n", dir.c_str(), e == ERROR_SUCCESS ? L"ready" : L"acl failed");
        rc |= e == ERROR_SUCCESS ? 0 : 1;
    }
    LocalFree(sd);
    return rc;
}

int bench(const std::wstring& query) {
    Index index;
    std::wstring dir = dataDir();
    for (wchar_t l : localNtfsVolumes()) {
        std::wstring err;
        auto t0 = std::chrono::steady_clock::now();
        bool ok = index.loadSnapshot(l, snapPath(dir, l), &err);
        const wchar_t* how = L"snapshot";
        if (!ok) {
            how = L"scan";
            ok = index.scanVolume(l, &err);
        }
        double ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
        wprintf(L"%lc: %ls %.0f ms %ls\n", l, how, ms, ok ? L"" : err.c_str());
    }
    wprintf(L"entries: %llu\n", index.entryCount());
    for (int run = 0; run < 5; ++run) {
        SearchStats st;
        auto t0 = std::chrono::steady_clock::now();
        auto rs = index.search(query, {20, nullptr}, &st);
        double ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
        wprintf(L"run %d: %.2f ms, %llu matched\n", run, ms, st.matched);
        if (run == 4)
            for (auto& r : rs) wprintf(L"  %ls %ls\n", r.strong ? L"S" : L"w", r.path.c_str());
    }
    return 0;
}

}  // namespace

int wmain(int argc, wchar_t** argv) {
    gStop = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    std::wstring a1 = argc > 1 ? argv[1] : L"";
    if (a1 == L"--console") {
        gConsole = true;
        SetConsoleCtrlHandler([](DWORD) -> BOOL { SetEvent(gStop); return TRUE; }, TRUE);
        return runService();
    }
    if (a1 == L"--install") return install();
    if (a1 == L"--uninstall") return uninstall();
    if (a1 == L"--stop") return stopAll();
    if (a1 == L"--prepare-data") return prepareData();
    if (a1 == L"--bench" && argc > 2) return bench(argv[2]);
    if (a1 == L"--set-journal-size" && argc > 2) {
        uint64_t mb = _wcstoui64(argv[2], nullptr, 10);
        std::vector<wchar_t> vols;
        for (int i = 3; i < argc; ++i) vols.push_back(argv[i][0]);
        if (vols.empty()) vols = localNtfsVolumes();
        int rc = 0;
        for (wchar_t l : vols) {
            std::wstring err;
            bool ok = mb >= 1 && setJournalSize(l, mb, &err);
            wprintf(L"%lc: %ls %ls\n", l, ok ? L"journal set to" : L"failed", ok ? (std::to_wstring(mb) + L" MB").c_str() : err.c_str());
            rc |= ok ? 0 : 1;
        }
        return rc;
    }
    if (!a1.empty()) {
        fwprintf(stderr,
                 L"usage: sexton-indexd [--console | --install | --uninstall | --stop | --prepare-data | --bench <query> |"
                 L" --set-journal-size <MB> [letters]]\n");
        return 2;
    }
    SERVICE_TABLE_ENTRYW table[] = {{const_cast<LPWSTR>(kServiceName), serviceMain}, {nullptr, nullptr}};
    return StartServiceCtrlDispatcherW(table) ? 0 : 1;
}
