// SPDX-License-Identifier: GPL-3.0-or-later
// Phase check: a file written by a known test process is attributed to it.
// Starts the ETW session, runs history_test_helper (path given as argv[1]) against a
// fresh temp dir, then asserts lastWriters() names the helper's image and pid, and
// that folderTimeline() holds create, modify, rename, delete in that order.
// Needs elevation; exits 77 (ctest skip) when ETW access is denied.
#include "sexton/history.h"

#include <windows.h>

#include <cstdio>
#include <string>
#include <vector>

using namespace sexton::history;

namespace {
int failures = 0;
void check(bool ok, const char* what) {
    std::printf("%s  %s\n", ok ? "ok  " : "FAIL", what);
    if (!ok) ++failures;
}
bool same(const std::wstring& a, const std::wstring& b) {
    return CompareStringOrdinal(a.c_str(), -1, b.c_str(), -1, TRUE) == CSTR_EQUAL;
}
std::wstring fullPath(const std::wstring& p) {
    wchar_t buf[MAX_PATH * 4];
    GetFullPathNameW(p.c_str(), DWORD(std::size(buf)), buf, nullptr);
    // Long form, so 8.3 temp paths compare equal to what the kernel reports.
    wchar_t lng[MAX_PATH * 4];
    return GetLongPathNameW(buf, lng, DWORD(std::size(lng))) ? lng : buf;
}
void dump(const std::vector<Change>& v) {
    for (const auto& c : v)
        std::wprintf(L"      %-6s pid=%lu image=%s path=%s%s%s\n", opName(c.op), c.pid, c.image.c_str(), c.path.c_str(),
                     c.newPath.empty() ? L"" : L" -> ", c.newPath.c_str());
}
} // namespace

int wmain(int argc, wchar_t** argv) {
    if (argc < 2) { std::printf("usage: history_attribution_test <helper.exe>\n"); return 2; }
    const std::wstring helper = fullPath(argv[1]);

    wchar_t tmp[MAX_PATH];
    GetTempPathW(MAX_PATH, tmp);
    const std::wstring base = fullPath(std::wstring(tmp) + L"sexton-history-test-" + std::to_wstring(GetCurrentProcessId()));
    const std::wstring work = base + L"\\work", storeDir = base + L"\\store";
    CreateDirectoryW(base.c_str(), nullptr);
    CreateDirectoryW(work.c_str(), nullptr);

    Store store(storeDir);
    Tracer tracer(store);
    std::wstring err;
    if (!tracer.start(&err)) {
        std::wprintf(L"skip: %s\n", err.c_str());
        return err.find(L": 5") != std::wstring::npos ? 77 : 1;
    }
    Sleep(1500); // let the session's name rundown settle before the helper opens files

    STARTUPINFOW si{sizeof si};
    PROCESS_INFORMATION pi{};
    std::wstring cmd = L"\"" + helper + L"\" \"" + work + L"\"";
    if (!CreateProcessW(helper.c_str(), cmd.data(), nullptr, nullptr, FALSE, 0, nullptr, nullptr, &si, &pi)) {
        std::printf("FAIL  could not start helper (%lu)\n", GetLastError());
        return 1;
    }
    WaitForSingleObject(pi.hProcess, 10000);
    DWORD code = 1;
    GetExitCodeProcess(pi.hProcess, &code);
    const DWORD helperPid = pi.dwProcessId;
    CloseHandle(pi.hThread);
    CloseHandle(pi.hProcess);
    check(code == 0, "helper wrote, renamed and deleted its file");

    const std::wstring a = work + L"\\a.txt", b = work + L"\\b.txt";
    std::vector<Change> writers, timeline;
    // Real-time delivery lags by the flush timer; poll rather than sleep a fixed time.
    for (int i = 0; i < 40; ++i) {
        Sleep(250);
        writers = store.lastWriters(a);
        timeline = store.folderTimeline(work, 0);
        bool del = false;
        for (const auto& c : timeline) del |= c.op == Op::Delete;
        if (!writers.empty() && del) break;
    }
    tracer.stop();
    std::printf("events seen by the session: %llu\n", tracer.eventsSeen());

    std::wprintf(L"helper pid=%lu image=%s\nlastWriters(%s):\n", helperPid, helper.c_str(), a.c_str());
    dump(writers);
    std::wprintf(L"folderTimeline(%s):\n", work.c_str());
    dump(timeline);

    const Change* w = nullptr;
    for (const auto& c : writers)
        if (c.op == Op::Modify) { w = &c; break; }
    check(w != nullptr, "lastWriters(a.txt) has a modify record");
    check(w && w->pid == helperPid, "writer pid == helper pid");
    check(w && same(w->image, helper), "writer image == helper exe path");

    // Order of the first create, modify, rename, delete by the helper.
    std::vector<Op> seq;
    bool renameOk = false, deleteOk = false;
    for (const auto& c : timeline) {
        if (c.pid != helperPid) continue;
        if (seq.empty() || seq.back() != c.op) seq.push_back(c.op);
        if (c.op == Op::Rename && same(c.path, a) && (c.newPath.empty() || same(c.newPath, b))) renameOk = true;
        if (c.op == Op::Delete && same(c.path, b)) deleteOk = true;
    }
    const auto pos = [&](Op op) {
        for (std::size_t i = 0; i < seq.size(); ++i)
            if (seq[i] == op) return int(i);
        return -1;
    };
    check(pos(Op::Create) >= 0 && pos(Op::Create) < pos(Op::Modify), "create precedes modify");
    check(renameOk, "rename a.txt -> b.txt in folderTimeline");
    check(deleteOk, "delete b.txt in folderTimeline");
    check(pos(Op::Modify) >= 0 && pos(Op::Modify) < pos(Op::Rename) && pos(Op::Rename) < pos(Op::Delete),
          "modify < rename < delete in timeline order");

    RemoveDirectoryW(work.c_str());
    std::printf("%s (%d failure%s)\n", failures ? "FAILED" : "PASSED", failures, failures == 1 ? "" : "s");
    return failures ? 1 : 0;
}
