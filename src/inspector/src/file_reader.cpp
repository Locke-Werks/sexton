// SPDX-License-Identifier: GPL-3.0-or-later
#include <windows.h>

#include <algorithm>
#include <array>
#include <format>
#include <list>
#include <unordered_map>

#include "bounded.h"
#include "strata/bytesource.hpp"

namespace sexton::inspector {

// ---------------------------------------------------------------- cancel token

struct CancelToken::State {
    std::atomic<bool> flag{false};
    HANDLE ev = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    ~State() { CloseHandle(ev); }
};

CancelToken::CancelToken() : s_(std::make_shared<State>()) {}
void CancelToken::cancel() const {
    s_->flag = true;
    SetEvent(s_->ev);
}
bool CancelToken::cancelled() const { return s_->flag.load(); }
void* CancelToken::event() const { return s_->ev; }

namespace detail {

std::wstring widen(const std::string& s) {
    if (s.empty()) return {};
    int n = MultiByteToWideChar(CP_UTF8, 0, s.data(), static_cast<int>(s.size()), nullptr, 0);
    std::wstring w(static_cast<size_t>(n), L'\0');
    MultiByteToWideChar(CP_UTF8, 0, s.data(), static_cast<int>(s.size()), w.data(), n);
    return w;
}

std::string narrow(const std::wstring& w) {
    if (w.empty()) return {};
    int n = WideCharToMultiByte(CP_UTF8, 0, w.data(), static_cast<int>(w.size()), nullptr, 0, nullptr, nullptr);
    std::string s(static_cast<size_t>(n), '\0');
    WideCharToMultiByte(CP_UTF8, 0, w.data(), static_cast<int>(w.size()), s.data(), n, nullptr, nullptr);
    return s;
}

}  // namespace detail

namespace {

Error win32Error(DWORD code, std::string_view what) {
    Error e;
    e.code = code;
    e.message = std::format("{} failed (error {})", what, code);
    if (code == ERROR_NETNAME_DELETED || code == ERROR_UNEXP_NET_ERR || code == ERROR_BAD_NETPATH ||
        code == ERROR_SEM_TIMEOUT)
        e.message = std::format("{}: the share stopped answering (error {})", what, code);
    return e;
}

// One read in flight. Heap-owned so that if the kernel never completes a
// cancelled read, the buffer it may still write into is leaked rather than
// freed under it.
struct Inflight {
    OVERLAPPED ov{};
    std::vector<uint8_t> buf;
    Inflight() { ov.hEvent = CreateEventW(nullptr, TRUE, FALSE, nullptr); }
    ~Inflight() { CloseHandle(ov.hEvent); }
};

std::mutex zombieLock;
std::vector<std::shared_ptr<Inflight>>& zombies() {
    static auto* z = new std::vector<std::shared_ptr<Inflight>>();  // never destroyed on purpose
    return *z;
}

}  // namespace

using Page = std::shared_ptr<const std::vector<uint8_t>>;

struct FileReader::Impl {
    HANDLE h = INVALID_HANDLE_VALUE;
    uint64_t size = 0;
    ReaderOptions opt;
    CancelToken cancel;
    std::shared_ptr<IoFaultInjector> faults;
    std::mutex m;
    std::optional<Error> failure;
    std::list<uint64_t> lru;
    std::unordered_map<uint64_t, std::pair<Page, std::list<uint64_t>::iterator>> cache;

    Result<Page> page(uint64_t idx) {
        if (failure) return std::unexpected(*failure);
        if (auto it = cache.find(idx); it != cache.end()) {
            lru.splice(lru.begin(), lru, it->second.second);
            return it->second.first;
        }
        uint64_t off = idx * opt.pageSize;
        uint32_t len = static_cast<uint32_t>(std::min<uint64_t>(opt.pageSize, size - std::min(size, off)));
        auto r = issue(off, len);
        if (!r) {
            failure = r.error();
            return std::unexpected(r.error());
        }
        lru.push_front(idx);
        cache[idx] = {*r, lru.begin()};
        while (cache.size() > std::max<size_t>(opt.maxPages, 2)) {
            cache.erase(lru.back());
            lru.pop_back();
        }
        return *r;
    }

    Result<Page> issue(uint64_t off, uint32_t len) {
        if (cancel.cancelled()) return std::unexpected(Error{ERROR_CANCELLED, "cancelled", false, true});
        if (len == 0) return std::make_shared<const std::vector<uint8_t>>();
        if (faults) {
            switch (faults->before(off, len)) {
                case IoFaultInjector::Fault::None: break;
                case IoFaultInjector::Fault::Fail: return std::unexpected(win32Error(ERROR_NETNAME_DELETED, "read"));
                case IoFaultInjector::Fault::Hang: {
                    // What a pulled cable looks like from here: nothing
                    // completes, so only the timeout or a cancel ends it.
                    DWORD w = WaitForSingleObject(static_cast<HANDLE>(cancel.event()), opt.timeoutMs);
                    if (w == WAIT_OBJECT_0) return std::unexpected(Error{ERROR_CANCELLED, "cancelled", false, true});
                    return std::unexpected(Error{WAIT_TIMEOUT, std::format("read at {:#x} timed out", off), true, false});
                }
            }
        }
        auto io = std::make_shared<Inflight>();
        io->buf.resize(len);
        io->ov.Offset = static_cast<DWORD>(off);
        io->ov.OffsetHigh = static_cast<DWORD>(off >> 32);
        DWORD got = 0;
        if (!ReadFile(h, io->buf.data(), len, nullptr, &io->ov)) {
            DWORD e = GetLastError();
            if (e == ERROR_HANDLE_EOF) return std::make_shared<const std::vector<uint8_t>>();
            if (e != ERROR_IO_PENDING) return std::unexpected(win32Error(e, "read"));
            HANDLE waits[2] = {io->ov.hEvent, static_cast<HANDLE>(cancel.event())};
            DWORD w = WaitForMultipleObjects(2, waits, FALSE, opt.timeoutMs);
            if (w != WAIT_OBJECT_0) {
                CancelIoEx(h, &io->ov);
                // Give the redirector a moment to acknowledge; if it does not,
                // abandon the buffer instead of blocking here.
                if (WaitForSingleObject(io->ov.hEvent, 2000) != WAIT_OBJECT_0) {
                    std::lock_guard lk(zombieLock);
                    zombies().push_back(io);
                }
                if (w == WAIT_OBJECT_0 + 1) return std::unexpected(Error{ERROR_CANCELLED, "cancelled", false, true});
                return std::unexpected(
                    Error{WAIT_TIMEOUT, std::format("read at {:#x} timed out after {} ms", off, opt.timeoutMs), true, false});
            }
        }
        if (!GetOverlappedResult(h, &io->ov, &got, FALSE)) {
            DWORD e = GetLastError();
            if (e == ERROR_HANDLE_EOF) got = 0;
            else return std::unexpected(win32Error(e, "read"));
        }
        io->buf.resize(got);
        return std::make_shared<const std::vector<uint8_t>>(std::move(io->buf));
    }
};

FileReader::FileReader() : d(std::make_unique<Impl>()) {}

FileReader::~FileReader() {
    if (d->h != INVALID_HANDLE_VALUE) CloseHandle(d->h);
}

Result<std::unique_ptr<FileReader>> FileReader::open(const std::wstring& path, ReaderOptions opt, CancelToken cancel,
                                                     std::shared_ptr<IoFaultInjector> faults) {
    if (opt.pageSize < 4096) opt.pageSize = 4096;
    struct Opened {
        HANDLE h = INVALID_HANDLE_VALUE;
        uint64_t size = 0;
        DWORD err = 0;
    };
    auto r = detail::runBounded<Opened>(
        [path]() {
            Opened o;
            o.h = CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr,
                              OPEN_EXISTING, FILE_FLAG_OVERLAPPED | FILE_FLAG_SEQUENTIAL_SCAN, nullptr);
            if (o.h == INVALID_HANDLE_VALUE) {
                o.err = GetLastError();
                return o;
            }
            LARGE_INTEGER sz{};
            if (!GetFileSizeEx(o.h, &sz)) {
                o.err = GetLastError();
                CloseHandle(o.h);
                o.h = INVALID_HANDLE_VALUE;
                return o;
            }
            o.size = static_cast<uint64_t>(sz.QuadPart);
            return o;
        },
        opt.timeoutMs, cancel,
        [](Opened& o) {
            if (o.h != INVALID_HANDLE_VALUE) CloseHandle(o.h);
        });
    if (!r) {
        r.error().message = "open: " + r.error().message;
        return std::unexpected(r.error());
    }
    if (r->h == INVALID_HANDLE_VALUE) return std::unexpected(win32Error(r->err, "open"));
    std::unique_ptr<FileReader> fr(new FileReader());
    fr->d->h = r->h;
    fr->d->size = r->size;
    fr->d->opt = opt;
    fr->d->cancel = std::move(cancel);
    fr->d->faults = std::move(faults);
    return fr;
}

uint64_t FileReader::size() const { return d->size; }

Result<size_t> FileReader::read(uint64_t offset, std::span<uint8_t> out) {
    std::lock_guard lk(d->m);
    size_t done = 0;
    while (done < out.size() && offset + done < d->size) {
        uint64_t pos = offset + done;
        uint64_t idx = pos / d->opt.pageSize;
        auto p = d->page(idx);
        if (!p) return std::unexpected(p.error());
        uint64_t inPage = pos - idx * d->opt.pageSize;
        if (inPage >= (*p)->size()) break;
        size_t n = std::min<size_t>(out.size() - done, (*p)->size() - static_cast<size_t>(inPage));
        std::memcpy(out.data() + done, (*p)->data() + inPage, n);
        done += n;
    }
    return done;
}

void FileReader::cancel() {
    d->cancel.cancel();
}

std::optional<Error> FileReader::failure() const {
    std::lock_guard lk(d->m);
    if (d->failure) return d->failure;
    if (d->cancel.cancelled()) return Error{ERROR_CANCELLED, "cancelled", false, true};
    return std::nullopt;
}

namespace {

// Strata parsers hold spans briefly (a field, a header), so a ring of the
// last 64 buffers is enough to keep every live span valid.
class ReaderSource final : public strata::ByteSource {
public:
    explicit ReaderSource(FileReader& r) : r_(r) {}
    uint64_t size() const override { return r_.size(); }
    std::span<const uint8_t> view(uint64_t off, uint64_t len) const override {
        uint64_t sz = r_.size();
        if (off >= sz) return {};
        len = std::min({len, sz - off, uint64_t{64} << 20});
        auto buf = std::make_shared<std::vector<uint8_t>>(static_cast<size_t>(len));
        auto got = r_.read(off, *buf);
        if (!got) return {};
        buf->resize(*got);
        std::lock_guard lk(m_);
        ring_[next_++ % ring_.size()] = buf;
        return {buf->data(), buf->size()};
    }

private:
    FileReader& r_;
    mutable std::mutex m_;
    mutable std::array<std::shared_ptr<std::vector<uint8_t>>, 64> ring_;
    mutable size_t next_ = 0;
};

}  // namespace

std::unique_ptr<strata::ByteSource> FileReader::byteSource() { return std::make_unique<ReaderSource>(*this); }

}  // namespace sexton::inspector
