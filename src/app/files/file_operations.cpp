// SPDX-License-Identifier: GPL-3.0-or-later
#include "file_operations.h"

#include "com_util.h"
#include "folder_item.h"
#include "gui_post.h"
#include "zip_writer.h"

#include "app/worker.h"

#include <QDateTime>
#include <QHash>
#include <QVariantMap>

#include <objbase.h>
#include <shellapi.h>
#include <sherrors.h>
#include <shlobj.h>
#include <shlwapi.h>
#include <shobjidl.h>
#include <wrl/client.h>

#include <algorithm>
#include <atomic>
#include <condition_variable>
#include <map>
#include <mutex>

using Microsoft::WRL::ComPtr;

namespace sexton::files {

// ---------------------------------------------------------------------------
// Shared state
// ---------------------------------------------------------------------------

struct UndoStep {
    enum Action { MoveBack, RenameBack, DeleteCreated, Restore };
    Action action = MoveBack;
    QString path;      // where the item is now
    QString folder;    // the folder it goes back to
    QString name;      // the name it goes back to
    QByteArray idList; // Restore: the item in the Recycle Bin
    qint64 size = -1;  // DeleteCreated: as made, to tell whether it was changed since
    qint64 modified = 0;
    bool isFolder = false;
};

struct UndoRecord {
    FileOperation::Kind kind = FileOperation::Copy;
    QString text;
    std::vector<UndoStep> steps;
};

struct PlanItem {
    enum Action { CopyTo, MoveTo, Remove, RenameTo, Create };
    Action action = CopyTo;
    QString source;          // parsing path of the item acted on
    QByteArray sourceIdList; // instead of source, for an item in the Recycle Bin
    QString destFolder;      // CopyTo, MoveTo, Create
    QString newName;         // RenameTo, Create; CopyTo/MoveTo when it changes name
    bool recycle = false;    // Remove
    bool folder = false;     // Create: a folder rather than an empty file
    bool undoDelete = false; // Remove from an undo: permanent only if unchanged since made
    qint64 expectSize = -1;
    qint64 expectModified = 0;
    bool expectFolder = false;
    bool restore = false;    // MoveTo out of the Recycle Bin: destination read while preparing

    // Filled in while preparing.
    ComPtr<IShellItem> item;
    QString key;             // NameKey of the parsing name, to match sink callbacks
    QString sourcePath;      // file system path, when there is one
    QString originalFolder;
    QString originalName;
    bool isFolder = false;
    qint64 bytes = 0;

    // Decided.
    bool skip = false;
    bool renameOnCollision = false;
    int conflict = -1;

    // Outcome.
    bool done = false;
    HRESULT hr = S_OK;
    QString resultPath;
    QByteArray resultIdList;
};

struct OperationShared {
    FileOperation::Kind kind = FileOperation::Copy;
    std::vector<PlanItem> items;

    std::mutex mutex;
    std::condition_variable cv;
    std::vector<FileOperation::Resolution> decisions;
    std::atomic_bool cancel{false};

    // Extract: the archive whose items become the plan, and the folder they
    // go to (made first).
    QString expandFrom;
    QString extractTo;
    // Compress: the archive is made beside the first source, then every
    // source is copied into it.
    bool makeZip = false;
    // Link: a shortcut to each source is made in this folder.
    QString linkFolder;
    QString zipPath;
};

namespace {

constexpr qint64 kProgressIntervalMs = 50;
constexpr int kMaxRecent = 20;
constexpr int kMaxUndo = 50;

QString KeyOf(IShellItem* item)
{
    return NameKey(DisplayName(item, SIGDN_DESKTOPABSOLUTEPARSING));
}

bool Exists(const QString& path, WIN32_FILE_ATTRIBUTE_DATA* data = nullptr)
{
    WIN32_FILE_ATTRIBUTE_DATA d{};
    const std::wstring w = path.toStdWString();
    if (!GetFileAttributesExW(w.c_str(), GetFileExInfoStandard, &d)) {
        return false;
    }
    if (data) {
        *data = d;
    }
    return true;
}

qint64 SizeOf(const WIN32_FILE_ATTRIBUTE_DATA& d)
{
    return static_cast<qint64>((static_cast<quint64>(d.nFileSizeHigh) << 32) | d.nFileSizeLow);
}

bool IsEmptyFolder(const QString& path)
{
    const std::wstring pattern = JoinPath(path, QStringLiteral("*")).toStdWString();
    WIN32_FIND_DATAW fd{};
    HANDLE find = FindFirstFileExW(pattern.c_str(), FindExInfoBasic, &fd, FindExSearchNameMatch, nullptr, 0);
    if (find == INVALID_HANDLE_VALUE) {
        return true;
    }
    bool empty = true;
    do {
        if (!(fd.cFileName[0] == L'.'
              && (fd.cFileName[1] == 0 || (fd.cFileName[1] == L'.' && fd.cFileName[2] == 0)))) {
            empty = false;
            break;
        }
    } while (FindNextFileW(find, &fd));
    FindClose(find);
    return empty;
}

// Bytes and entries under path, for the progress total. A junction or
// symbolic link counts as one entry: the copy engine moves the link.
void Measure(const QString& path, qint64& bytes, int& items, const std::atomic_bool& cancel)
{
    WIN32_FILE_ATTRIBUTE_DATA d{};
    if (!Exists(path, &d)) {
        return;
    }
    ++items;
    if (!(d.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY)) {
        bytes += SizeOf(d);
        return;
    }
    if (d.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT) {
        return;
    }
    std::vector<QString> pending{path};
    while (!pending.empty() && !cancel.load()) {
        const QString dir = std::move(pending.back());
        pending.pop_back();
        const std::wstring pattern = JoinPath(dir, QStringLiteral("*")).toStdWString();
        WIN32_FIND_DATAW fd{};
        HANDLE find = FindFirstFileExW(pattern.c_str(), FindExInfoBasic, &fd, FindExSearchNameMatch, nullptr,
                                       FIND_FIRST_EX_LARGE_FETCH);
        if (find == INVALID_HANDLE_VALUE) {
            continue;
        }
        do {
            if (fd.cFileName[0] == L'.'
                && (fd.cFileName[1] == 0 || (fd.cFileName[1] == L'.' && fd.cFileName[2] == 0))) {
                continue;
            }
            ++items;
            if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) {
                if (!(fd.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT)) {
                    pending.push_back(JoinPath(dir, QString::fromWCharArray(fd.cFileName)));
                }
            } else {
                bytes += static_cast<qint64>((static_cast<quint64>(fd.nFileSizeHigh) << 32) | fd.nFileSizeLow);
            }
        } while (FindNextFileW(find, &fd));
        FindClose(find);
    }
}

DWORD BitBucketValue(const std::wstring& key, const wchar_t* name, DWORD fallback)
{
    DWORD value = 0;
    DWORD size = sizeof(value);
    return RegGetValueW(HKEY_CURRENT_USER, key.c_str(), name, RRF_RT_REG_DWORD, nullptr, &value, &size) == ERROR_SUCCESS
        ? value
        : fallback;
}

// Whether an item of `bytes` at `path` would really land in the Recycle Bin.
// With FOF_NO_UI the copy engine deletes outright, without a word, whatever
// cannot be recycled: network and removable volumes, a volume set to "Don't
// move files to the Recycle Bin", and anything larger than the bin allows.
// Those are asked about before anything is deleted.
bool WouldRecycle(const QString& path, qint64 bytes)
{
    if (path.startsWith(QLatin1String("\\\\")) || path.size() < 2 || path[1] != u':') {
        return false;
    }
    const std::wstring root = (path.left(2) + u'\\').toStdWString();
    if (GetDriveTypeW(root.c_str()) != DRIVE_FIXED) {
        return false;
    }
    static const std::wstring kBitBucket = L"Software\\Microsoft\\Windows\\CurrentVersion\\Explorer\\BitBucket";
    DWORD nuke = BitBucketValue(kBitBucket, L"NukeOnDelete", 0);
    DWORD max_mb = BitBucketValue(kBitBucket, L"MaxCapacity", 0);
    wchar_t volume[MAX_PATH] = {};
    if (GetVolumeNameForVolumeMountPointW(root.c_str(), volume, MAX_PATH)) {
        // \\?\Volume{GUID}\ -> {GUID}, the key the per-volume settings use.
        const std::wstring v = volume;
        const auto open = v.find(L'{');
        const auto close = v.find(L'}');
        if (open != std::wstring::npos && close != std::wstring::npos && close > open) {
            const std::wstring key = kBitBucket + L"\\Volume\\" + v.substr(open, close - open + 1);
            nuke = BitBucketValue(key, L"NukeOnDelete", nuke);
            max_mb = BitBucketValue(key, L"MaxCapacity", max_mb);
        }
    }
    if (nuke) {
        return false;
    }
    return max_mb == 0 || bytes <= static_cast<qint64>(max_mb) * 1024 * 1024;
}

// "name (2).ext", the first free one.
QString UniqueName(const QString& folder, const QString& name, bool is_folder)
{
    const qsizetype dot = is_folder ? -1 : name.lastIndexOf(u'.');
    const QString stem = dot > 0 ? name.left(dot) : name;
    const QString ext = dot > 0 ? name.mid(dot) : QString();
    for (int n = 2; n < 10000; ++n) {
        const QString candidate = QStringLiteral("%1 (%2)%3").arg(stem).arg(n).arg(ext);
        if (!Exists(JoinPath(folder, candidate))) {
            return candidate;
        }
    }
    return name;
}

bool IsCancelled(HRESULT hr)
{
    return hr == HRESULT_FROM_WIN32(ERROR_CANCELLED) || hr == E_ABORT || hr == COPYENGINE_E_USER_CANCELLED;
}

bool IsAccessDenied(HRESULT hr)
{
    return hr == E_ACCESSDENIED || hr == HRESULT_FROM_WIN32(ERROR_ACCESS_DENIED)
        || hr == COPYENGINE_E_ACCESS_DENIED_SRC || hr == COPYENGINE_E_ACCESS_DENIED_DEST
        || hr == COPYENGINE_E_REQUIRES_ELEVATION;
}

QString MessageFor(HRESULT hr)
{
    if (IsAccessDenied(hr)) {
        return QStringLiteral("Access is denied.");
    }
    if (hr == HRESULT_FROM_WIN32(ERROR_SHARING_VIOLATION) || hr == COPYENGINE_E_SHARING_VIOLATION_SRC
        || hr == COPYENGINE_E_SHARING_VIOLATION_DEST) {
        return QStringLiteral("The file is open in another program.");
    }
    if (hr == COPYENGINE_E_DISK_FULL || hr == HRESULT_FROM_WIN32(ERROR_DISK_FULL)) {
        return QStringLiteral("There is not enough space on the disk.");
    }
    if (hr == COPYENGINE_E_PATH_TOO_DEEP_SRC || hr == COPYENGINE_E_PATH_TOO_DEEP_DEST
        || hr == COPYENGINE_E_NEWFILE_NAME_TOO_LONG || hr == COPYENGINE_E_NEWFOLDER_NAME_TOO_LONG) {
        return QStringLiteral("The path is too long.");
    }
    if (hr == COPYENGINE_E_DEST_SAME_TREE || hr == COPYENGINE_E_DEST_SUBTREE) {
        return QStringLiteral("The destination folder is inside the source folder.");
    }
    return ErrorText(hr);
}

QVariantMap ErrorEntry(const QString& path, HRESULT hr)
{
    return {
        {QStringLiteral("path"), path},
        {QStringLiteral("message"), MessageFor(hr)},
        {QStringLiteral("code"), static_cast<qint64>(static_cast<quint32>(hr))},
        {QStringLiteral("accessDenied"), IsAccessDenied(hr)},
    };
}

}  // namespace

// ---------------------------------------------------------------------------
// The operation's thread
// ---------------------------------------------------------------------------

struct OperationRunner {
    std::shared_ptr<OperationShared> s;
    QPointer<QObject> guard;
    QHash<QString, int> by_key;
    QVariantList errors;
    qint64 total_bytes = 0;
    int total_items = 0;
    qint64 done_bytes = 0;
    int done_items = 0;
    QString current;
    ULONGLONG last_post = 0;

    FileOperation* op() const { return static_cast<FileOperation*>(guard.data()); }

    void postProgress(bool force)
    {
        const ULONGLONG now = GetTickCount64();
        if (!force && now - last_post < static_cast<ULONGLONG>(kProgressIntervalMs)) {
            return;
        }
        last_post = now;
        const qint64 bytes = done_bytes;
        const int items = done_items;
        const QString cur = current;
        PostToGui(guard, [g = guard, bytes, items, cur]() {
            static_cast<FileOperation*>(g.data())->onProgress(bytes, items, cur);
        });
    }

    HRESULT pre(IShellItem* item)
    {
        if (s->cancel.load()) {
            return HRESULT_FROM_WIN32(ERROR_CANCELLED);
        }
        current = DisplayName(item, SIGDN_NORMALDISPLAY);
        postProgress(false);
        return S_OK;
    }

    HRESULT post(IShellItem* item, HRESULT hr, IShellItem* created, bool recycled)
    {
        ++done_items;
        const auto it = by_key.constFind(KeyOf(item));
        if (it != by_key.constEnd()) {
            PlanItem& p = s->items[static_cast<std::size_t>(*it)];
            p.hr = hr;
            p.done = SUCCEEDED(hr);
            if (created && SUCCEEDED(hr)) {
                if (recycled) {
                    PIDLIST_ABSOLUTE list = nullptr;
                    if (SUCCEEDED(SHGetIDListFromObject(created, &list)) && list) {
                        p.resultIdList = IdListBytes(list);
                        CoTaskMemFree(list);
                    }
                } else {
                    p.resultPath = DisplayName(created, SIGDN_FILESYSPATH);
                    if (p.resultPath.isEmpty()) {
                        p.resultPath = DisplayName(created, SIGDN_DESKTOPABSOLUTEPARSING);
                    }
                }
            }
            by_key.erase(it);
        }
        if (FAILED(hr) && !IsCancelled(hr)) {
            QString path = DisplayName(item, SIGDN_FILESYSPATH);
            if (path.isEmpty()) {
                path = DisplayName(item, SIGDN_NORMALDISPLAY);
            }
            errors.push_back(ErrorEntry(path, hr));
        }
        postProgress(false);
        return s->cancel.load() ? HRESULT_FROM_WIN32(ERROR_CANCELLED) : S_OK;
    }

    HRESULT postNew(HRESULT hr, IShellItem* created, const QString& folder, const QString& name)
    {
        ++done_items;
        for (auto& p : s->items) {
            if (p.action == PlanItem::Create && !p.done && p.hr == S_OK) {
                p.hr = hr;
                p.done = SUCCEEDED(hr);
                if (created && SUCCEEDED(hr)) {
                    p.resultPath = DisplayName(created, SIGDN_FILESYSPATH);
                }
                break;
            }
        }
        if (FAILED(hr) && !IsCancelled(hr)) {
            errors.push_back(ErrorEntry(JoinPath(folder, name), hr));
        }
        return S_OK;
    }

    HRESULT progress(UINT total, UINT so_far)
    {
        if (total > 0 && total_bytes > 0) {
            done_bytes = static_cast<qint64>(static_cast<double>(total_bytes) * so_far / total);
        }
        postProgress(false);
        return s->cancel.load() ? HRESULT_FROM_WIN32(ERROR_CANCELLED) : S_OK;
    }

    // Everything before IFileOperation runs: resolve items, measure, and
    // find the conflicts to ask about.
    QVariantList prepare();
    bool waitForDecisions(int conflicts);
    HRESULT runGroup(const std::vector<std::size_t>& indices, bool rename_on_collision, bool recycle);
    std::shared_ptr<UndoRecord> undoRecord() const;
    void expandArchive();
    void runCompress();
    void runLinks();
    void run();
};

// Extract: one CopyTo per item at the archive's top level, into a folder
// made for them. The archive is read through the shell's own zip folder.
void OperationRunner::expandArchive()
{
    const std::wstring dest = s->extractTo.toStdWString();
    const int made = Exists(s->extractTo) ? ERROR_SUCCESS : SHCreateDirectoryExW(nullptr, dest.c_str(), nullptr);
    if (made != ERROR_SUCCESS && made != ERROR_ALREADY_EXISTS) {
        errors.push_back(ErrorEntry(s->extractTo, HRESULT_FROM_WIN32(static_cast<DWORD>(made))));
        return;
    }
    ComPtr<IShellItem> archive;
    const std::wstring zip = s->expandFrom.toStdWString();
    HRESULT hr = SHCreateItemFromParsingName(zip.c_str(), nullptr, IID_PPV_ARGS(&archive));
    ComPtr<IEnumShellItems> items;
    if (SUCCEEDED(hr)) {
        hr = archive->BindToHandler(nullptr, BHID_EnumItems, IID_PPV_ARGS(&items));
    }
    if (FAILED(hr) || !items) {
        errors.push_back(ErrorEntry(s->expandFrom, FAILED(hr) ? hr : E_FAIL));
        return;
    }
    for (;;) {
        ComPtr<IShellItem> child;
        ULONG fetched = 0;
        if (s->cancel.load() || items->Next(1, &child, &fetched) != S_OK || fetched == 0) {
            break;
        }
        PIDLIST_ABSOLUTE list = nullptr;
        if (FAILED(SHGetIDListFromObject(child.Get(), &list)) || !list) {
            continue;
        }
        PlanItem p;
        p.action = PlanItem::CopyTo;
        p.sourceIdList = IdListBytes(list);
        p.destFolder = s->extractTo;
        CoTaskMemFree(list);
        s->items.push_back(std::move(p));
    }
}

// Compress: a new archive beside the first source, named after it, written
// by ZipWriter. Nothing to ask about, since the name is always a free one.
void OperationRunner::runCompress()
{
    auto give_up = [this](const QString& path, HRESULT hr) {
        errors.push_back(ErrorEntry(path, hr));
        for (auto& p : s->items) {
            p.skip = true;
        }
    };
    if (s->items.empty()) {
        return;
    }
    const QString first = s->items.front().source;
    WIN32_FILE_ATTRIBUTE_DATA d{};
    if (first.isEmpty() || !Exists(first, &d)) {
        give_up(first, HRESULT_FROM_WIN32(ERROR_FILE_NOT_FOUND));
        return;
    }
    const QString folder = ParentPath(first);
    QString stem = LeafName(first);
    if (!(d.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY)) {
        const qsizetype dot = stem.lastIndexOf(u'.');
        if (dot > 0) {
            stem = stem.left(dot);
        }
    }
    QString name = stem + QStringLiteral(".zip");
    if (Exists(JoinPath(folder, name))) {
        name = UniqueName(folder, name, false);
    }
    const QString path = JoinPath(folder, name);

    for (auto& p : s->items) {
        Measure(p.source, total_bytes, total_items, s->cancel);
    }
    {
        const qint64 bytes = total_bytes;
        const int items = total_items;
        PostToGui(guard, [g = guard, bytes, items]() { static_cast<FileOperation*>(g.data())->onPrepared(bytes, items); });
        PostToGui(guard, [g = guard]() { static_cast<FileOperation*>(g.data())->setState(FileOperation::Running); });
    }

    ZipWriter zip(path);
    HRESULT hr = zip.open();
    if (FAILED(hr)) {
        give_up(path, hr);
        return;
    }
    for (auto& p : s->items) {
        if (s->cancel.load()) {
            break;
        }
        current = LeafName(p.source);
        postProgress(true);
        hr = zip.add(p.source, LeafName(p.source), s->cancel, [this](qint64 bytes) {
            done_bytes = bytes;
            postProgress(false);
            return !s->cancel.load();
        });
        if (FAILED(hr)) {
            break;
        }
        p.done = true;
        ++done_items;
    }
    for (const auto& f : zip.failures()) {
        errors.push_back(ErrorEntry(f.path, f.hr));
    }
    if (SUCCEEDED(hr) && !s->cancel.load()) {
        hr = zip.finish();
    }
    if (FAILED(hr) || s->cancel.load()) {
        // Half an archive is worse than none.
        zip.discard();
        if (FAILED(hr) && !IsCancelled(hr)) {
            errors.push_back(ErrorEntry(path, hr));
        }
        for (auto& p : s->items) {
            p.done = false;
        }
        return;
    }
    s->zipPath = path;
}

// Link: "name - Shortcut.lnk" for each source, numbered when taken, as
// Explorer's Create shortcut here names them.
void OperationRunner::runLinks()
{
    total_items = static_cast<int>(s->items.size());
    PostToGui(guard, [g = guard, items = total_items]() {
        auto* op = static_cast<FileOperation*>(g.data());
        op->onPrepared(0, items);
        op->setState(FileOperation::Running);
    });
    for (auto& p : s->items) {
        if (s->cancel.load()) {
            break;
        }
        if (p.source.isEmpty() || !Exists(p.source)) {
            p.hr = HRESULT_FROM_WIN32(ERROR_FILE_NOT_FOUND);
            errors.push_back(ErrorEntry(p.source, p.hr));
            continue;
        }
        QString name = LeafName(p.source) + QStringLiteral(" - Shortcut.lnk");
        if (Exists(JoinPath(s->linkFolder, name))) {
            name = UniqueName(s->linkFolder, name, false);
        }
        const QString path = JoinPath(s->linkFolder, name);
        ComPtr<IShellLinkW> link;
        HRESULT hr = CoCreateInstance(CLSID_ShellLink, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&link));
        const std::wstring target = p.source.toStdWString();
        const std::wstring dir = ParentPath(p.source).toStdWString();
        if (SUCCEEDED(hr)) {
            hr = link->SetPath(target.c_str());
        }
        if (SUCCEEDED(hr)) {
            link->SetWorkingDirectory(dir.c_str());
        }
        ComPtr<IPersistFile> file;
        if (SUCCEEDED(hr)) {
            hr = link.As(&file);
        }
        const std::wstring out = path.toStdWString();
        if (SUCCEEDED(hr)) {
            hr = file->Save(out.c_str(), TRUE);
        }
        p.hr = hr;
        if (FAILED(hr)) {
            errors.push_back(ErrorEntry(path, hr));
            continue;
        }
        p.done = true;
        p.resultPath = path;
        ++done_items;
        postProgress(false);
    }
}

class ProgressSink final : public IFileOperationProgressSink {
public:
    explicit ProgressSink(OperationRunner& r) : r_(r) {}

    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID riid, void** out) override
    {
        if (!out) {
            return E_POINTER;
        }
        if (riid == __uuidof(IUnknown) || riid == __uuidof(IFileOperationProgressSink)) {
            *out = static_cast<IFileOperationProgressSink*>(this);
            AddRef();
            return S_OK;
        }
        *out = nullptr;
        return E_NOINTERFACE;
    }
    // Lives on the runner's stack for the length of PerformOperations.
    ULONG STDMETHODCALLTYPE AddRef() override { return 2; }
    ULONG STDMETHODCALLTYPE Release() override { return 1; }

    HRESULT STDMETHODCALLTYPE StartOperations() override { return S_OK; }
    HRESULT STDMETHODCALLTYPE FinishOperations(HRESULT) override { return S_OK; }
    HRESULT STDMETHODCALLTYPE PreRenameItem(DWORD, IShellItem* item, LPCWSTR) override { return r_.pre(item); }
    HRESULT STDMETHODCALLTYPE PostRenameItem(DWORD, IShellItem* item, LPCWSTR, HRESULT hr, IShellItem* created) override
    {
        return r_.post(item, hr, created, false);
    }
    HRESULT STDMETHODCALLTYPE PreMoveItem(DWORD, IShellItem* item, IShellItem*, LPCWSTR) override
    {
        return r_.pre(item);
    }
    HRESULT STDMETHODCALLTYPE PostMoveItem(DWORD, IShellItem* item, IShellItem*, LPCWSTR, HRESULT hr,
                                           IShellItem* created) override
    {
        return r_.post(item, hr, created, false);
    }
    HRESULT STDMETHODCALLTYPE PreCopyItem(DWORD, IShellItem* item, IShellItem*, LPCWSTR) override
    {
        return r_.pre(item);
    }
    HRESULT STDMETHODCALLTYPE PostCopyItem(DWORD, IShellItem* item, IShellItem*, LPCWSTR, HRESULT hr,
                                           IShellItem* created) override
    {
        return r_.post(item, hr, created, false);
    }
    HRESULT STDMETHODCALLTYPE PreDeleteItem(DWORD, IShellItem* item) override { return r_.pre(item); }
    HRESULT STDMETHODCALLTYPE PostDeleteItem(DWORD, IShellItem* item, HRESULT hr, IShellItem* created) override
    {
        // `created` is the item as it now sits in the Recycle Bin, or null
        // when it was deleted outright.
        return r_.post(item, hr, created, true);
    }
    HRESULT STDMETHODCALLTYPE PreNewItem(DWORD, IShellItem*, LPCWSTR) override
    {
        return r_.s->cancel.load() ? HRESULT_FROM_WIN32(ERROR_CANCELLED) : S_OK;
    }
    HRESULT STDMETHODCALLTYPE PostNewItem(DWORD, IShellItem* folder, LPCWSTR name, LPCWSTR, DWORD, HRESULT hr,
                                          IShellItem* created) override
    {
        return r_.postNew(hr, created, DisplayName(folder, SIGDN_FILESYSPATH), QString::fromWCharArray(name ? name : L""));
    }
    HRESULT STDMETHODCALLTYPE UpdateProgress(UINT total, UINT so_far) override { return r_.progress(total, so_far); }
    HRESULT STDMETHODCALLTYPE ResetTimer() override { return S_OK; }
    HRESULT STDMETHODCALLTYPE PauseTimer() override { return S_OK; }
    HRESULT STDMETHODCALLTYPE ResumeTimer() override { return S_OK; }

private:
    OperationRunner& r_;
};

QVariantList OperationRunner::prepare()
{
    QVariantList conflicts;
    auto add_conflict = [&](PlanItem& p, const QString& kind, const QString& destination, const QStringList& choices) {
        p.conflict = static_cast<int>(conflicts.size());
        QVariantMap c{
            {QStringLiteral("index"), p.conflict},
            {QStringLiteral("kind"), kind},
            {QStringLiteral("source"), p.sourcePath.isEmpty() ? p.source : p.sourcePath},
            {QStringLiteral("destination"), destination},
            {QStringLiteral("name"), LeafName(destination)},
            {QStringLiteral("isFolder"), p.isFolder},
            {QStringLiteral("choices"), choices},
            {QStringLiteral("resolution"), static_cast<int>(FileOperation::Unresolved)},
        };
        WIN32_FILE_ATTRIBUTE_DATA d{};
        if (!p.sourcePath.isEmpty() && Exists(p.sourcePath, &d)) {
            c.insert(QStringLiteral("sourceSize"), SizeOf(d));
            c.insert(QStringLiteral("sourceModified"), QDateTime::fromMSecsSinceEpoch(FileTimeToMsecs(d.ftLastWriteTime)));
        }
        if (kind != u"noRecycleBin" && Exists(destination, &d)) {
            c.insert(QStringLiteral("destinationSize"), SizeOf(d));
            c.insert(QStringLiteral("destinationModified"),
                     QDateTime::fromMSecsSinceEpoch(FileTimeToMsecs(d.ftLastWriteTime)));
        }
        conflicts.push_back(c);
    };

    for (std::size_t i = 0; i < s->items.size(); ++i) {
        PlanItem& p = s->items[i];
        if (s->cancel.load()) {
            break;
        }
        if (p.skip) {
            continue;  // given up on before preparing (the archive could not be made)
        }
        if (FAILED(p.hr)) {
            // Refused before it started (an invalid name).
            p.skip = true;
            errors.push_back(ErrorEntry(p.newName.isEmpty() ? p.source : p.newName, p.hr));
            continue;
        }
        if (p.action != PlanItem::Create) {
            HRESULT hr = E_INVALIDARG;
            if (!p.sourceIdList.isEmpty()) {
                const PCIDLIST_ABSOLUTE list = AsIdList(p.sourceIdList);
                hr = list ? SHCreateItemFromIDList(list, IID_PPV_ARGS(&p.item)) : E_INVALIDARG;
            } else {
                const std::wstring w = p.source.toStdWString();
                hr = SHCreateItemFromParsingName(w.c_str(), nullptr, IID_PPV_ARGS(&p.item));
            }
            if (FAILED(hr)) {
                p.hr = hr;
                p.skip = true;
                errors.push_back(ErrorEntry(p.source, hr));
                continue;
            }
            p.key = KeyOf(p.item.Get());
            by_key.insert(p.key, static_cast<int>(i));
            p.sourcePath = DisplayName(p.item.Get(), SIGDN_FILESYSPATH);
            SFGAOF attrs = 0;
            p.item->GetAttributes(SFGAO_FOLDER | SFGAO_STREAM, &attrs);
            p.isFolder = (attrs & SFGAO_FOLDER) && !(attrs & SFGAO_STREAM);
            if (p.originalName.isEmpty()) {
                p.originalName = p.sourcePath.isEmpty() ? DisplayName(p.item.Get(), SIGDN_PARENTRELATIVEPARSING)
                                                        : LeafName(p.sourcePath);
            }
            if (p.originalFolder.isEmpty()) {
                p.originalFolder = ParentPath(p.sourcePath);
            }
            if (p.restore) {
                // Where it goes back to is what the bin recorded; a folder
                // deleted since is made again, as Explorer's restore does.
                RecycleInfo info;
                HRESULT why = S_OK;
                if (!ReadRecycleInfo(p.sourcePath, info) || info.originalPath.isEmpty()) {
                    why = HRESULT_FROM_WIN32(ERROR_FILE_NOT_FOUND);
                } else {
                    p.destFolder = ParentPath(info.originalPath);
                    p.newName = LeafName(info.originalPath);
                    const std::wstring dest = p.destFolder.toStdWString();
                    const int made = Exists(p.destFolder) ? ERROR_SUCCESS : SHCreateDirectoryExW(nullptr, dest.c_str(), nullptr);
                    if (made != ERROR_SUCCESS && made != ERROR_ALREADY_EXISTS) {
                        why = HRESULT_FROM_WIN32(static_cast<DWORD>(made));
                    }
                }
                if (FAILED(why)) {
                    p.hr = why;
                    p.skip = true;
                    errors.push_back(ErrorEntry(DisplayName(p.item.Get(), SIGDN_NORMALDISPLAY), why));
                    continue;
                }
            }
            if (!p.sourcePath.isEmpty() && p.action != PlanItem::RenameTo) {
                const qint64 before = total_bytes;
                Measure(p.sourcePath, total_bytes, total_items, s->cancel);
                p.bytes = total_bytes - before;
            } else {
                ++total_items;
            }
        } else {
            ++total_items;
        }

        switch (p.action) {
        case PlanItem::CopyTo:
        case PlanItem::MoveTo: {
            const QString name = p.newName.isEmpty() ? p.originalName : p.newName;
            const QString target = JoinPath(p.destFolder, name);
            if (p.newName.isEmpty() && !p.originalFolder.isEmpty() && SameName(p.originalFolder, p.destFolder)) {
                // Into its own folder: a copy becomes "name - Copy", a move
                // is nothing to do.
                if (p.action == PlanItem::CopyTo) {
                    p.renameOnCollision = true;
                } else {
                    p.skip = true;
                    p.done = true;
                }
                break;
            }
            if (p.isFolder && !p.sourcePath.isEmpty()
                && (SameName(p.sourcePath, p.destFolder)
                    || NameKey(p.destFolder).startsWith(NameKey(p.sourcePath) + u'\\'))) {
                p.skip = true;
                p.hr = COPYENGINE_E_DEST_SUBTREE;
                errors.push_back(ErrorEntry(p.sourcePath, p.hr));
                break;
            }
            if (Exists(target)) {
                add_conflict(p, QStringLiteral("exists"), target,
                             {QStringLiteral("Replace"), QStringLiteral("KeepBoth"), QStringLiteral("Skip")});
            }
            break;
        }
        case PlanItem::Remove:
            if (p.undoDelete) {
                // Undoing a copy or a new item: delete outright only what is
                // exactly as it was made; anything touched since goes to the
                // Recycle Bin, so undo never destroys work.
                WIN32_FILE_ATTRIBUTE_DATA d{};
                bool unchanged = false;
                if (Exists(p.sourcePath, &d)) {
                    if (p.expectFolder) {
                        unchanged = IsEmptyFolder(p.sourcePath);
                    } else {
                        unchanged = SizeOf(d) == p.expectSize
                            && FileTimeToMsecs(d.ftLastWriteTime) == p.expectModified;
                    }
                }
                p.recycle = !unchanged;
            }
            if (p.recycle && !WouldRecycle(p.sourcePath, p.bytes)) {
                // Removal is never permanent. Ordinary deletes go through
                // sexton::core (which falls back to .sexton-trash); this path
                // only serves undo, and it keeps the item rather than ask.
                p.skip = true;
                p.hr = HRESULT_FROM_WIN32(ERROR_NOT_SUPPORTED);
                errors.push_back(ErrorEntry(p.sourcePath, p.hr));
            }
            break;
        case PlanItem::RenameTo: {
            const QString target = JoinPath(p.originalFolder, p.newName);
            // A change of case only is the same file, not a conflict.
            if (!SameName(p.originalName, p.newName) && Exists(target)) {
                add_conflict(p, QStringLiteral("nameTaken"), target, {QStringLiteral("KeepBoth"), QStringLiteral("Skip")});
            }
            break;
        }
        case PlanItem::Create:
            p.renameOnCollision = true;
            break;
        }
    }
    return conflicts;
}

bool OperationRunner::waitForDecisions(int conflicts)
{
    std::unique_lock lock(s->mutex);
    s->decisions.assign(static_cast<std::size_t>(conflicts), FileOperation::Unresolved);
    lock.unlock();
    PostToGui(guard, [g = guard]() { static_cast<FileOperation*>(g.data())->setState(FileOperation::WaitingForDecision); });
    lock.lock();
    s->cv.wait(lock, [this] {
        if (s->cancel.load()) {
            return true;
        }
        for (auto d : s->decisions) {
            if (d == FileOperation::Unresolved) {
                return false;
            }
        }
        return true;
    });
    if (s->cancel.load()) {
        return false;
    }
    for (auto& p : s->items) {
        if (p.conflict < 0) {
            continue;
        }
        switch (s->decisions[static_cast<std::size_t>(p.conflict)]) {
        case FileOperation::Skip:
        case FileOperation::Unresolved:
            p.skip = true;
            p.done = true;
            break;
        case FileOperation::Replace:
            break;  // FOF_NOCONFIRMATION replaces
        case FileOperation::KeepBoth:
            if (p.action == PlanItem::RenameTo) {
                p.newName = UniqueName(p.originalFolder, p.newName, p.isFolder);
            } else {
                p.renameOnCollision = true;
            }
            break;
        case FileOperation::DeletePermanently:
            p.recycle = false;
            break;
        }
    }
    return true;
}

HRESULT OperationRunner::runGroup(const std::vector<std::size_t>& indices, bool rename_on_collision, bool recycle)
{
    ComPtr<IFileOperation> op;
    HRESULT hr = CoCreateInstance(CLSID_FileOperation, nullptr, CLSCTX_ALL, IID_PPV_ARGS(&op));
    if (FAILED(hr)) {
        return hr;
    }
    // FOF_NO_UI: no progress window, no confirmations, no error boxes. Name
    // conflicts were settled before this ran, so "yes to all" replaces
    // exactly what the user chose to replace.
    DWORD flags = FOF_NO_UI;
    if (rename_on_collision) {
        flags |= FOF_RENAMEONCOLLISION;
    }
    if (recycle) {
        flags |= FOF_ALLOWUNDO | FOFX_RECYCLEONDELETE;
    }
    op->SetOperationFlags(flags);
    ProgressSink sink(*this);
    DWORD cookie = 0;
    op->Advise(&sink, &cookie);

    // A std::map, not a QHash: ComPtr overloads unary &, and Qt's
    // containers take the address of their values, which releases them.
    std::map<std::wstring, ComPtr<IShellItem>> folders;
    HRESULT folder_hr = S_OK;
    auto folder_item = [&folders, &folder_hr](const QString& path) -> IShellItem* {
        const std::wstring w = path.toStdWString();
        auto it = folders.find(w);
        if (it == folders.end()) {
            ComPtr<IShellItem> item;
            folder_hr = SHCreateItemFromParsingName(w.c_str(), nullptr, IID_PPV_ARGS(&item));
            it = folders.emplace(w, std::move(item)).first;
        }
        return it->second.Get();
    };

    bool any = false;
    for (std::size_t i : indices) {
        PlanItem& p = s->items[i];
        const std::wstring name = p.newName.toStdWString();
        const wchar_t* new_name = p.newName.isEmpty() ? nullptr : name.c_str();
        HRESULT queued = S_OK;
        switch (p.action) {
        case PlanItem::CopyTo:
        case PlanItem::MoveTo: {
            IShellItem* dest = folder_item(p.destFolder);
            if (!dest) {
                queued = FAILED(folder_hr) ? folder_hr : E_FAIL;
                break;
            }
            queued = p.action == PlanItem::CopyTo ? op->CopyItem(p.item.Get(), dest, new_name, nullptr)
                                                  : op->MoveItem(p.item.Get(), dest, new_name, nullptr);
            break;
        }
        case PlanItem::Remove:
            queued = op->DeleteItem(p.item.Get(), nullptr);
            break;
        case PlanItem::RenameTo:
            queued = op->RenameItem(p.item.Get(), name.c_str(), nullptr);
            break;
        case PlanItem::Create: {
            IShellItem* dest = folder_item(p.destFolder);
            if (!dest) {
                queued = FAILED(folder_hr) ? folder_hr : E_FAIL;
                break;
            }
            queued = op->NewItem(dest, p.folder ? FILE_ATTRIBUTE_DIRECTORY : FILE_ATTRIBUTE_NORMAL, name.c_str(),
                                 nullptr, nullptr);
            break;
        }
        }
        if (FAILED(queued)) {
            p.hr = queued;
            errors.push_back(ErrorEntry(p.sourcePath.isEmpty() ? JoinPath(p.destFolder, p.newName) : p.sourcePath, queued));
        } else {
            any = true;
        }
    }
    if (any) {
        hr = op->PerformOperations();
    }
    op->Unadvise(cookie);
    return hr;
}

std::shared_ptr<UndoRecord> OperationRunner::undoRecord() const
{
    auto record = std::make_shared<UndoRecord>();
    record->kind = s->kind;
    if (s->kind == FileOperation::Compress) {
        // Taking back a compress removes the archive it made, on the same
        // terms as any made file: outright only if untouched since.
        WIN32_FILE_ATTRIBUTE_DATA d{};
        if (s->zipPath.isEmpty() || !Exists(s->zipPath, &d)) {
            return nullptr;
        }
        UndoStep step;
        step.action = UndoStep::DeleteCreated;
        step.path = s->zipPath;
        step.size = SizeOf(d);
        step.modified = FileTimeToMsecs(d.ftLastWriteTime);
        record->steps.push_back(std::move(step));
        record->text = QStringLiteral("Undo compress");
        return record;
    }
    for (const auto& p : s->items) {
        if (!p.done || p.skip || FAILED(p.hr)) {
            continue;
        }
        UndoStep step;
        switch (s->kind) {
        case FileOperation::Copy:
        case FileOperation::Extract:
        case FileOperation::Link:
        case FileOperation::NewFolder:
        case FileOperation::NewFile: {
            if (p.resultPath.isEmpty()) {
                continue;
            }
            step.action = UndoStep::DeleteCreated;
            step.path = p.resultPath;
            WIN32_FILE_ATTRIBUTE_DATA d{};
            if (Exists(p.resultPath, &d)) {
                step.isFolder = (d.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) != 0;
                step.size = SizeOf(d);
                step.modified = FileTimeToMsecs(d.ftLastWriteTime);
            }
            break;
        }
        case FileOperation::Move:
            if (p.resultPath.isEmpty() || p.originalFolder.isEmpty()) {
                continue;
            }
            step.action = UndoStep::MoveBack;
            step.path = p.resultPath;
            step.folder = p.originalFolder;
            step.name = p.originalName;
            break;
        case FileOperation::Recycle:
            if (p.resultIdList.isEmpty() || p.originalFolder.isEmpty()) {
                continue;  // deleted outright after all
            }
            step.action = UndoStep::Restore;
            step.idList = p.resultIdList;
            step.folder = p.originalFolder;
            step.name = p.originalName;
            break;
        case FileOperation::Rename:
            if (p.resultPath.isEmpty()) {
                continue;
            }
            step.action = UndoStep::RenameBack;
            step.path = p.resultPath;
            step.name = p.originalName;
            break;
        case FileOperation::Delete:
        case FileOperation::Undo:
        case FileOperation::Restore:
        case FileOperation::Compress:
            return nullptr;
        }
        record->steps.push_back(std::move(step));
    }
    if (record->steps.empty()) {
        return nullptr;
    }
    switch (s->kind) {
    case FileOperation::Copy:
        record->text = QStringLiteral("Undo copy");
        break;
    case FileOperation::Link:
        record->text = QStringLiteral("Undo shortcut");
        break;
    case FileOperation::Extract:
        record->text = QStringLiteral("Undo extract");
        break;
    case FileOperation::Move:
        record->text = QStringLiteral("Undo move");
        break;
    case FileOperation::Recycle:
        record->text = QStringLiteral("Undo delete");
        break;
    case FileOperation::Rename:
        record->text = QStringLiteral("Undo rename");
        break;
    case FileOperation::NewFolder:
        record->text = QStringLiteral("Undo new folder");
        break;
    case FileOperation::NewFile:
        record->text = QStringLiteral("Undo new file");
        break;
    default:
        break;
    }
    return record;
}

void OperationRunner::run()
{
    sexton::ComScope com;
    FileOperation::State final_state = FileOperation::Finished;
    std::shared_ptr<UndoRecord> undo;
    QStringList results;
    QStringList results_override;

    if (!s->expandFrom.isEmpty()) {
        expandArchive();
    }
    QVariantList conflicts;
    if (s->makeZip) {
        runCompress();
    } else if (!s->linkFolder.isEmpty()) {
        runLinks();
    } else {
        conflicts = prepare();
        const qint64 bytes = total_bytes;
        const int items = total_items;
        PostToGui(guard, [g = guard, bytes, items]() { static_cast<FileOperation*>(g.data())->onPrepared(bytes, items); });
    }
    bool go = !s->cancel.load() && !s->makeZip && s->linkFolder.isEmpty();
    if (s->makeZip && !s->zipPath.isEmpty()) {
        results_override = {s->zipPath};
    }
    if (go && !conflicts.isEmpty()) {
        PostToGui(guard, [g = guard, conflicts]() { static_cast<FileOperation*>(g.data())->onConflicts(conflicts); });
        go = waitForDecisions(static_cast<int>(conflicts.size()));
    }
    if (go) {
        PostToGui(guard, [g = guard]() { static_cast<FileOperation*>(g.data())->setState(FileOperation::Running); });
        // One IFileOperation per combination of flags the items need; each
        // group keeps request order.
        for (int group = 0; group < 4 && !s->cancel.load(); ++group) {
            const bool rename = (group & 1) != 0;
            const bool recycle = (group & 2) != 0;
            std::vector<std::size_t> indices;
            for (std::size_t i = 0; i < s->items.size(); ++i) {
                const PlanItem& p = s->items[i];
                if (p.skip || FAILED(p.hr) || p.renameOnCollision != rename
                    || (p.action == PlanItem::Remove ? p.recycle : false) != recycle) {
                    continue;
                }
                indices.push_back(i);
            }
            if (indices.empty()) {
                continue;
            }
            const HRESULT hr = runGroup(indices, rename, recycle);
            if (FAILED(hr) && !IsCancelled(hr) && errors.isEmpty()) {
                errors.push_back(ErrorEntry(QString(), hr));
            }
        }
        // Restored or deleted out of the Recycle Bin by acting on the $R
        // file: its $I twin, which holds the original name and date, goes
        // with it once the $R file is gone.
        for (const auto& p : s->items) {
            if (p.done && !p.sourceIdList.isEmpty() && !p.sourcePath.isEmpty() && !Exists(p.sourcePath)) {
                const QString info = RecycleInfoPath(p.sourcePath);
                if (!info.isEmpty()) {
                    const std::wstring w = info.toStdWString();
                    DeleteFileW(w.c_str());
                }
            }
        }
        if (s->kind == FileOperation::Extract) {
            results_override = {s->extractTo};
        }
    }
    int succeeded = 0;
    for (const auto& p : s->items) {
        if (p.done && !p.skip && SUCCEEDED(p.hr)) {
            ++succeeded;
            results.push_back(!p.resultPath.isEmpty() ? p.resultPath : p.sourcePath);
        }
    }
    if (!results_override.isEmpty() && succeeded > 0) {
        results = results_override;
    }
    if (s->cancel.load()) {
        final_state = FileOperation::Cancelled;
    } else if (!errors.isEmpty() && succeeded == 0) {
        final_state = FileOperation::Failed;
    }
    undo = undoRecord();
    // Shell items belong to this thread's apartment, which ends with this
    // function; the plan itself may outlive it on the GUI thread.
    for (auto& p : s->items) {
        p.item.Reset();
    }
    postProgress(true);
    PostToGui(guard, [g = guard, final_state, errs = errors, results, undo]() {
        static_cast<FileOperation*>(g.data())->onFinished(final_state, errs, results, undo);
    });
}

// ---------------------------------------------------------------------------
// FileOperation
// ---------------------------------------------------------------------------

FileOperation::FileOperation(int id, Kind kind, QString title, QObject* parent)
    : QObject(parent), id_(id), kind_(kind), title_(std::move(title))
{
}

FileOperation::~FileOperation()
{
    if (shared_) {
        shared_->cancel.store(true);
        shared_->cv.notify_all();
    }
    if (thread_.joinable()) {
        thread_.join();
    }
}

void FileOperation::start(std::shared_ptr<OperationShared> shared)
{
    shared_ = std::move(shared);
    const QPointer<QObject> guard(this);
    thread_ = std::thread([shared = shared_, guard]() {
        OperationRunner runner{shared, guard, {}, {}};
        runner.run();
    });
}

double FileOperation::progress() const
{
    if (state_ == Finished) {
        return 1.0;
    }
    if (total_bytes_ > 0) {
        return std::clamp(static_cast<double>(done_bytes_) / static_cast<double>(total_bytes_), 0.0, 1.0);
    }
    if (total_items_ > 0) {
        return std::clamp(static_cast<double>(done_items_) / total_items_, 0.0, 1.0);
    }
    return -1.0;
}

void FileOperation::cancel()
{
    if (isDone() || !shared_) {
        return;
    }
    shared_->cancel.store(true);
    shared_->cv.notify_all();
}

void FileOperation::resolve(int conflict, Resolution resolution)
{
    if (!shared_ || conflict < 0 || conflict >= conflicts_.size() || resolution == Unresolved) {
        return;
    }
    {
        std::lock_guard lock(shared_->mutex);
        if (static_cast<std::size_t>(conflict) < shared_->decisions.size()) {
            shared_->decisions[static_cast<std::size_t>(conflict)] = resolution;
        }
    }
    QVariantMap c = conflicts_[conflict].toMap();
    c.insert(QStringLiteral("resolution"), static_cast<int>(resolution));
    conflicts_[conflict] = c;
    Q_EMIT conflictsChanged();
    shared_->cv.notify_all();
}

void FileOperation::resolveAll(Resolution resolution)
{
    if (!shared_ || resolution == Unresolved) {
        return;
    }
    {
        std::lock_guard lock(shared_->mutex);
        for (auto& d : shared_->decisions) {
            if (d == Unresolved) {
                d = resolution;
            }
        }
    }
    for (qsizetype i = 0; i < conflicts_.size(); ++i) {
        QVariantMap c = conflicts_[i].toMap();
        if (c.value(QStringLiteral("resolution")).toInt() == Unresolved) {
            c.insert(QStringLiteral("resolution"), static_cast<int>(resolution));
            conflicts_[i] = c;
        }
    }
    Q_EMIT conflictsChanged();
    shared_->cv.notify_all();
}

void FileOperation::setState(State s)
{
    if (state_ != s && !isDone()) {
        state_ = s;
        Q_EMIT stateChanged();
    }
}

void FileOperation::onPrepared(qint64 bytes, int items)
{
    total_bytes_ = bytes;
    total_items_ = items;
    Q_EMIT progressChanged();
}

void FileOperation::onProgress(qint64 bytes, int items, const QString& current)
{
    done_bytes_ = bytes;
    done_items_ = items;
    current_ = current;
    Q_EMIT progressChanged();
}

void FileOperation::onConflicts(const QVariantList& conflicts)
{
    conflicts_ = conflicts;
    Q_EMIT conflictsChanged();
}

void FileOperation::onFinished(State state, const QVariantList& errors, const QStringList& results,
                               std::shared_ptr<UndoRecord> undo)
{
    errors_ = errors;
    results_ = results;
    if (!errors_.isEmpty()) {
        Q_EMIT errorsChanged();
    }
    if (state == Finished) {
        done_bytes_ = total_bytes_ > 0 ? total_bytes_ : done_bytes_;
        Q_EMIT progressChanged();
    }
    state_ = state;
    Q_EMIT stateChanged();
    if (auto* ops = qobject_cast<FileOperations*>(parent())) {
        ops->finished(this, std::move(undo));
    }
    Q_EMIT finished(state == Finished);
}

// ---------------------------------------------------------------------------
// FileOperations
// ---------------------------------------------------------------------------

FileOperations::FileOperations(QObject* parent) : QObject(parent) {}

FileOperations::~FileOperations()
{
    // Children (the operations) cancel and join their threads as they go.
}

FileOperations* FileOperations::instance()
{
    static FileOperations* ops = new FileOperations(nullptr);
    return ops;
}

FileOperations* FileOperations::create(QQmlEngine*, QJSEngine*)
{
    FileOperations* ops = instance();
    QJSEngine::setObjectOwnership(ops, QJSEngine::CppOwnership);
    return ops;
}

QList<FileOperation*> FileOperations::active() const
{
    QList<FileOperation*> out;
    for (const auto& p : active_) {
        if (p) {
            out.push_back(p.data());
        }
    }
    return out;
}

QString FileOperations::undoText() const
{
    return undo_.empty() ? QString() : undo_.back()->text;
}

FileOperation* FileOperations::launch(int kind, const QString& title, std::shared_ptr<OperationShared> shared)
{
    auto* op = new FileOperation(next_id_++, static_cast<FileOperation::Kind>(kind), title, this);
    QJSEngine::setObjectOwnership(op, QJSEngine::CppOwnership);
    shared->kind = op->kind();
    active_.push_back(op);
    Q_EMIT activeChanged();
    op->start(std::move(shared));
    return op;
}

void FileOperations::finished(FileOperation* op, std::shared_ptr<UndoRecord> undo)
{
    active_.removeAll(QPointer<FileOperation>(op));
    recent_.push_back(op);
    while (recent_.size() > kMaxRecent) {
        if (FileOperation* old = recent_.takeFirst()) {
            old->deleteLater();
        }
    }
    if (undo && !undo->steps.empty()) {
        undo_.push_back(std::move(undo));
        if (undo_.size() > static_cast<std::size_t>(kMaxUndo)) {
            undo_.erase(undo_.begin());
        }
        Q_EMIT undoChanged();
    }
    Q_EMIT activeChanged();
    Q_EMIT operationFinished(op);
}

namespace {

// A parsing path, or an "ossid:" item id for an item a path cannot name
// exactly (one in the Recycle Bin).
void SetSource(PlanItem& p, const QString& source)
{
    p.sourceIdList = IdListFromItemId(source);
    if (p.sourceIdList.isEmpty()) {
        p.source = source;
    }
}

QString Items(int n)
{
    return n == 1 ? QStringLiteral("1 item") : QStringLiteral("%1 items").arg(n);
}

}  // namespace

FileOperation* FileOperations::copy(const QStringList& sources, const QString& destination)
{
    auto shared = std::make_shared<OperationShared>();
    for (const QString& s : sources) {
        PlanItem p;
        p.action = PlanItem::CopyTo;
        SetSource(p, s);
        p.destFolder = destination;
        shared->items.push_back(std::move(p));
    }
    return launch(FileOperation::Copy,
                  QStringLiteral("Copying %1 to %2").arg(Items(static_cast<int>(sources.size())), LeafName(destination)),
                  std::move(shared));
}

FileOperation* FileOperations::move(const QStringList& sources, const QString& destination)
{
    auto shared = std::make_shared<OperationShared>();
    for (const QString& s : sources) {
        PlanItem p;
        p.action = PlanItem::MoveTo;
        SetSource(p, s);
        p.destFolder = destination;
        shared->items.push_back(std::move(p));
    }
    return launch(FileOperation::Move,
                  QStringLiteral("Moving %1 to %2").arg(Items(static_cast<int>(sources.size())), LeafName(destination)),
                  std::move(shared));
}

FileOperation* FileOperations::recycle(const QStringList& paths)
{
    auto shared = std::make_shared<OperationShared>();
    for (const QString& s : paths) {
        PlanItem p;
        p.action = PlanItem::Remove;
        SetSource(p, s);
        p.recycle = true;
        shared->items.push_back(std::move(p));
    }
    return launch(FileOperation::Recycle, QStringLiteral("Deleting %1").arg(Items(static_cast<int>(paths.size()))),
                  std::move(shared));
}

FileOperation* FileOperations::deletePermanently(const QStringList& paths)
{
    auto shared = std::make_shared<OperationShared>();
    for (const QString& s : paths) {
        PlanItem p;
        p.action = PlanItem::Remove;
        SetSource(p, s);
        p.recycle = false;
        shared->items.push_back(std::move(p));
    }
    return launch(FileOperation::Delete,
                  QStringLiteral("Permanently deleting %1").arg(Items(static_cast<int>(paths.size()))),
                  std::move(shared));
}

FileOperation* FileOperations::restore(const QStringList& items)
{
    auto shared = std::make_shared<OperationShared>();
    for (const QString& s : items) {
        PlanItem p;
        p.action = PlanItem::MoveTo;
        p.restore = true;
        SetSource(p, s);
        shared->items.push_back(std::move(p));
    }
    return launch(FileOperation::Restore, QStringLiteral("Restoring %1").arg(Items(static_cast<int>(items.size()))),
                  std::move(shared));
}

FileOperation* FileOperations::extract(const QString& zip, const QString& destination)
{
    auto shared = std::make_shared<OperationShared>();
    shared->expandFrom = zip;
    shared->extractTo = destination;
    return launch(FileOperation::Extract,
                  QStringLiteral("Extracting %1 to %2").arg(LeafName(zip), LeafName(destination)), std::move(shared));
}

FileOperation* FileOperations::compress(const QStringList& sources)
{
    auto shared = std::make_shared<OperationShared>();
    shared->makeZip = true;
    for (const QString& s : sources) {
        PlanItem p;
        p.action = PlanItem::CopyTo;
        SetSource(p, s);
        shared->items.push_back(std::move(p));
    }
    return launch(FileOperation::Compress, QStringLiteral("Compressing %1").arg(Items(static_cast<int>(sources.size()))),
                  std::move(shared));
}

FileOperation* FileOperations::createShortcuts(const QStringList& sources, const QString& folder)
{
    auto shared = std::make_shared<OperationShared>();
    shared->linkFolder = folder;
    for (const QString& s : sources) {
        PlanItem p;
        p.action = PlanItem::Create;
        p.source = s;
        shared->items.push_back(std::move(p));
    }
    return launch(FileOperation::Link,
                  QStringLiteral("Creating %1").arg(sources.size() == 1 ? QStringLiteral("a shortcut")
                                                                         : QStringLiteral("%1 shortcuts").arg(sources.size())),
                  std::move(shared));
}

FileOperation* FileOperations::rename(const QString& path, const QString& newName)
{
    auto shared = std::make_shared<OperationShared>();
    PlanItem p;
    p.action = PlanItem::RenameTo;
    p.source = path;
    p.newName = newName;
    const QString why = validateName(newName);
    if (!why.isEmpty()) {
        p.hr = HRESULT_FROM_WIN32(ERROR_INVALID_NAME);
    }
    shared->items.push_back(std::move(p));
    return launch(FileOperation::Rename, QStringLiteral("Renaming %1").arg(LeafName(path)), std::move(shared));
}

FileOperation* FileOperations::newFolder(const QString& folder, const QString& name)
{
    auto shared = std::make_shared<OperationShared>();
    PlanItem p;
    p.action = PlanItem::Create;
    p.destFolder = folder;
    p.folder = true;
    p.newName = name.isEmpty() ? QStringLiteral("New folder") : name;
    if (!validateName(p.newName).isEmpty()) {
        p.hr = HRESULT_FROM_WIN32(ERROR_INVALID_NAME);
    }
    shared->items.push_back(std::move(p));
    return launch(FileOperation::NewFolder, QStringLiteral("Creating a folder"), std::move(shared));
}

FileOperation* FileOperations::newFile(const QString& folder, const QString& name)
{
    auto shared = std::make_shared<OperationShared>();
    PlanItem p;
    p.action = PlanItem::Create;
    p.destFolder = folder;
    p.folder = false;
    p.newName = name.isEmpty() ? QStringLiteral("New Text Document.txt") : name;
    if (!validateName(p.newName).isEmpty()) {
        p.hr = HRESULT_FROM_WIN32(ERROR_INVALID_NAME);
    }
    shared->items.push_back(std::move(p));
    return launch(FileOperation::NewFile, QStringLiteral("Creating a file"), std::move(shared));
}

FileOperation* FileOperations::undo()
{
    if (undo_.empty()) {
        return nullptr;
    }
    const std::shared_ptr<UndoRecord> record = undo_.back();
    undo_.pop_back();
    Q_EMIT undoChanged();
    auto shared = std::make_shared<OperationShared>();
    for (const UndoStep& step : record->steps) {
        PlanItem p;
        switch (step.action) {
        case UndoStep::MoveBack:
            p.action = PlanItem::MoveTo;
            p.source = step.path;
            p.destFolder = step.folder;
            p.newName = SameName(LeafName(step.path), step.name) ? QString() : step.name;
            break;
        case UndoStep::RenameBack:
            p.action = PlanItem::RenameTo;
            p.source = step.path;
            p.newName = step.name;
            break;
        case UndoStep::DeleteCreated:
            p.action = PlanItem::Remove;
            p.source = step.path;
            p.undoDelete = true;
            p.expectSize = step.size;
            p.expectModified = step.modified;
            p.expectFolder = step.isFolder;
            break;
        case UndoStep::Restore:
            p.action = PlanItem::MoveTo;
            p.sourceIdList = step.idList;
            p.destFolder = step.folder;
            p.newName = step.name;
            break;
        }
        shared->items.push_back(std::move(p));
    }
    return launch(FileOperation::Undo, record->text, std::move(shared));
}

QString FileOperations::validateName(const QString& name)
{
    if (name.trimmed().isEmpty()) {
        return QStringLiteral("A name can't be empty.");
    }
    for (QChar c : name) {
        if (c.unicode() < 32 || QStringLiteral("\\/:*?\"<>|").contains(c)) {
            return QStringLiteral("A name can't contain any of these characters: \\ / : * ? \" < > |");
        }
    }
    if (name.endsWith(u'.') || name.endsWith(u' ')) {
        return QStringLiteral("A name can't end with a space or a period.");
    }
    if (name.size() > 255) {
        return QStringLiteral("That name is too long.");
    }
    const QString base = name.section(u'.', 0, 0).trimmed().toUpper();
    static const QStringList kReserved = [] {
        QStringList r{QStringLiteral("CON"), QStringLiteral("PRN"), QStringLiteral("AUX"), QStringLiteral("NUL")};
        for (int i = 1; i <= 9; ++i) {
            r << QStringLiteral("COM%1").arg(i) << QStringLiteral("LPT%1").arg(i);
        }
        return r;
    }();
    if (kReserved.contains(base)) {
        return QStringLiteral("“%1” is reserved by Windows.").arg(name.section(u'.', 0, 0));
    }
    return {};
}

}  // namespace sexton::files
