// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>

#include <atomic>
#include <cstdint>
#include <functional>
#include <mutex>
#include <shared_mutex>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

#include "sexton/index.h"

namespace sexton::index {

inline constexpr uint32_t kNone = 0xFFFFFFFFu;
inline constexpr uint32_t kRootRecord = 5;
inline constexpr int kMaxDepth = 1024;  // bounds every parent walk (cycles)

// Seconds since 1980-01-01 UTC fit u32 until 2116 and halve the date columns.
inline constexpr int64_t kEpoch1980Secs = 11960006400LL;
inline uint32_t ftToSecs(int64_t ft) {
    int64_t s = ft / 10000000LL - kEpoch1980Secs;
    if (s < 0) return 0;
    if (s > 0xFFFFFFFFLL) return 0xFFFFFFFFu;
    return static_cast<uint32_t>(s);
}
inline int64_t secsToFt(uint32_t s) { return (static_cast<int64_t>(s) + kEpoch1980Secs) * 10000000LL; }

enum Flag : uint8_t {
    fUsed = 1,
    fDir = 2,
    fSink = 4,      // this entry or an ancestor is build output, caches, temp
    fSameLen = 8,   // folded name has the same byte layout as the original
    fFrec = 16,     // has a frecency record
    fSinkSelf = 32, // this directory's own name is a sink name
};

struct Frecency {
    uint32_t count = 0;
    uint32_t last = 0;  // secs since 1980
};

// Struct-of-arrays, dense. Entries are addressed by dense index; recToIdx maps
// MFT record numbers to it. Deleted entries keep their slot with fUsed clear.
struct VolumeData {
    std::vector<uint32_t> rec;
    std::vector<uint16_t> seq;
    std::vector<uint32_t> nameOff, foldOff;
    std::vector<uint16_t> nameLen, foldLen;
    std::vector<uint32_t> parent;  // dense index, kNone for the root
    std::vector<uint64_t> size;    // files: data size, dirs: aggregate of descendants
    std::vector<uint32_t> mtime, ctime, attrs, secId;
    std::vector<uint8_t> flags;
    std::vector<uint32_t> recToIdx;
    std::string pool;  // UTF-8 names, original and folded
    std::unordered_map<uint32_t, std::pair<uint32_t, uint32_t>> sdMap;  // secId -> (off, len) in sdBlob
    std::string sdBlob;
    std::unordered_map<uint32_t, Frecency> frecency;  // dense index -> record
    uint32_t root = kNone;
    uint64_t journalId = 0;
    int64_t nextUsn = 0;

    size_t count() const { return rec.size(); }
    void clear() { *this = VolumeData{}; }
};

struct Volume {
    wchar_t letter = 0;
    uint32_t serial = 0;
    std::atomic<VolumeState> state{VolumeState::scanning};
    std::wstring detail;
    mutable std::shared_mutex mu;
    VolumeData d;
    std::atomic<uint64_t> epoch{0};    // bumps on rescan/load; invalidates caches
    std::vector<uint32_t> changeLog;   // dense indices touched since epoch start
    HANDLE handle = INVALID_HANDLE_VALUE;  // raw volume, kept for the journal
    uint32_t recordSize = 1024;
    HANDLE followThread = nullptr;
    bool synthetic = false;
};

// ---- names ----
// Returns true if folded has the same byte layout as utf8 (ASCII-only case fold).
bool foldName(std::wstring_view name, std::string& utf8, std::string& folded);
std::string toUtf8(std::wstring_view s);
std::wstring fromUtf8(std::string_view s);
std::string foldQuery(std::wstring_view s);

// ---- volume data maintenance (caller holds the exclusive lock) ----
uint32_t appendEntry(VolumeData& d, uint32_t record, uint16_t seq, uint32_t parentIdx,
                     std::wstring_view name, uint64_t size, uint32_t mtime, uint32_t ctime,
                     uint32_t attrs, uint32_t secId, bool isDir);
void setName(VolumeData& d, uint32_t idx, std::wstring_view name);
void computeSinkAll(VolumeData& d);
void computeSinkOne(VolumeData& d, uint32_t idx);
void computeFolderSizes(VolumeData& d);
void addUpChain(VolumeData& d, uint32_t fromParent, int64_t delta);
void removeEntry(VolumeData& d, uint32_t idx);
bool isSinkName(std::string_view folded, std::string_view parentFolded);
std::wstring buildPath(const Volume& v, uint32_t idx);

// ---- NTFS ----
bool scanNtfs(Volume& v, VolumeData& out, std::wstring* error);
bool queryJournal(HANDLE h, uint64_t& id, int64_t& next, int64_t& lowest, std::wstring* error);
HANDLE openVolume(wchar_t letter, std::wstring* error);

// ---- snapshot ----
bool writeSnapshot(const Volume& v, const std::wstring& file, std::wstring* error);
bool readSnapshot(Volume& v, VolumeData& out, const std::wstring& file, std::wstring* error);

// ---- thread pool ----
void parallelFor(size_t tasks, const std::function<void(size_t)>& fn);
unsigned poolThreads();

// Bounded SD validation (IsValidSecurityDescriptor takes no length and can read past a bad buffer).
bool validRelativeSd(const uint8_t* sd, uint32_t len);

// ---- access ----
bool accessAllowed(AccessContext* ctx, const Volume& v, uint32_t idx, uint32_t desired);

}  // namespace sexton::index
