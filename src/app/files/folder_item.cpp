// SPDX-License-Identifier: GPL-3.0-or-later
#include "folder_item.h"

#include "com_util.h"

#include <QHash>

#include <objbase.h>
#include <propkey.h>
#include <shellapi.h>
#include <shlguid.h>
#include <shlobj.h>
#include <shlwapi.h>
#include <wrl/client.h>

#include <cstring>
#include <mutex>

using Microsoft::WRL::ComPtr;

namespace sexton::files {

namespace {

// IThumbnailProvider, as registered under a type's ShellEx key.
constexpr wchar_t kThumbnailHandler[] = L"{E357FCCD-A995-4576-B01F-234630154E96}";

// Types whose icon is taken from the file itself even where the registry
// does not say so in a form we read (DefaultIcon "%1", an IconHandler).
constexpr const wchar_t* kOwnIconTypes[] = {
    L".exe", L".lnk", L".url", L".ico", L".cur", L".ani", L".scr", L".appref-ms", L".msc", L".cpl", L".website",
};

TypeInfo Compute(const QString& type)
{
    TypeInfo t;
    const bool folder = type == u"folder";
    const std::wstring ext = type.toStdWString();
    const std::wstring probe = folder ? std::wstring(L"folder") : L"file" + ext;
    SHFILEINFOW sfi{};
    if (SHGetFileInfoW(probe.c_str(), folder ? FILE_ATTRIBUTE_DIRECTORY : FILE_ATTRIBUTE_NORMAL, &sfi, sizeof(sfi),
                       SHGFI_TYPENAME | SHGFI_USEFILEATTRIBUTES)) {
        t.typeText = QString::fromWCharArray(sfi.szTypeName);
    }
    if (folder || ext.empty()) {
        if (t.typeText.isEmpty()) {
            t.typeText = folder ? QStringLiteral("File folder") : QStringLiteral("File");
        }
        return t;
    }
    for (const wchar_t* own : kOwnIconTypes) {
        if (_wcsicmp(own, ext.c_str()) == 0) {
            t.ownIcon = true;
        }
    }
    HKEY key = nullptr;
    if (SUCCEEDED(AssocQueryKeyW(ASSOCF_INIT_IGNOREUNKNOWN, ASSOCKEY_CLASS, ext.c_str(), nullptr, &key)) && key) {
        t.neverShowExtension = RegQueryValueExW(key, L"NeverShowExt", nullptr, nullptr, nullptr, nullptr)
            == ERROR_SUCCESS;
        HKEY handler = nullptr;
        if (RegOpenKeyExW(key, L"ShellEx\\IconHandler", 0, KEY_READ, &handler) == ERROR_SUCCESS) {
            t.ownIcon = true;
            RegCloseKey(handler);
        }
        RegCloseKey(key);
    }
    wchar_t buffer[MAX_PATH] = {};
    DWORD n = MAX_PATH;
    if (SUCCEEDED(AssocQueryStringW(ASSOCF_INIT_IGNOREUNKNOWN, ASSOCSTR_DEFAULTICON, ext.c_str(), nullptr, buffer,
                                    &n))) {
        const std::wstring icon = buffer;
        if (icon == L"%1" || icon == L"\"%1\"") {
            t.ownIcon = true;
        }
    }
    n = MAX_PATH;
    if (SUCCEEDED(AssocQueryStringW(ASSOCF_INIT_IGNOREUNKNOWN, ASSOCSTR_SHELLEXTENSION, ext.c_str(),
                                    kThumbnailHandler, buffer, &n))) {
        t.thumbnail = true;
    }
    PERCEIVED perceived = PERCEIVED_TYPE_UNSPECIFIED;
    PERCEIVEDFLAG pflags = 0;
    if (SUCCEEDED(AssocGetPerceivedType(ext.c_str(), &perceived, &pflags, nullptr))
        && (perceived == PERCEIVED_TYPE_IMAGE || perceived == PERCEIVED_TYPE_VIDEO)) {
        t.thumbnail = true;
    }
    return t;
}

// Folders flagged read-only or system may carry a desktop.ini that renames
// them for display ("Documents" over a folder named something else in
// another language) or gives them their own icon. That is the flag Explorer
// itself checks before it reads desktop.ini.
void ApplyFolderCustomisation(FolderItem& item, const QString& folder)
{
    if (!(item.attributes & (FILE_ATTRIBUTE_READONLY | FILE_ATTRIBUTE_SYSTEM))) {
        return;
    }
    const QString full = JoinPath(folder, item.name);
    const std::wstring ini = JoinPath(full, QStringLiteral("desktop.ini")).toStdWString();
    if (GetFileAttributesW(ini.c_str()) == INVALID_FILE_ATTRIBUTES) {
        return;
    }
    item.flags |= FolderItem::OwnIcon;
    ComPtr<IShellItem> shell_item;
    const std::wstring w = full.toStdWString();
    if (SUCCEEDED(SHCreateItemFromParsingName(w.c_str(), nullptr, IID_PPV_ARGS(&shell_item)))) {
        const QString display = DisplayName(shell_item.Get(), SIGDN_NORMALDISPLAY);
        if (!display.isEmpty() && display != item.name) {
            item.displayName = display;
            item.flags |= FolderItem::DisplayIsFinal;
        }
    }
}

void ApplyType(FolderItem& item)
{
    const QString ext = item.extension();
    const TypeInfo t = TypeInfoFor(ext);
    item.typeText = t.typeText;
    if (t.neverShowExtension) {
        item.flags |= FolderItem::NeverShowExtension;
    }
    if (t.ownIcon) {
        item.flags |= FolderItem::OwnIcon;
    }
    if (t.thumbnail) {
        item.flags |= FolderItem::Thumbnail;
    }
    if (ext == u".lnk" || ext == u".url") {
        item.flags |= FolderItem::Link;
    }
}

FolderItem ItemFromShellItem(IShellItem2* item)
{
    FolderItem it;
    it.name = DisplayName(item, SIGDN_PARENTRELATIVEPARSING);
    it.displayName = DisplayName(item, SIGDN_NORMALDISPLAY);
    it.parsingPath = DisplayName(item, SIGDN_DESKTOPABSOLUTEPARSING);
    if (it.displayName.isEmpty()) {
        it.displayName = it.name;
    }
    SFGAOF a = 0;
    item->GetAttributes(SFGAO_FOLDER | SFGAO_STREAM | SFGAO_FILESYSTEM | SFGAO_HIDDEN | SFGAO_LINK, &a);
    it.flags = FolderItem::DisplayIsFinal;
    if ((a & SFGAO_FOLDER) && !(a & SFGAO_STREAM)) {
        it.flags |= FolderItem::Folder;
    }
    if (a & SFGAO_FILESYSTEM) {
        it.flags |= FolderItem::FileSystem;
    }
    if (a & SFGAO_LINK) {
        it.flags |= FolderItem::Link;
    }
    ULONG attributes = 0;
    if (SUCCEEDED(item->GetUInt32(PKEY_FileAttributes, &attributes))) {
        it.attributes = attributes;
    }
    // Hidden as the shell sees it, which is what the view filters on: a
    // drive's root directory carries the hidden and system bits on disk,
    // and This PC still shows it.
    if (a & SFGAO_HIDDEN) {
        it.attributes |= FILE_ATTRIBUTE_HIDDEN;
    } else {
        it.attributes &= ~static_cast<quint32>(FILE_ATTRIBUTE_HIDDEN);
    }
    ULONGLONG size = 0;
    if (!it.isFolder() && SUCCEEDED(item->GetUInt64(PKEY_Size, &size))) {
        it.size = static_cast<qint64>(size);
    }
    FILETIME ft{};
    if (SUCCEEDED(item->GetFileTime(PKEY_DateModified, &ft))) {
        it.modified = FileTimeToMsecs(ft);
    }
    if (SUCCEEDED(item->GetFileTime(PKEY_DateCreated, &ft))) {
        it.created = FileTimeToMsecs(ft);
    }
    PWSTR type = nullptr;
    if (SUCCEEDED(item->GetString(PKEY_ItemTypeText, &type))) {
        it.typeText = TakeCoString(type);
    }
    // Files on disk seen through a virtual folder (a library) still share
    // their type's icon; everything else is drawn from the item itself.
    if ((a & SFGAO_FILESYSTEM) && !it.isFolder()) {
        const QString shown_type = it.typeText;
        it.name = LeafName(it.parsingPath);
        ApplyType(it);
        if (!shown_type.isEmpty()) {
            it.typeText = shown_type;
        }
    } else {
        it.flags |= FolderItem::OwnIcon;
    }
    PIDLIST_ABSOLUTE list = nullptr;
    if (SUCCEEDED(SHGetIDListFromObject(item, &list)) && list) {
        it.idList = IdListBytes(list);
        CoTaskMemFree(list);
    }
    return it;
}

// Original location and date deleted. The $I file is read first: it holds
// the full original path and a UTC time. The bin's own detail columns are
// the fallback, for a bin item whose $I file cannot be read.
void AddRecycleDetails(FolderItem& it, IShellFolder2* bin, PCUITEMID_CHILD child)
{
    RecycleInfo info;
    if (ReadRecycleInfo(it.parsingPath, info)) {
        it.originalPath = info.originalPath;
        it.deleted = info.deleted;
        if (info.size >= 0) {
            it.size = info.size;
        }
        return;
    }
    SHCOLUMNID from{PSGUID_DISPLACED, PID_DISPLACED_FROM};
    VARIANT v;
    VariantInit(&v);
    if (SUCCEEDED(bin->GetDetailsEx(child, &from, &v)) && v.vt == VT_BSTR && v.bstrVal) {
        it.originalPath = JoinPath(QString::fromWCharArray(v.bstrVal), it.displayName);
    }
    VariantClear(&v);
}

class Batcher {
public:
    Batcher(const BatchSink& sink, int first, int max, int flush_ms)
        : sink_(sink), target_(first), max_(max), flush_ms_(static_cast<ULONGLONG>(flush_ms)),
          last_(GetTickCount64())
    {
        pending_.reserve(static_cast<std::size_t>(first));
    }

    void add(FolderItem&& item)
    {
        pending_.push_back(std::move(item));
        if (static_cast<int>(pending_.size()) >= target_ || GetTickCount64() - last_ >= flush_ms_) {
            flush();
        }
    }

    void flush()
    {
        last_ = GetTickCount64();
        if (pending_.empty()) {
            return;
        }
        sink_(std::move(pending_));
        pending_ = {};
        target_ = std::min(target_ * 4, max_);
        pending_.reserve(static_cast<std::size_t>(target_));
    }

private:
    const BatchSink& sink_;
    std::vector<FolderItem> pending_;
    int target_;
    int max_;
    ULONGLONG flush_ms_;
    ULONGLONG last_;
};

HRESULT EnumerateDisk(const QString& path, const sexton::CancelToken& cancel, Batcher& batcher)
{
    const std::wstring pattern = JoinPath(path, QStringLiteral("*")).toStdWString();
    WIN32_FIND_DATAW fd{};
    HANDLE find = FindFirstFileExW(pattern.c_str(), FindExInfoBasic, &fd, FindExSearchNameMatch, nullptr,
                                   FIND_FIRST_EX_LARGE_FETCH);
    if (find == INVALID_HANDLE_VALUE) {
        const DWORD err = GetLastError();
        return err == ERROR_FILE_NOT_FOUND ? S_OK : HRESULT_FROM_WIN32(err);
    }
    HRESULT result = S_OK;
    do {
        if (cancel.cancelled()) {
            result = E_ABORT;
            break;
        }
        if (fd.cFileName[0] == L'.'
            && (fd.cFileName[1] == 0 || (fd.cFileName[1] == L'.' && fd.cFileName[2] == 0))) {
            continue;
        }
        batcher.add(ItemFromFindData(fd, path));
    } while (FindNextFileW(find, &fd));
    if (result == S_OK) {
        const DWORD err = GetLastError();
        if (err != ERROR_NO_MORE_FILES) {
            result = HRESULT_FROM_WIN32(err);
        }
    }
    FindClose(find);
    batcher.flush();
    return result;
}

HRESULT EnumerateShell(const Location& location, const sexton::CancelToken& cancel, Batcher& batcher)
{
    const QByteArray bytes = location.idList();
    const PCIDLIST_ABSOLUTE list = AsIdList(bytes);
    if (!list) {
        return E_INVALIDARG;
    }
    ComPtr<IShellFolder> folder;
    HRESULT hr = SHBindToObject(nullptr, list, nullptr, IID_PPV_ARGS(&folder));
    if (FAILED(hr)) {
        return hr;
    }
    ComPtr<IEnumIDList> items;
    hr = folder->EnumObjects(nullptr,
                             SHCONTF_FOLDERS | SHCONTF_NONFOLDERS | SHCONTF_INCLUDEHIDDEN | SHCONTF_INCLUDESUPERHIDDEN,
                             &items);
    if (FAILED(hr)) {
        return hr;
    }
    if (hr != S_OK || !items) {
        return S_OK;  // empty
    }
    // The Recycle Bin's items also carry where they came from and when.
    ComPtr<IShellFolder2> bin;
    if (location.kind() == u"recyclebin") {
        folder.As(&bin);
    }
    constexpr ULONG kChunk = 64;
    PITEMID_CHILD children[kChunk] = {};
    HRESULT result = S_OK;
    for (;;) {
        ULONG fetched = 0;
        hr = items->Next(kChunk, children, &fetched);
        for (ULONG i = 0; i < fetched; ++i) {
            if (!cancel.cancelled()) {
                ComPtr<IShellItem2> item;
                if (SUCCEEDED(SHCreateItemWithParent(list, folder.Get(), children[i], IID_PPV_ARGS(&item)))) {
                    FolderItem it = ItemFromShellItem(item.Get());
                    if (bin) {
                        AddRecycleDetails(it, bin.Get(), children[i]);
                    }
                    batcher.add(std::move(it));
                }
            }
            CoTaskMemFree(children[i]);
        }
        if (cancel.cancelled()) {
            result = E_ABORT;
            break;
        }
        // Not `hr != S_OK`: aggregate folders such as This PC answer S_FALSE
        // with a short chunk whenever one of their sources runs dry, and
        // more follow. Only an empty answer is the end.
        if (FAILED(hr) || fetched == 0) {
            break;
        }
    }
    batcher.flush();
    return result;
}

}  // namespace

QString FolderItem::extension() const
{
    if (isFolder()) {
        return {};
    }
    const qsizetype dot = name.lastIndexOf(u'.');
    return dot < 0 ? QString() : name.mid(dot).toLower();
}

QString FolderItem::fullPath(const QString& folder) const
{
    return parsingPath.isEmpty() ? JoinPath(folder, name) : parsingPath;
}

QString RecycleInfoPath(const QString& recycled)
{
    const QString leaf = LeafName(recycled);
    if (!leaf.startsWith(QLatin1String("$R"), Qt::CaseInsensitive) || leaf.size() < 3) {
        return {};
    }
    return JoinPath(ParentPath(recycled), QStringLiteral("$I") + leaf.mid(2));
}

bool ReadRecycleInfo(const QString& recycled, RecycleInfo& out)
{
    const QString info = RecycleInfoPath(recycled);
    if (info.isEmpty()) {
        return false;
    }
    const std::wstring w = info.toStdWString();
    HANDLE file = CreateFileW(w.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                              nullptr, OPEN_EXISTING, 0, nullptr);
    if (file == INVALID_HANDLE_VALUE) {
        return false;
    }
    // Version 1 (Vista to 8.1): header, size, time, then WCHAR[260].
    // Version 2 (10 on): header, size, time, a u32 count of WCHARs with the
    // terminator, then the path. Everything little endian.
    std::vector<unsigned char> buffer(24 + 4 + 32768 * 2);
    DWORD read = 0;
    const BOOL ok = ReadFile(file, buffer.data(), static_cast<DWORD>(buffer.size()), &read, nullptr);
    CloseHandle(file);
    if (!ok || read < 24 + 2) {
        return false;
    }
    auto u64 = [&buffer](int at) {
        quint64 v = 0;
        std::memcpy(&v, buffer.data() + at, sizeof(v));
        return v;
    };
    const quint64 version = u64(0);
    const auto* chars = reinterpret_cast<const wchar_t*>(buffer.data() + (version == 2 ? 28 : 24));
    qsizetype max_chars = 0;
    if (version == 1) {
        max_chars = std::min<qsizetype>(MAX_PATH, (static_cast<qsizetype>(read) - 24) / 2);
    } else if (version == 2 && read >= 28) {
        quint32 count = 0;
        std::memcpy(&count, buffer.data() + 24, sizeof(count));
        max_chars = std::min<qsizetype>(count, (static_cast<qsizetype>(read) - 28) / 2);
    } else {
        return false;
    }
    qsizetype n = 0;
    while (n < max_chars && chars[n] != 0) {
        ++n;
    }
    if (n == 0) {
        return false;
    }
    out.originalPath = QString::fromWCharArray(chars, n);
    out.size = static_cast<qint64>(u64(8));
    FILETIME ft{};
    const quint64 time = u64(16);
    ft.dwLowDateTime = static_cast<DWORD>(time & 0xFFFFFFFFu);
    ft.dwHighDateTime = static_cast<DWORD>(time >> 32);
    out.deleted = FileTimeToMsecs(ft);
    return true;
}

TypeInfo TypeInfoFor(const QString& type)
{
    static std::mutex mutex;
    static QHash<QString, TypeInfo> cache;
    {
        std::lock_guard lock(mutex);
        const auto it = cache.constFind(type);
        if (it != cache.constEnd()) {
            return *it;
        }
    }
    TypeInfo computed = Compute(type);
    std::lock_guard lock(mutex);
    return *cache.insert(type, std::move(computed));
}

FolderItem ItemFromFindData(const WIN32_FIND_DATAW& fd, const QString& folder)
{
    FolderItem it;
    it.name = QString::fromWCharArray(fd.cFileName);
    it.displayName = it.name;
    it.attributes = fd.dwFileAttributes;
    it.flags = FolderItem::FileSystem;
    it.modified = FileTimeToMsecs(fd.ftLastWriteTime);
    it.created = FileTimeToMsecs(fd.ftCreationTime);
    if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) {
        it.flags |= FolderItem::Folder;
        it.typeText = TypeInfoFor(QStringLiteral("folder")).typeText;
        ApplyFolderCustomisation(it, folder);
    } else {
        it.size = static_cast<qint64>((static_cast<quint64>(fd.nFileSizeHigh) << 32) | fd.nFileSizeLow);
        ApplyType(it);
    }
    return it;
}

bool StatItem(const QString& folder, const QString& name, FolderItem& out)
{
    const std::wstring full = JoinPath(folder, name).toStdWString();
    WIN32_FIND_DATAW fd{};
    HANDLE find = FindFirstFileExW(full.c_str(), FindExInfoBasic, &fd, FindExSearchNameMatch, nullptr, 0);
    if (find == INVALID_HANDLE_VALUE) {
        return false;
    }
    FindClose(find);
    out = ItemFromFindData(fd, folder);
    return true;
}

bool ListsFromDisk(const Location& location, QString* path)
{
    const QString kind = location.kind();
    if (kind != u"folder" && kind != u"drive") {
        return false;
    }
    const QString p = location.path();
    if (p.isEmpty()) {
        return false;
    }
    const std::wstring w = p.toStdWString();
    const DWORD a = GetFileAttributesW(w.c_str());
    if (a == INVALID_FILE_ATTRIBUTES || !(a & FILE_ATTRIBUTE_DIRECTORY)) {
        return false;
    }
    if (path) {
        *path = p;
    }
    return true;
}

HRESULT EnumerateFolder(const Location& location, const sexton::CancelToken& cancel, const BatchSink& sink,
                        int first_batch, int max_batch, int flush_ms)
{
    Batcher batcher(sink, first_batch, max_batch, flush_ms);
    QString path;
    if (ListsFromDisk(location, &path)) {
        return EnumerateDisk(path, cancel, batcher);
    }
    return EnumerateShell(location, cancel, batcher);
}

int CompareNames(const QString& a, const QString& b)
{
    return StrCmpLogicalW(reinterpret_cast<PCWSTR>(a.utf16()), reinterpret_cast<PCWSTR>(b.utf16()));
}

}  // namespace sexton::files
