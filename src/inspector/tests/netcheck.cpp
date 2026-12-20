// SPDX-License-Identifier: GPL-3.0-or-later
// Phase 7 check: "pulling the network mid-read on S: leaves Sexton running".
//
// Runs the buffered reader, inspect() and the thumbnail path against a large
// file on S: in this process, and ends every stall as an error value:
//   A. fault injection: reads succeed, then the next read never completes
//      (what a pulled cable looks like) or fails with ERROR_NETNAME_DELETED.
//   B. the real SMB read with a 1 ms timeout, proving the overlapped wait,
//      CancelIoEx and the bounded open all give up rather than block.
//   C. a plain sequential read over the network (with --long, the whole
//      file), which is the window in which to block the share by hand.
// The process printing its last line is the pass condition; exit 0.
//
// Usage: inspector_netcheck [--dir S:\files\.sexton-test] [--size BYTES]
//                           [--long] [--keep]
#include <windows.h>

#include "../../../tests/crt_quiet.h"

#include <QCoreApplication>

#include <chrono>
#include <cstdio>
#include <format>
#include <future>
#include <string>

#include "sexton/inspector.h"

using namespace sexton::inspector;
using Clock = std::chrono::steady_clock;

namespace {

int failures = 0;

void check(bool ok, const char* what, const std::string& detail = {}) {
    std::printf("  [%s] %s%s%s\n", ok ? "ok" : "FAIL", what, detail.empty() ? "" : ": ", detail.c_str());
    if (!ok) ++failures;
}

long long ms(Clock::time_point t) {
    return std::chrono::duration_cast<std::chrono::milliseconds>(Clock::now() - t).count();
}

class Injector final : public IoFaultInjector {
public:
    Injector(uint64_t from, Fault f) : from_(from), f_(f) {}
    Fault before(uint64_t off, uint32_t) override { return off >= from_ ? f_ : Fault::None; }
private:
    uint64_t from_;
    Fault f_;
};

bool makeFile(const std::wstring& dir, const std::wstring& path, uint64_t size) {
    CreateDirectoryW(dir.c_str(), nullptr);
    DWORD attrs = GetFileAttributesW(path.c_str());
    if (attrs != INVALID_FILE_ATTRIBUTES) {
        WIN32_FILE_ATTRIBUTE_DATA ad{};
        GetFileAttributesExW(path.c_str(), GetFileExInfoStandard, &ad);
        if (((uint64_t{ad.nFileSizeHigh} << 32) | ad.nFileSizeLow) == size) return true;
    }
    HANDLE h = CreateFileW(path.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, 0, nullptr);
    if (h == INVALID_HANDLE_VALUE) return false;
    // A recognisable but unparsed head, then zeros to the end: the server
    // stores the tail sparse, so making 2 GB costs one SetEndOfFile.
    char head[4096];
    for (int i = 0; i < 4096; ++i) head[i] = static_cast<char>((i * 131) ^ 0x5a);
    DWORD wrote = 0;
    WriteFile(h, head, sizeof head, &wrote, nullptr);
    LARGE_INTEGER li;
    li.QuadPart = static_cast<LONGLONG>(size);
    bool ok = SetFilePointerEx(h, li, nullptr, FILE_BEGIN) && SetEndOfFile(h);
    CloseHandle(h);
    return ok;
}

}  // namespace

int main(int argc, char** argv) {
    QCoreApplication app(argc, argv);
    std::wstring dir = L"S:\\files\\.sexton-test";
    uint64_t size = 2ull << 30;
    bool longRead = false, keep = false;
    for (int i = 1; i < argc; ++i) {
        std::string a = argv[i];
        if (a == "--dir" && i + 1 < argc) dir = QString::fromLocal8Bit(argv[++i]).toStdWString();
        else if (a == "--size" && i + 1 < argc) size = std::stoull(argv[++i]);
        else if (a == "--long") longRead = true;
        else if (a == "--keep") keep = true;
    }
    const std::wstring parent = dir.substr(0, dir.find_last_of(L'\\'));
    if (GetFileAttributesW(parent.c_str()) == INVALID_FILE_ATTRIBUTES) {
        std::printf("netcheck: SKIP, %ls is not reachable from this session\n", parent.c_str());
        return 77;
    }
    const std::wstring file = dir + L"\\netcheck-2g.bin";
    std::printf("netcheck: test file %ls, %llu bytes\n", file.c_str(), static_cast<unsigned long long>(size));
    auto t0 = Clock::now();
    if (!makeFile(dir, file, size)) {
        std::printf("netcheck: FAIL, could not create the test file (error %lu)\n", GetLastError());
        return 1;
    }
    std::printf("  created in %lld ms\n", ms(t0));

    // ---------------------------------------------------------------- A
    std::printf("A. fault injection on the real file (network stays up)\n");
    {
        ReaderOptions o;
        o.pageSize = 1 << 20;
        o.maxPages = 16;
        o.timeoutMs = 1500;
        auto r = FileReader::open(file, o, {}, std::make_shared<Injector>(64ull << 20, IoFaultInjector::Fault::Hang));
        check(r.has_value(), "open over smb");
        if (r) {
            std::vector<uint8_t> buf(1 << 20);
            uint64_t off = 0;
            Result<size_t> res = 0;
            auto t = Clock::now();
            while (off < size) {
                res = (*r)->read(off, buf);
                if (!res) break;
                off += *res;
            }
            check(!res && res.error().timedOut, "reader: stall mid-read ends as a timeout value",
                  std::format("{} MB read, then '{}' after {} ms", off >> 20, res ? "" : res.error().message, ms(t)));
            auto t2 = Clock::now();
            auto again = (*r)->read(0, buf);
            check(!again && ms(t2) < 50, "reader: poisoned afterwards, no second wait", std::format("{} ms", ms(t2)));
        }
        InspectOptions io;
        io.reader.timeoutMs = 1500;
        io.faults = std::make_shared<Injector>(256ull << 20, IoFaultInjector::Fault::Hang);
        auto t = Clock::now();
        auto rep = inspect(file, io);
        check(rep && (*rep)->readError && (*rep)->readError->timedOut && (*rep)->analysis.root,
              "inspect: partial structure plus a read error",
              std::format("{} ms, {} layers", ms(t), rep && (*rep)->analysis.root ? (*rep)->analysis.root->children.size() : 0));

        io.faults = std::make_shared<Injector>(0, IoFaultInjector::Fault::Fail);
        auto failed = inspect(file, io);
        check(failed && (*failed)->readError && (*failed)->readError->code == ERROR_NETNAME_DELETED,
              "inspect: network name deleted is a value",
              failed && (*failed)->readError ? (*failed)->readError->message : std::string());

        wchar_t tmp[MAX_PATH];
        GetTempPathW(MAX_PATH, tmp);
        ThumbnailService thumbs(nullptr, QString::fromWCharArray(tmp) + "sexton-netcheck-thumbs", 1);
        InspectOptions to;
        to.reader.timeoutMs = 1500;
        to.faults = std::make_shared<Injector>(0, IoFaultInjector::Fault::Hang);
        thumbs.setInspectOptions(to);
        std::promise<Result<Thumb>> p;
        auto f = p.get_future();
        t = Clock::now();
        thumbs.request(QString::fromStdWString(file), 128, true, [&p](Result<Thumb> res) { p.set_value(std::move(res)); });
        bool ready = f.wait_for(std::chrono::seconds(30)) == std::future_status::ready;
        auto tr = ready ? f.get() : Result<Thumb>(std::unexpected(Error{0, "no callback"}));
        check(ready && !tr, "thumbnail: stalled share ends as an error value",
              std::format("{} ms, '{}'", ms(t), tr ? "" : tr.error().message));
    }

    // ---------------------------------------------------------------- B
    std::printf("B. real smb reads with a 1 ms timeout\n");
    {
        int timedOut = 0, completed = 0, openTimedOut = 0;
        for (int i = 0; i < 16; ++i) {
            ReaderOptions o;
            o.pageSize = 4 << 20;
            o.timeoutMs = 1;
            auto t = Clock::now();
            auto r = FileReader::open(file, o);
            if (!r) {
                if (r.error().timedOut) ++openTimedOut;
                continue;
            }
            std::vector<uint8_t> buf(4 << 20);
            uint64_t off = (size / 16) * i;
            auto res = (*r)->read(off, buf);
            if (!res && res.error().timedOut) ++timedOut;
            else if (res) ++completed;
            if (ms(t) > 2500) check(false, "1 ms read returned late", std::format("{} ms", ms(t)));
        }
        check(timedOut + openTimedOut > 0, "timeout path taken on real smb i/o",
              std::format("{} reads timed out, {} opens timed out, {} completed inside 1 ms", timedOut, openTimedOut, completed));
        InspectOptions io;
        io.reader.timeoutMs = 1;
        io.timeoutMs = 1;
        auto t = Clock::now();
        auto rep = inspect(file, io);
        check(ms(t) < 5000, "inspect with 1 ms budget returns",
              std::format("{} ms, {}", ms(t),
                          !rep ? "error: " + rep.error().message
                               : (*rep)->readError ? "partial: " + (*rep)->readError->message : std::string("completed")));
    }

    // ---------------------------------------------------------------- C
    std::printf("C. plain read over the network%s\n", longRead ? " (whole file; block the share now to test by hand)" : "");
    {
        ReaderOptions o;
        o.pageSize = 1 << 20;
        o.maxPages = 16;
        o.timeoutMs = 10000;
        auto r = FileReader::open(file, o);
        check(r.has_value(), "open");
        if (r) {
            uint64_t limit = longRead ? size : std::min<uint64_t>(size, 256ull << 20);
            std::vector<uint8_t> buf(1 << 20);
            uint64_t off = 0;
            auto t = Clock::now();
            Result<size_t> res = 0;
            while (off < limit) {
                res = (*r)->read(off, buf);
                if (!res || *res == 0) break;
                off += *res;
            }
            long long el = std::max<long long>(1, ms(t));
            if (res) {
                check(off >= limit, "sequential read", std::format("{} MB in {} ms, {:.1f} MB/s", off >> 20, el, (off >> 20) * 1000.0 / el));
            } else {
                // With the share blocked by hand this is the expected result.
                std::printf("  [ok] read stopped as a value after %llu MB: %s (%s)\n", static_cast<unsigned long long>(off >> 20),
                            res.error().message.c_str(), res.error().timedOut ? "timed out" : "failed");
            }
        }
    }

    if (!keep) {
        BOOL del = DeleteFileW(file.c_str());
        RemoveDirectoryW(dir.c_str());
        check(del || GetLastError() == ERROR_FILE_NOT_FOUND, "test file removed from S:");
    }
    std::printf("netcheck: %s, process still running at exit (%d failure%s)\n", failures ? "FAIL" : "PASS", failures,
                failures == 1 ? "" : "s");
    return failures ? 1 : 0;
}
