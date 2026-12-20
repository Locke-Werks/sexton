// SPDX-License-Identifier: GPL-3.0-or-later
// What the file system knows about a file, without reading its data.
#include <windows.h>

#include <format>

#include "bounded.h"

namespace sexton::inspector {

bool FileId::valid() const {
    for (auto b : id)
        if (b) return true;
    return volumeSerial != 0;
}

namespace {

constexpr DWORD kCloudMask =
    FILE_ATTRIBUTE_RECALL_ON_OPEN | FILE_ATTRIBUTE_RECALL_ON_DATA_ACCESS | FILE_ATTRIBUTE_OFFLINE;

#ifndef FILE_FLAG_OPEN_NO_RECALL
#define FILE_FLAG_OPEN_NO_RECALL 0x00100000
#endif

void readZone(const std::wstring& path, DiskFacts& f) {
    HANDLE h = CreateFileW((path + L":Zone.Identifier").c_str(), GENERIC_READ,
                           FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING, 0, nullptr);
    if (h == INVALID_HANDLE_VALUE) {
        f.notes.push_back(std::format("zone identifier unreadable (error {})", GetLastError()));
        return;
    }
    char buf[4096];
    DWORD got = 0;
    ReadFile(h, buf, sizeof buf, &got, nullptr);
    CloseHandle(h);
    std::string_view s(buf, got);
    size_t p = 0;
    while (p < s.size()) {
        size_t e = s.find_first_of("\r\n", p);
        if (e == std::string_view::npos) e = s.size();
        std::string_view line = s.substr(p, e - p);
        if (line.starts_with("ZoneId=")) f.zoneId = std::atoi(std::string(line.substr(7)).c_str());
        else if (line.starts_with("HostUrl=")) f.hostUrl = line.substr(8);
        else if (line.starts_with("ReferrerUrl=")) f.referrerUrl = line.substr(12);
        p = e + 1;
    }
}

void effectiveAccess(const std::wstring& path, DiskFacts& f) {
    DWORD need = 0;
    const SECURITY_INFORMATION si = OWNER_SECURITY_INFORMATION | GROUP_SECURITY_INFORMATION | DACL_SECURITY_INFORMATION;
    GetFileSecurityW(path.c_str(), si, nullptr, 0, &need);
    if (!need) {
        f.notes.push_back(std::format("security descriptor unreadable (error {})", GetLastError()));
        return;
    }
    std::vector<uint8_t> sd(need);
    if (!GetFileSecurityW(path.c_str(), si, sd.data(), need, &need)) {
        f.notes.push_back(std::format("security descriptor unreadable (error {})", GetLastError()));
        return;
    }
    HANDLE proc = nullptr, imp = nullptr;
    if (!OpenProcessToken(GetCurrentProcess(), TOKEN_DUPLICATE | TOKEN_QUERY, &proc)) return;
    BOOL ok = DuplicateToken(proc, SecurityImpersonation, &imp);
    CloseHandle(proc);
    if (!ok) return;
    GENERIC_MAPPING map{FILE_GENERIC_READ, FILE_GENERIC_WRITE, FILE_GENERIC_EXECUTE, FILE_ALL_ACCESS};
    PRIVILEGE_SET ps{};
    DWORD psLen = sizeof ps, granted = 0;
    BOOL status = FALSE;
    if (AccessCheck(sd.data(), imp, MAXIMUM_ALLOWED, &map, &ps, &psLen, &granted, &status) && status) {
        auto has = [&](DWORD m) { return (granted & m) == m; };
        if (has(FILE_GENERIC_READ)) f.access.push_back("read");
        if (has(FILE_WRITE_DATA)) f.access.push_back("write");
        if (has(FILE_APPEND_DATA)) f.access.push_back("append");
        if (has(FILE_EXECUTE)) f.access.push_back("execute");
        if (has(DELETE)) f.access.push_back("delete");
        if (has(WRITE_DAC)) f.access.push_back("change permissions");
        if (has(WRITE_OWNER)) f.access.push_back("take ownership");
        if (f.access.empty()) f.access.push_back("none");
    } else {
        f.notes.push_back(std::format("access check failed (error {})", GetLastError()));
    }
    CloseHandle(imp);
}

DiskFacts gather(const std::wstring& path, bool full) {
    DiskFacts f;
    WIN32_FILE_ATTRIBUTE_DATA ad{};
    if (!GetFileAttributesExW(path.c_str(), GetFileExInfoStandard, &ad)) {
        f.notes.push_back(std::format("!stat failed (error {})", GetLastError()));
        return f;
    }
    f.attributes = ad.dwFileAttributes;
    f.cloud = (ad.dwFileAttributes & kCloudMask) != 0;
    f.size = (uint64_t{ad.nFileSizeHigh} << 32) | ad.nFileSizeLow;
    f.modified = (uint64_t{ad.ftLastWriteTime.dwHighDateTime} << 32) | ad.ftLastWriteTime.dwLowDateTime;

    // No data access and no recall: attributes and security only.
    HANDLE h = CreateFileW(path.c_str(), FILE_READ_ATTRIBUTES, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                           nullptr, OPEN_EXISTING, FILE_FLAG_BACKUP_SEMANTICS | FILE_FLAG_OPEN_NO_RECALL, nullptr);
    if (h != INVALID_HANDLE_VALUE) {
        FILE_ID_INFO id{};
        if (GetFileInformationByHandleEx(h, FileIdInfo, &id, sizeof id)) {
            f.fileId.volumeSerial = id.VolumeSerialNumber;
            std::memcpy(f.fileId.id, id.FileId.Identifier, 16);
        } else {
            BY_HANDLE_FILE_INFORMATION bi{};
            if (GetFileInformationByHandle(h, &bi)) {
                f.fileId.volumeSerial = bi.dwVolumeSerialNumber;
                uint64_t idx = (uint64_t{bi.nFileIndexHigh} << 32) | bi.nFileIndexLow;
                std::memcpy(f.fileId.id, &idx, 8);
            }
        }
        BY_HANDLE_FILE_INFORMATION bi{};
        if (GetFileInformationByHandle(h, &bi)) f.linkCount = bi.nNumberOfLinks;
        CloseHandle(h);
    } else {
        f.notes.push_back(std::format("file id unavailable (error {})", GetLastError()));
    }
    if (!full) return f;

    if (f.linkCount > 1) {
        wchar_t vol[MAX_PATH] = {};
        GetVolumePathNameW(path.c_str(), vol, MAX_PATH);
        std::wstring volume(vol);
        if (!volume.empty() && volume.back() == L'\\') volume.pop_back();
        std::wstring name(1024, L'\0');
        DWORD len = static_cast<DWORD>(name.size());
        HANDLE fh = FindFirstFileNameW(path.c_str(), 0, &len, name.data());
        if (fh != INVALID_HANDLE_VALUE) {
            do {
                f.linkPaths.push_back(volume + name.c_str());
                len = static_cast<DWORD>(name.size());
            } while (f.linkPaths.size() < 64 && FindNextFileNameW(fh, &len, name.data()));
            FindClose(fh);
        } else {
            f.notes.push_back(std::format("hard link paths unavailable (error {})", GetLastError()));
        }
    }

    WIN32_FIND_STREAM_DATA sd{};
    HANDLE sh = FindFirstStreamW(path.c_str(), FindStreamInfoStandard, &sd, 0);
    bool hasZone = false;
    if (sh != INVALID_HANDLE_VALUE) {
        do {
            std::wstring n = sd.cStreamName;
            if (n == L"::$DATA") continue;
            f.streams.push_back({n, static_cast<uint64_t>(sd.StreamSize.QuadPart)});
            if (n == L":Zone.Identifier:$DATA") hasZone = true;
        } while (f.streams.size() < 256 && FindNextStreamW(sh, &sd));
        FindClose(sh);
    } else if (GetLastError() != ERROR_HANDLE_EOF) {
        f.notes.push_back(std::format("alternate streams unavailable (error {})", GetLastError()));
    }
    // A cloud provider may hydrate on any open of the file's streams.
    if (hasZone && !f.cloud) readZone(path, f);
    effectiveAccess(path, f);
    return f;
}

}  // namespace

Result<DiskFacts> diskFacts(const std::wstring& path, uint32_t timeoutMs, bool full) {
    auto r = detail::runBounded<DiskFacts>([path, full]() { return gather(path, full); }, timeoutMs, CancelToken{});
    if (!r) {
        r.error().message = "file system: " + r.error().message;
        return r;
    }
    if (!r->notes.empty() && r->notes.front().starts_with("!")) {
        Error e{0, r->notes.front().substr(1)};
        return std::unexpected(e);
    }
    return r;
}

}  // namespace sexton::inspector
