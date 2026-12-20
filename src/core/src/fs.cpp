// SPDX-License-Identifier: GPL-3.0-or-later
#include "sexton/core.h"
#include "win.h"

#include <QDir>
#include <QFileInfo>

#include <winternl.h>
#include <shellapi.h>
#include <cfapi.h>
#include <shobjidl_core.h>
#include <winioctl.h>
#include <wrl/client.h>

using Microsoft::WRL::ComPtr;

namespace sexton::core {

namespace {

// ntifs.h is kernel-only; the user-mode layout of the two link kinds we read.
struct ReparseBuffer {
    ULONG tag;
    USHORT dataLength;
    USHORT reserved;
    union {
        struct {
            USHORT substituteOffset, substituteLength, printOffset, printLength;
            ULONG flags;
            WCHAR path[1];
        } symlink;
        struct {
            USHORT substituteOffset, substituteLength, printOffset, printLength;
            WCHAR path[1];
        } mount;
    };
};

QString StripNtPrefix(QString p)
{
    if (p.startsWith(QLatin1String("\\??\\UNC\\"))) {
        return QStringLiteral("\\\\") + p.mid(8);
    }
    if (p.startsWith(QLatin1String("\\??\\")) || p.startsWith(QLatin1String("\\\\?\\"))) {
        return p.mid(4);
    }
    return p;
}

QString ReadLinkTarget(const QString& path, quint32 tag)
{
    HANDLE h = CreateFileW(Wide(path), FILE_READ_ATTRIBUTES, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                           nullptr, OPEN_EXISTING, FILE_FLAG_OPEN_REPARSE_POINT | FILE_FLAG_BACKUP_SEMANTICS, nullptr);
    if (h == INVALID_HANDLE_VALUE) {
        return {};
    }
    alignas(8) unsigned char buf[MAXIMUM_REPARSE_DATA_BUFFER_SIZE];
    DWORD got = 0;
    const BOOL ok = DeviceIoControl(h, FSCTL_GET_REPARSE_POINT, nullptr, 0, buf, sizeof(buf), &got, nullptr);
    CloseHandle(h);
    if (!ok) {
        return {};
    }
    const auto* r = reinterpret_cast<const ReparseBuffer*>(buf);
    QString target;
    bool relative = false;
    if (tag == IO_REPARSE_TAG_SYMLINK) {
        const auto& s = r->symlink;
        // The print name is what the user typed; the substitute is the NT path.
        const USHORT off = s.printLength ? s.printOffset : s.substituteOffset;
        const USHORT len = s.printLength ? s.printLength : s.substituteLength;
        target = QString::fromWCharArray(s.path + off / sizeof(WCHAR), len / sizeof(WCHAR));
        relative = (s.flags & 1) != 0;  // SYMLINK_FLAG_RELATIVE
    } else if (tag == IO_REPARSE_TAG_MOUNT_POINT) {
        const auto& m = r->mount;
        target = QString::fromWCharArray(m.path + m.substituteOffset / sizeof(WCHAR),
                                         m.substituteLength / sizeof(WCHAR));
    }
    target = StripNtPrefix(target);
    if (relative) {
        target = QFileInfo(path).dir().absoluteFilePath(target);
    }
    return cleanPath(target);
}

// Records where IFileOperation put each recycled item.
class RecycleSink final : public IFileOperationProgressSink {
public:
    QString stored;
    HRESULT result = S_OK;

    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID riid, void** out) override
    {
        if (riid == __uuidof(IUnknown) || riid == __uuidof(IFileOperationProgressSink)) {
            *out = static_cast<IFileOperationProgressSink*>(this);
            return S_OK;
        }
        *out = nullptr;
        return E_NOINTERFACE;
    }
    ULONG STDMETHODCALLTYPE AddRef() override { return 2; }
    ULONG STDMETHODCALLTYPE Release() override { return 1; }
    HRESULT STDMETHODCALLTYPE StartOperations() override { return S_OK; }
    HRESULT STDMETHODCALLTYPE FinishOperations(HRESULT) override { return S_OK; }
    HRESULT STDMETHODCALLTYPE PreRenameItem(DWORD, IShellItem*, LPCWSTR) override { return S_OK; }
    HRESULT STDMETHODCALLTYPE PostRenameItem(DWORD, IShellItem*, LPCWSTR, HRESULT, IShellItem*) override { return S_OK; }
    HRESULT STDMETHODCALLTYPE PreMoveItem(DWORD, IShellItem*, IShellItem*, LPCWSTR) override { return S_OK; }
    HRESULT STDMETHODCALLTYPE PostMoveItem(DWORD, IShellItem*, IShellItem*, LPCWSTR, HRESULT, IShellItem*) override { return S_OK; }
    HRESULT STDMETHODCALLTYPE PreCopyItem(DWORD, IShellItem*, IShellItem*, LPCWSTR) override { return S_OK; }
    HRESULT STDMETHODCALLTYPE PostCopyItem(DWORD, IShellItem*, IShellItem*, LPCWSTR, HRESULT, IShellItem*) override { return S_OK; }
    HRESULT STDMETHODCALLTYPE PreDeleteItem(DWORD, IShellItem*) override { return S_OK; }
    HRESULT STDMETHODCALLTYPE PostDeleteItem(DWORD, IShellItem*, HRESULT hr, IShellItem* created) override
    {
        result = hr;
        if (created) {
            PWSTR p = nullptr;
            if (SUCCEEDED(created->GetDisplayName(SIGDN_FILESYSPATH, &p))) {
                stored = QString::fromWCharArray(p);
                CoTaskMemFree(p);
            }
        }
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE PreNewItem(DWORD, IShellItem*, LPCWSTR) override { return S_OK; }
    HRESULT STDMETHODCALLTYPE PostNewItem(DWORD, IShellItem*, LPCWSTR, LPCWSTR, DWORD, HRESULT, IShellItem*) override { return S_OK; }
    HRESULT STDMETHODCALLTYPE UpdateProgress(UINT, UINT) override { return S_OK; }
    HRESULT STDMETHODCALLTYPE ResetTimer() override { return S_OK; }
    HRESULT STDMETHODCALLTYPE PauseTimer() override { return S_OK; }
    HRESULT STDMETHODCALLTYPE ResumeTimer() override { return S_OK; }
};

struct ComScope {
    HRESULT hr;
    ComScope() : hr(CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED | COINIT_DISABLE_OLE1DDE)) {}
    ~ComScope()
    {
        if (SUCCEEDED(hr)) {
            CoUninitialize();
        }
    }
};

bool RemoveTree(const QString& path, QString* error)
{
    const std::wstring w = path.toStdWString();
    WIN32_FILE_ATTRIBUTE_DATA d{};
    if (!GetFileAttributesExW(w.c_str(), GetFileExInfoStandard, &d)) {
        return SetError(error, path, GetLastError());
    }
    if (d.dwFileAttributes & FILE_ATTRIBUTE_READONLY) {
        SetFileAttributesW(w.c_str(), d.dwFileAttributes & ~FILE_ATTRIBUTE_READONLY);
    }
    const bool dir = d.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY;
    bool link = false;
    if (d.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT) {
        WIN32_FIND_DATAW fd{};
        HANDLE f = FindFirstFileW(w.c_str(), &fd);
        if (f != INVALID_HANDLE_VALUE) {
            FindClose(f);
            link = fd.dwReserved0 == IO_REPARSE_TAG_MOUNT_POINT || fd.dwReserved0 == IO_REPARSE_TAG_SYMLINK;
        }
    }
    if (dir && !link) {
        for (const QString& child : FileSystem::real().list(path)) {
            if (!RemoveTree(child, error)) {
                return false;
            }
        }
    }
    // A directory link is removed with RemoveDirectory, which deletes the link
    // and never touches what it points to.
    const BOOL ok = dir ? RemoveDirectoryW(w.c_str()) : DeleteFileW(w.c_str());
    return ok || SetError(error, path, GetLastError());
}

}  // namespace

bool ItemInfo::cloudOnly() const
{
    return (attributes & (FILE_ATTRIBUTE_RECALL_ON_DATA_ACCESS | FILE_ATTRIBUTE_RECALL_ON_OPEN | FILE_ATTRIBUTE_OFFLINE)) != 0;
}

bool ItemInfo::readOnly() const
{
    return (attributes & FILE_ATTRIBUTE_READONLY) != 0;
}

QString cleanPath(const QString& path)
{
    QString p = QDir::toNativeSeparators(QDir::cleanPath(path));
    if (p.size() == 2 && p[1] == u':') {
        p += u'\\';
    }
    return p;
}

bool isUnder(const QString& path, const QString& root)
{
    const QString p = cleanPath(path);
    QString r = cleanPath(root);
    if (p.compare(r, Qt::CaseInsensitive) == 0) {
        return true;
    }
    if (!r.endsWith(u'\\')) {
        r += u'\\';
    }
    return p.startsWith(r, Qt::CaseInsensitive);
}

bool SetError(QString* error, const QString& path, DWORD code)
{
    if (error) {
        wchar_t* msg = nullptr;
        FormatMessageW(FORMAT_MESSAGE_ALLOCATE_BUFFER | FORMAT_MESSAGE_FROM_SYSTEM | FORMAT_MESSAGE_IGNORE_INSERTS,
                       nullptr, code, 0, reinterpret_cast<LPWSTR>(&msg), 0, nullptr);
        *error = path + QStringLiteral(": ") + (msg ? QString::fromWCharArray(msg).trimmed() : QString::number(code));
        LocalFree(msg);
    }
    return false;
}

FileSystem& FileSystem::real()
{
    static FileSystem fs;
    return fs;
}

ItemInfo FileSystem::stat(const QString& path)
{
    ItemInfo info;
    WIN32_FILE_ATTRIBUTE_DATA d{};
    if (!GetFileAttributesExW(Wide(path), GetFileExInfoStandard, &d)) {
        return info;
    }
    info.exists = true;
    info.attributes = d.dwFileAttributes;
    info.isDir = d.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY;
    info.size = info.isDir ? 0 : (static_cast<qint64>(d.nFileSizeHigh) << 32) | d.nFileSizeLow;
    if (d.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT) {
        WIN32_FIND_DATAW fd{};
        HANDLE f = FindFirstFileW(Wide(path), &fd);
        if (f != INVALID_HANDLE_VALUE) {
            FindClose(f);
            info.reparseTag = fd.dwReserved0;
        }
        // Cloud placeholders are reparse points too, but they are files to
        // the user; only these two are links.
        if (info.reparseTag == IO_REPARSE_TAG_MOUNT_POINT) {
            info.link = LinkKind::Junction;
        } else if (info.reparseTag == IO_REPARSE_TAG_SYMLINK) {
            info.link = LinkKind::Symlink;
        }
        if (info.link != LinkKind::None) {
            info.linkTarget = ReadLinkTarget(path, info.reparseTag);
            info.size = 0;
        }
    }
    return info;
}

QStringList FileSystem::list(const QString& dir)
{
    QStringList out;
    WIN32_FIND_DATAW fd{};
    const QString pattern = cleanPath(dir) + QStringLiteral("\\*");
    HANDLE f = FindFirstFileExW(Wide(pattern), FindExInfoBasic, &fd, FindExSearchNameMatch, nullptr,
                                FIND_FIRST_EX_LARGE_FETCH);
    if (f == INVALID_HANDLE_VALUE) {
        return out;
    }
    do {
        const QString name = QString::fromWCharArray(fd.cFileName);
        if (name != u"." && name != u"..") {
            out << cleanPath(dir) + u'\\' + name;
        }
    } while (FindNextFileW(f, &fd));
    FindClose(f);
    return out;
}

std::vector<LockHolder> FileSystem::lockHolders(const QStringList& files)
{
    return findLockHolders(files);
}

QString FileSystem::cloudProvider(const QString& path)
{
    alignas(8) unsigned char buf[sizeof(CF_SYNC_ROOT_PROVIDER_INFO) + 64];
    DWORD got = 0;
    if (FAILED(CfGetSyncRootInfoByPath(Wide(path), CF_SYNC_ROOT_INFO_PROVIDER, buf, sizeof(buf), &got))) {
        return {};
    }
    const auto* info = reinterpret_cast<const CF_SYNC_ROOT_PROVIDER_INFO*>(buf);
    return QString::fromWCharArray(info->ProviderName);
}

// Network and removable volumes, a volume set to "don't move files to the
// recycle bin", and anything larger than the bin allows are deleted outright
// by the shell, silently. Copied from src/app/files/file_operations.cpp
// (WouldRecycle), split so the reason is known.
RecycleSupport FileSystem::recycleSupport(const QString& path, qint64 bytes)
{
    if (path.startsWith(QLatin1String("\\\\")) || path.size() < 2 || path[1] != u':') {
        return RecycleSupport::NoBin;
    }
    // The volume the path is on, which for a folder mount point is not the
    // drive letter's.
    wchar_t vol_root[MAX_PATH] = {};
    const std::wstring root = GetVolumePathNameW(Wide(cleanPath(path)), vol_root, MAX_PATH)
        ? std::wstring(vol_root)
        : (path.left(2) + u'\\').toStdWString();
    if (GetDriveTypeW(root.c_str()) != DRIVE_FIXED) {
        return RecycleSupport::NoBin;
    }
    return recycleDecision(readBitBucket(path), bytes);
}

RecycleSupport recycleDecision(const BitBucketSettings& s, qint64 bytes)
{
    const auto nuke = s.volumeNuke ? s.volumeNuke : s.globalNuke;
    const auto max_mb = s.volumeMaxMb ? s.volumeMaxMb : s.globalMaxMb;
    // MaxCapacity 0 is not "unlimited": the shell then has no room and
    // deletes outright, which is exactly what removal must never do.
    if ((nuke && *nuke != 0) || (max_mb && *max_mb == 0)) {
        return RecycleSupport::NoBin;
    }
    return !max_mb || bytes <= static_cast<qint64>(*max_mb) * 1024 * 1024 ? RecycleSupport::Yes
                                                                          : RecycleSupport::TooBig;
}

BitBucketSettings readBitBucket(const QString& path)
{
    BitBucketSettings s;
    auto get = [](const std::wstring& key, const wchar_t* name) -> std::optional<quint32> {
        DWORD value = 0;
        DWORD size = sizeof(value);
        if (RegGetValueW(HKEY_CURRENT_USER, key.c_str(), name, RRF_RT_REG_DWORD, nullptr, &value, &size)
            == ERROR_SUCCESS) {
            return value;
        }
        return std::nullopt;
    };
    static const std::wstring kBitBucket = L"Software\\Microsoft\\Windows\\CurrentVersion\\Explorer\\BitBucket";
    s.globalNuke = get(kBitBucket, L"NukeOnDelete");
    s.globalMaxMb = get(kBitBucket, L"MaxCapacity");
    wchar_t vol_root[MAX_PATH] = {};
    if (!GetVolumePathNameW(Wide(cleanPath(path)), vol_root, MAX_PATH)) {
        return s;
    }
    wchar_t volume[MAX_PATH] = {};
    if (GetVolumeNameForVolumeMountPointW(vol_root, volume, MAX_PATH)) {
        const std::wstring v = volume;
        const auto open = v.find(L'{');
        const auto close = v.find(L'}');
        if (open != std::wstring::npos && close != std::wstring::npos && close > open) {
            const std::wstring key = kBitBucket + L"\\Volume\\" + v.substr(open, close - open + 1);
            s.volumeNuke = get(key, L"NukeOnDelete");
            s.volumeMaxMb = get(key, L"MaxCapacity");
        }
    }
    return s;
}

QString FileSystem::trashRoot(const QString& path)
{
    const QString p = cleanPath(path);
    if (p.startsWith(QLatin1String("\\\\"))) {
        // \\server\share\...
        const QStringList parts = p.mid(2).split(u'\\');
        if (parts.size() >= 2) {
            return QStringLiteral("\\\\%1\\%2\\").arg(parts[0], parts[1]);
        }
    }
    wchar_t root[MAX_PATH] = {};
    if (GetVolumePathNameW(Wide(p), root, MAX_PATH)) {
        return QString::fromWCharArray(root);
    }
    return p.left(3);
}

bool FileSystem::recycle(const QString& path, QString* stored, QString* error)
{
    ComScope com;
    ComPtr<IFileOperation> op;
    HRESULT hr = CoCreateInstance(CLSID_FileOperation, nullptr, CLSCTX_ALL, IID_PPV_ARGS(&op));
    if (FAILED(hr)) {
        return SetError(error, path, hr);
    }
    op->SetOperationFlags(FOF_NO_UI | FOF_ALLOWUNDO | FOFX_RECYCLEONDELETE);
    ComPtr<IShellItem> item;
    hr = SHCreateItemFromParsingName(Wide(path), nullptr, IID_PPV_ARGS(&item));
    if (FAILED(hr)) {
        return SetError(error, path, hr);
    }
    RecycleSink sink;
    DWORD cookie = 0;
    op->Advise(&sink, &cookie);
    op->DeleteItem(item.Get(), nullptr);
    hr = op->PerformOperations();
    op->Unadvise(cookie);
    if (FAILED(hr) || FAILED(sink.result)) {
        return SetError(error, path, FAILED(hr) ? hr : sink.result);
    }
    if (sink.stored.isEmpty()) {
        // The shell deleted it outright; the planner should have caught this.
        if (error) {
            *error = path + QStringLiteral(": deleted without going to the recycle bin");
        }
        return false;
    }
    if (stored) {
        *stored = sink.stored;
    }
    return true;
}

bool FileSystem::unrecycle(const QString& stored, const QString& original, QString* error)
{
    QDir().mkpath(QFileInfo(original).absolutePath());
    if (!MoveFileExW(Wide(stored), Wide(original), 0)) {
        return SetError(error, original, GetLastError());
    }
    // $Rxxxx holds the item, $Ixxxx its record; drop the record so the bin
    // does not list a ghost.
    const QFileInfo fi(stored);
    if (fi.fileName().startsWith(QLatin1String("$R"))) {
        const QString info = fi.absolutePath() + QStringLiteral("/$I") + fi.fileName().mid(2);
        DeleteFileW(Wide(QDir::toNativeSeparators(info)));
    }
    return true;
}

bool FileSystem::removePermanently(const QString& path, QString* error)
{
    return RemoveTree(cleanPath(path), error);
}

}  // namespace sexton::core
