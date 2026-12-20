// SPDX-License-Identifier: GPL-3.0-or-later
#include "places_model.h"

#include "com_util.h"
#include "dir_watcher.h"
#include "gui_post.h"
#include "image_provider.h"
#include "shell_namespace.h"

#include "app/worker.h"

#include <QCoreApplication>
#include <QQmlEngine>
#include <QTimer>

#include <windows.h>

#include <knownfolders.h>
#include <propsys.h>
#include <sddl.h>
#include <shlobj.h>
#include <wrl/client.h>

#include <algorithm>
#include <memory>

using Microsoft::WRL::ComPtr;

namespace sexton::files {

namespace {

constexpr wchar_t kSyncRoots[] = L"SOFTWARE\\Microsoft\\Windows\\CurrentVersion\\Explorer\\SyncRootManager";

QString UserSid()
{
    HANDLE token = nullptr;
    if (!OpenProcessToken(GetCurrentProcess(), TOKEN_QUERY, &token)) {
        return {};
    }
    QString out;
    DWORD size = 0;
    GetTokenInformation(token, TokenUser, nullptr, 0, &size);
    std::vector<BYTE> buffer(size);
    if (size && GetTokenInformation(token, TokenUser, buffer.data(), size, &size)) {
        LPWSTR s = nullptr;
        if (ConvertSidToStringSidW(reinterpret_cast<TOKEN_USER*>(buffer.data())->User.Sid, &s)) {
            out = QString::fromWCharArray(s);
            LocalFree(s);
        }
    }
    CloseHandle(token);
    return out;
}

// Every folder a cloud files provider registered for this user.
QStringList SyncRootPaths()
{
    QStringList out;
    const QString sid = UserSid();
    HKEY root = nullptr;
    if (sid.isEmpty() || RegOpenKeyExW(HKEY_LOCAL_MACHINE, kSyncRoots, 0, KEY_READ, &root) != ERROR_SUCCESS) {
        return out;
    }
    const std::wstring value = sid.toStdWString();
    for (DWORD i = 0;; ++i) {
        wchar_t name[512] = {};
        DWORD n = static_cast<DWORD>(std::size(name));
        if (RegEnumKeyExW(root, i, name, &n, nullptr, nullptr, nullptr, nullptr) != ERROR_SUCCESS) {
            break;
        }
        const std::wstring sub = std::wstring(name) + L"\\UserSyncRoots";
        wchar_t path[MAX_PATH * 2] = {};
        DWORD size = sizeof(path) - sizeof(wchar_t);
        if (RegGetValueW(root, sub.c_str(), value.c_str(), RRF_RT_REG_SZ, nullptr, path, &size) == ERROR_SUCCESS) {
            const QString p = QString::fromWCharArray(path);
            if (!p.isEmpty() && !out.contains(p, Qt::CaseInsensitive)) {
                out.push_back(p);
            }
        }
    }
    RegCloseKey(root);
    return out;
}

QString KnownFolderPath(REFKNOWNFOLDERID id)
{
    PWSTR raw = nullptr;
    if (FAILED(SHGetKnownFolderPath(id, KF_FLAG_DEFAULT, nullptr, &raw))) {
        CoTaskMemFree(raw);
        return {};
    }
    return TakeCoString(raw);
}

QString DriveTypeName(UINT type)
{
    switch (type) {
    case DRIVE_FIXED:
        return QStringLiteral("fixed");
    case DRIVE_REMOVABLE:
        return QStringLiteral("removable");
    case DRIVE_REMOTE:
        return QStringLiteral("network");
    case DRIVE_CDROM:
        return QStringLiteral("optical");
    case DRIVE_RAMDISK:
        return QStringLiteral("ram");
    default:
        return QStringLiteral("unknown");
    }
}

// Every live model, GUI thread only.
std::vector<PlacesModel*>& Models()
{
    static std::vector<PlacesModel*> models;
    return models;
}

// The file behind the pinned list (the Quick access jump list), in the
// folder of automatic jump lists. That folder changes whenever any program's
// recent items do, so only this name counts.
constexpr wchar_t kPinnedListFile[] = L"f01b4d95cf55d32a.automaticDestinations-ms";

void WatchPinnedList()
{
    static std::unique_ptr<DirWatcher> watcher;
    static QTimer* debounce = nullptr;
    if (watcher) {
        return;
    }
    const QString folder = KnownFolderPath(FOLDERID_Recent);
    if (folder.isEmpty()) {
        return;
    }
    debounce = new QTimer(QCoreApplication::instance());
    debounce->setSingleShot(true);
    debounce->setInterval(400);
    QObject::connect(debounce, &QTimer::timeout, [] { PlacesModel::refreshAll(); });
    const QString file = QString::fromWCharArray(kPinnedListFile);
    const QPointer<QObject> guard(debounce);
    watcher = std::make_unique<DirWatcher>(
        JoinPath(folder, QStringLiteral("AutomaticDestinations")), [guard, file](std::vector<DirWatcher::Change>&& changes) {
            const bool ours = std::any_of(changes.begin(), changes.end(), [&file](const DirWatcher::Change& c) {
                return c.kind == DirWatcher::Change::Overflow || SameName(c.name, file);
            });
            if (ours) {
                PostToGui(guard, [guard]() { static_cast<QTimer*>(guard.data())->start(); });
            }
        });
}

}  // namespace

PlacesModel::PlacesModel(QObject* parent) : QAbstractListModel(parent)
{
    Models().push_back(this);
    WatchPinnedList();
    refresh();
}

PlacesModel::~PlacesModel()
{
    auto& models = Models();
    models.erase(std::remove(models.begin(), models.end(), this), models.end());
}

void PlacesModel::refreshAll()
{
    for (PlacesModel* m : Models()) {
        m->refresh();
    }
}

bool PlacesModel::PinnedFolders(QStringList& out, std::vector<Location>* locations)
{
    ComPtr<IShellItem> quick;
    const std::wstring name = QString::fromUtf16(shell::kQuickAccess).prepend(QStringLiteral("shell:")).toStdWString();
    if (FAILED(SHCreateItemFromParsingName(name.c_str(), nullptr, IID_PPV_ARGS(&quick)))) {
        return false;
    }
    // Not in propkey.h; the name is what Explorer's own column uses.
    PROPERTYKEY pinned_key{};
    if (FAILED(PSGetPropertyKeyFromName(L"System.Home.IsPinned", &pinned_key))) {
        return false;
    }
    ComPtr<IEnumShellItems> items;
    if (FAILED(quick->BindToHandler(nullptr, BHID_EnumItems, IID_PPV_ARGS(&items))) || !items) {
        return false;
    }
    for (;;) {
        ComPtr<IShellItem> item;
        ULONG fetched = 0;
        if (items->Next(1, &item, &fetched) != S_OK || fetched == 0) {
            break;
        }
        ComPtr<IShellItem2> item2;
        BOOL pinned = FALSE;
        if (FAILED(item.As(&item2)) || FAILED(item2->GetBool(pinned_key, &pinned)) || !pinned) {
            continue;  // frequent folders share the list; only pinned ones are places
        }
        // The entries are the Quick access folder's own items standing for
        // the folders; the parsing name is the folder itself.
        const QString parsing = DisplayName(item.Get(), SIGDN_DESKTOPABSOLUTEPARSING);
        if (parsing.isEmpty()) {
            continue;
        }
        out.push_back(parsing);
        if (locations) {
            Location l = shell::FromParsingName(parsing);
            locations->push_back(l.valid() ? std::move(l) : shell::FromItem(item.Get()));
        }
    }
    return true;
}

void PlacesModel::classBegin()
{
    InstallImageProvider(qmlEngine(this));
}

std::vector<PlacesModel::Place> PlacesModel::Read()
{
    std::vector<Place> out;
    auto add = [&out](Location l, const char* group) {
        if (l.valid()) {
            Place p;
            p.location = std::move(l);
            p.group = QString::fromLatin1(group);
            out.push_back(std::move(p));
        }
    };

    add(shell::Home(), "quick");
    QStringList pinned;
    std::vector<Location> pinned_locations;
    if (PinnedFolders(pinned, &pinned_locations)) {
        for (Location& l : pinned_locations) {
            Place place;
            place.location = std::move(l);
            if (place.location.valid()) {
                place.group = QStringLiteral("quick");
                place.pinned = true;
                out.push_back(std::move(place));
            }
        }
    } else {
        // Desktop by its path: its known folder ID list is the namespace
        // root, which lists This PC and the rest besides the desktop's files.
        add(shell::FromParsingName(KnownFolderPath(FOLDERID_Desktop)), "quick");
        for (const KNOWNFOLDERID* id : {&FOLDERID_Downloads, &FOLDERID_Documents, &FOLDERID_Pictures,
                                        &FOLDERID_Music, &FOLDERID_Videos}) {
            add(shell::FromKnownFolder(*id), "quick");
        }
    }

    QStringList clouds;
    const QString onedrive = KnownFolderPath(FOLDERID_SkyDrive);
    if (!onedrive.isEmpty()) {
        clouds.push_back(onedrive);
    }
    for (const QString& p : SyncRootPaths()) {
        if (!clouds.contains(p, Qt::CaseInsensitive)) {
            clouds.push_back(p);
        }
    }
    for (const QString& p : clouds) {
        add(shell::FromParsingName(p), "cloud");
    }

    add(shell::FromParsingName(QString::fromUtf16(shell::kThisPc)), "thispc");
    wchar_t drives[512] = {};
    const DWORD n = GetLogicalDriveStringsW(static_cast<DWORD>(std::size(drives)), drives);
    for (const wchar_t* d = drives; n && *d; d += wcslen(d) + 1) {
        const UINT type = GetDriveTypeW(d);
        if (type == DRIVE_NO_ROOT_DIR) {
            continue;
        }
        Place p;
        p.location = shell::FromParsingName(QString::fromWCharArray(d));
        if (!p.location.valid()) {
            continue;
        }
        p.group = QStringLiteral("thispc");
        p.driveType = DriveTypeName(type);
        ULARGE_INTEGER free_bytes{};
        ULARGE_INTEGER total_bytes{};
        // An empty card reader or optical drive fails here; it is still a drive.
        if (GetDiskFreeSpaceExW(d, &free_bytes, &total_bytes, nullptr)) {
            p.total = static_cast<qint64>(total_bytes.QuadPart);
            p.free = static_cast<qint64>(free_bytes.QuadPart);
        }
        out.push_back(std::move(p));
    }

    const Location libraries = shell::FromParsingName(QString::fromUtf16(shell::kLibraries));
    if (libraries.valid()) {
        for (Location& l : shell::ChildFolders(libraries, sexton::CancelToken(), false)) {
            add(std::move(l), "libraries");
        }
    }
    add(shell::FromParsingName(QString::fromUtf16(shell::kNetwork)), "network");
    add(shell::FromParsingName(QString::fromUtf16(shell::kRecycleBin)), "recyclebin");
    return out;
}

void PlacesModel::refresh()
{
    const quint64 generation = ++generation_;
    if (!loading_) {
        loading_ = true;
        Q_EMIT loadingChanged();
    }
    sexton::RunAsync(this, []() { return Read(); }, [this, generation](std::vector<Place> places) {
        if (generation != generation_) {
            return;
        }
        beginResetModel();
        places_ = std::move(places);
        endResetModel();
        loading_ = false;
        Q_EMIT loadingChanged();
        Q_EMIT countChanged();
    });
}

Location PlacesModel::locationAt(int row) const
{
    if (row < 0 || static_cast<std::size_t>(row) >= places_.size()) {
        return {};
    }
    return places_[static_cast<std::size_t>(row)].location;
}

int PlacesModel::rowCount(const QModelIndex& parent) const
{
    return parent.isValid() ? 0 : static_cast<int>(places_.size());
}

QHash<int, QByteArray> PlacesModel::roleNames() const
{
    return {
        {NameRole, "name"},
        {LocationRole, "location"},
        {GroupRole, "group"},
        {KindRole, "kind"},
        {IconSourceRole, "iconSource"},
        {PathRole, "path"},
        {ParsingNameRole, "parsingName"},
        {TotalBytesRole, "totalBytes"},
        {FreeBytesRole, "freeBytes"},
        {DriveTypeRole, "driveType"},
        {PinnedRole, "pinned"},
    };
}

QVariant PlacesModel::data(const QModelIndex& index, int role) const
{
    if (!index.isValid() || index.row() < 0 || static_cast<std::size_t>(index.row()) >= places_.size()) {
        return {};
    }
    const Place& p = places_[static_cast<std::size_t>(index.row())];
    switch (role) {
    case Qt::DisplayRole:
    case NameRole:
        return p.location.displayName();
    case LocationRole:
        return QVariant::fromValue(p.location);
    case GroupRole:
        return p.group;
    case KindRole:
        return p.location.kind();
    case IconSourceRole:
        return p.location.iconSource();
    case PathRole:
        return p.location.path();
    case ParsingNameRole:
        return p.location.parsingName();
    case TotalBytesRole:
        return static_cast<qlonglong>(p.total);
    case FreeBytesRole:
        return static_cast<qlonglong>(p.free);
    case DriveTypeRole:
        return p.driveType;
    case PinnedRole:
        return p.pinned;
    default:
        return {};
    }
}

}  // namespace sexton::files
