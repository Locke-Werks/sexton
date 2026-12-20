// SPDX-License-Identifier: GPL-3.0-or-later
// Extraction and compression policy: the double-click rules, partial folders,
// Mark of the Web, path safety and "remove only after full success".

#include "sexton/archive.h"
#include "engine7z.h"

#include <windows.h>
#include <shellapi.h>
#include <shobjidl.h>

#include <algorithm>
#include <array>
#include <condition_variable>
#include <cwctype>
#include <fstream>
#include <mutex>
#include <optional>
#include <set>

namespace sexton::archive {

using detail::ExtractRequest;

namespace {

std::wstring lower(std::wstring s)
{
    for (auto &c : s) c = static_cast<wchar_t>(std::towlower(c));
    return s;
}

std::wstring extNoDot(const fs::path &p)
{
    std::wstring e = lower(p.extension().wstring());
    return e.empty() ? e : e.substr(1);
}

bool isNumeric3(const std::wstring &e)
{
    return e.size() == 3 && std::all_of(e.begin(), e.end(), [](wchar_t c) { return c >= L'0' && c <= L'9'; });
}

// Rule 1: a fixed list, matched against the last extension only.
const std::set<std::wstring> &archiveExts()
{
    static const std::set<std::wstring> s{
        L"7z", L"zip", L"zipx", L"rar", L"tar", L"gz", L"tgz", L"bz2", L"tbz", L"tbz2",
        L"xz", L"txz", L"zst", L"tzst", L"lz4", L"lz", L"lzma", L"tlz", L"cab", L"iso",
        L"wim", L"arj", L"lzh", L"lha", L"z", L"cpio", L"001"};
    return s;
}

// Single-stream compressors whose payload is usually a tar to unpack too.
bool isStreamFormat(const std::wstring &format)
{
    static const std::set<std::wstring> s{L"gzip", L"bzip2", L"xz", L"zstd", L"lz4", L"lzma",
                                          L"lzma86", L"lzip", L"z"};
    return s.count(lower(format)) != 0;
}

bool partNumber(const std::wstring &stemLower, std::wstring *base, int *n)
{
    // "name.part03" -> base "name", n 3
    size_t dot = stemLower.rfind(L".part");
    if (dot == std::wstring::npos) return false;
    std::wstring digits = stemLower.substr(dot + 5);
    if (digits.empty() || digits.size() > 4
        || !std::all_of(digits.begin(), digits.end(), [](wchar_t c) { return c >= L'0' && c <= L'9'; }))
        return false;
    if (base) *base = stemLower.substr(0, dot);
    if (n) *n = std::stoi(digits);
    return true;
}

std::string readMotw(const fs::path &archive)
{
    std::wstring ads = archive.wstring() + L":Zone.Identifier";
    HANDLE h = CreateFileW(ads.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING, 0, nullptr);
    if (h == INVALID_HANDLE_VALUE) return {};
    std::string data(64 * 1024, '\0');
    DWORD got = 0;
    ReadFile(h, data.data(), static_cast<DWORD>(data.size()), &got, nullptr);
    CloseHandle(h);
    data.resize(got);
    return data;
}

bool isReservedName(const std::wstring &comp)
{
    std::wstring base = lower(comp.substr(0, comp.find(L'.')));
    static const std::set<std::wstring> r{L"con", L"prn", L"aux", L"nul", L"conin$", L"conout$"};
    if (r.count(base)) return true;
    if (base.size() == 4 && (base.starts_with(L"com") || base.starts_with(L"lpt")) && base[3] >= L'0' && base[3] <= L'9')
        return true;
    return false;
}

// Rule 9: the entry's relative path, or nothing if it could escape the target.
std::optional<std::vector<std::wstring>> safeComponents(const std::wstring &path)
{
    if (path.empty()) return std::nullopt;
    if (path[0] == L'\\' || path[0] == L'/') return std::nullopt;
    if (path.find(L':') != std::wstring::npos) return std::nullopt;   // drive letters and ADS
    std::vector<std::wstring> out;
    size_t pos = 0;
    while (pos <= path.size()) {
        size_t sep = path.find_first_of(L"\\/", pos);
        if (sep == std::wstring::npos) sep = path.size();
        std::wstring c = path.substr(pos, sep - pos);
        pos = sep + 1;
        if (c.empty() || c == L".") continue;
        if (c == L"..") return std::nullopt;
        if (c.back() == L'.' || c.back() == L' ') return std::nullopt;
        if (isReservedName(c)) return std::nullopt;
        if (std::any_of(c.begin(), c.end(), [](wchar_t ch) { return ch < 32 || wcschr(L"<>\"|?*", ch); }))
            return std::nullopt;
        out.push_back(c);
    }
    if (out.empty()) return std::nullopt;
    return out;
}

fs::path makeHiddenDir(const fs::path &parent, const std::wstring &tag)
{
    static std::atomic<unsigned> counter{0};
    for (int i = 0; i < 100; ++i) {
        wchar_t suffix[64];
        swprintf_s(suffix, L"%lu-%u", GetCurrentProcessId(), counter++);
        fs::path p = parent / (L".sexton-" + tag + L"-" + suffix);
        if (CreateDirectoryW(p.c_str(), nullptr)) {
            SetFileAttributesW(p.c_str(), FILE_ATTRIBUTE_HIDDEN);
            return p;
        }
        if (GetLastError() != ERROR_ALREADY_EXISTS) break;
    }
    return {};
}

// Our own scratch folders are removed outright; they never held user data.
void removeScratch(const fs::path &p)
{
    if (p.empty()) return;
    std::error_code ec;
    for (auto &e : fs::recursive_directory_iterator(p, ec))
        SetFileAttributesW(e.path().c_str(), FILE_ATTRIBUTE_NORMAL);
    fs::remove_all(p, ec);
}

std::mutex &hookMutex()
{
    static std::mutex m;
    return m;
}
RecycleHook &hook()
{
    static RecycleHook h;
    return h;
}

bool recycleWithShell(const std::vector<fs::path> &paths, std::wstring *trouble)
{
    HRESULT init = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED | COINIT_DISABLE_OLE1DDE);
    bool ok = false;
    IFileOperation *op = nullptr;
    if (SUCCEEDED(CoCreateInstance(CLSID_FileOperation, nullptr, CLSCTX_ALL, IID_PPV_ARGS(&op)))) {
        // FOF_WANTNUKEWARNING overrides FOF_NOCONFIRMATION for the one case
        // that matters: if the shell would delete instead of recycle, it asks.
        op->SetOperationFlags(FOF_ALLOWUNDO | FOFX_RECYCLEONDELETE | FOF_NOCONFIRMATION | FOF_WANTNUKEWARNING
                              | FOF_SILENT | FOF_NOERRORUI);
        bool queued = true;
        for (auto &p : paths) {
            IShellItem *item = nullptr;
            if (FAILED(SHCreateItemFromParsingName(p.c_str(), nullptr, IID_PPV_ARGS(&item)))) { queued = false; break; }
            queued = SUCCEEDED(op->DeleteItem(item, nullptr)) && queued;
            item->Release();
        }
        if (queued && SUCCEEDED(op->PerformOperations())) {
            BOOL aborted = FALSE;
            op->GetAnyOperationsAborted(&aborted);
            ok = !aborted;
        }
        op->Release();
    }
    if (SUCCEEDED(init)) CoUninitialize();
    std::error_code ec;
    for (auto &p : paths)
        if (fs::exists(p, ec)) ok = false;
    if (!ok && trouble) *trouble = L"could not move to the recycle bin";
    return ok;
}

bool moveToTrash(const fs::path &p, std::wstring *trouble)
{
    wchar_t root[MAX_PATH];
    if (!GetVolumePathNameW(p.c_str(), root, MAX_PATH)) {
        if (trouble) *trouble = L"cannot find the volume root";
        return false;
    }
    fs::path trash = fs::path(root) / L".sexton-trash";
    std::error_code ec;
    if (!fs::exists(trash, ec)) {
        if (!CreateDirectoryW(trash.c_str(), nullptr) && GetLastError() != ERROR_ALREADY_EXISTS) {
            if (trouble) *trouble = L"cannot create .sexton-trash";
            return false;
        }
        SetFileAttributesW(trash.c_str(), FILE_ATTRIBUTE_HIDDEN);
    }
    fs::path dest = uniqueTarget(trash, p.filename().wstring());
    if (!MoveFileExW(p.c_str(), dest.c_str(), 0)) {
        if (trouble) *trouble = L"cannot move to .sexton-trash";
        return false;
    }
    return true;
}

struct Item {
    detail::UpdateItem u;
    size_t top = 0;     // index of the selected source this came from
};

std::int64_t ft64(const FILETIME &f)
{
    return (static_cast<std::int64_t>(f.dwHighDateTime) << 32) | f.dwLowDateTime;
}

bool statItem(const fs::path &p, detail::UpdateItem &u)
{
    WIN32_FILE_ATTRIBUTE_DATA d{};
    if (!GetFileAttributesExW(p.c_str(), GetFileExInfoStandard, &d)) return false;
    u.attrib = d.dwFileAttributes;
    u.isDir = (d.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) != 0;
    u.size = u.isDir ? 0 : (static_cast<std::uint64_t>(d.nFileSizeHigh) << 32) | d.nFileSizeLow;
    u.mtime = ft64(d.ftLastWriteTime);
    u.ctime = ft64(d.ftCreationTime);
    u.atime = ft64(d.ftLastAccessTime);
    return true;
}

// Collects every file under the selection. Reparse points are stored as
// nothing and mark their top-level source as not safe to delete.
std::vector<Item> collect(const std::vector<fs::path> &sources, std::vector<bool> &safeToDelete,
                          std::wstring &trouble)
{
    std::vector<Item> items;
    safeToDelete.assign(sources.size(), true);
    for (size_t t = 0; t < sources.size(); ++t) {
        const fs::path &src = sources[t];
        fs::path base = src.parent_path();
        Item top;
        top.top = t;
        if (!statItem(src, top.u)) { trouble = L"cannot read " + src.wstring(); return {}; }
        top.u.source = src;
        top.u.archivePath = src.filename().wstring();
        if (top.u.attrib & FILE_ATTRIBUTE_REPARSE_POINT) { safeToDelete[t] = false; continue; }
        items.push_back(top);
        if (!top.u.isDir) continue;
        std::error_code ec;
        fs::recursive_directory_iterator it(src, fs::directory_options::none, ec), end;
        if (ec) { trouble = L"cannot read " + src.wstring(); return {}; }
        for (; it != end; it.increment(ec)) {
            if (ec) { safeToDelete[t] = false; break; }
            Item i;
            i.top = t;
            if (!statItem(it->path(), i.u)) { safeToDelete[t] = false; continue; }
            if (i.u.attrib & FILE_ATTRIBUTE_REPARSE_POINT) {
                safeToDelete[t] = false;
                if (i.u.isDir) it.disable_recursion_pending();
                continue;
            }
            i.u.source = it->path();
            i.u.archivePath = fs::relative(it->path(), base, ec).wstring();
            items.push_back(i);
        }
    }
    return items;
}

std::wstring formatLabelExt(Format f)
{
    switch (f) {
    case Format::SevenZip: return L".7z";
    case Format::Zip: return L".zip";
    case Format::TarZst: return L".tar.zst";
    }
    return L".7z";
}

fs::path uniqueFile(const fs::path &dir, const std::wstring &stem, const std::wstring &ext)
{
    std::error_code ec;
    fs::path p = dir / (stem + ext);
    for (int n = 2; fs::exists(p, ec) || fs::exists(fs::path(p.wstring() + L".001"), ec); ++n)
        p = dir / (stem + L" (" + std::to_wstring(n) + L")" + ext);
    return p;
}

// Moves each top-level child of `from` into `to`, renaming on clashes.
bool moveChildren(const fs::path &from, const fs::path &to, std::vector<fs::path> &placed, std::wstring &trouble)
{
    std::error_code ec;
    for (auto &e : fs::directory_iterator(from, ec)) {
        fs::path dest = uniqueTarget(to, e.path().filename().wstring());
        if (!MoveFileExW(e.path().c_str(), dest.c_str(), 0)) {
            trouble = L"cannot move " + e.path().filename().wstring() + L" into place";
            return false;
        }
        placed.push_back(dest);
    }
    return !ec;
}

// Decompresses a .tar.gz style outer stream to a scratch tar. Returns the
// tar path or empty with trouble set.
fs::path unwrapTar(const fs::path &archive, const detail::OpenOutcome &outer, const fs::path &scratch,
                   const std::wstring &password, const ProgressFn &progress, std::stop_token stop,
                   std::wstring &trouble, std::vector<fs::path> &volumes)
{
    ExtractRequest req;
    req.archive = archive;
    req.password = password;
    req.destinations.assign(outer.entries.size(), {});
    fs::path tar = scratch / L"inner.tar";
    req.destinations[0] = tar;
    req.progress = progress;
    req.stop = stop;
    auto r = detail::extractEntries(req);
    volumes.insert(volumes.end(), r.volumes.begin(), r.volumes.end());
    if (!r.ok) { trouble = r.trouble; return {}; }
    return tar;
}

bool wantsUnwrap(const fs::path &archive, const detail::OpenOutcome &o)
{
    if (!isStreamFormat(o.format) || o.entries.size() != 1) return false;
    // A nameless stream (zstd, lz4) is named after the archive minus its last extension.
    std::wstring inner = o.entries[0].path == L"[no name]" ? lower(archive.stem().wstring()) : lower(o.entries[0].path);
    static const std::set<std::wstring> tarShort{L"tgz", L"tbz", L"tbz2", L"txz", L"tzst", L"tlz"};
    return inner.ends_with(L".tar") || tarShort.count(extNoDot(archive)) != 0;
}

Result doExtract(const fs::path &archiveIn, const ExtractOptions &opts, const ProgressFn &progress,
                 std::stop_token stop)
{
    Result res;
    fs::path archive = archiveIn;
    {
        auto set = volumeSet(archiveIn);
        if (!set.empty()) archive = set.front();
    }
    const fs::path parent = archive.parent_path();
    const std::wstring name = archiveStem(archive);
    std::string motw = readMotw(archive);

    detail::OpenOutcome listing = detail::openAndList(archive, opts.password);
    if (!listing.ok) { res.trouble = listing.trouble; return res; }
    std::vector<fs::path> volumes = listing.volumes;

    fs::path outParent = opts.mode == ExtractMode::ToFolder ? opts.destination : parent;
    std::error_code ec;
    if (opts.mode == ExtractMode::ToFolder) fs::create_directories(outParent, ec);
    fs::path partial = makeHiddenDir(outParent, L"partial");
    if (partial.empty()) { res.trouble = L"cannot create a folder in " + outParent.wstring(); return res; }
    fs::path scratch;
    auto fail = [&](const std::wstring &t) {
        removeScratch(partial);
        removeScratch(scratch);
        res.ok = false;
        res.cancelled = stop.stop_requested();
        res.trouble = res.cancelled ? L"cancelled" : t;
        return res;
    };

    fs::path engineArchive = archive;
    if (wantsUnwrap(archive, listing)) {
        scratch = makeHiddenDir(parent, L"work");
        if (scratch.empty()) return fail(L"cannot create a work folder");
        std::wstring t;
        fs::path tar = unwrapTar(archive, listing, scratch, opts.password, progress, stop, t, volumes);
        if (tar.empty()) return fail(t);
        engineArchive = tar;
        listing = detail::openAndList(tar, {});
        if (!listing.ok) return fail(L"inner tar: " + listing.trouble);
    }

    // Rule 9, then rule 3.
    std::vector<std::vector<std::wstring>> rel(listing.entries.size());
    for (size_t i = 0; i < listing.entries.size(); ++i) {
        const Entry &e = listing.entries[i];
        if (e.path == L"[no name]") {
            std::wstring n = engineArchive == archive ? archive.stem().wstring() : name;
            rel[i] = {n.empty() ? name : n};
            continue;
        }
        auto c = safeComponents(e.path);
        if (!c) return fail(L"unsafe path at entry " + e.path);
        rel[i] = *c;
    }
    if (opts.mode == ExtractMode::ToNamedFolder && !rel.empty()) {
        bool allUnder = true, anyBelow = false;
        for (size_t i = 0; i < rel.size(); ++i) {
            if (lower(rel[i][0]) != lower(name)) { allUnder = false; break; }
            if (rel[i].size() == 1 && !listing.entries[i].isDir) { allUnder = false; break; }
            if (rel[i].size() > 1) anyBelow = true;
        }
        if (allUnder && anyBelow)
            for (auto &r : rel) r.erase(r.begin());
    }
    ExtractRequest req;
    req.archive = engineArchive;
    req.password = engineArchive == archive ? opts.password : std::wstring{};
    req.motw = motw;
    req.progress = progress;
    req.stop = stop;
    req.destinations.resize(rel.size());
    for (size_t i = 0; i < rel.size(); ++i) {
        if (rel[i].empty()) continue;   // the collapsed root folder itself
        fs::path d = partial;
        for (auto &c : rel[i]) d /= c;
        req.destinations[i] = d;
    }
    auto out = detail::extractEntries(req);
    if (engineArchive == archive) volumes.insert(volumes.end(), out.volumes.begin(), out.volumes.end());
    if (!out.ok) return fail(out.trouble);
    removeScratch(scratch);
    scratch.clear();

    // Rule 4: everything succeeded, put it in place.
    if (opts.mode == ExtractMode::ToNamedFolder) {
        fs::path target = uniqueTarget(parent, name);
        if (!MoveFileExW(partial.c_str(), target.c_str(), 0)) return fail(L"cannot rename the folder into place");
        SetFileAttributesW(target.c_str(), FILE_ATTRIBUTE_NORMAL);
        res.output = target;
    } else {
        std::vector<fs::path> placed;
        std::wstring t;
        if (!moveChildren(partial, outParent, placed, t)) {
            // Put back what already moved so the failure leaves nothing behind.
            for (auto &p : placed) MoveFileExW(p.c_str(), (partial / p.filename()).c_str(), 0);
            return fail(t);
        }
        removeScratch(partial);
        res.output = outParent;
    }
    res.ok = true;

    // Rule 5: only now, and the whole set.
    if (opts.removeArchive) {
        std::vector<fs::path> set = volumeSet(archive);
        for (auto &v : volumes)
            if (std::find(set.begin(), set.end(), v) == set.end()) set.push_back(v);
        std::wstring t;
        if (recycle(set, &t)) res.removed = set;
        else res.trouble = L"extracted, but the archive was kept: " + t;
    }
    return res;
}

} // namespace

// ---- public ----------------------------------------------------------------

void setEngineDllPath(const fs::path &dll) { detail::setDllPath(dll); }

bool engineAvailable(std::wstring *trouble) { return detail::loadEngine(trouble); }

bool isArchiveName(const fs::path &file)
{
    std::wstring e = extNoDot(file);
    if (e.empty() || !archiveExts().count(e)) return false;
    // Of numbered volumes only the first starts an extraction.
    if (isNumeric3(e)) return e == L"001";
    return true;
}

std::wstring archiveStem(const fs::path &archive)
{
    fs::path p = archive.filename();
    std::wstring e = extNoDot(p);
    if (isNumeric3(e)) { p = p.stem(); e = extNoDot(p); }
    static const std::set<std::wstring> streams{L"gz", L"bz2", L"xz", L"zst", L"lz4", L"lz", L"lzma", L"z"};
    bool stream = streams.count(e) != 0;
    if (!e.empty()) p = p.stem();
    if (e == L"rar") {
        std::wstring base;
        if (partNumber(lower(p.wstring()), &base, nullptr)) p = p.wstring().substr(0, base.size());
    }
    if (stream && extNoDot(p) == L"tar") p = p.stem();
    std::wstring s = p.wstring();
    return s.empty() ? L"archive" : s;
}

std::vector<fs::path> volumeSet(const fs::path &archive)
{
    std::error_code ec;
    const fs::path dir = archive.parent_path();
    std::wstring e = extNoDot(archive);
    std::vector<fs::path> out;
    if (isNumeric3(e)) {
        std::wstring stem = archive.stem().wstring();
        for (int i = 1; i < 1000; ++i) {
            wchar_t num[8];
            swprintf_s(num, L".%03d", i);
            fs::path p = dir / (stem + num);
            if (!fs::exists(p, ec)) break;
            out.push_back(p);
        }
        return out.empty() ? std::vector<fs::path>{archive} : out;
    }
    if (e == L"rar") {
        std::wstring base;
        std::wstring stem = archive.stem().wstring();
        if (partNumber(lower(stem), &base, nullptr)) {
            std::wstring realBase = stem.substr(0, base.size());
            std::vector<std::pair<int, fs::path>> found;
            for (auto &d : fs::directory_iterator(dir, ec)) {
                if (extNoDot(d.path()) != L"rar") continue;
                std::wstring b;
                int n = 0;
                if (partNumber(lower(d.path().stem().wstring()), &b, &n) && b == lower(realBase))
                    found.push_back({n, d.path()});
            }
            std::sort(found.begin(), found.end());
            for (auto &f : found) out.push_back(f.second);
            if (!out.empty()) return out;
        }
        return {archive};
    }
    if (e == L"zip") {
        // Split zip: name.z01, name.z02 ... then name.zip last; first is z01.
        out.clear();
        for (int i = 1; i < 100; ++i) {
            wchar_t num[8];
            swprintf_s(num, L".z%02d", i);
            fs::path p = dir / (archive.stem().wstring() + num);
            if (!fs::exists(p, ec)) break;
            out.push_back(p);
        }
        out.push_back(archive);
        return out;
    }
    return {archive};
}

fs::path uniqueTarget(const fs::path &dir, const std::wstring &name)
{
    std::error_code ec;
    fs::path p = dir / name;
    if (!fs::exists(p, ec) && !fs::is_symlink(p, ec)) return p;
    fs::path n(name);
    // Files keep their extension after the counter: "a (2).txt".
    std::wstring stem = n.has_extension() && !fs::is_directory(p, ec) ? n.stem().wstring() : name;
    std::wstring ext = stem == name ? L"" : n.extension().wstring();
    for (int i = 2;; ++i) {
        fs::path c = dir / (stem + L" (" + std::to_wstring(i) + L")" + ext);
        if (!fs::exists(c, ec) && !fs::is_symlink(c, ec)) return c;
    }
}

Listing listEntries(const fs::path &archive, const std::wstring &password)
{
    Listing l;
    auto set = volumeSet(archive);
    auto o = detail::openAndList(set.empty() ? archive : set.front(), password);
    l.ok = o.ok;
    l.trouble = o.trouble;
    l.format = o.format;
    l.entries = std::move(o.entries);
    return l;
}

Result extract(const fs::path &archive, const ExtractOptions &opts, const ProgressFn &progress, std::stop_token stop)
{
    return doExtract(archive, opts, progress, stop);
}

Result test(const fs::path &archiveIn, const std::wstring &password, const ProgressFn &progress, std::stop_token stop)
{
    Result res;
    auto set = volumeSet(archiveIn);
    fs::path archive = set.empty() ? archiveIn : set.front();
    auto listing = detail::openAndList(archive, password);
    if (!listing.ok) { res.trouble = listing.trouble; return res; }
    ExtractRequest req;
    req.archive = archive;
    req.password = password;
    req.testOnly = true;
    req.progress = progress;
    req.stop = stop;
    if (wantsUnwrap(archive, listing)) {
        // The outer checksum alone does not prove the tar inside is whole.
        fs::path scratch = makeHiddenDir(archive.parent_path(), L"work");
        std::vector<fs::path> vols;
        std::wstring t;
        fs::path tar = unwrapTar(archive, listing, scratch, password, progress, stop, t, vols);
        if (tar.empty()) { removeScratch(scratch); res.trouble = t; res.cancelled = stop.stop_requested(); return res; }
        req.archive = tar;
        req.password.clear();
        auto r = detail::extractEntries(req);
        removeScratch(scratch);
        res.ok = r.ok;
        res.cancelled = r.cancelled;
        res.trouble = r.ok ? L"" : L"inner tar: " + r.trouble;
        return res;
    }
    auto r = detail::extractEntries(req);
    res.ok = r.ok;
    res.cancelled = r.cancelled;
    res.trouble = r.trouble;
    return res;
}

Result openOnDoubleClick(const fs::path &archive, const ProgressFn &progress, std::stop_token stop)
{
    if (!isArchiveName(archive)) {
        Result r;
        r.trouble = L"not an archive by name";
        return r;
    }
    ExtractOptions o;
    o.mode = ExtractMode::ToNamedFolder;
    o.removeArchive = true;
    return doExtract(archive, o, progress, stop);
}

std::vector<Result> extractMany(const std::vector<fs::path> &archives, const ExtractOptions &opts, std::stop_token stop)
{
    std::vector<Result> results(archives.size());
    std::atomic<size_t> next{0};
    unsigned n = std::max(1u, std::min<unsigned>(static_cast<unsigned>(archives.size()),
                                                 std::max(2u, std::thread::hardware_concurrency() / 2)));
    {
        std::vector<std::jthread> workers;
        for (unsigned w = 0; w < n; ++w)
            workers.emplace_back([&] {
                for (size_t i; (i = next++) < archives.size();) {
                    ExtractOptions o = opts;
                    if (o.mode == ExtractMode::Here) o.mode = ExtractMode::ToNamedFolder;
                    results[i] = doExtract(archives[i], o, {}, stop);
                }
            });
    }
    return results;
}

fs::path defaultArchivePath(const std::vector<fs::path> &sources, Format format)
{
    if (sources.empty()) return {};
    fs::path first = sources.front();
    std::error_code ec;
    std::wstring stem;
    if (sources.size() == 1)
        stem = fs::is_directory(first, ec) ? first.filename().wstring() : first.stem().wstring();
    else
        stem = first.parent_path().filename().wstring();
    if (stem.empty()) stem = L"archive";
    return uniqueFile(first.parent_path(), stem, formatLabelExt(format));
}

Result compress(const std::vector<fs::path> &sources, const fs::path &destArchive, const CompressOptions &opts,
                const ProgressFn &progress, std::stop_token stop)
{
    Result res;
    if (sources.empty()) { res.trouble = L"nothing selected"; return res; }
    std::vector<bool> safe;
    std::wstring t;
    std::vector<Item> items = collect(sources, safe, t);
    if (!t.empty()) { res.trouble = t; return res; }

    detail::UpdateRequest req;
    req.level = opts.level;
    req.password = opts.password;
    req.progress = progress;
    req.stop = stop;
    for (auto &i : items) req.items.push_back(i.u);
    fs::path scratch;
    detail::UpdateOutcome out;
    if (opts.format == Format::TarZst) {
        scratch = makeHiddenDir(destArchive.parent_path(), L"work");
        if (scratch.empty()) { res.trouble = L"cannot create a work folder"; return res; }
        req.format = L"tar";
        req.dest = scratch / L"inner.tar";
        auto tarOut = detail::writeArchive(req);
        if (!tarOut.ok) { removeScratch(scratch); res.trouble = tarOut.trouble; res.cancelled = tarOut.cancelled; return res; }
        out.fullyRead = tarOut.fullyRead;
        detail::UpdateRequest z;
        z.format = L"zstd";
        z.level = std::clamp(opts.level * 2, 1, 19);
        z.progress = progress;
        z.stop = stop;
        z.dest = destArchive;
        z.volumeSize = opts.volumeSize;
        detail::UpdateItem tarItem;
        tarItem.source = req.dest;
        std::wstring inner = destArchive.filename().wstring();
        if (lower(inner).ends_with(L".zst")) inner.resize(inner.size() - 4);
        tarItem.archivePath = inner;
        statItem(req.dest, tarItem);
        z.items.push_back(tarItem);
        auto zo = detail::writeArchive(z);
        removeScratch(scratch);
        if (!zo.ok) { res.trouble = zo.trouble; res.cancelled = zo.cancelled; return res; }
        out.ok = true;
        out.outputs = zo.outputs;
    } else {
        req.format = opts.format == Format::Zip ? L"zip" : L"7z";
        req.dest = destArchive;
        req.volumeSize = opts.volumeSize;
        out = detail::writeArchive(req);
        if (!out.ok) { res.trouble = out.trouble; res.cancelled = out.cancelled; return res; }
    }
    res.output = out.outputs.empty() ? destArchive : out.outputs.front();
    res.ok = true;
    if (!opts.removeOriginals) return res;

    // Test the new archive before anything is removed.
    Result tr = test(res.output, opts.password, {}, stop);
    if (!tr.ok) {
        res.trouble = L"archive written but failed its test, originals kept: " + tr.trouble;
        return res;
    }
    for (size_t i = 0; i < items.size(); ++i)
        if (!out.fullyRead[i]) safe[items[i].top] = false;
    // A folder that gained files while it was being archived keeps them all.
    std::vector<fs::path> remove;
    for (size_t s = 0; s < sources.size(); ++s) {
        if (!safe[s]) continue;
        std::vector<bool> again;
        std::wstring t2;
        auto now = collect({sources[s]}, again, t2);
        size_t before = static_cast<size_t>(std::count_if(items.begin(), items.end(), [&](const Item &i) { return i.top == s; }));
        if (!t2.empty() || now.size() != before) continue;
        remove.push_back(sources[s]);
    }
    std::wstring rt;
    if (!remove.empty()) {
        if (recycle(remove, &rt)) res.removed = remove;
        else res.trouble = L"archived, but originals were kept: " + rt;
    }
    if (remove.size() != sources.size() && res.trouble.empty())
        res.trouble = L"some originals were kept because they were not read in full";
    return res;
}

std::vector<MenuItem> menuItemsFor(const std::vector<fs::path> &selection)
{
    std::vector<MenuItem> m;
    if (selection.empty()) return m;
    bool allArchives = std::all_of(selection.begin(), selection.end(), [](const fs::path &p) { return isArchiveName(p); });
    if (allArchives) {
        std::wstring folder = selection.size() == 1 ? archiveStem(selection.front()) + L"\\" : L"each name\\";
        m.push_back({L"extract to " + folder + L" and delete", Action::ExtractToFolderAndDelete});
        m.push_back({L"extract to " + folder, Action::ExtractToFolder});
        m.push_back({L"extract here", Action::ExtractHere});
        m.push_back({L"extract...", Action::ExtractDialog});
        m.push_back({L"test", Action::Test});
        return m;
    }
    auto label = [&](Format f) { return defaultArchivePath(selection, f).filename().wstring(); };
    m.push_back({L"compress to " + label(Format::SevenZip), Action::Compress7z});
    m.push_back({L"compress to " + label(Format::Zip), Action::CompressZip});
    m.push_back({L"compress to " + label(Format::TarZst), Action::CompressTarZst});
    m.push_back({L"compress to " + label(Format::SevenZip) + L" and delete", Action::Compress7zAndDelete});
    m.push_back({L"compress to " + label(Format::Zip) + L" and delete", Action::CompressZipAndDelete});
    m.push_back({L"compress to " + label(Format::TarZst) + L" and delete", Action::CompressTarZstAndDelete});
    m.push_back({L"compress...", Action::CompressDialog});
    for (auto &i : m) i.label = lower(i.label);
    return m;
}

bool bitBucketKeeps(const BitBucketSettings &s)
{
    const auto nuke = s.volumeNuke ? s.volumeNuke : s.globalNuke;
    const auto maxMb = s.volumeMaxMb ? s.volumeMaxMb : s.globalMaxMb;
    // MaxCapacity 0 leaves the bin no room, so the shell deletes outright.
    return !(nuke && *nuke != 0) && !(maxMb && *maxMb == 0);
}

BitBucketSettings readBitBucket(const fs::path &p)
{
    BitBucketSettings s;
    auto get = [](const std::wstring &key, const wchar_t *name) -> std::optional<unsigned long> {
        DWORD value = 0, size = sizeof(value);
        if (RegGetValueW(HKEY_CURRENT_USER, key.c_str(), name, RRF_RT_REG_DWORD, nullptr, &value, &size)
            == ERROR_SUCCESS)
            return value;
        return std::nullopt;
    };
    static const std::wstring kBitBucket = L"Software\\Microsoft\\Windows\\CurrentVersion\\Explorer\\BitBucket";
    s.globalNuke = get(kBitBucket, L"NukeOnDelete");
    s.globalMaxMb = get(kBitBucket, L"MaxCapacity");
    wchar_t root[MAX_PATH], volume[MAX_PATH];
    if (GetVolumePathNameW(p.c_str(), root, MAX_PATH) && GetVolumeNameForVolumeMountPointW(root, volume, MAX_PATH)) {
        std::wstring v = volume;
        auto open = v.find(L'{'), close = v.find(L'}');
        if (open != std::wstring::npos && close != std::wstring::npos && close > open) {
            std::wstring key = kBitBucket + L"\\Volume\\" + v.substr(open, close - open + 1);
            s.volumeNuke = get(key, L"NukeOnDelete");
            s.volumeMaxMb = get(key, L"MaxCapacity");
        }
    }
    return s;
}

bool hasRecycleBin(const fs::path &p)
{
    wchar_t root[MAX_PATH];
    if (!GetVolumePathNameW(p.c_str(), root, MAX_PATH)) return false;
    if (root[0] == L'\\' && root[1] == L'\\') return false;
    if (GetDriveTypeW(root) != DRIVE_FIXED) return false;
    // SHQueryRecycleBin succeeds even when the shell would nuke, so the
    // BitBucket settings decide.
    if (!bitBucketKeeps(readBitBucket(p))) return false;
    SHQUERYRBINFO info{sizeof(info)};
    return SHQueryRecycleBinW(root, &info) == S_OK;
}

void setRecycleHook(RecycleHook h)
{
    std::lock_guard lk(hookMutex());
    hook() = std::move(h);
}

bool recycle(const std::vector<fs::path> &paths, std::wstring *trouble)
{
    {
        std::lock_guard lk(hookMutex());
        if (hook()) {
            bool ok = hook()(paths);
            if (!ok && trouble) *trouble = L"recycle failed";
            return ok;
        }
    }
    std::vector<fs::path> shell, trash;
    for (auto &p : paths) (hasRecycleBin(p) ? shell : trash).push_back(p);
    bool ok = true;
    if (!shell.empty()) ok = recycleWithShell(shell, trouble) && ok;
    for (auto &p : trash) ok = moveToTrash(p, trouble) && ok;
    return ok;
}

// ---- Job ---------------------------------------------------------------------

struct Job::State {
    std::mutex m;
    std::condition_variable cv;
    bool done = false;
    Result result;
};

Job::Job(Work work, ProgressFn progress) : state_(std::make_shared<State>())
{
    thread_ = std::jthread([s = state_, work = std::move(work), progress = std::move(progress)](std::stop_token st) {
        Result r = work(progress, st);
        std::lock_guard lk(s->m);
        s->result = std::move(r);
        s->done = true;
        s->cv.notify_all();
    });
}

Job::~Job()
{
    thread_.request_stop();
}

void Job::cancel() { thread_.request_stop(); }

bool Job::finished() const
{
    std::lock_guard lk(state_->m);
    return state_->done;
}

Result Job::wait()
{
    std::unique_lock lk(state_->m);
    state_->cv.wait(lk, [&] { return state_->done; });
    return state_->result;
}

} // namespace sexton::archive
