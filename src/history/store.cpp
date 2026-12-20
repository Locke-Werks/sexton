// SPDX-License-Identifier: GPL-3.0-or-later
#include "sexton/history.h"

#include <windows.h>
#include <shlobj.h>

#include <algorithm>
#include <cstring>
#include <map>
#include <mutex>

namespace sexton::history {

const wchar_t* opName(Op op) noexcept {
    switch (op) {
    case Op::Create: return L"create";
    case Op::Modify: return L"modify";
    case Op::Rename: return L"rename";
    case Op::Delete: return L"delete";
    }
    return L"?";
}

std::uint64_t nowFileTime() noexcept {
    FILETIME ft;
    GetSystemTimePreciseAsFileTime(&ft);
    return (std::uint64_t(ft.dwHighDateTime) << 32) | ft.dwLowDateTime;
}

namespace {

// Record layout, little endian:
//   u32 magic 'SXH1' | u32 bodyBytes | u8 op | u8 pad[3] | u32 pid | u64 time |
//   u64 processStart | u16 imageChars | u16 pathChars | u16 newPathChars | u16 pad |
//   utf16 image, path, newPath
// The magic lets a reader resynchronise past a torn tail left by a crash.
constexpr std::uint32_t kMagic = 0x31485853;
constexpr std::size_t kFixed = 4 + 4 + 4 + 4 + 8 + 8 + 8;

bool iequal(const std::wstring& a, const std::wstring& b) {
    return a.size() == b.size() &&
           CompareStringOrdinal(a.data(), int(a.size()), b.data(), int(b.size()), TRUE) == CSTR_EQUAL;
}

bool iprefix(const std::wstring& s, const std::wstring& prefix) {
    return s.size() >= prefix.size() &&
           CompareStringOrdinal(s.data(), int(prefix.size()), prefix.data(), int(prefix.size()), TRUE) == CSTR_EQUAL;
}

std::wstring parentOf(const std::wstring& p) {
    const auto i = p.find_last_of(L'\\');
    return i == std::wstring::npos ? std::wstring() : p.substr(0, i);
}

std::wstring normFolder(std::wstring f) {
    std::replace(f.begin(), f.end(), L'/', L'\\');
    while (f.size() > 3 && f.back() == L'\\') f.pop_back();
    if (f.size() == 3 && f.back() == L'\\') f.pop_back(); // "C:\" -> "C:"
    return f;
}

std::wstring volumeKey(const std::wstring& path) {
    if (path.size() >= 2 && path[1] == L':' && iswalpha(path[0]))
        return std::wstring(1, wchar_t(towupper(path[0])));
    return L"other";
}

void put16(std::string& b, std::uint16_t v) { b.append(reinterpret_cast<const char*>(&v), 2); }
void put32(std::string& b, std::uint32_t v) { b.append(reinterpret_cast<const char*>(&v), 4); }
void put64(std::string& b, std::uint64_t v) { b.append(reinterpret_cast<const char*>(&v), 8); }

std::string encode(const Change& c) {
    const auto clip = [](const std::wstring& s) { return std::min<std::size_t>(s.size(), 0x7fff); };
    const std::size_t ni = clip(c.image), np = clip(c.path), nn = clip(c.newPath);
    const std::size_t body = kFixed - 8 + (ni + np + nn) * 2;
    std::string b;
    b.reserve(8 + body);
    put32(b, kMagic);
    put32(b, std::uint32_t(body));
    b.push_back(char(c.op));
    b.append(3, '\0');
    put32(b, c.pid);
    put64(b, c.time);
    put64(b, c.processStart);
    put16(b, std::uint16_t(ni));
    put16(b, std::uint16_t(np));
    put16(b, std::uint16_t(nn));
    put16(b, 0);
    b.append(reinterpret_cast<const char*>(c.image.data()), ni * 2);
    b.append(reinterpret_cast<const char*>(c.path.data()), np * 2);
    b.append(reinterpret_cast<const char*>(c.newPath.data()), nn * 2);
    return b;
}

template <class F>
void scanFile(const std::wstring& file, F&& visit) {
    HANDLE h = CreateFileW(file.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                           nullptr, OPEN_EXISTING, FILE_FLAG_SEQUENTIAL_SCAN, nullptr);
    if (h == INVALID_HANDLE_VALUE) return;
    LARGE_INTEGER sz{};
    GetFileSizeEx(h, &sz);
    std::string data(std::size_t(sz.QuadPart), '\0');
    DWORD got = 0;
    std::size_t off = 0;
    while (off < data.size() &&
           ReadFile(h, data.data() + off, DWORD(std::min<std::size_t>(data.size() - off, 1u << 24)), &got, nullptr) && got)
        off += got;
    CloseHandle(h);
    data.resize(off);

    std::size_t p = 0;
    while (p + 8 <= data.size()) {
        std::uint32_t magic, body;
        std::memcpy(&magic, data.data() + p, 4);
        std::memcpy(&body, data.data() + p + 4, 4);
        if (magic != kMagic || body < kFixed - 8 || p + 8 + body > data.size()) {
            ++p;
            continue;
        }
        const char* r = data.data() + p + 8;
        Change c;
        c.op = Op(std::uint8_t(r[0]));
        std::memcpy(&c.pid, r + 4, 4);
        std::memcpy(&c.time, r + 8, 8);
        std::memcpy(&c.processStart, r + 16, 8);
        std::uint16_t ni, np, nn;
        std::memcpy(&ni, r + 24, 2);
        std::memcpy(&np, r + 26, 2);
        std::memcpy(&nn, r + 28, 2);
        if (kFixed - 8 + (std::size_t(ni) + np + nn) * 2 != body) { ++p; continue; }
        const char* s = r + 32;
        c.image.assign(reinterpret_cast<const wchar_t*>(s), ni); s += ni * 2;
        c.path.assign(reinterpret_cast<const wchar_t*>(s), np); s += np * 2;
        c.newPath.assign(reinterpret_cast<const wchar_t*>(s), nn);
        visit(c);
        p += 8 + body;
    }
}

} // namespace

struct Store::Impl {
    std::wstring root;
    std::uint64_t cap;
    mutable std::mutex mu;
    struct Log { HANDLE h = INVALID_HANDLE_VALUE; std::uint64_t size = 0; };
    std::map<std::wstring, Log> logs;

    std::wstring live(const std::wstring& vol) const { return root + L"\\" + vol + L".log"; }
    std::wstring old(const std::wstring& vol) const { return root + L"\\" + vol + L".1.log"; }

    Log& open(const std::wstring& vol) {
        auto& l = logs[vol];
        if (l.h != INVALID_HANDLE_VALUE) return l;
        SHCreateDirectoryExW(nullptr, root.c_str(), nullptr);
        l.h = CreateFileW(live(vol).c_str(), FILE_APPEND_DATA, FILE_SHARE_READ | FILE_SHARE_DELETE, nullptr,
                          OPEN_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
        LARGE_INTEGER sz{};
        if (l.h != INVALID_HANDLE_VALUE && GetFileSizeEx(l.h, &sz)) l.size = std::uint64_t(sz.QuadPart);
        return l;
    }

    void rotate(const std::wstring& vol) {
        auto& l = logs[vol];
        if (l.h != INVALID_HANDLE_VALUE) CloseHandle(l.h);
        l = {};
        MoveFileExW(live(vol).c_str(), old(vol).c_str(), MOVEFILE_REPLACE_EXISTING);
    }

    std::vector<std::wstring> files(const std::wstring& vol) const { return {old(vol), live(vol)}; }

    std::vector<std::wstring> allVolumes() const {
        std::vector<std::wstring> v;
        WIN32_FIND_DATAW fd;
        HANDLE f = FindFirstFileW((root + L"\\*.log").c_str(), &fd);
        if (f == INVALID_HANDLE_VALUE) return v;
        do {
            std::wstring n = fd.cFileName;
            n.resize(n.size() - 4);
            if (n.size() > 2 && n.ends_with(L".1")) n.resize(n.size() - 2);
            if (std::find(v.begin(), v.end(), n) == v.end()) v.push_back(n);
        } while (FindNextFileW(f, &fd));
        FindClose(f);
        return v;
    }
};

std::wstring Store::defaultRoot() {
    PWSTR pd = nullptr;
    std::wstring r = L"C:\\ProgramData";
    if (SUCCEEDED(SHGetKnownFolderPath(FOLDERID_ProgramData, 0, nullptr, &pd))) r = pd;
    CoTaskMemFree(pd);
    return r + L"\\Sexton\\history";
}

Store::Store(std::wstring root, std::uint64_t capBytes) : d_(std::make_unique<Impl>()) {
    d_->root = normFolder(std::move(root));
    d_->cap = std::max<std::uint64_t>(capBytes, 64 * 1024);
}

Store::~Store() {
    for (auto& [_, l] : d_->logs)
        if (l.h != INVALID_HANDLE_VALUE) CloseHandle(l.h);
}

const std::wstring& Store::root() const noexcept { return d_->root; }

void Store::append(const Change& c) {
    const std::string rec = encode(c);
    const std::wstring vol = volumeKey(c.path);
    std::lock_guard lock(d_->mu);
    auto* l = &d_->open(vol);
    if (l->size + rec.size() > d_->cap / 2) {
        d_->rotate(vol);
        l = &d_->open(vol);
    }
    if (l->h == INVALID_HANDLE_VALUE) return;
    DWORD wrote = 0;
    // One WriteFile per record: FILE_APPEND_DATA makes it atomic with respect to readers.
    if (WriteFile(l->h, rec.data(), DWORD(rec.size()), &wrote, nullptr)) l->size += wrote;
}

std::vector<Change> Store::lastWriters(const std::wstring& rawPath, std::size_t max) const {
    const std::wstring path = normFolder(rawPath);
    std::vector<Change> out;
    {
        std::lock_guard lock(d_->mu);
        for (const auto& f : d_->files(volumeKey(path)))
            scanFile(f, [&](const Change& c) {
                if (iequal(c.path, path) || (c.op == Op::Rename && iequal(c.newPath, path))) out.push_back(c);
            });
    }
    std::stable_sort(out.begin(), out.end(), [](const Change& a, const Change& b) { return a.time > b.time; });
    if (out.size() > max) out.resize(max);
    return out;
}

std::vector<Change> Store::folderTimeline(const std::wstring& rawFolder, std::uint64_t since,
                                          bool recursive) const {
    const std::wstring folder = normFolder(rawFolder);
    const std::wstring below = folder + L"\\";
    const auto inside = [&](const std::wstring& p) {
        if (p.empty()) return false;
        return recursive ? iprefix(p, below) : iequal(parentOf(p), folder);
    };
    std::vector<Change> out;
    {
        std::lock_guard lock(d_->mu);
        for (const auto& f : d_->files(volumeKey(folder)))
            scanFile(f, [&](const Change& c) {
                if (c.time >= since && (inside(c.path) || inside(c.newPath))) out.push_back(c);
            });
    }
    std::stable_sort(out.begin(), out.end(), [](const Change& a, const Change& b) { return a.time < b.time; });
    return out;
}

} // namespace sexton::history
