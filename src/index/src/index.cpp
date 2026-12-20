// SPDX-License-Identifier: GPL-3.0-or-later
#include "internal.h"
#include "query.h"

#include <winioctl.h>
#include <aclapi.h>
#include <sddl.h>

#include <algorithm>
#include <cmath>
#include <deque>

namespace sexton::index {

uint32_t applyRecord(Volume& v, uint64_t frn, std::vector<uint8_t>& buf, int depth, bool* created);

namespace {

constexpr size_t kChunk = 1u << 16;  // entries per scan task
constexpr size_t kChangeLogMax = 1u << 20;
constexpr size_t kLandedMax = 1024;

struct Landed {
    wchar_t letter;
    uint32_t idx, rec;
    uint16_t seq;
};

struct MatchCache {
    bool valid = false;
    std::string wordsText, filterKey;
    std::vector<wchar_t> letters;
    std::vector<uint64_t> epochs;
    std::vector<size_t> logPos;
    std::vector<std::pair<size_t, std::vector<uint32_t>>> lists;  // (volume slot, dense indices)
};

struct ResolvedPath {
    wchar_t letter;
    uint32_t idx, rec;
    uint16_t seq;
    uint64_t epoch;
};

uint32_t nowSecs() {
    FILETIME ft;
    GetSystemTimeAsFileTime(&ft);
    return ftToSecs(int64_t((uint64_t(ft.dwHighDateTime) << 32) | ft.dwLowDateTime));
}

bool isSep(char c) {
    switch (c) {
    case ' ': case '_': case '-': case '.': case '(': case ')': case '[': case ']': case '{': case '}':
    case '+': case ',': case ';': case '\'': case '&': case '!': case '@': case '#': case '~': case '=':
        return true;
    default:
        return false;
    }
}

}  // namespace

struct Index::Impl {
    mutable std::mutex volMu;  // guards the vector, not the volumes
    std::vector<std::unique_ptr<Volume>> volumes;
    std::mutex cacheMu;
    MatchCache cache;
    std::mutex pathMu;
    std::unordered_map<std::wstring, ResolvedPath> pathCache;
    std::mutex landedMu;
    std::deque<Landed> landed;
    std::atomic<bool> dirty{false};
    std::atomic<bool> stopping{false};

    Volume* find(wchar_t letter) const {
        letter = towupper(letter);
        std::lock_guard g(volMu);
        for (auto& v : volumes)
            if (v->letter == letter) return v.get();
        return nullptr;
    }
    Volume& getOrAdd(wchar_t letter) {
        letter = towupper(letter);
        std::lock_guard g(volMu);
        for (auto& v : volumes)
            if (v->letter == letter) return *v;
        volumes.push_back(std::make_unique<Volume>());
        volumes.back()->letter = letter;
        return *volumes.back();
    }
    std::vector<Volume*> all() const {
        std::lock_guard g(volMu);
        std::vector<Volume*> out;
        for (auto& v : volumes) out.push_back(v.get());
        return out;
    }
    void touched(Volume& v, uint32_t idx) {
        v.changeLog.push_back(idx);
        if (v.changeLog.size() > kChangeLogMax) {
            v.changeLog.clear();
            ++v.epoch;
        }
        dirty = true;
    }
    void pushLanded(Volume& v, uint32_t idx) {
        std::lock_guard g(landedMu);
        landed.push_back({v.letter, idx, v.d.rec[idx], v.d.seq[idx]});
        if (landed.size() > kLandedMax) landed.pop_front();
    }

    // Caller holds the volume's lock (any mode). Bounded by kMaxDepth (M11).
    static bool underDir(const VolumeData& d, uint32_t i, uint32_t dir) {
        for (int k = 0; i != kNone && k < kMaxDepth; ++k) {
            if (i == dir) return true;
            i = d.parent[i];
        }
        return false;
    }

    // Resolution never touches the disk (M8). Caller holds no volume lock.
    bool resolve(std::wstring_view path, Volume*& vol, uint32_t& idx);

    bool processJournal(Volume& v, bool wait, int64_t stopAt, std::wstring* error);
    bool rescan(Volume& v, std::wstring* error);
};

// ------------------------------------------------------------------ lifecycle

Index::Index() : impl_(std::make_unique<Impl>()) {}
Index::~Index() {
    stop();
    for (auto* v : impl_->all())
        if (v->handle != INVALID_HANDLE_VALUE) CloseHandle(v->handle);
}

static uint32_t volumeSerial(wchar_t letter) {
    wchar_t root[] = L"X:\\";
    root[0] = letter;
    DWORD serial = 0;
    GetVolumeInformationW(root, nullptr, 0, &serial, nullptr, nullptr, nullptr, 0);
    return serial;
}

std::vector<wchar_t> localNtfsVolumes() {
    std::vector<wchar_t> out;
    DWORD mask = GetLogicalDrives();
    for (int i = 0; i < 26; ++i) {
        if (!(mask & (1u << i))) continue;
        wchar_t root[] = L"X:\\";
        root[0] = wchar_t(L'A' + i);
        if (GetDriveTypeW(root) != DRIVE_FIXED) continue;
        wchar_t fs[32] = {};
        if (GetVolumeInformationW(root, nullptr, 0, nullptr, nullptr, nullptr, fs, 32) && wcscmp(fs, L"NTFS") == 0)
            out.push_back(root[0]);
    }
    return out;
}

bool Index::Impl::rescan(Volume& v, std::wstring* error) {
    if (v.handle == INVALID_HANDLE_VALUE) {
        v.handle = openVolume(v.letter, error);
        if (v.handle == INVALID_HANDLE_VALUE) {
            v.state = VolumeState::failed;
            return false;
        }
    }
    v.serial = volumeSerial(v.letter);
    VolumeData fresh;
    if (!scanNtfs(v, fresh, error)) {
        v.state = VolumeState::failed;
        if (error) v.detail = *error;
        return false;
    }
    std::unique_lock g(v.mu);
    // Carry frecency across the rescan by MFT record + sequence.
    for (auto& [idx, f] : v.d.frecency) {
        uint32_t rec = v.d.rec[idx];
        if (rec < fresh.recToIdx.size()) {
            uint32_t ni = fresh.recToIdx[rec];
            if (ni != kNone && fresh.seq[ni] == v.d.seq[idx]) {
                fresh.frecency[ni] = f;
                fresh.flags[ni] |= fFrec;
            }
        }
    }
    v.d = std::move(fresh);
    v.changeLog.clear();
    ++v.epoch;
    dirty = true;
    return true;
}

bool Index::scanVolume(wchar_t letter, std::wstring* error) {
    Volume& v = impl_->getOrAdd(letter);
    v.state = VolumeState::scanning;
    if (!impl_->rescan(v, error)) return false;
    v.state = VolumeState::ready;
    return true;
}

bool Index::saveSnapshot(wchar_t letter, const std::wstring& file, std::wstring* error) {
    Volume* v = impl_->find(letter);
    if (!v) {
        if (error) *error = L"unknown volume";
        return false;
    }
    std::shared_lock g(v->mu);
    return writeSnapshot(*v, file, error);
}

bool Index::loadSnapshot(wchar_t letter, const std::wstring& file, std::wstring* error) {
    Volume& v = impl_->getOrAdd(letter);
    if (!v.synthetic) v.serial = volumeSerial(v.letter);
    VolumeData fresh;
    if (!readSnapshot(v, fresh, file, error)) return false;
    std::unique_lock g(v.mu);
    v.d = std::move(fresh);
    v.changeLog.clear();
    ++v.epoch;
    v.state = VolumeState::ready;
    return true;
}

// ------------------------------------------------------------------ journal

bool Index::Impl::processJournal(Volume& v, bool wait, int64_t stopAt, std::wstring* error) {
    static thread_local std::vector<uint8_t> buf(1u << 20);
    std::vector<uint8_t> recBuf;
    for (;;) {
        if (stopping) return true;
        READ_USN_JOURNAL_DATA_V0 rq{};
        rq.StartUsn = v.d.nextUsn;
        rq.ReasonMask = 0xFFFFFFFF;
        rq.BytesToWaitFor = wait ? 1 : 0;
        rq.UsnJournalID = v.d.journalId;
        DWORD got = 0;
        if (!DeviceIoControl(v.handle, FSCTL_READ_USN_JOURNAL, &rq, sizeof rq, buf.data(), DWORD(buf.size()), &got,
                             nullptr)) {
            DWORD e = GetLastError();
            if (e == ERROR_OPERATION_ABORTED) return true;
            if (error) *error = L"FSCTL_READ_USN_JOURNAL error " + std::to_wstring(e);
            if (e == ERROR_JOURNAL_ENTRY_DELETED || e == ERROR_JOURNAL_NOT_ACTIVE ||
                e == ERROR_JOURNAL_DELETE_IN_PROGRESS || e == ERROR_INVALID_PARAMETER) {
                if (!rescan(v, error)) return false;
                v.state = VolumeState::rescanned;
                continue;
            }
            return false;
        }
        if (got < sizeof(USN)) return false;
        int64_t next = *(USN*)buf.data();

        // Coalesce to the last reason per file, first-seen order (parents before children).
        std::vector<std::pair<uint64_t, uint32_t>> work;
        std::unordered_map<uint64_t, size_t> pos;
        for (DWORD off = sizeof(USN); off + sizeof(USN_RECORD_COMMON_HEADER) <= got;) {
            auto* h = (USN_RECORD_COMMON_HEADER*)(buf.data() + off);
            if (h->RecordLength == 0 || off + h->RecordLength > got) break;
            uint64_t frn = 0;
            uint32_t reason = 0;
            if (h->MajorVersion == 2) {
                auto* r = (USN_RECORD_V2*)h;
                frn = r->FileReferenceNumber;
                reason = r->Reason;
            } else if (h->MajorVersion == 3) {
                auto* r = (USN_RECORD_V3*)h;
                std::memcpy(&frn, r->FileReferenceNumber.Identifier, 8);
                reason = r->Reason;
            }
            if (frn) {
                auto it = pos.find(frn);
                if (it == pos.end()) {
                    pos[frn] = work.size();
                    work.push_back({frn, reason});
                } else {
                    // Keep FILE_CREATE seen earlier so "just landed" still sees it.
                    work[it->second].second = reason | (work[it->second].second & USN_REASON_FILE_CREATE);
                }
            }
            off += h->RecordLength;
        }

        for (size_t b = 0; b < work.size(); b += 256) {
            // Short exclusive sections so a burst does not stall queries (M15).
            std::unique_lock g(v.mu);
            for (size_t k = b; k < std::min(work.size(), b + 256); ++k) {
                auto [frn, reason] = work[k];
                uint32_t recNo = uint32_t(frn & 0xFFFFFFFFFFFFull);
                if (reason & USN_REASON_FILE_DELETE) {
                    uint32_t idx = recNo < v.d.recToIdx.size() ? v.d.recToIdx[recNo] : kNone;
                    if (idx != kNone && v.d.seq[idx] == uint16_t(frn >> 48)) {
                        removeEntry(v.d, idx);
                        touched(v, idx);
                    }
                    continue;
                }
                bool created = false;
                uint32_t idx = applyRecord(v, frn, recBuf, 0, &created);
                if (idx != kNone) {
                    touched(v, idx);
                    if ((reason & USN_REASON_FILE_CREATE) && (v.d.flags[idx] & fUsed) && !(v.d.flags[idx] & fDir))
                        pushLanded(v, idx);
                }
            }
        }
        {
            std::unique_lock g(v.mu);
            v.d.nextUsn = next;
        }
        if (!work.empty()) dirty = true;
        if (!wait && (got <= sizeof(USN) || next >= stopAt)) return true;
    }
}

bool Index::catchUp(wchar_t letter, std::wstring* error) {
    Volume* v = impl_->find(letter);
    if (!v) return false;
    if (v->handle == INVALID_HANDLE_VALUE) {
        v->handle = openVolume(v->letter, error);
        if (v->handle == INVALID_HANDLE_VALUE) return false;
        NTFS_VOLUME_DATA_BUFFER nv{};
        DWORD got = 0;
        if (DeviceIoControl(v->handle, FSCTL_GET_NTFS_VOLUME_DATA, nullptr, 0, &nv, sizeof nv, &got, nullptr))
            v->recordSize = nv.BytesPerFileRecordSegment;
    }
    uint64_t id = 0;
    int64_t next = 0, lowest = 0;
    if (!queryJournal(v->handle, id, next, lowest, error)) return false;
    if (id != v->d.journalId || v->d.nextUsn < lowest) {
        // The journal moved past the snapshot: nothing short of a rescan is correct (M13).
        if (!impl_->rescan(*v, error)) return false;
        v->state = VolumeState::rescanned;
        v->detail = L"journal wrapped since snapshot";
        return true;
    }
    bool ok = impl_->processJournal(*v, false, next, error);
    if (v->state != VolumeState::rescanned) v->state = VolumeState::ready;
    return ok;
}

void Index::follow(wchar_t letter) {
    Volume* v = impl_->find(letter);
    if (!v || v->handle == INVALID_HANDLE_VALUE) return;
    HANDLE self = nullptr;
    DuplicateHandle(GetCurrentProcess(), GetCurrentThread(), GetCurrentProcess(), &self, 0, FALSE,
                    DUPLICATE_SAME_ACCESS);
    v->followThread = self;
    while (!impl_->stopping) {
        std::wstring err;
        if (!impl_->processJournal(*v, true, INT64_MAX, &err)) {
            v->detail = err;
            Sleep(1000);
        }
    }
    v->followThread = nullptr;
    CloseHandle(self);
}

void Index::stop() {
    impl_->stopping = true;
    for (auto* v : impl_->all())
        if (v->followThread) CancelSynchronousIo(v->followThread);
}

bool Index::takeDirty() { return impl_->dirty.exchange(false); }

bool setJournalSize(wchar_t letter, uint64_t megabytes, std::wstring* error) {
    HANDLE h = openVolume(letter, error);
    if (h == INVALID_HANDLE_VALUE) return false;
    CREATE_USN_JOURNAL_DATA c{};
    c.MaximumSize = megabytes << 20;
    c.AllocationDelta = c.MaximumSize / 8;
    DWORD got = 0;
    BOOL ok = DeviceIoControl(h, FSCTL_CREATE_USN_JOURNAL, &c, sizeof c, nullptr, 0, &got, nullptr);
    if (!ok && error) *error = L"FSCTL_CREATE_USN_JOURNAL error " + std::to_wstring(GetLastError());
    CloseHandle(h);
    return ok != FALSE;
}

// ------------------------------------------------------------------ paths

bool Index::Impl::resolve(std::wstring_view path, Volume*& vol, uint32_t& idx) {
    std::wstring p(path);
    for (auto& c : p)
        if (c == L'/') c = L'\\';
    while (p.size() > 3 && p.back() == L'\\') p.pop_back();
    if (p.size() < 2 || p[1] != L':') return false;
    std::string key = foldQuery(p);
    std::wstring wkey = fromUtf8(key);
    vol = find(p[0]);
    if (!vol) return false;
    {
        std::lock_guard g(pathMu);
        auto it = pathCache.find(wkey);
        if (it != pathCache.end()) {
            std::shared_lock vg(vol->mu);
            auto& r = it->second;
            if (r.epoch == vol->epoch && r.idx < vol->d.count() && (vol->d.flags[r.idx] & fUsed) &&
                vol->d.rec[r.idx] == r.rec && vol->d.seq[r.idx] == r.seq) {
                idx = r.idx;
                return true;
            }
        }
    }
    std::vector<std::string> comps;
    size_t start = 2;
    while (start < key.size()) {
        if (key[start] == '\\') { ++start; continue; }
        size_t e = key.find('\\', start);
        if (e == std::string::npos) e = key.size();
        comps.push_back(key.substr(start, e - start));
        start = e;
    }
    std::shared_lock vg(vol->mu);
    const VolumeData& d = vol->d;
    if (comps.empty()) {
        if (d.root == kNone) return false;
        idx = d.root;
        return true;
    }
    const std::string& last = comps.back();
    const uint32_t n = uint32_t(d.count());
    std::atomic<uint32_t> found{kNone};
    size_t tasks = (n + kChunk - 1) / kChunk;
    parallelFor(tasks, [&](size_t t) {
        uint32_t b = uint32_t(t * kChunk), e = std::min<uint32_t>(n, uint32_t((t + 1) * kChunk));
        for (uint32_t i = b; i < e && found == kNone; ++i) {
            if (d.foldLen[i] != last.size() || !(d.flags[i] & fUsed)) continue;
            if (std::memcmp(d.pool.data() + d.foldOff[i], last.data(), last.size()) != 0) continue;
            uint32_t c = d.parent[i];
            size_t k = comps.size() - 1;
            bool ok = true;
            while (k > 0) {
                --k;
                if (c == kNone || c == d.root ||
                    std::string_view(d.pool.data() + d.foldOff[c], d.foldLen[c]) != comps[k]) {
                    ok = false;
                    break;
                }
                c = d.parent[c];
            }
            if (ok && c == d.root) found = i;
        }
    });
    if (found == kNone) return false;
    idx = found;
    std::lock_guard g(pathMu);
    if (pathCache.size() > 4096) pathCache.clear();
    pathCache[wkey] = {vol->letter, idx, d.rec[idx], d.seq[idx], vol->epoch};
    return true;
}

void Index::recordOpen(std::wstring_view path) {
    Volume* v = nullptr;
    uint32_t idx = 0;
    if (!impl_->resolve(path, v, idx)) return;
    std::unique_lock g(v->mu);
    if (idx >= v->d.count() || !(v->d.flags[idx] & fUsed)) return;
    auto& f = v->d.frecency[idx];
    ++f.count;
    f.last = nowSecs();
    v->d.flags[idx] |= fFrec;
    impl_->dirty = true;
}

std::optional<uint64_t> Index::folderSize(std::wstring_view path, AccessContext* access) {
    Volume* v = nullptr;
    uint32_t idx = 0;
    if (!impl_->resolve(path, v, idx)) return std::nullopt;
    std::shared_lock g(v->mu);
    if (idx >= v->d.count() || !(v->d.flags[idx] & fUsed)) return std::nullopt;
    // Listing the folder itself is what an aggregate of its contents discloses.
    if (!accessAllowed(access, *v, idx, FILE_LIST_DIRECTORY)) return std::nullopt;
    return v->d.size[idx];
}

// ------------------------------------------------------------------ search

namespace {

uint16_t frecencyScore(const Frecency& f, uint32_t now) {
    double ageDays = now > f.last ? (now - f.last) / 86400.0 : 0.0;
    double s = f.count * std::exp2(-ageDays / 7.0) * 256.0;
    return uint16_t(std::min(65535.0, s));
}

bool boundaryAt(const char* orig, const char* fold, bool sameLen, size_t pos) {
    if (pos == 0) return true;
    if (isSep(fold[pos - 1])) return true;
    if (sameLen) {
        char c = orig[pos], p = orig[pos - 1];
        if (c >= 'A' && c <= 'Z' && p >= 'a' && p <= 'z') return true;  // camelCase
        bool cd = c >= '0' && c <= '9', pd = p >= '0' && p <= '9';
        if (cd != pd && !(c >= 'A' && c <= 'Z' && pd)) return cd;  // "file2" -> digit run starts a word
    }
    return false;
}

// A word that starts with '.' names the extension (".pdf" matches a.pdf and
// a.pdfx, not a.pdf.bak); any other word is a substring of the full name,
// extension included.
bool wordHit(std::string_view name, std::string_view w) {
    if (w.size() > 1 && w[0] == '.') {
        size_t dot = name.rfind('.');
        return dot != std::string_view::npos && dot != 0 && name.substr(dot).starts_with(w);
    }
    return name.find(w) != std::string_view::npos;
}

struct Cand {
    uint64_t key;
    uint64_t id;  // volume slot << 32 | dense index
    bool operator>(const Cand& o) const { return key != o.key ? key > o.key : id < o.id; }
};

}  // namespace

static bool strongMatch(const VolumeData& d, uint32_t i, const std::vector<std::string>& words) {
    const char* fold = d.pool.data() + d.foldOff[i];
    const char* orig = d.pool.data() + d.nameOff[i];
    std::string_view name(fold, d.foldLen[i]);
    bool same = d.flags[i] & fSameLen;
    for (auto& w : words) {
        if (w.size() > 1 && w[0] == '.') {
            if (!wordHit(name, w)) return false;  // extension prefix: always a word start
            continue;
        }
        bool hit = false;
        for (size_t p = name.find(w); p != std::string_view::npos; p = name.find(w, p + 1)) {
            if (boundaryAt(orig, fold, same, p)) { hit = true; break; }
        }
        if (!hit) return false;
    }
    return true;
}

static Result makeResult(const Volume& v, uint32_t i, bool strong) {
    Result r;
    r.path = buildPath(v, i);
    r.size = v.d.size[i];
    r.modified = secsToFt(v.d.mtime[i]);
    r.attributes = v.d.attrs[i];
    r.strong = strong;
    return r;
}

// Names are data of the parent directory, so visibility is "can list the parent".
static bool canSee(AccessContext* ctx, const Volume& v, uint32_t i) {
    uint32_t p = v.d.parent[i];
    return accessAllowed(ctx, v, p == kNone ? i : p, FILE_LIST_DIRECTORY);
}

std::vector<Result> Index::search(std::wstring_view query, const SearchOptions& opts, SearchStats* stats) {
    FILETIME nowFt;
    GetSystemTimeAsFileTime(&nowFt);
    ParsedQuery pq = parseQuery(query, int64_t((uint64_t(nowFt.dwHighDateTime) << 32) | nowFt.dwLowDateTime));
    if (pq.empty()) return {};
    const size_t limit = std::clamp<size_t>(opts.limit, 1, 1000);

    std::vector<std::pair<Volume*, uint32_t>> inDirs;
    for (auto& p : pq.inPaths) {
        Volume* v = nullptr;
        uint32_t idx = 0;
        if (impl_->resolve(p, v, idx)) inDirs.push_back({v, idx});
    }
    if (!pq.inPaths.empty() && inDirs.empty()) return {};  // same answer as "exists but hidden" (M8)

    std::lock_guard cacheLock(impl_->cacheMu);
    auto vols = impl_->all();
    std::vector<std::shared_lock<std::shared_mutex>> locks;
    for (auto* v : vols) locks.emplace_back(v->mu);

    MatchCache& c = impl_->cache;
    bool incremental = c.valid && c.filterKey == pq.filterKey && pq.wordsText.starts_with(c.wordsText) &&
                       c.letters.size() == vols.size();
    for (size_t k = 0; incremental && k < vols.size(); ++k)
        incremental = c.letters[k] == vols[k]->letter && c.epochs[k] == vols[k]->epoch &&
                      c.logPos[k] <= vols[k]->changeLog.size();

    struct Task {
        size_t vol;
        const uint32_t* list;  // null: dense range [b, e)
        size_t b, e;
    };
    std::vector<Task> tasks;
    std::vector<std::vector<uint32_t>> dirty(vols.size());
    for (size_t k = 0; k < vols.size(); ++k) {
        Volume& v = *vols[k];
        if (!inDirs.empty() && std::none_of(inDirs.begin(), inDirs.end(), [&](auto& p) { return p.first == &v; }))
            continue;
        if (incremental) {
            auto& log = v.changeLog;
            dirty[k].assign(log.begin() + c.logPos[k], log.end());
            std::sort(dirty[k].begin(), dirty[k].end());
            dirty[k].erase(std::unique(dirty[k].begin(), dirty[k].end()), dirty[k].end());
            for (auto& [lv, m] : c.lists)
                if (lv == k)
                    for (size_t b = 0; b < m.size(); b += kChunk)
                        tasks.push_back({k, m.data(), b, std::min(m.size(), b + kChunk)});
            if (!dirty[k].empty()) tasks.push_back({k, dirty[k].data(), 0, dirty[k].size()});
        } else {
            size_t n = v.d.count();
            for (size_t b = 0; b < n; b += kChunk) tasks.push_back({k, nullptr, b, std::min(n, b + kChunk)});
        }
    }

    const uint32_t now = nowSecs();
    size_t K = std::max<size_t>(limit * 4, 256);
    // Ranking is fused into the scan: a one-letter query matches millions of
    // names, and a second pass over them would double the keystroke cost.
    auto rank = [&](std::vector<Cand>& h, const VolumeData& d, size_t vol, uint32_t i) {
        uint8_t f = d.flags[i];
        uint64_t key = 0;
        if (!(f & fSink)) key |= 1ull << 63;
        if (strongMatch(d, i, pq.words)) key |= 1ull << 62;
        if (f & fFrec) {
            auto it = d.frecency.find(i);
            if (it != d.frecency.end()) key |= uint64_t(frecencyScore(it->second, now)) << 46;
        }
        key |= uint64_t(255 - std::min<uint32_t>(d.nameLen[i], 255)) << 38;
        key |= uint64_t(d.mtime[i]) << 6;
        Cand cd{key, (uint64_t(vol) << 32) | i};
        if (h.size() < K) {
            h.push_back(cd);
            std::push_heap(h.begin(), h.end(), std::greater<Cand>{});
        } else if (cd > h.front()) {
            std::pop_heap(h.begin(), h.end(), std::greater<Cand>{});
            h.back() = cd;
            std::push_heap(h.begin(), h.end(), std::greater<Cand>{});
        }
    };
    std::vector<std::vector<uint32_t>> taskOut(tasks.size());
    std::vector<std::vector<Cand>> heaps(tasks.size());
    std::atomic<uint64_t> scanned{0};
    parallelFor(tasks.size(), [&](size_t t) {
        const Task& tk = tasks[t];
        const Volume& v = *vols[tk.vol];
        const VolumeData& d = v.d;
        const char* pool = d.pool.data();
        const bool isDirtyList = tk.list && tk.list == dirty[tk.vol].data();
        const auto& dl = dirty[tk.vol];
        auto& out = taskOut[t];
        for (size_t j = tk.b; j < tk.e; ++j) {
            uint32_t i = tk.list ? tk.list[j] : uint32_t(j);
            // Cached entries that changed since are re-tested from the dirty list instead.
            if (tk.list && !isDirtyList && !dl.empty() && std::binary_search(dl.begin(), dl.end(), i)) continue;
            if (i >= d.count()) continue;
            uint8_t f = d.flags[i];
            if (!(f & fUsed) || i == d.root) continue;
            if (pq.hasSize && (d.size[i] < pq.sizeMin || d.size[i] > pq.sizeMax)) continue;
            if (pq.hasModified && (d.mtime[i] < pq.mtMin || d.mtime[i] > pq.mtMax)) continue;
            std::string_view name(pool + d.foldOff[i], d.foldLen[i]);
            if (!pq.exts.empty()) {
                if (f & fDir) continue;
                size_t dot = name.rfind('.');
                if (dot == std::string_view::npos) continue;
                std::string_view ext = name.substr(dot + 1);
                if (std::none_of(pq.exts.begin(), pq.exts.end(), [&](auto& e) { return ext == e; })) continue;
            }
            bool ok = true;
            for (auto& w : pq.words)
                if (!wordHit(name, w)) { ok = false; break; }
            if (!ok) continue;
            if (!inDirs.empty()) {
                bool under = false;
                for (auto& [iv, idir] : inDirs)
                    if (iv == &v && Impl::underDir(d, d.parent[i], idir)) { under = true; break; }
                if (!under) continue;
            }
            out.push_back(i);
            rank(heaps[t], d, tk.vol, i);
        }
        scanned += tk.e - tk.b;
    });

    std::vector<std::pair<size_t, std::vector<uint32_t>>> lists;
    uint64_t total = 0;
    for (size_t t = 0; t < tasks.size(); ++t) {
        total += taskOut[t].size();
        if (!taskOut[t].empty()) lists.push_back({tasks[t].vol, std::move(taskOut[t])});
    }
    std::vector<Result> results;
    uint32_t widenings = 0;
    uint64_t hidden = 0;
    for (;;) {
        results.clear();
        std::vector<Cand> all;
        for (auto& h : heaps) all.insert(all.end(), h.begin(), h.end());
        size_t keep = std::min(K, all.size());
        std::partial_sort(all.begin(), all.begin() + keep, all.end(), std::greater<Cand>{});
        all.resize(keep);
        for (auto& cd : all) {
            const Volume& v = *vols[cd.id >> 32];
            uint32_t i = uint32_t(cd.id);
            if (!canSee(opts.access, v, i)) { ++hidden; continue; }
            results.push_back(makeResult(v, i, (cd.key >> 62) & 1));
            if (results.size() == limit) break;
        }
        // Access checks can hide most candidates; widen until the limit is met or every match was tried.
        if (results.size() == limit || K >= total) break;
        K *= 8;
        ++widenings;
        heaps.assign(lists.size(), {});
        parallelFor(lists.size(), [&](size_t t) {
            const VolumeData& d = vols[lists[t].first]->d;
            for (uint32_t i : lists[t].second) rank(heaps[t], d, lists[t].first, i);
        });
    }

    c.valid = true;
    c.wordsText = pq.wordsText;
    c.filterKey = pq.filterKey;
    c.letters.clear();
    c.epochs.clear();
    c.logPos.clear();
    for (auto* v : vols) {
        c.letters.push_back(v->letter);
        c.epochs.push_back(v->epoch);
        c.logPos.push_back(v->changeLog.size());
    }
    c.lists = std::move(lists);
    if (stats) {
        stats->scanned = scanned;
        stats->matched = total;
        stats->incremental = incremental;
        stats->widenings = widenings;
        stats->hidden = hidden;
    }
    return results;
}

std::vector<Result> Index::justLanded(size_t n, AccessContext* access) {
    std::vector<Landed> copy;
    {
        std::lock_guard g(impl_->landedMu);
        copy.assign(impl_->landed.rbegin(), impl_->landed.rend());
    }
    std::vector<Result> out;
    for (auto& l : copy) {
        if (out.size() >= n) break;
        Volume* v = impl_->find(l.letter);
        if (!v) continue;
        std::shared_lock g(v->mu);
        const VolumeData& d = v->d;
        if (l.idx >= d.count() || !(d.flags[l.idx] & fUsed) || d.rec[l.idx] != l.rec || d.seq[l.idx] != l.seq) continue;
        if (!canSee(access, *v, l.idx)) continue;
        out.push_back(makeResult(*v, l.idx, false));
    }
    return out;
}

std::vector<VolumeStatus> Index::status() const {
    std::vector<VolumeStatus> out;
    for (auto* v : impl_->all()) {
        VolumeStatus s;
        s.letter = v->letter;
        s.serial = v->serial;
        s.state = v->state;
        std::shared_lock g(v->mu);
        for (size_t i = 0; i < v->d.count(); ++i) {
            if (!(v->d.flags[i] & fUsed)) continue;
            ++s.entries;
            s.unknownSd += !v->d.sdMap.count(v->d.secId[i]);
        }
        s.descriptors = v->d.sdMap.size();
        s.detail = v->detail;
        out.push_back(s);
    }
    return out;
}

uint64_t Index::entryCount() const {
    uint64_t n = 0;
    for (auto& s : status()) n += s.entries;
    return n;
}

// ------------------------------------------------------------------ synthetic

void Index::addSyntheticVolume(wchar_t letter) {
    Volume& v = impl_->getOrAdd(letter);
    std::unique_lock g(v.mu);
    v.synthetic = true;
    v.d.clear();
    v.d.root = appendEntry(v.d, kRootRecord, 1, kNone, L".", 0, 0, 0, FILE_ATTRIBUTE_DIRECTORY, 0, true);
    v.state = VolumeState::ready;
    ++v.epoch;
}

void Index::addSyntheticSd(wchar_t letter, uint32_t secId, const std::wstring& sddl) {
    Volume* v = impl_->find(letter);
    PSECURITY_DESCRIPTOR sd = nullptr;
    ULONG len = 0;
    if (!v || !ConvertStringSecurityDescriptorToSecurityDescriptorW(sddl.c_str(), SDDL_REVISION_1, &sd, &len)) return;
    std::unique_lock g(v->mu);
    while (v->d.sdBlob.size() % 8) v->d.sdBlob.push_back(0);
    v->d.sdMap[secId] = {uint32_t(v->d.sdBlob.size()), uint32_t(len)};
    v->d.sdBlob.append((const char*)sd, len);
    LocalFree(sd);
}

void Index::addSyntheticEntry(wchar_t letter, uint32_t record, uint32_t parentRecord, std::wstring_view name,
                              uint64_t size, int64_t modified, uint32_t attributes, uint32_t secId) {
    Volume* v = impl_->find(letter);
    if (!v) return;
    std::unique_lock g(v->mu);
    VolumeData& d = v->d;
    uint32_t pi = parentRecord < d.recToIdx.size() ? d.recToIdx[parentRecord] : kNone;
    if (pi == kNone) pi = d.root;
    bool dir = attributes & FILE_ATTRIBUTE_DIRECTORY;
    uint32_t idx = appendEntry(d, record, 1, pi, name, size, ftToSecs(modified), ftToSecs(modified), attributes, secId, dir);
    computeSinkOne(d, idx);
    if (!dir) addUpChain(d, pi, int64_t(size));
    impl_->touched(*v, idx);
}

void Index::finishSynthetic(wchar_t letter) {
    Volume* v = impl_->find(letter);
    if (!v) return;
    std::unique_lock g(v->mu);
    computeSinkAll(v->d);
    computeFolderSizes(v->d);
}

void Index::removeSyntheticEntry(wchar_t letter, uint32_t record) {
    Volume* v = impl_->find(letter);
    if (!v) return;
    std::unique_lock g(v->mu);
    uint32_t idx = record < v->d.recToIdx.size() ? v->d.recToIdx[record] : kNone;
    if (idx == kNone) return;
    removeEntry(v->d, idx);
    impl_->touched(*v, idx);
}

void Index::noteCreated(wchar_t letter, uint32_t record) {
    Volume* v = impl_->find(letter);
    if (!v) return;
    std::shared_lock g(v->mu);
    uint32_t idx = record < v->d.recToIdx.size() ? v->d.recToIdx[record] : kNone;
    if (idx != kNone) impl_->pushLanded(*v, idx);
}

}  // namespace sexton::index
