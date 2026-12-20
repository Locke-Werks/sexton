// SPDX-License-Identifier: GPL-3.0-or-later
#include "folder_model.h"

#include "address.h"
#include "com_util.h"
#include "gui_post.h"
#include "image_ids.h"
#include "image_provider.h"
#include "shell_namespace.h"

#include <QDateTime>
#include <QQmlEngine>
#include <QSet>

#include <windows.h>

#include <shlwapi.h>

#include <algorithm>

namespace sexton::files {

namespace {

// Inserting a batch run by run keeps views precise (each row animates in
// place); past this many separate runs one append plus a single sorted
// layout change is far cheaper than hundreds of inserts into a large vector.
constexpr std::size_t kMaxInsertRuns = 32;
// A filter change touching more rows than this is a reset, not a diff.
constexpr std::size_t kMaxFilterRuns = 64;
// Sorting more than this runs on the pool instead of the GUI thread.
constexpr std::size_t kSyncSortLimit = 5000;
// Watcher bursts (an unzip, a build) gather this long before being looked up.
constexpr int kChangeDelayMs = 60;

constexpr wchar_t kAdvancedKey[] = L"Software\\Microsoft\\Windows\\CurrentVersion\\Explorer\\Advanced";

DWORD ExplorerSetting(const wchar_t* name, DWORD fallback)
{
    DWORD value = 0;
    DWORD size = sizeof(value);
    if (RegGetValueW(HKEY_CURRENT_USER, kAdvancedKey, name, RRF_RT_REG_DWORD, nullptr, &value, &size)
        != ERROR_SUCCESS) {
        return fallback;
    }
    return value;
}

bool IsDriveRoot(const QString& path)
{
    return path.size() == 3 && path[1] == u':' && path[2] == u'\\';
}

template <typename T>
int Cmp(T a, T b)
{
    return a < b ? -1 : (b < a ? 1 : 0);
}

// Disk items are told apart by name, which is all the watcher reports.
// Items of a virtual folder by their parsing name: parent-relative names
// there are not unique (This PC's drives and its folder shortcuts can share
// them).
QString ItemKey(const FolderItem& item)
{
    return item.parsingPath.isEmpty() ? NameKey(item.name) : NameKey(item.parsingPath);
}

}  // namespace

FolderModel::FolderModel(QObject* parent) : QAbstractListModel(parent)
{
    // Explorer's own choices for this user, read once: a few HKCU values.
    show_hidden_ = ExplorerSetting(L"Hidden", 2) == 1;
    show_system_ = ExplorerSetting(L"ShowSuperHidden", 0) == 1;
    show_extensions_ = ExplorerSetting(L"HideFileExt", 1) == 0;

    change_timer_.setSingleShot(true);
    change_timer_.setInterval(kChangeDelayMs);
    connect(&change_timer_, &QTimer::timeout, this, &FolderModel::flushChanges);
}

FolderModel::~FolderModel()
{
    cancel_.cancel();
    watcher_.reset();
}

// ---------------------------------------------------------------------------
// QAbstractItemModel
// ---------------------------------------------------------------------------

int FolderModel::rowCount(const QModelIndex& parent) const
{
    return parent.isValid() ? 0 : static_cast<int>(rows_.size());
}

QHash<int, QByteArray> FolderModel::roleNames() const
{
    return {
        {NameRole, "name"},
        {DisplayNameRole, "displayName"},
        {ParsingPathRole, "parsingPath"},
        {PathRole, "path"},
        {TypeRole, "typeText"},
        {SizeRole, "size"},
        {SizeTextRole, "sizeText"},
        {DateModifiedRole, "dateModified"},
        {DateCreatedRole, "dateCreated"},
        {AttributesRole, "attributes"},
        {IsFolderRole, "isFolder"},
        {IsHiddenRole, "isHidden"},
        {IsSystemRole, "isSystem"},
        {IsLinkRole, "isLink"},
        {IsFileSystemRole, "isFileSystem"},
        {ExtensionRole, "extension"},
        {IconSourceRole, "iconSource"},
        {ThumbnailSourceRole, "thumbnailSource"},
        {OriginalLocationRole, "originalLocation"},
        {DateDeletedRole, "dateDeleted"},
    };
}

QString FolderModel::displayOf(const FolderItem& item) const
{
    if (item.is(FolderItem::DisplayIsFinal) || item.isFolder()) {
        return item.displayName;
    }
    if (show_extensions_ && !item.is(FolderItem::NeverShowExtension)) {
        return item.displayName;
    }
    const qsizetype dot = item.displayName.lastIndexOf(u'.');
    // ".gitignore" is all extension; hiding it would leave nothing.
    return dot > 0 ? item.displayName.left(dot) : item.displayName;
}

QVariant FolderModel::data(const QModelIndex& index, int role) const
{
    if (!index.isValid() || index.row() < 0 || static_cast<std::size_t>(index.row()) >= rows_.size()) {
        return {};
    }
    const FolderItem& item = items_[static_cast<std::size_t>(rows_[static_cast<std::size_t>(index.row())])];
    switch (role) {
    case Qt::DisplayRole:
    case DisplayNameRole:
        return displayOf(item);
    case NameRole:
        return item.name;
    case ParsingPathRole:
        return item.fullPath(disk_path_);
    case PathRole:
        return item.is(FolderItem::FileSystem) ? item.fullPath(disk_path_) : QString();
    case TypeRole:
        return item.typeText;
    case SizeRole:
        return static_cast<qlonglong>(item.size);
    case SizeTextRole: {
        if (item.size < 0) {
            return QString();
        }
        wchar_t buffer[64] = {};
        StrFormatKBSizeW(item.size, buffer, static_cast<UINT>(std::size(buffer)));
        return QString::fromWCharArray(buffer);
    }
    case DateModifiedRole:
        return item.modified ? QVariant(QDateTime::fromMSecsSinceEpoch(item.modified)) : QVariant();
    case DateCreatedRole:
        return item.created ? QVariant(QDateTime::fromMSecsSinceEpoch(item.created)) : QVariant();
    case AttributesRole:
        return item.attributes;
    case IsFolderRole:
        return item.isFolder();
    case IsHiddenRole:
        return item.hidden();
    case IsSystemRole:
        return item.system();
    case IsLinkRole:
        return item.is(FolderItem::Link);
    case IsFileSystemRole:
        return item.is(FolderItem::FileSystem);
    case ExtensionRole:
        return item.extension();
    case OriginalLocationRole:
        return item.originalPath.isEmpty() ? QString() : ParentPath(item.originalPath);
    case DateDeletedRole:
        return item.deleted ? QVariant(QDateTime::fromMSecsSinceEpoch(item.deleted)) : QVariant();
    case IconSourceRole:
    case ThumbnailSourceRole: {
        const QString path = item.fullPath(disk_path_);
        QString fallback = item.isFolder() ? QStringLiteral("folder") : QStringLiteral("file");
        if (IsDriveRoot(path)) {
            fallback = QStringLiteral("drive");
        }
        if (role == ThumbnailSourceRole && item.is(FolderItem::Thumbnail)) {
            return ids::Thumb(fallback, path);
        }
        if (item.is(FolderItem::OwnIcon)) {
            return ids::Item(fallback, path);
        }
        if (item.isFolder()) {
            return ids::Type(QStringLiteral("folder"));
        }
        const QString ext = item.extension();
        return ext.size() > 1 ? ids::Type(ext) : ids::Stock(QStringLiteral("file"));
    }
    default:
        return {};
    }
}

QVariantMap FolderModel::get(int row) const
{
    QVariantMap out;
    if (row < 0 || static_cast<std::size_t>(row) >= rows_.size()) {
        return out;
    }
    const QModelIndex i = index(row, 0);
    const auto names = roleNames();
    for (auto it = names.begin(); it != names.end(); ++it) {
        out.insert(QString::fromUtf8(it.value()), data(i, it.key()));
    }
    return out;
}

int FolderModel::indexOfName(const QString& name) const
{
    const auto it = by_name_.constFind(NameKey(name));
    if (it != by_name_.constEnd()) {
        return rowOfItem(*it);
    }
    if (disk_path_.isEmpty()) {
        // A virtual folder keys rows by parsing name; look for the name.
        for (std::size_t r = 0; r < rows_.size(); ++r) {
            if (SameName(items_[static_cast<std::size_t>(rows_[r])].name, name)) {
                return static_cast<int>(r);
            }
        }
    }
    return -1;
}

QStringList FolderModel::keysOf(const QList<int>& rows) const
{
    QStringList out;
    out.reserve(rows.size());
    for (int row : rows) {
        if (row >= 0 && static_cast<std::size_t>(row) < rows_.size()) {
            out.push_back(ItemKey(items_[static_cast<std::size_t>(rows_[static_cast<std::size_t>(row)])]));
        }
    }
    return out;
}

QList<int> FolderModel::rowsOf(const QStringList& keys) const
{
    QList<int> out;
    out.reserve(keys.size());
    for (const QString& key : keys) {
        const auto it = by_name_.constFind(key);
        if (it == by_name_.constEnd()) {
            continue;
        }
        const int row = rowOfItem(*it);
        if (row >= 0) {
            out.push_back(row);
        }
    }
    std::sort(out.begin(), out.end());
    return out;
}

int FolderModel::findPrefix(const QString& prefix, int from) const
{
    const int n = static_cast<int>(rows_.size());
    if (prefix.isEmpty() || n == 0) {
        return -1;
    }
    for (int k = 1; k <= n; ++k) {
        const int row = ((from < 0 ? -1 : from) + k) % n;
        const FolderItem& item = items_[static_cast<std::size_t>(rows_[static_cast<std::size_t>(row)])];
        if (displayOf(item).startsWith(prefix, Qt::CaseInsensitive)) {
            return row;
        }
    }
    return -1;
}

qint64 FolderModel::totalSize(const QList<int>& rows) const
{
    qint64 total = 0;
    for (int row : rows) {
        if (row >= 0 && static_cast<std::size_t>(row) < rows_.size()) {
            const FolderItem& item = items_[static_cast<std::size_t>(rows_[static_cast<std::size_t>(row)])];
            if (!item.isFolder() && item.size > 0) {
                total += item.size;
            }
        }
    }
    return total;
}

QVariantMap FolderModel::find(const QString& name) const
{
    const auto it = by_name_.constFind(NameKey(name));
    if (it == by_name_.constEnd()) {
        return {{QStringLiteral("exists"), false}};
    }
    const FolderItem& item = items_[static_cast<std::size_t>(*it)];
    return {
        {QStringLiteral("exists"), true},
        {QStringLiteral("isFolder"), item.isFolder()},
        {QStringLiteral("parsingPath"), item.fullPath(disk_path_)},
    };
}

QStringList FolderModel::parsingPaths(const QList<int>& rows) const
{
    QStringList out;
    for (int row : rows) {
        if (row >= 0 && static_cast<std::size_t>(row) < rows_.size()) {
            out.push_back(items_[static_cast<std::size_t>(rows_[static_cast<std::size_t>(row)])].fullPath(disk_path_));
        }
    }
    return out;
}

QStringList FolderModel::itemIds(const QList<int>& rows) const
{
    QStringList out;
    for (int row : rows) {
        if (row >= 0 && static_cast<std::size_t>(row) < rows_.size()) {
            const FolderItem& item = items_[static_cast<std::size_t>(rows_[static_cast<std::size_t>(row)])];
            out.push_back(item.idList.isEmpty() ? item.fullPath(disk_path_) : ItemIdFromIdList(item.idList));
        }
    }
    return out;
}

void FolderModel::requestLocation(int row)
{
    if (row < 0 || static_cast<std::size_t>(row) >= rows_.size()) {
        return;
    }
    const FolderItem& item = items_[static_cast<std::size_t>(rows_[static_cast<std::size_t>(row)])];
    const QByteArray id_list = item.idList;
    const QString path = item.fullPath(disk_path_);
    sexton::RunAsync(
        this,
        [id_list, path]() {
            if (!id_list.isEmpty()) {
                return shell::FromIdList(AsIdList(id_list));
            }
            return shell::FromParsingName(path);
        },
        [this, row](Location l) {
            if (l.valid()) {
                Q_EMIT locationForRowReady(row, l);
            }
        });
}

// ---------------------------------------------------------------------------
// QQmlParserStatus: bindings set location and the sort in any order; the
// load waits until they are all in.
// ---------------------------------------------------------------------------

void FolderModel::classBegin()
{
    complete_ = false;
    // Its rows name image://ossfiles URLs; make sure something serves them.
    InstallImageProvider(qmlEngine(this));
}

void FolderModel::componentComplete()
{
    complete_ = true;
    if (location_.valid()) {
        load();
    }
}

// ---------------------------------------------------------------------------
// Properties
// ---------------------------------------------------------------------------

void FolderModel::setLocation(const Location& location)
{
    if (location_.valid() && location_.equals(location) && location_.idList() == location.idList()) {
        return;
    }
    location_ = location;
    Q_EMIT locationChanged();
    if (complete_) {
        load();
    }
}

void FolderModel::setFolder(const QString& text)
{
    const quint64 request = ++folder_request_;
    sexton::RunAsync(
        this, [text]() { return address::Resolve(text, Location()); },
        [this, request](address::Resolution r) {
            if (request != folder_request_) {
                return;
            }
            if (!r.error.isEmpty()) {
                setError(r.error);
                return;
            }
            setLocation(r.location);
        });
}

void FolderModel::setSortColumn(SortColumn column)
{
    if (sort_.column != column) {
        sort_.column = column;
        Q_EMIT sortChanged();
        resort();
    }
}

void FolderModel::setSortOrder(Qt::SortOrder order)
{
    if (sort_.order != order) {
        sort_.order = order;
        Q_EMIT sortChanged();
        resort();
    }
}

void FolderModel::setFoldersFirst(bool on)
{
    if (sort_.folders_first != on) {
        sort_.folders_first = on;
        Q_EMIT sortChanged();
        resort();
    }
}

void FolderModel::setFilterText(const QString& text)
{
    if (filter_text_ != text) {
        filter_text_ = text;
        filter_wild_ = text.contains(u'*') || text.contains(u'?');
        Q_EMIT filterChanged();
        refilter();
    }
}

void FolderModel::setNameFilters(const QStringList& patterns)
{
    // "*" and "*.*" mean every file, which is no filter at all.
    QStringList cleaned;
    for (const QString& p : patterns) {
        const QString t = p.trimmed();
        if (t == u"*" || t == u"*.*") {
            cleaned.clear();
            break;
        }
        if (!t.isEmpty()) {
            cleaned.push_back(t);
        }
    }
    if (name_filters_ != cleaned) {
        name_filters_ = cleaned;
        name_filter_spec_ = cleaned.join(u';');
        Q_EMIT filterChanged();
        refilter();
    }
}

void FolderModel::setFoldersOnly(bool on)
{
    if (folders_only_ != on) {
        folders_only_ = on;
        Q_EMIT filterChanged();
        refilter();
    }
}

void FolderModel::readSpace()
{
    if (disk_path_.isEmpty()) {
        return;
    }
    const QString path = disk_path_;
    const quint64 generation = generation_;
    sexton::RunAsync(
        this,
        [path]() {
            ULARGE_INTEGER free_bytes{};
            ULARGE_INTEGER total{};
            const std::wstring w = path.toStdWString();
            if (!GetDiskFreeSpaceExW(w.c_str(), &free_bytes, &total, nullptr)) {
                return std::pair<qint64, qint64>(-1, -1);
            }
            return std::pair<qint64, qint64>(static_cast<qint64>(free_bytes.QuadPart),
                                             static_cast<qint64>(total.QuadPart));
        },
        [this, generation](std::pair<qint64, qint64> space) {
            if (generation != generation_) {
                return;
            }
            if (free_bytes_ != space.first || total_bytes_ != space.second) {
                free_bytes_ = space.first;
                total_bytes_ = space.second;
                Q_EMIT spaceChanged();
            }
        });
}

void FolderModel::setShowHidden(bool on)
{
    if (show_hidden_ != on) {
        show_hidden_ = on;
        Q_EMIT filterChanged();
        refilter();
    }
}

void FolderModel::setShowSystem(bool on)
{
    if (show_system_ != on) {
        show_system_ = on;
        Q_EMIT filterChanged();
        refilter();
    }
}

void FolderModel::setShowExtensions(bool on)
{
    if (show_extensions_ != on) {
        show_extensions_ = on;
        Q_EMIT showExtensionsChanged();
        if (!rows_.empty()) {
            Q_EMIT dataChanged(index(0, 0), index(static_cast<int>(rows_.size()) - 1, 0),
                               {Qt::DisplayRole, DisplayNameRole});
        }
    }
}

void FolderModel::setLoading(bool on)
{
    if (loading_ != on) {
        loading_ = on;
        Q_EMIT loadingChanged();
    }
}

void FolderModel::setError(const QString& error)
{
    if (error_ != error) {
        error_ = error;
        Q_EMIT errorChanged();
    }
}

void FolderModel::emitCount()
{
    Q_EMIT countChanged();
}

// ---------------------------------------------------------------------------
// Loading
// ---------------------------------------------------------------------------

void FolderModel::load()
{
    cancel_.cancel();
    stopWatcher();
    ++generation_;
    ++mutations_;
    ++sort_generation_;
    active_ = sort_;
    beginResetModel();
    items_.clear();
    order_.clear();
    rows_.clear();
    by_name_.clear();
    live_count_ = 0;
    disk_path_.clear();
    endResetModel();
    if (free_bytes_ != -1 || total_bytes_ != -1) {
        free_bytes_ = total_bytes_ = -1;
        Q_EMIT spaceChanged();
    }
    batch_count_ = 0;
    pending_names_.clear();
    pending_resync_ = false;
    change_timer_.stop();
    setError({});
    emitCount();
    if (!location_.valid()) {
        setLoading(false);
        return;
    }
    setLoading(true);
    cancel_ = sexton::CancelToken();
    const sexton::CancelToken cancel = cancel_;
    const quint64 generation = generation_;
    const Location location = location_;
    const QPointer<QObject> guard(this);
    sexton::RunAsync(
        this,
        [location, cancel, guard, generation]() -> long {
            QString path;
            if (ListsFromDisk(location, &path)) {
                // Watching starts before listing so nothing created while
                // the listing runs is missed; the two meet by name.
                PostToGui(guard, [guard, path, generation]() {
                    static_cast<FolderModel*>(guard.data())->startWatcher(path, generation);
                });
            }
            return EnumerateFolder(location, cancel, [&](std::vector<FolderItem>&& batch) {
                auto shared = std::make_shared<std::vector<FolderItem>>(std::move(batch));
                PostToGui(guard, [guard, shared, generation]() {
                    static_cast<FolderModel*>(guard.data())->applyBatch(std::move(*shared), generation);
                });
            });
        },
        [this, generation](long hr) { loadFinished(hr, generation); });
}

void FolderModel::refresh()
{
    if (!location_.valid()) {
        return;
    }
    if (items_.empty()) {
        load();
        return;
    }
    resync();
}

void FolderModel::resync()
{
    if (loading_) {
        return;  // a listing is already on its way
    }
    const sexton::CancelToken cancel = cancel_;
    const quint64 generation = generation_;
    const Location location = location_;
    setLoading(true);
    sexton::RunAsync(
        this,
        [location, cancel]() {
            std::pair<long, std::vector<FolderItem>> out;
            out.first = EnumerateFolder(
                location, cancel,
                [&](std::vector<FolderItem>&& batch) {
                    for (auto& i : batch) {
                        out.second.push_back(std::move(i));
                    }
                },
                4096, 1 << 30, 1 << 30);
            return out;
        },
        [this, generation](std::pair<long, std::vector<FolderItem>> r) {
            if (generation != generation_) {
                return;
            }
            setLoading(false);
            if (FAILED(r.first)) {
                if (r.first != E_ABORT) {
                    setError(ErrorText(r.first));
                }
                return;
            }
            applyResync(std::move(r.second), generation);
            Q_EMIT loaded();
        });
}

void FolderModel::loadFinished(long hr, quint64 generation)
{
    if (generation != generation_) {
        return;
    }
    setLoading(false);
    if (FAILED(hr) && hr != E_ABORT) {
        setError(ErrorText(hr));
    }
    Q_EMIT loaded();
}

void FolderModel::applyBatch(std::vector<FolderItem>&& batch, quint64 generation)
{
    if (generation != generation_) {
        return;
    }
    ++batch_count_;
    std::vector<int> fresh;
    fresh.reserve(batch.size());
    for (auto& item : batch) {
        const QString key = ItemKey(item);
        const auto it = by_name_.constFind(key);
        if (it != by_name_.constEnd()) {
            updateItem(*it, std::move(item));  // the watcher saw it first
            continue;
        }
        const int index = static_cast<int>(items_.size());
        items_.push_back(std::move(item));
        by_name_.insert(key, index);
        ++live_count_;
        fresh.push_back(index);
    }
    insertItems(std::move(fresh));
    emitCount();
}

void FolderModel::applyResync(std::vector<FolderItem>&& all, quint64 generation)
{
    if (generation != generation_) {
        return;
    }
    QSet<QString> present;
    present.reserve(static_cast<qsizetype>(all.size()));
    std::vector<int> fresh;
    for (auto& item : all) {
        const QString key = ItemKey(item);
        present.insert(key);
        const auto it = by_name_.constFind(key);
        if (it == by_name_.constEnd()) {
            const int index = static_cast<int>(items_.size());
            items_.push_back(std::move(item));
            by_name_.insert(key, index);
            ++live_count_;
            fresh.push_back(index);
            continue;
        }
        const FolderItem& old = items_[static_cast<std::size_t>(*it)];
        if (old.size != item.size || old.modified != item.modified || old.attributes != item.attributes
            || old.displayName != item.displayName || old.name != item.name) {
            updateItem(*it, std::move(item));
        }
    }
    std::vector<int> gone;
    for (auto it = by_name_.constBegin(); it != by_name_.constEnd(); ++it) {
        if (!present.contains(it.key())) {
            gone.push_back(it.value());
        }
    }
    for (int index : gone) {
        removeItem(index);
    }
    insertItems(std::move(fresh));
    readSpace();
    emitCount();
}

// ---------------------------------------------------------------------------
// Live updates
// ---------------------------------------------------------------------------

void FolderModel::startWatcher(const QString& path, quint64 generation)
{
    if (generation != generation_) {
        return;
    }
    disk_path_ = path;
    readSpace();
    const QPointer<QObject> guard(this);
    watcher_ = std::make_unique<DirWatcher>(path, [guard, generation](std::vector<DirWatcher::Change>&& changes) {
        auto shared = std::make_shared<std::vector<DirWatcher::Change>>(std::move(changes));
        PostToGui(guard, [guard, shared, generation]() {
            auto* model = static_cast<FolderModel*>(guard.data());
            if (generation == model->generation_) {
                model->queueChanges(std::move(*shared));
            }
        });
    });
    Q_EMIT liveChanged();
}

void FolderModel::stopWatcher()
{
    if (watcher_) {
        watcher_.reset();
        Q_EMIT liveChanged();
    }
}

void FolderModel::queueChanges(std::vector<DirWatcher::Change>&& changes)
{
    for (auto& c : changes) {
        switch (c.kind) {
        case DirWatcher::Change::Overflow:
            pending_resync_ = true;
            break;
        case DirWatcher::Change::Gone:
            setError(QStringLiteral("This folder is no longer available."));
            stopWatcher();
            return;
        default:
            if (!c.name.isEmpty()) {
                pending_names_.push_back(std::move(c.name));
            }
            break;
        }
    }
    if (!change_timer_.isActive()) {
        change_timer_.start();
    }
}

void FolderModel::flushChanges()
{
    if (stats_in_flight_ || loading_) {
        // One lookup at a time, so answers apply in the order changes came.
        change_timer_.start();
        return;
    }
    if (pending_resync_) {
        pending_resync_ = false;
        pending_names_.clear();
        resync();
        return;
    }
    pending_names_.removeDuplicates();
    const QStringList names = std::move(pending_names_);
    pending_names_ = {};
    if (names.isEmpty() || disk_path_.isEmpty()) {
        return;
    }
    stats_in_flight_ = true;
    const QString path = disk_path_;
    const quint64 generation = generation_;
    sexton::RunAsync(
        this,
        [path, names]() {
            std::pair<std::vector<FolderItem>, QStringList> out;
            for (const QString& name : names) {
                FolderItem item;
                if (StatItem(path, name, item)) {
                    out.first.push_back(std::move(item));
                } else {
                    out.second.push_back(name);
                }
            }
            return out;
        },
        [this, generation](std::pair<std::vector<FolderItem>, QStringList> r) {
            stats_in_flight_ = false;
            applyStats(std::move(r.first), r.second, generation);
            if (!pending_names_.isEmpty() || pending_resync_) {
                change_timer_.start();
            }
        });
}

void FolderModel::applyStats(std::vector<FolderItem>&& found, const QStringList& missing, quint64 generation)
{
    if (generation != generation_) {
        return;
    }
    for (const QString& name : missing) {
        const auto it = by_name_.constFind(NameKey(name));
        if (it != by_name_.constEnd()) {
            removeItem(*it);
        }
    }
    std::vector<int> fresh;
    for (auto& item : found) {
        const QString key = ItemKey(item);
        const auto it = by_name_.constFind(key);
        if (it != by_name_.constEnd()) {
            updateItem(*it, std::move(item));
            continue;
        }
        const int index = static_cast<int>(items_.size());
        items_.push_back(std::move(item));
        by_name_.insert(key, index);
        ++live_count_;
        fresh.push_back(index);
    }
    insertItems(std::move(fresh));
    readSpace();
    emitCount();
}

// ---------------------------------------------------------------------------
// Rows
// ---------------------------------------------------------------------------

int FolderModel::Compare(const FolderItem& a, const FolderItem& b, const Sort& sort)
{
    if (sort.folders_first && a.isFolder() != b.isFolder()) {
        return a.isFolder() ? -1 : 1;  // whichever the direction
    }
    int c = 0;
    switch (sort.column) {
    case Name:
        break;
    case Size:
        c = Cmp(a.size, b.size);
        break;
    case Type:
        c = a.typeText.compare(b.typeText, Qt::CaseInsensitive);
        break;
    case DateModified:
        c = Cmp(a.modified, b.modified);
        break;
    case DateCreated:
        c = Cmp(a.created, b.created);
        break;
    case OriginalLocation:
        c = CompareNames(ParentPath(a.originalPath), ParentPath(b.originalPath));
        break;
    case DateDeleted:
        c = Cmp(a.deleted, b.deleted);
        break;
    }
    if (c == 0) {
        c = CompareNames(a.displayName, b.displayName);
    }
    return sort.order == Qt::DescendingOrder ? -c : c;
}

bool FolderModel::less(int a, int b) const
{
    const int c = Compare(items_[static_cast<std::size_t>(a)], items_[static_cast<std::size_t>(b)], active_);
    return c != 0 ? c < 0 : a < b;
}

bool FolderModel::passes(const FolderItem& item) const
{
    if (item.is(FolderItem::Removed)) {
        return false;
    }
    if (item.hidden() && !show_hidden_) {
        return false;
    }
    if (item.hidden() && item.system() && !show_system_) {
        return false;
    }
    if (folders_only_ && !item.isFolder()) {
        return false;
    }
    if (!name_filter_spec_.isEmpty() && !item.isFolder()
        && !PathMatchSpecW(reinterpret_cast<PCWSTR>(item.name.utf16()),
                           reinterpret_cast<PCWSTR>(name_filter_spec_.utf16()))) {
        return false;
    }
    if (filter_text_.isEmpty()) {
        return true;
    }
    if (filter_wild_) {
        return PathMatchSpecW(reinterpret_cast<PCWSTR>(item.name.utf16()),
                              reinterpret_cast<PCWSTR>(filter_text_.utf16()))
            || PathMatchSpecW(reinterpret_cast<PCWSTR>(item.displayName.utf16()),
                              reinterpret_cast<PCWSTR>(filter_text_.utf16()));
    }
    return item.displayName.contains(filter_text_, Qt::CaseInsensitive)
        || item.name.contains(filter_text_, Qt::CaseInsensitive);
}

int FolderModel::rowOfItem(int index) const
{
    const auto cmp = [this](int x, int y) { return less(x, y); };
    const auto it = std::lower_bound(rows_.begin(), rows_.end(), index, cmp);
    if (it == rows_.end() || *it != index) {
        return -1;
    }
    return static_cast<int>(it - rows_.begin());
}

void FolderModel::insertItems(std::vector<int> fresh)
{
    if (fresh.empty()) {
        return;
    }
    ++mutations_;
    const auto cmp = [this](int x, int y) { return less(x, y); };
    std::sort(fresh.begin(), fresh.end(), cmp);

    std::vector<int> merged;
    merged.reserve(order_.size() + fresh.size());
    std::merge(order_.begin(), order_.end(), fresh.begin(), fresh.end(), std::back_inserter(merged), cmp);
    order_ = std::move(merged);

    std::vector<int> visible;
    visible.reserve(fresh.size());
    for (int f : fresh) {
        if (passes(items_[static_cast<std::size_t>(f)])) {
            visible.push_back(f);
        }
    }
    if (visible.empty()) {
        return;
    }
    if (rows_.empty()) {
        beginInsertRows({}, 0, static_cast<int>(visible.size()) - 1);
        rows_ = std::move(visible);
        endInsertRows();
        return;
    }

    // Where each lands; monotonic because both lists are sorted.
    std::vector<std::size_t> at(visible.size());
    std::size_t lo = 0;
    std::size_t runs = 0;
    for (std::size_t k = 0; k < visible.size(); ++k) {
        at[k] = static_cast<std::size_t>(std::upper_bound(rows_.begin() + static_cast<std::ptrdiff_t>(lo), rows_.end(),
                                                          visible[k], cmp)
                                         - rows_.begin());
        lo = at[k];
        if (k == 0 || at[k] != at[k - 1]) {
            ++runs;
        }
    }

    if (runs <= kMaxInsertRuns) {
        // Back to front, so earlier positions stay valid.
        std::size_t end = visible.size();
        while (end > 0) {
            std::size_t begin = end - 1;
            while (begin > 0 && at[begin - 1] == at[end - 1]) {
                --begin;
            }
            const int row = static_cast<int>(at[begin]);
            const int n = static_cast<int>(end - begin);
            beginInsertRows({}, row, row + n - 1);
            rows_.insert(rows_.begin() + row, visible.begin() + static_cast<std::ptrdiff_t>(begin),
                         visible.begin() + static_cast<std::ptrdiff_t>(end));
            endInsertRows();
            end = begin;
        }
        return;
    }

    // Many scattered rows: append them, then sort them into place with one
    // layout change, which views treat as data changing in place.
    const std::size_t old_count = rows_.size();
    beginInsertRows({}, static_cast<int>(old_count), static_cast<int>(old_count + visible.size()) - 1);
    rows_.insert(rows_.end(), visible.begin(), visible.end());
    endInsertRows();
    std::vector<int> sorted;
    sorted.reserve(rows_.size());
    std::merge(rows_.begin(), rows_.begin() + static_cast<std::ptrdiff_t>(old_count), visible.begin(), visible.end(),
               std::back_inserter(sorted), cmp);
    applyOrder(std::move(sorted));
}

void FolderModel::applyOrder(std::vector<int> order)
{
    Q_EMIT layoutAboutToBeChanged({}, QAbstractItemModel::VerticalSortHint);
    const QModelIndexList from = persistentIndexList();
    std::vector<int> item_of(static_cast<std::size_t>(from.size()));
    for (qsizetype i = 0; i < from.size(); ++i) {
        const int row = from[i].row();
        item_of[static_cast<std::size_t>(i)] =
            (row >= 0 && static_cast<std::size_t>(row) < rows_.size()) ? rows_[static_cast<std::size_t>(row)] : -1;
    }
    rows_ = std::move(order);
    if (!from.isEmpty()) {
        std::vector<int> row_of(items_.size(), -1);
        for (std::size_t r = 0; r < rows_.size(); ++r) {
            row_of[static_cast<std::size_t>(rows_[r])] = static_cast<int>(r);
        }
        QModelIndexList to;
        to.reserve(from.size());
        for (qsizetype i = 0; i < from.size(); ++i) {
            const int item = item_of[static_cast<std::size_t>(i)];
            const int row = item >= 0 ? row_of[static_cast<std::size_t>(item)] : -1;
            to.push_back(row >= 0 ? index(row, from[i].column()) : QModelIndex());
        }
        changePersistentIndexList(from, to);
    }
    Q_EMIT layoutChanged({}, QAbstractItemModel::VerticalSortHint);
}

void FolderModel::removeItem(int index)
{
    FolderItem& item = items_[static_cast<std::size_t>(index)];
    if (item.is(FolderItem::Removed)) {
        return;
    }
    ++mutations_;
    const auto cmp = [this](int x, int y) { return less(x, y); };
    const int row = rowOfItem(index);
    if (row >= 0) {
        beginRemoveRows({}, row, row);
        rows_.erase(rows_.begin() + row);
        endRemoveRows();
    }
    const auto it = std::lower_bound(order_.begin(), order_.end(), index, cmp);
    if (it != order_.end() && *it == index) {
        order_.erase(it);
    }
    by_name_.remove(ItemKey(item));
    --live_count_;
    // The slot stays so indices into items_ remain valid; its memory goes.
    item = FolderItem{};
    item.flags = FolderItem::Removed;
}

void FolderModel::updateItem(int index, FolderItem&& fresh)
{
    ++mutations_;
    const auto cmp = [this](int x, int y) { return less(x, y); };
    const int row = rowOfItem(index);
    const auto oit = std::lower_bound(order_.begin(), order_.end(), index, cmp);
    if (oit != order_.end() && *oit == index) {
        order_.erase(oit);
    }
    const QString old_key = ItemKey(items_[static_cast<std::size_t>(index)]);
    items_[static_cast<std::size_t>(index)] = std::move(fresh);
    const QString new_key = ItemKey(items_[static_cast<std::size_t>(index)]);
    if (old_key != new_key) {
        by_name_.remove(old_key);
        by_name_.insert(new_key, index);
    }
    order_.insert(std::lower_bound(order_.begin(), order_.end(), index, cmp), index);

    const bool visible = passes(items_[static_cast<std::size_t>(index)]);
    if (row >= 0 && visible) {
        const bool in_place = (row == 0 || less(rows_[static_cast<std::size_t>(row) - 1], index))
            && (static_cast<std::size_t>(row) + 1 >= rows_.size()
                || less(index, rows_[static_cast<std::size_t>(row) + 1]));
        if (in_place) {
            Q_EMIT dataChanged(this->index(row, 0), this->index(row, 0));
            return;
        }
    }
    if (row >= 0) {
        beginRemoveRows({}, row, row);
        rows_.erase(rows_.begin() + row);
        endRemoveRows();
    }
    if (visible) {
        const auto at = std::lower_bound(rows_.begin(), rows_.end(), index, cmp);
        const int to = static_cast<int>(at - rows_.begin());
        beginInsertRows({}, to, to);
        rows_.insert(at, index);
        endInsertRows();
    }
}

void FolderModel::refilter()
{
    std::vector<int> wanted;
    wanted.reserve(order_.size());
    for (int i : order_) {
        if (passes(items_[static_cast<std::size_t>(i)])) {
            wanted.push_back(i);
        }
    }
    if (wanted == rows_) {
        return;
    }
    std::vector<char> in_old(items_.size(), 0);
    std::vector<char> in_new(items_.size(), 0);
    for (int i : rows_) {
        in_old[static_cast<std::size_t>(i)] = 1;
    }
    for (int i : wanted) {
        in_new[static_cast<std::size_t>(i)] = 1;
    }
    // Count the runs a diff would take; past a point a reset is cheaper for
    // everyone than a storm of small removes and inserts.
    std::size_t runs = 0;
    bool in_run = false;
    for (int i : rows_) {
        const bool drop = !in_new[static_cast<std::size_t>(i)];
        runs += (drop && !in_run) ? 1 : 0;
        in_run = drop;
    }
    in_run = false;
    for (int i : wanted) {
        const bool add = !in_old[static_cast<std::size_t>(i)];
        runs += (add && !in_run) ? 1 : 0;
        in_run = add;
    }
    if (runs > kMaxFilterRuns) {
        beginResetModel();
        rows_ = std::move(wanted);
        endResetModel();
        emitCount();
        return;
    }
    // Removals, back to front.
    for (std::size_t end = rows_.size(); end > 0;) {
        if (in_new[static_cast<std::size_t>(rows_[end - 1])]) {
            --end;
            continue;
        }
        std::size_t begin = end - 1;
        while (begin > 0 && !in_new[static_cast<std::size_t>(rows_[begin - 1])]) {
            --begin;
        }
        beginRemoveRows({}, static_cast<int>(begin), static_cast<int>(end) - 1);
        rows_.erase(rows_.begin() + static_cast<std::ptrdiff_t>(begin), rows_.begin() + static_cast<std::ptrdiff_t>(end));
        endRemoveRows();
        end = begin;
    }
    // Insertions, front to back: rows_ is now `wanted` minus what is new.
    for (std::size_t k = 0; k < wanted.size();) {
        if (in_old[static_cast<std::size_t>(wanted[k])]) {
            ++k;
            continue;
        }
        std::size_t end = k + 1;
        while (end < wanted.size() && !in_old[static_cast<std::size_t>(wanted[end])]) {
            ++end;
        }
        beginInsertRows({}, static_cast<int>(k), static_cast<int>(end) - 1);
        rows_.insert(rows_.begin() + static_cast<std::ptrdiff_t>(k), wanted.begin() + static_cast<std::ptrdiff_t>(k),
                     wanted.begin() + static_cast<std::ptrdiff_t>(end));
        endInsertRows();
        k = end;
    }
    emitCount();
}

void FolderModel::resort()
{
    ++sort_generation_;
    if (order_.empty()) {
        active_ = sort_;
        return;
    }
    const auto finish = [this](const Sort& sort, std::vector<int> order) {
        active_ = sort;
        order_ = std::move(order);
        std::vector<int> rows;
        rows.reserve(rows_.size());
        for (int i : order_) {
            if (passes(items_[static_cast<std::size_t>(i)])) {
                rows.push_back(i);
            }
        }
        applyOrder(std::move(rows));
    };
    if (order_.size() <= kSyncSortLimit) {
        std::vector<int> order = order_;
        const Sort sort = sort_;
        std::sort(order.begin(), order.end(), [this, &sort](int x, int y) {
            const int c = Compare(items_[static_cast<std::size_t>(x)], items_[static_cast<std::size_t>(y)], sort);
            return c != 0 ? c < 0 : x < y;
        });
        finish(sort, std::move(order));
        return;
    }
    // Large folders sort a snapshot on the pool. If items change meanwhile
    // (a batch lands, the watcher reports) the result is stale and the sort
    // runs again against the new state.
    auto snapshot = std::make_shared<std::vector<FolderItem>>(items_);
    std::vector<int> order = order_;
    const Sort sort = sort_;
    const quint64 sort_generation = sort_generation_;
    const quint64 mutations = mutations_;
    sexton::RunAsync(
        this,
        [snapshot, order = std::move(order), sort]() mutable {
            std::sort(order.begin(), order.end(), [&](int x, int y) {
                const int c = Compare((*snapshot)[static_cast<std::size_t>(x)], (*snapshot)[static_cast<std::size_t>(y)],
                                      sort);
                return c != 0 ? c < 0 : x < y;
            });
            return order;
        },
        [this, sort_generation, mutations, finish, sort](std::vector<int> sorted) {
            if (sort_generation != sort_generation_) {
                return;  // a newer sort was asked for
            }
            if (mutations != mutations_) {
                resort();
                return;
            }
            finish(sort, std::move(sorted));
        });
}

}  // namespace sexton::files
