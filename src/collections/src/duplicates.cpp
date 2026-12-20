// SPDX-License-Identifier: GPL-3.0-or-later
#include "sexton/collections.h"

#include <QDir>

#include <windows.h>

#define XXH_INLINE_ALL
#include "xxhash.h"

#include <algorithm>
#include <cstring>
#include <map>
#include <unordered_map>

namespace sexton::collections {

namespace {

struct Handle {
    HANDLE h = INVALID_HANDLE_VALUE;
    ~Handle() { if (h != INVALID_HANDLE_VALUE) CloseHandle(h); }
    explicit operator bool() const { return h != INVALID_HANDLE_VALUE; }
};

HANDLE openRead(const QString &path, DWORD extraFlags = 0)
{
    // FILE_SHARE_DELETE so a hash in progress never blocks a rename or delete
    // the user starts elsewhere.
    return CreateFileW(reinterpret_cast<LPCWSTR>(QDir::toNativeSeparators(path).utf16()),
                       GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                       nullptr, OPEN_EXISTING, FILE_FLAG_SEQUENTIAL_SCAN | extraFlags, nullptr);
}

Digest toDigest(XXH128_hash_t h)
{
    Digest d;
    std::memcpy(d.data(), &h.low64, 8);
    std::memcpy(d.data() + 8, &h.high64, 8);
    return d;
}

bool readAt(HANDLE h, std::uint64_t offset, void *buf, DWORD len, DWORD *got)
{
    OVERLAPPED ov{};
    ov.Offset = DWORD(offset & 0xffffffff);
    ov.OffsetHigh = DWORD(offset >> 32);
    return ReadFile(h, buf, len, got, &ov) != 0;
}

struct DigestHash {
    size_t operator()(const Digest &d) const noexcept
    {
        size_t v;
        std::memcpy(&v, d.data(), sizeof v);
        return v;
    }
};

} // namespace

std::optional<Digest> Xxh3Hasher::partial(const QString &path, std::uint64_t size)
{
    Handle f{openRead(path)};
    if (!f)
        return std::nullopt;
    XXH3_state_t *st = XXH3_createState();
    XXH3_128bits_reset(st);
    std::vector<char> buf(kPartialChunk);
    auto hashRange = [&](std::uint64_t off, std::uint64_t len) {
        DWORD got = 0;
        if (!readAt(f.h, off, buf.data(), DWORD(len), &got) || got != len)
            return false;
        XXH3_128bits_update(st, buf.data(), got);
        return true;
    };
    bool ok;
    if (size <= 2 * kPartialChunk) {
        ok = size <= kPartialChunk ? hashRange(0, size)
                                   : hashRange(0, kPartialChunk) && hashRange(kPartialChunk, size - kPartialChunk);
    } else {
        ok = hashRange(0, kPartialChunk) && hashRange(size - kPartialChunk, kPartialChunk);
    }
    const auto h = XXH3_128bits_digest(st);
    XXH3_freeState(st);
    if (!ok)
        return std::nullopt;
    return toDigest(h);
}

std::optional<Digest> Xxh3Hasher::full(const QString &path)
{
    Handle f{openRead(path)};
    if (!f)
        return std::nullopt;
    XXH3_state_t *st = XXH3_createState();
    XXH3_128bits_reset(st);
    std::vector<char> buf(1 << 20);
    bool ok = true;
    for (;;) {
        DWORD got = 0;
        if (!ReadFile(f.h, buf.data(), DWORD(buf.size()), &got, nullptr)) {
            ok = false;
            break;
        }
        if (got == 0)
            break;
        XXH3_128bits_update(st, buf.data(), got);
    }
    const auto h = XXH3_128bits_digest(st);
    XXH3_freeState(st);
    if (!ok)
        return std::nullopt;
    return toDigest(h);
}

std::optional<FileIdentity> fileIdentity(const QString &path)
{
    Handle f{CreateFileW(reinterpret_cast<LPCWSTR>(QDir::toNativeSeparators(path).utf16()),
                         FILE_READ_ATTRIBUTES, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                         nullptr, OPEN_EXISTING, FILE_FLAG_BACKUP_SEMANTICS, nullptr)};
    if (!f)
        return std::nullopt;
    FILE_ID_INFO info{};
    if (GetFileInformationByHandleEx(f.h, FileIdInfo, &info, sizeof info)) {
        FileIdentity id;
        id.volume = info.VolumeSerialNumber;
        std::memcpy(id.id.data(), info.FileId.Identifier, 16);
        return id;
    }
    BY_HANDLE_FILE_INFORMATION bh{};
    if (!GetFileInformationByHandle(f.h, &bh))
        return std::nullopt;
    FileIdentity id;
    id.volume = bh.dwVolumeSerialNumber;
    const std::uint64_t idx = (std::uint64_t(bh.nFileIndexHigh) << 32) | bh.nFileIndexLow;
    std::memcpy(id.id.data(), &idx, 8);
    return id;
}

std::vector<FileRecord> listFiles(const QStringList &roots, const std::atomic_bool *cancel)
{
    std::vector<FileRecord> out;
    std::vector<QString> stack(roots.begin(), roots.end());
    while (!stack.empty()) {
        if (cancel && cancel->load())
            break;
        const QString dir = QDir::toNativeSeparators(stack.back());
        stack.pop_back();
        const QString pattern = dir + QStringLiteral("\\*");
        WIN32_FIND_DATAW fd;
        HANDLE h = FindFirstFileExW(reinterpret_cast<LPCWSTR>(pattern.utf16()), FindExInfoBasic, &fd,
                                    FindExSearchNameMatch, nullptr, FIND_FIRST_EX_LARGE_FETCH);
        if (h == INVALID_HANDLE_VALUE)
            continue;
        do {
            const QString name = QString::fromWCharArray(fd.cFileName);
            if (name == QLatin1String(".") || name == QLatin1String(".."))
                continue;
            // Junctions and symlinks would revisit or escape the tree.
            if (fd.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT)
                continue;
            const QString full = dir + QLatin1Char('\\') + name;
            if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY)
                stack.push_back(full);
            else
                out.push_back({full, (std::uint64_t(fd.nFileSizeHigh) << 32) | fd.nFileSizeLow});
        } while (FindNextFileW(h, &fd));
        FindClose(h);
    }
    return out;
}

DuplicateResult findDuplicates(const std::vector<FileRecord> &files, Hasher &hasher,
                               const DuplicateOptions &options)
{
    DuplicateResult res;
    res.stats.filesSeen = files.size();
    auto cancelled = [&] { return options.cancel && options.cancel->load(); };
    auto identify = options.identify ? options.identify : [](const QString &p) { return fileIdentity(p); };

    std::map<std::uint64_t, std::vector<const FileRecord *>> bySize;
    for (const auto &f : files)
        if (f.size >= options.minSize)
            bySize[f.size].push_back(&f);

    for (auto &[size, group] : bySize) {
        if (cancelled())
            break;
        if (group.size() < 2)
            continue;  // a unique size can never be a duplicate: never opened, never hashed
        res.stats.sizeCandidates += group.size();

        // Hard links are one file under several names; keep one path per id.
        std::vector<const FileRecord *> distinct;
        std::vector<FileIdentity> seen;
        for (const auto *f : group) {
            const auto id = identify(f->path);
            if (id && std::find(seen.begin(), seen.end(), *id) != seen.end()) {
                ++res.stats.hardLinksCollapsed;
                continue;
            }
            if (id)
                seen.push_back(*id);
            distinct.push_back(f);
        }
        if (distinct.size() < 2)
            continue;

        std::unordered_map<Digest, std::vector<const FileRecord *>, DigestHash> byPartial;
        for (const auto *f : distinct) {
            ++res.stats.partialHashes;
            if (auto d = hasher.partial(f->path, size))
                byPartial[*d].push_back(f);
            else
                ++res.stats.unreadable;
        }

        for (auto &[pd, survivors] : byPartial) {
            if (survivors.size() < 2)
                continue;
            // Up to two chunks the partial hash already covered every byte.
            if (size <= 2 * kPartialChunk) {
                DuplicateGroup g{size, {}};
                for (const auto *f : survivors)
                    g.paths << f->path;
                res.groups.push_back(std::move(g));
                continue;
            }
            std::unordered_map<Digest, QStringList, DigestHash> byFull;
            for (const auto *f : survivors) {
                if (cancelled())
                    break;
                ++res.stats.fullHashes;
                if (auto d = hasher.full(f->path))
                    byFull[*d] << f->path;
                else
                    ++res.stats.unreadable;
            }
            for (auto &[fd, paths] : byFull)
                if (paths.size() >= 2)
                    res.groups.push_back({size, paths});
        }
    }

    for (auto &g : res.groups) {
        g.paths.sort(Qt::CaseInsensitive);
        res.reclaimableBytes += g.reclaimable();
    }
    std::sort(res.groups.begin(), res.groups.end(), [](const DuplicateGroup &a, const DuplicateGroup &b) {
        if (a.reclaimable() != b.reclaimable())
            return a.reclaimable() > b.reclaimable();
        return a.paths.value(0) < b.paths.value(0);
    });
    return res;
}

} // namespace sexton::collections
