// SPDX-License-Identifier: GPL-3.0-or-later
// Snapshot format: header, then each column as raw little-endian arrays, then
// the SD table and frecency. The loader treats the file as untrusted (M17).
#include "internal.h"

#include <cstring>

namespace sexton::index {

namespace {

constexpr char kMagic[8] = {'S', 'X', 'I', 'D', 'X', '0', '0', '1'};

struct Header {
    char magic[8];
    uint32_t version;
    uint32_t serial;
    uint64_t journalId;
    int64_t nextUsn;
    uint64_t count;
    uint64_t recToIdxCount;
    uint64_t poolBytes;
    uint64_t sdBlobBytes;
    uint64_t sdCount;
    uint64_t frecCount;
    uint32_t root;
    uint32_t recordSize;
    uint64_t checksum;  // over everything after the header
};

// Word-at-a-time mix: hashing ~700 MB byte by byte would cost most of the load budget.
// Streaming: the writer and reader split the byte stream into different calls,
// so partial words carry over between calls and the result depends only on the bytes.
struct Hasher {
    uint64_t h = 0x9E3779B97F4A7C15ull;
    uint8_t carry[8];
    size_t carried = 0;
    void mix(uint64_t w) {
        h = (h ^ w) * 0xFF51AFD7ED558CCDull;
        h ^= h >> 32;
    }
    void add(const void* p, size_t n) {
        auto* b = (const uint8_t*)p;
        size_t i = 0;
        while (carried && i < n) {
            carry[carried++] = b[i++];
            if (carried == 8) {
                uint64_t w;
                std::memcpy(&w, carry, 8);
                mix(w);
                carried = 0;
            }
        }
        for (; i + 8 <= n; i += 8) {
            uint64_t w;
            std::memcpy(&w, b + i, 8);
            mix(w);
        }
        while (i < n) carry[carried++] = b[i++];
    }
    uint64_t value() const {
        uint64_t v = h;
        for (size_t i = 0; i < carried; ++i) v = (v ^ carry[i]) * 0x100000001B3ull;
        return v;
    }
};

class Writer {
public:
    explicit Writer(HANDLE h) : h_(h) { buf_.reserve(kBuf); }
    template <class T>
    void vec(const std::vector<T>& v) { raw(v.data(), v.size() * sizeof(T)); }
    void raw(const void* p, size_t n) {
        hash.add(p, n);
        auto* b = (const char*)p;
        while (n) {
            size_t take = std::min(n, kBuf - buf_.size());
            buf_.append(b, take);
            b += take;
            n -= take;
            if (buf_.size() == kBuf) flush();
        }
    }
    bool flush() {
        DWORD w = 0;
        if (!buf_.empty() && (!WriteFile(h_, buf_.data(), DWORD(buf_.size()), &w, nullptr) || w != buf_.size()))
            ok = false;
        buf_.clear();
        return ok;
    }
    Hasher hash;
    bool ok = true;
private:
    static constexpr size_t kBuf = 8u << 20;
    HANDLE h_;
    std::string buf_;
};

class Reader {
public:
    explicit Reader(HANDLE h) : h_(h) {}
    template <class T>
    bool vec(std::vector<T>& v, uint64_t n) {
        if (n > (1ull << 32)) return false;
        v.resize(size_t(n));
        return raw(v.data(), size_t(n) * sizeof(T));
    }
    bool raw(void* p, size_t n) {
        auto* b = (char*)p;
        while (n) {
            DWORD chunk = DWORD(std::min<size_t>(n, 64u << 20)), got = 0;
            if (!ReadFile(h_, b, chunk, &got, nullptr) || got != chunk) return false;
            hash.add(b, chunk);
            b += chunk;
            n -= chunk;
        }
        return true;
    }
    Hasher hash;
private:
    HANDLE h_;
};

bool fail(std::wstring* e, const wchar_t* m) {
    if (e) *e = m;
    return false;
}

}  // namespace

bool writeSnapshot(const Volume& v, const std::wstring& file, std::wstring* error) {
    const VolumeData& d = v.d;
    std::wstring tmp = file + L".tmp";
    HANDLE h = CreateFileW(tmp.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (h == INVALID_HANDLE_VALUE) return fail(error, L"cannot create snapshot file");
    Header hd{};
    std::memcpy(hd.magic, kMagic, 8);
    hd.version = 1;
    hd.serial = v.serial;
    hd.journalId = d.journalId;
    hd.nextUsn = d.nextUsn;
    hd.count = d.count();
    hd.recToIdxCount = d.recToIdx.size();
    hd.poolBytes = d.pool.size();
    hd.sdBlobBytes = d.sdBlob.size();
    hd.sdCount = d.sdMap.size();
    hd.frecCount = d.frecency.size();
    hd.root = d.root;
    hd.recordSize = v.recordSize;
    DWORD w = 0;
    WriteFile(h, &hd, sizeof hd, &w, nullptr);  // placeholder, rewritten with the checksum
    Writer wr(h);
    wr.vec(d.rec); wr.vec(d.seq); wr.vec(d.nameOff); wr.vec(d.foldOff); wr.vec(d.nameLen); wr.vec(d.foldLen);
    wr.vec(d.parent); wr.vec(d.size); wr.vec(d.mtime); wr.vec(d.ctime); wr.vec(d.attrs); wr.vec(d.secId);
    wr.vec(d.flags);
    wr.raw(d.pool.data(), d.pool.size());
    wr.raw(d.sdBlob.data(), d.sdBlob.size());
    for (auto& [id, ol] : d.sdMap) {
        uint32_t t[3] = {id, ol.first, ol.second};
        wr.raw(t, sizeof t);
    }
    for (auto& [idx, f] : d.frecency) {
        uint32_t t[3] = {idx, f.count, f.last};
        wr.raw(t, sizeof t);
    }
    bool ok = wr.flush();
    hd.checksum = wr.hash.value();
    SetFilePointer(h, 0, nullptr, FILE_BEGIN);
    ok = ok && WriteFile(h, &hd, sizeof hd, &w, nullptr) && w == sizeof hd;
    ok = ok && FlushFileBuffers(h);
    CloseHandle(h);
    if (!ok) {
        DeleteFileW(tmp.c_str());
        return fail(error, L"snapshot write failed");
    }
    if (!MoveFileExW(tmp.c_str(), file.c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH))
        return fail(error, L"snapshot rename failed");
    return true;
}

bool readSnapshot(Volume& v, VolumeData& d, const std::wstring& file, std::wstring* error) {
    HANDLE h = CreateFileW(file.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING,
                           FILE_FLAG_SEQUENTIAL_SCAN, nullptr);
    if (h == INVALID_HANDLE_VALUE) return fail(error, L"no snapshot");
    struct Closer { HANDLE h; ~Closer() { CloseHandle(h); } } closer{h};
    Header hd{};
    DWORD got = 0;
    if (!ReadFile(h, &hd, sizeof hd, &got, nullptr) || got != sizeof hd) return fail(error, L"snapshot truncated");
    if (std::memcmp(hd.magic, kMagic, 8) != 0 || hd.version != 1) return fail(error, L"snapshot format mismatch");
    if (v.serial && hd.serial != v.serial) return fail(error, L"snapshot belongs to another volume");
    if (hd.count > (1ull << 31) || hd.recToIdxCount > (1ull << 32) || hd.poolBytes > (1ull << 32) ||
        hd.sdBlobBytes > (1ull << 31) || hd.sdCount > (1ull << 26) || hd.frecCount > (1ull << 24))
        return fail(error, L"snapshot sizes out of range");
    Reader r(h);
    const uint64_t n = hd.count;
    bool ok = r.vec(d.rec, n) && r.vec(d.seq, n) && r.vec(d.nameOff, n) && r.vec(d.foldOff, n) &&
              r.vec(d.nameLen, n) && r.vec(d.foldLen, n) && r.vec(d.parent, n) && r.vec(d.size, n) &&
              r.vec(d.mtime, n) && r.vec(d.ctime, n) && r.vec(d.attrs, n) && r.vec(d.secId, n) &&
              r.vec(d.flags, n);
    if (ok) {
        d.pool.resize(size_t(hd.poolBytes));
        d.sdBlob.resize(size_t(hd.sdBlobBytes));
        ok = r.raw(d.pool.data(), d.pool.size()) && r.raw(d.sdBlob.data(), d.sdBlob.size());
    }
    std::vector<uint32_t> sd(size_t(hd.sdCount) * 3), fr(size_t(hd.frecCount) * 3);
    ok = ok && r.raw(sd.data(), sd.size() * 4) && r.raw(fr.data(), fr.size() * 4);
    if (!ok) return fail(error, L"snapshot truncated");
    if (r.hash.value() != hd.checksum) return fail(error, L"snapshot checksum mismatch");

    // Bounds validation: a bad index here would be an out-of-bounds read in SYSTEM.
    const uint64_t pool = d.pool.size();
    for (uint64_t i = 0; i < n; ++i) {
        if (uint64_t(d.nameOff[i]) + d.nameLen[i] > pool || uint64_t(d.foldOff[i]) + d.foldLen[i] > pool ||
            (d.parent[i] != kNone && d.parent[i] >= n) || d.rec[i] >= hd.recToIdxCount)
            return fail(error, L"snapshot entry out of bounds");
    }
    if (hd.root != kNone && hd.root >= n) return fail(error, L"snapshot root out of bounds");
    for (size_t i = 0; i < sd.size(); i += 3) {
        if (uint64_t(sd[i + 1]) + sd[i + 2] > d.sdBlob.size() || sd[i + 1] % 8) return fail(error, L"snapshot SD out of bounds");
        if (!validRelativeSd((const uint8_t*)d.sdBlob.data() + sd[i + 1], sd[i + 2]))
            return fail(error, L"snapshot SD invalid");
        d.sdMap[sd[i]] = {sd[i + 1], sd[i + 2]};
    }
    for (size_t i = 0; i < fr.size(); i += 3)
        if (fr[i] < n) d.frecency[fr[i]] = {fr[i + 1], fr[i + 2]};
    d.recToIdx.assign(size_t(hd.recToIdxCount), kNone);
    for (uint32_t i = 0; i < n; ++i)
        if (d.flags[i] & fUsed) d.recToIdx[d.rec[i]] = i;
    d.root = hd.root;
    d.journalId = hd.journalId;
    d.nextUsn = hd.nextUsn;
    v.recordSize = hd.recordSize ? hd.recordSize : 1024;
    return true;
}

}  // namespace sexton::index
