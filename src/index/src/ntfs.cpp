// SPDX-License-Identifier: GPL-3.0-or-later
// Raw MFT reader. Everything read here is user-influenced metadata, so every
// offset is bounds-checked against the record (threat model M10).
#include "internal.h"

#include <winioctl.h>
#include <aclapi.h>
#include <sddl.h>

#include <condition_variable>
#include <cstring>
#include <algorithm>
#include <deque>
#include <thread>

namespace sexton::index {

namespace {

template <class T>
T rd(const uint8_t* p) {
    T v;
    std::memcpy(&v, p, sizeof v);
    return v;
}

struct Run {
    int64_t lcn;  // -1 = sparse
    uint64_t clusters;
};

bool decodeRuns(const uint8_t* p, const uint8_t* end, std::vector<Run>& runs) {
    int64_t lcn = 0;
    while (p < end && *p) {
        uint8_t h = *p++;
        int lenBytes = h & 0xF, offBytes = h >> 4;
        if (lenBytes == 0 || lenBytes > 8 || offBytes > 8 || p + lenBytes + offBytes > end) return false;
        uint64_t len = 0;
        for (int i = 0; i < lenBytes; ++i) len |= uint64_t(p[i]) << (8 * i);
        p += lenBytes;
        if (offBytes == 0) {
            runs.push_back({-1, len});
            continue;
        }
        int64_t off = 0;
        for (int i = 0; i < offBytes; ++i) off |= int64_t(p[i]) << (8 * i);
        if (p[offBytes - 1] & 0x80) off |= -(int64_t(1) << (8 * offBytes));  // sign extend
        p += offBytes;
        lcn += off;
        runs.push_back({lcn, len});
    }
    return true;
}

bool applyFixup(uint8_t* r, uint32_t size) {
    uint16_t usaOfs = rd<uint16_t>(r + 4), usaCount = rd<uint16_t>(r + 6);
    if (usaCount < 2 || usaOfs + usaCount * 2u > size) return false;
    uint32_t stride = size / (usaCount - 1);
    if (stride < 256 || stride * (usaCount - 1u) != size) return false;
    // Writing the saved words back is idempotent, so a record that already has
    // its fixups applied (FSCTL_GET_NTFS_FILE_RECORD) comes out unchanged.
    for (uint32_t i = 1; i < usaCount; ++i) std::memcpy(r + i * stride - 2, r + usaOfs + i * 2, 2);
    return true;
}

struct Parsed {
    bool inUse = false, isDir = false, haveSi = false, haveName = false, haveData = false;
    uint64_t baseRef = 0;
    uint16_t seq = 0;
    int64_t ctime = 0, mtime = 0;
    uint32_t attrs = 0, secId = 0;
    uint64_t parentRef = 0;
    uint8_t nameSpace = 0xFF;
    uint8_t nameLen = 0;
    wchar_t name[256];
    uint64_t dataSize = 0;
    std::vector<Run> namedRuns;  // unnamed $DATA runs ($MFT record 0 only)
    uint64_t namedSize = 0;
    // wantStream fragments by starting VCN: a big stream ($SDS on a busy
    // volume) is split across extension records behind $ATTRIBUTE_LIST.
    std::vector<std::pair<uint64_t, std::vector<Run>>> frags;
};

// wantStream: name of a non-resident $DATA stream whose runs are wanted ($SDS).
bool parseRecord(uint8_t* r, uint32_t size, Parsed& out, const wchar_t* wantStream = nullptr) {
    if (size < 64 || std::memcmp(r, "FILE", 4) != 0) return false;
    uint16_t flags = rd<uint16_t>(r + 0x16);
    out.inUse = flags & 1;
    if (!out.inUse) return true;
    if (!applyFixup(r, size)) return false;
    out.isDir = flags & 2;
    out.seq = rd<uint16_t>(r + 0x10);
    out.baseRef = rd<uint64_t>(r + 0x20) & 0xFFFFFFFFFFFFull;
    uint32_t used = std::min<uint32_t>(rd<uint32_t>(r + 0x18), size);
    uint32_t off = rd<uint16_t>(r + 0x14);
    while (off + 16 <= used) {
        const uint8_t* a = r + off;
        uint32_t type = rd<uint32_t>(a);
        if (type == 0xFFFFFFFF) break;
        uint32_t len = rd<uint32_t>(a + 4);
        if (len < 16 || off + len > used) break;
        bool nonres = a[8] != 0;
        uint8_t nameLen = a[9];
        uint16_t nameOff = rd<uint16_t>(a + 0xA);
        if (nameLen && nameOff + nameLen * 2u > len) break;
        if (!nonres) {
            if (len < 0x18) break;
            uint32_t vlen = rd<uint32_t>(a + 0x10);
            uint16_t voff = rd<uint16_t>(a + 0x14);
            if (voff + uint64_t(vlen) > len) break;
            const uint8_t* v = a + voff;
            if (type == 0x10 && vlen >= 0x24) {  // $STANDARD_INFORMATION
                out.haveSi = true;
                out.ctime = rd<int64_t>(v);
                out.mtime = rd<int64_t>(v + 8);
                out.attrs = rd<uint32_t>(v + 0x20);
                if (vlen >= 0x38) out.secId = rd<uint32_t>(v + 0x34);
            } else if (type == 0x30 && vlen >= 0x42) {  // $FILE_NAME
                uint8_t nl = v[0x40], ns = v[0x41];
                if (0x42u + nl * 2u <= vlen && ns != 2) {
                    // Prefer Win32 (1) or Win32+DOS (3) over POSIX (0); the first of a kind wins.
                    bool better = !out.haveName || (out.nameSpace == 0 && ns != 0);
                    if (better) {
                        out.haveName = true;
                        out.nameSpace = ns;
                        out.parentRef = rd<uint64_t>(v);
                        out.nameLen = nl;
                        std::memcpy(out.name, v + 0x42, nl * 2u);
                    }
                }
            } else if (type == 0x80 && nameLen == 0) {
                out.haveData = true;
                out.dataSize = vlen;
            }
        } else {
            if (len < 0x40) break;
            uint64_t lowVcn = rd<uint64_t>(a + 0x10);
            uint16_t mpOff = rd<uint16_t>(a + 0x20);
            uint64_t dataSize = rd<uint64_t>(a + 0x30);
            if (type == 0x80 && nameLen == 0 && lowVcn == 0) {
                out.haveData = true;
                out.dataSize = dataSize;
            }
            if (type == 0x80 && wantStream && nameLen == wcslen(wantStream) &&
                std::memcmp(a + nameOff, wantStream, nameLen * 2u) == 0) {
                if (lowVcn == 0) out.namedSize = dataSize;
                std::vector<Run> runs;
                if (mpOff < len && decodeRuns(a + mpOff, a + len, runs)) out.frags.push_back({lowVcn, std::move(runs)});
            }
            if (type == 0x80 && nameLen == 0 && !wantStream && mpOff < len && lowVcn == 0 &&
                out.namedRuns.empty()) {
                // Unnamed $DATA runs: only consumed for record 0 ($MFT itself).
                decodeRuns(a + mpOff, a + len, out.namedRuns);
                out.namedSize = dataSize;
            }
        }
        off += len;
    }
    return true;
}

bool readAt(HANDLE h, uint64_t offset, void* buf, DWORD len) {
    OVERLAPPED ov{};
    ov.Offset = DWORD(offset);
    ov.OffsetHigh = DWORD(offset >> 32);
    DWORD got = 0;
    return ReadFile(h, buf, len, &got, &ov) && got == len;
}

std::wstring lastError(const wchar_t* what) {
    return std::wstring(what) + L" failed, error " + std::to_wstring(GetLastError());
}

void addSd(VolumeData& d, uint32_t secId, const uint8_t* sd, uint32_t len) {
    if (d.sdMap.count(secId) || len < 20 || !validRelativeSd(sd, len)) return;
    while (d.sdBlob.size() % 8) d.sdBlob.push_back(0);  // AccessCheck wants aligned SDs
    d.sdMap[secId] = {uint32_t(d.sdBlob.size()), len};
    d.sdBlob.append((const char*)sd, len);
}

// $SDS: 256 KiB blocks, each followed by a mirror copy. Entries are 16-aligned
// with header {hash u32, secId u32, offset u64, length u32}. Mirrors are
// dropped by the offset self-check and the secId dedupe.
void parseSds(VolumeData& d, const std::vector<uint8_t>& sds) {
    size_t pos = 0;
    while (pos + 20 <= sds.size()) {
        uint32_t secId = rd<uint32_t>(&sds[pos + 4]);
        uint64_t selfOff = rd<uint64_t>(&sds[pos + 8]);
        uint32_t len = rd<uint32_t>(&sds[pos + 16]);
        if (selfOff != pos || len < 20 || pos + len > sds.size()) {
            pos = (pos / 0x40000 + 1) * 0x40000;
            continue;
        }
        addSd(d, secId, &sds[pos + 20], len - 20);
        pos += (len + 15) & ~size_t(15);
    }
}

bool readRuns(HANDLE h, uint64_t clusterSize, const std::vector<Run>& runs, uint64_t total, std::vector<uint8_t>& out) {
    out.assign(size_t((total + clusterSize - 1) / clusterSize * clusterSize), 0);
    uint64_t pos = 0;
    for (auto& r : runs) {
        uint64_t bytes = r.clusters * clusterSize;
        if (pos >= out.size()) break;
        bytes = std::min<uint64_t>(bytes, out.size() - pos);
        if (r.lcn >= 0) {
            for (uint64_t done = 0; done < bytes;) {
                DWORD chunk = DWORD(std::min<uint64_t>(bytes - done, 64ull << 20));
                if (!readAt(h, uint64_t(r.lcn) * clusterSize + done, out.data() + pos + done, chunk)) return false;
                done += chunk;
            }
        }
        pos += bytes;
    }
    out.resize(size_t(total));
    return true;
}

}  // namespace

HANDLE openVolume(wchar_t letter, std::wstring* error) {
    wchar_t path[] = L"\\\\.\\X:";
    path[4] = letter;
    HANDLE h = CreateFileW(path, GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr,
                           OPEN_EXISTING, 0, nullptr);
    if (h == INVALID_HANDLE_VALUE && error) *error = lastError(L"open volume");
    return h;
}

bool queryJournal(HANDLE h, uint64_t& id, int64_t& next, int64_t& lowest, std::wstring* error) {
    USN_JOURNAL_DATA_V0 j{};
    DWORD got = 0;
    if (!DeviceIoControl(h, FSCTL_QUERY_USN_JOURNAL, nullptr, 0, &j, sizeof j, &got, nullptr)) {
        if (error) *error = lastError(L"FSCTL_QUERY_USN_JOURNAL");
        return false;
    }
    id = j.UsnJournalID;
    next = j.NextUsn;
    lowest = j.LowestValidUsn;
    return true;
}

// Single pass over the MFT. A reader thread keeps the disk busy while this
// thread parses, so the scan costs max(read, parse) rather than the sum.
bool scanNtfs(Volume& v, VolumeData& d, std::wstring* error) {
    HANDLE h = v.handle;
    NTFS_VOLUME_DATA_BUFFER nv{};
    DWORD got = 0;
    if (!DeviceIoControl(h, FSCTL_GET_NTFS_VOLUME_DATA, nullptr, 0, &nv, sizeof nv, &got, nullptr)) {
        if (error) *error = lastError(L"FSCTL_GET_NTFS_VOLUME_DATA");
        return false;
    }
    const uint32_t recSize = nv.BytesPerFileRecordSegment;
    const uint64_t cluster = nv.BytesPerCluster;
    v.recordSize = recSize;
    int64_t lowest = 0;
    // Journal position before reading the MFT, so the replay covers changes made during the scan.
    if (!queryJournal(h, d.journalId, d.nextUsn, lowest, error)) return false;

    std::vector<uint8_t> rec0(recSize);
    if (!readAt(h, uint64_t(nv.MftStartLcn.QuadPart) * cluster, rec0.data(), recSize)) {
        if (error) *error = lastError(L"read $MFT record 0");
        return false;
    }
    Parsed p0;
    if (!parseRecord(rec0.data(), recSize, p0) || p0.namedRuns.empty()) {
        if (error) *error = L"cannot parse $MFT record 0";
        return false;
    }
    const uint64_t mftBytes = std::min<uint64_t>(p0.namedSize, uint64_t(nv.MftValidDataLength.QuadPart));
    const uint64_t totalRecords = mftBytes / recSize;

    // Raw records are kept as parent *record numbers* first, fixed up to dense
    // indices after the pass since children can precede parents in the MFT.
    d.recToIdx.assign(size_t(totalRecords), kNone);
    const size_t guess = size_t(totalRecords * 0.85);
    for (auto* vec : {&d.rec, &d.nameOff, &d.foldOff, &d.parent, &d.mtime, &d.ctime, &d.attrs, &d.secId})
        vec->reserve(guess);
    d.seq.reserve(guess); d.nameLen.reserve(guess); d.foldLen.reserve(guess);
    d.size.reserve(guess); d.flags.reserve(guess);
    d.pool.reserve(guess * 22);

    struct ExtData { uint32_t base; uint64_t size; };
    std::vector<ExtData> extData;
    std::vector<std::pair<uint64_t, std::vector<Run>>> sdsFrags;
    uint64_t sdsSize = 0;
    std::vector<uint32_t> parentRec;
    parentRec.reserve(guess);

    constexpr size_t kChunk = 32u << 20;
    struct Buf { std::vector<uint8_t> data; uint64_t firstRecord = 0; size_t bytes = 0; bool last = false, fail = false; };
    std::mutex m;
    std::condition_variable cv;
    std::deque<Buf> full;
    std::vector<std::vector<uint8_t>> freeBufs(3, std::vector<uint8_t>(kChunk));

    std::thread reader([&] {
        uint64_t vcnBytes = 0;
        for (auto& r : p0.namedRuns) {
            uint64_t runBytes = r.clusters * cluster;
            for (uint64_t done = 0; done < runBytes && vcnBytes + done < mftBytes;) {
                uint64_t want = std::min<uint64_t>({runBytes - done, kChunk, mftBytes - (vcnBytes + done)});
                want = (want / recSize) * recSize;
                if (want == 0) break;
                std::vector<uint8_t> b;
                {
                    std::unique_lock g(m);
                    cv.wait(g, [&] { return !freeBufs.empty(); });
                    b = std::move(freeBufs.back());
                    freeBufs.pop_back();
                }
                Buf out;
                out.firstRecord = (vcnBytes + done) / recSize;
                out.bytes = size_t(want);
                if (r.lcn < 0) std::memset(b.data(), 0, size_t(want));
                else if (!readAt(h, uint64_t(r.lcn) * cluster + done, b.data(), DWORD(want))) out.fail = true;
                out.data = std::move(b);
                const bool failed = out.fail;  // the parser may pop `out` as soon as the lock drops
                {
                    std::lock_guard g(m);
                    full.push_back(std::move(out));
                }
                cv.notify_all();
                done += want;
                if (failed) goto finish;
            }
            vcnBytes += runBytes;
        }
    finish:
        Buf end;
        end.last = true;
        std::lock_guard g(m);
        full.push_back(std::move(end));
        cv.notify_all();
    });

    bool ok = true;
    Parsed p;
    for (;;) {
        Buf b;
        {
            std::unique_lock g(m);
            cv.wait(g, [&] { return !full.empty(); });
            b = std::move(full.front());
            full.pop_front();
        }
        if (b.last) break;
        if (b.fail) {
            ok = false;
            if (error) *error = L"read of $MFT failed";
        }
        if (ok) {
            for (size_t off = 0; off + recSize <= b.bytes; off += recSize) {
                uint8_t* r = b.data.data() + off;
                if (!(rd<uint16_t>(r + 0x16) & 1)) continue;  // not in use: skip before fixups
                uint64_t recNo = b.firstRecord + off / recSize;
                p.haveSi = p.haveName = p.haveData = false;
                p.nameSpace = 0xFF;
                p.secId = 0;
                p.attrs = 0;
                p.ctime = p.mtime = 0;
                p.namedRuns.clear();
                if (!parseRecord(r, recSize, p, L"\x1")) continue;  // "\x1": never matches, skips run decode
                if (!p.inUse) continue;
                if (recNo == 9 || p.baseRef == 9) {  // $Secure or one of its extension records
                    Parsed ps;
                    if (parseRecord(r, recSize, ps, L"$SDS")) {
                        if (ps.namedSize) sdsSize = ps.namedSize;
                        for (auto& f : ps.frags) sdsFrags.push_back(std::move(f));
                    }
                }
                if (p.baseRef != 0) {
                    if (p.haveData) extData.push_back({uint32_t(p.baseRef), p.dataSize});
                    continue;
                }
                if (!p.haveName || recNo > 0xFFFFFFFFull) continue;
                // NTFS metafiles ($MFT, $Bitmap, ...) and $Extend's children are not user files.
                if (recNo < 24 && recNo != kRootRecord) continue;
                if ((p.parentRef & 0xFFFFFFFFFFFFull) == 11) continue;
                uint32_t idx = appendEntry(d, uint32_t(recNo), p.seq, kNone, std::wstring_view(p.name, p.nameLen),
                                           p.haveData ? p.dataSize : 0, ftToSecs(p.mtime), ftToSecs(p.ctime),
                                           p.attrs | (p.isDir ? FILE_ATTRIBUTE_DIRECTORY : 0), p.secId, p.isDir);
                parentRec.push_back(uint32_t(p.parentRef & 0xFFFFFFFFFFFFull));
                (void)idx;
            }
        }
        {
            std::lock_guard g(m);
            freeBufs.push_back(std::move(b.data));
        }
        cv.notify_all();
    }
    reader.join();
    if (!ok) return false;

    for (auto& e : extData) {
        if (e.base < d.recToIdx.size()) {
            uint32_t i = d.recToIdx[e.base];
            if (i != kNone && !(d.flags[i] & fDir) && d.size[i] == 0) d.size[i] = e.size;
        }
    }
    const uint32_t n = uint32_t(d.count());
    d.root = kRootRecord < d.recToIdx.size() ? d.recToIdx[kRootRecord] : kNone;
    for (uint32_t i = 0; i < n; ++i) {
        uint32_t pr = parentRec[i];
        uint32_t pi = (i == d.root || pr >= d.recToIdx.size()) ? kNone : d.recToIdx[pr];
        if (pi == i) pi = kNone;
        // Orphans (parent record not in use) hang off the root so they stay findable.
        d.parent[i] = (pi == kNone && i != d.root) ? d.root : pi;
    }

    // Security descriptors from $Secure:$SDS, fragments gathered during the pass.
    std::sort(sdsFrags.begin(), sdsFrags.end(), [](auto& a, auto& b) { return a.first < b.first; });
    std::vector<Run> sdsRuns;
    for (auto& f : sdsFrags) sdsRuns.insert(sdsRuns.end(), f.second.begin(), f.second.end());
    std::vector<uint8_t> sds;
    if (!sdsRuns.empty() && sdsSize && readRuns(h, cluster, sdsRuns, sdsSize, sds)) parseSds(d, sds);

    computeSinkAll(d);
    computeFolderSizes(d);
    return true;
}

// ---------------------------------------------------------------- journal follow

namespace {

bool fetchRecord(Volume& v, uint64_t frn, std::vector<uint8_t>& buf, Parsed& out) {
    NTFS_FILE_RECORD_INPUT_BUFFER in{};
    in.FileReferenceNumber.QuadPart = int64_t(frn & 0xFFFFFFFFFFFFull);
    buf.resize(sizeof(NTFS_FILE_RECORD_OUTPUT_BUFFER) + v.recordSize);
    DWORD got = 0;
    if (!DeviceIoControl(v.handle, FSCTL_GET_NTFS_FILE_RECORD, &in, sizeof in, buf.data(), DWORD(buf.size()), &got,
                         nullptr))
        return false;
    auto* o = (NTFS_FILE_RECORD_OUTPUT_BUFFER*)buf.data();
    // The FSCTL returns the nearest in-use record at or below the one asked for.
    if ((uint64_t(o->FileReferenceNumber.QuadPart) & 0xFFFFFFFFFFFFull) != (frn & 0xFFFFFFFFFFFFull)) {
        out.inUse = false;
        return true;
    }
    if (o->FileRecordLength > v.recordSize) return false;
    out = Parsed{};
    return parseRecord(o->FileRecordBuffer, o->FileRecordLength, out, L"\x1");
}

void fetchUnknownSd(Volume& v, uint64_t frn, uint32_t secId) {
    if (v.d.sdMap.count(secId)) return;
    FILE_ID_DESCRIPTOR fid{};
    fid.dwSize = sizeof fid;
    fid.Type = FileIdType;
    fid.FileId.QuadPart = int64_t(frn);
    HANDLE f = OpenFileById(v.handle, &fid, READ_CONTROL, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                            nullptr, FILE_FLAG_BACKUP_SEMANTICS);
    if (f == INVALID_HANDLE_VALUE) return;
    PSECURITY_DESCRIPTOR sd = nullptr;
    if (GetSecurityInfo(f, SE_FILE_OBJECT,
                        OWNER_SECURITY_INFORMATION | GROUP_SECURITY_INFORMATION | DACL_SECURITY_INFORMATION, nullptr,
                        nullptr, nullptr, nullptr, &sd) == ERROR_SUCCESS) {
        addSd(v.d, secId, (const uint8_t*)sd, GetSecurityDescriptorLength(sd));
        LocalFree(sd);
    }
    CloseHandle(f);
}

}  // namespace

// Applies one refreshed record. Caller holds the exclusive lock.
// Returns the dense index touched, or kNone.
uint32_t applyRecord(Volume& v, uint64_t frn, std::vector<uint8_t>& buf, int depth, bool* created);

uint32_t applyRecord(Volume& v, uint64_t frn, std::vector<uint8_t>& buf, int depth, bool* created) {
    VolumeData& d = v.d;
    uint32_t recNo = uint32_t(frn & 0xFFFFFFFFull);
    Parsed p;
    if (!fetchRecord(v, frn, buf, p)) return kNone;
    uint32_t old = recNo < d.recToIdx.size() ? d.recToIdx[recNo] : kNone;
    if (!p.inUse) {
        if (old != kNone) removeEntry(d, old);
        return old;
    }
    if (p.baseRef != 0) return depth < 4 ? applyRecord(v, p.baseRef, buf, depth + 1, created) : kNone;
    if (!p.haveName) return kNone;
    uint32_t parentRec = uint32_t(p.parentRef & 0xFFFFFFFFull);
    uint32_t pi = parentRec < d.recToIdx.size() ? d.recToIdx[parentRec] : kNone;
    if (pi == kNone && depth < 64 && parentRec != recNo) {
        applyRecord(v, p.parentRef, buf, depth + 1, nullptr);
        pi = parentRec < d.recToIdx.size() ? d.recToIdx[parentRec] : kNone;
    }
    if (pi == kNone) pi = d.root;
    if (p.secId && !d.sdMap.count(p.secId)) fetchUnknownSd(v, frn, p.secId);

    uint32_t attrs = p.attrs | (p.isDir ? FILE_ATTRIBUTE_DIRECTORY : 0);
    std::wstring_view name(p.name, p.nameLen);
    if (old != kNone && d.seq[old] != p.seq) {
        removeEntry(d, old);  // record reused by a different file
        old = kNone;
    }
    if (old == kNone) {
        uint64_t sz = p.haveData ? p.dataSize : 0;
        uint32_t idx = appendEntry(d, recNo, p.seq, pi, name, sz, ftToSecs(p.mtime), ftToSecs(p.ctime), attrs,
                                   p.secId, p.isDir);
        computeSinkOne(d, idx);
        if (!p.isDir) addUpChain(d, pi, int64_t(sz));
        if (created) *created = true;
        return idx;
    }
    // In-place update: a moved directory carries its aggregate with it.
    if (d.parent[old] != pi) {
        addUpChain(d, d.parent[old], -int64_t(d.size[old]));
        d.parent[old] = pi;
        addUpChain(d, pi, int64_t(d.size[old]));
    }
    if (!p.isDir && p.haveData && p.dataSize != d.size[old]) {
        addUpChain(d, pi, int64_t(p.dataSize) - int64_t(d.size[old]));
        d.size[old] = p.dataSize;
    }
    std::string u8, f8;
    foldName(name, u8, f8);
    if (u8 != std::string_view(d.pool.data() + d.nameOff[old], d.nameLen[old])) setName(d, old, name);
    d.mtime[old] = ftToSecs(p.mtime);
    d.ctime[old] = ftToSecs(p.ctime);
    d.attrs[old] = attrs;
    d.secId[old] = p.secId;
    computeSinkOne(d, old);
    return old;
}

}  // namespace sexton::index
