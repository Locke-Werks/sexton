// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include "dir_watcher.h"
#include "folder_item.h"
#include "location.h"

#include "app/worker.h"

#include <QAbstractListModel>
#include <QHash>
#include <QString>
#include <QTimer>
#include <QVariantMap>
#include <QtQml/qqmlparserstatus.h>
#include <QtQml/qqmlregistration.h>

#include <memory>
#include <vector>

namespace sexton::files {

// The items of one folder, for a Files view.
//
// Loading runs on the app pool and streams: the first rows arrive after a
// hundred or so entries, later batches grow so a folder of 100k entries
// costs a few dozen model updates, not 100k. Rows are kept sorted as they
// arrive (folders first, then the sort column), and filtered by name and by
// the hidden/system settings without re-listing the folder.
//
// A folder on disk stays live: a watcher reports creations, deletions,
// renames and writes, and only the changed names are looked up again. Moving
// the model elsewhere cancels the listing in flight.
class FolderModel : public QAbstractListModel, public QQmlParserStatus {
    Q_OBJECT
    QML_ELEMENT
    Q_INTERFACES(QQmlParserStatus)
    Q_PROPERTY(sexton::files::Location location READ location WRITE setLocation NOTIFY locationChanged FINAL)
    // Any address text (a path, shell: name, ...), resolved on the pool; the
    // resolved place then shows up in `location`.
    Q_PROPERTY(QString folder READ folder WRITE setFolder NOTIFY locationChanged FINAL)
    Q_PROPERTY(bool loading READ loading NOTIFY loadingChanged FINAL)
    // Rows shown, and items in the folder before filtering.
    Q_PROPERTY(int count READ count NOTIFY countChanged FINAL)
    Q_PROPERTY(int totalCount READ totalCount NOTIFY countChanged FINAL)
    Q_PROPERTY(SortColumn sortColumn READ sortColumn WRITE setSortColumn NOTIFY sortChanged FINAL)
    Q_PROPERTY(Qt::SortOrder sortOrder READ sortOrder WRITE setSortOrder NOTIFY sortChanged FINAL)
    Q_PROPERTY(bool foldersFirst READ foldersFirst WRITE setFoldersFirst NOTIFY sortChanged FINAL)
    // Substring of the name, or a wildcard pattern when it has * or ?.
    Q_PROPERTY(QString filterText READ filterText WRITE setFilterText NOTIFY filterChanged FINAL)
    // Defaults follow Explorer's own settings for this user.
    Q_PROPERTY(bool showHidden READ showHidden WRITE setShowHidden NOTIFY filterChanged FINAL)
    // Hidden and system together: "protected operating system files".
    Q_PROPERTY(bool showSystem READ showSystem WRITE setShowSystem NOTIFY filterChanged FINAL)
    Q_PROPERTY(bool showExtensions READ showExtensions WRITE setShowExtensions NOTIFY showExtensionsChanged FINAL)
    // A picker's type filter: files must match one of these patterns
    // ("*.txt"); folders always show. Empty shows every file.
    Q_PROPERTY(QStringList nameFilters READ nameFilters WRITE setNameFilters NOTIFY filterChanged FINAL)
    // A folder picker's listing: folders only (zip archives are files here).
    Q_PROPERTY(bool foldersOnly READ foldersOnly WRITE setFoldersOnly NOTIFY filterChanged FINAL)
    // Space on the folder's volume, read with each load; -1 when unknown.
    Q_PROPERTY(qint64 freeBytes READ freeBytes NOTIFY spaceChanged FINAL)
    Q_PROPERTY(qint64 totalBytes READ totalBytes NOTIFY spaceChanged FINAL)
    // Whether changes on disk show up by themselves (folders on disk only).
    Q_PROPERTY(bool live READ live NOTIFY liveChanged FINAL)
    Q_PROPERTY(QString error READ error NOTIFY errorChanged FINAL)
    // Batches applied by the current load; for diagnostics and the tests.
    Q_PROPERTY(int batchCount READ batchCount NOTIFY loadingChanged FINAL)

public:
    enum Role {
        NameRole = Qt::UserRole + 1,
        DisplayNameRole,
        ParsingPathRole,
        PathRole,
        TypeRole,
        SizeRole,
        SizeTextRole,
        DateModifiedRole,
        DateCreatedRole,
        AttributesRole,
        IsFolderRole,
        IsHiddenRole,
        IsSystemRole,
        IsLinkRole,
        IsFileSystemRole,
        ExtensionRole,
        IconSourceRole,
        ThumbnailSourceRole,
        OriginalLocationRole,  // Recycle Bin: the folder it was deleted from
        DateDeletedRole,       // Recycle Bin
    };
    Q_ENUM(Role)

    enum SortColumn { Name, Size, Type, DateModified, DateCreated, OriginalLocation, DateDeleted };
    Q_ENUM(SortColumn)

    explicit FolderModel(QObject* parent = nullptr);
    ~FolderModel() override;

    // QAbstractItemModel
    int rowCount(const QModelIndex& parent = {}) const override;
    QVariant data(const QModelIndex& index, int role) const override;
    QHash<int, QByteArray> roleNames() const override;

    // QQmlParserStatus
    void classBegin() override;
    void componentComplete() override;

    [[nodiscard]] Location location() const { return location_; }
    void setLocation(const Location& location);
    [[nodiscard]] QString folder() const { return location_.addressText(); }
    void setFolder(const QString& text);
    [[nodiscard]] bool loading() const { return loading_; }
    [[nodiscard]] int count() const { return static_cast<int>(rows_.size()); }
    [[nodiscard]] int totalCount() const { return live_count_; }
    [[nodiscard]] SortColumn sortColumn() const { return sort_.column; }
    void setSortColumn(SortColumn column);
    [[nodiscard]] Qt::SortOrder sortOrder() const { return sort_.order; }
    void setSortOrder(Qt::SortOrder order);
    [[nodiscard]] bool foldersFirst() const { return sort_.folders_first; }
    void setFoldersFirst(bool on);
    [[nodiscard]] QString filterText() const { return filter_text_; }
    void setFilterText(const QString& text);
    [[nodiscard]] bool showHidden() const { return show_hidden_; }
    void setShowHidden(bool on);
    [[nodiscard]] bool showSystem() const { return show_system_; }
    void setShowSystem(bool on);
    [[nodiscard]] QStringList nameFilters() const { return name_filters_; }
    void setNameFilters(const QStringList& patterns);
    [[nodiscard]] bool foldersOnly() const { return folders_only_; }
    void setFoldersOnly(bool on);
    [[nodiscard]] qint64 freeBytes() const { return free_bytes_; }
    [[nodiscard]] qint64 totalBytes() const { return total_bytes_; }
    [[nodiscard]] bool showExtensions() const { return show_extensions_; }
    void setShowExtensions(bool on);
    [[nodiscard]] bool live() const { return watcher_ != nullptr; }
    [[nodiscard]] QString error() const { return error_; }
    [[nodiscard]] int batchCount() const { return batch_count_; }

    // Lists the folder again and applies only the differences, so the view
    // keeps its scroll position and selection.
    Q_INVOKABLE void refresh();
    // Every role of one row, by role name.
    Q_INVOKABLE QVariantMap get(int row) const;
    // The row showing `name` (the on-disk name, case ignored), or -1.
    Q_INVOKABLE int indexOfName(const QString& name) const;
    // Whether the folder holds `name`, shown or not (filtered out, hidden):
    // {exists, isFolder, parsingPath}. For a save's overwrite check.
    Q_INVOKABLE QVariantMap find(const QString& name) const;
    // Type-to-find: the first row after `from` (wrapping) whose shown name
    // starts with `prefix`, ignoring case; -1 if none.
    Q_INVOKABLE int findPrefix(const QString& prefix, int from) const;
    // Bytes in the files among `rows` (folders count nothing), for the
    // status bar's selection size.
    Q_INVOKABLE qint64 totalSize(const QList<int>& rows) const;
    // Parsing paths of rows, for file operations and the shell host.
    Q_INVOKABLE QStringList parsingPaths(const QList<int>& rows) const;
    // Rows as FileOperations sources that name the item exactly: its ID
    // list where it has one (an item in the Recycle Bin, which must be acted
    // on through the bin so its record goes with it), else its path.
    Q_INVOKABLE QStringList itemIds(const QList<int>& rows) const;
    // A selection by item rather than by row, for keeping it across changes
    // that move rows (a sort, an item added or gone): keysOf before, rowsOf
    // after. rowsOf leaves out items no longer shown, and is sorted.
    Q_INVOKABLE QStringList keysOf(const QList<int>& rows) const;
    Q_INVOKABLE QList<int> rowsOf(const QStringList& keys) const;
    // A Location for a row that is a folder, for navigating into it. Rows
    // listed from disk carry no ID list, so this resolves on the pool and
    // answers through locationForRowReady.
    Q_INVOKABLE void requestLocation(int row);

Q_SIGNALS:
    void locationChanged();
    void loadingChanged();
    void countChanged();
    void sortChanged();
    void filterChanged();
    void showExtensionsChanged();
    void spaceChanged();
    void liveChanged();
    void errorChanged();
    // The load finished (all batches applied), successfully or not.
    void loaded();
    void locationForRowReady(int row, const sexton::files::Location& location);

public:
    struct Sort {
        SortColumn column = Name;
        Qt::SortOrder order = Qt::AscendingOrder;
        bool folders_first = true;
    };
    // <0, 0, >0 like strcmp; ties in the column fall back to the name.
    static int Compare(const FolderItem& a, const FolderItem& b, const Sort& sort);

private:
    void load();
    void resync();
    void setLoading(bool on);
    void setError(const QString& error);
    void startWatcher(const QString& path, quint64 generation);
    void readSpace();
    void stopWatcher();

    // Batches and live updates.
    void applyBatch(std::vector<FolderItem>&& batch, quint64 generation);
    void loadFinished(long hr, quint64 generation);
    void queueChanges(std::vector<DirWatcher::Change>&& changes);
    void flushChanges();
    void applyStats(std::vector<FolderItem>&& found, const QStringList& missing, quint64 generation);
    void applyResync(std::vector<FolderItem>&& all, quint64 generation);

    // Row bookkeeping over items_: order_ holds every live item sorted,
    // rows_ the visible subsequence of it.
    bool less(int a, int b) const;
    bool passes(const FolderItem& item) const;
    void insertItems(std::vector<int> fresh);
    void removeItem(int index);
    void updateItem(int index, FolderItem&& item);
    void refilter();
    void resort();
    void applyOrder(std::vector<int> order);
    QString displayOf(const FolderItem& item) const;
    int rowOfItem(int index) const;
    void emitCount();

    Location location_;
    QString disk_path_;  // set when listed from disk
    std::vector<FolderItem> items_;
    std::vector<int> order_;
    std::vector<int> rows_;
    QHash<QString, int> by_name_;  // NameKey(name) -> index into items_
    int live_count_ = 0;

    Sort sort_;    // what the properties ask for
    Sort active_;  // what order_ and rows_ are sorted by; differs while a pool sort runs
    QString filter_text_;
    bool filter_wild_ = false;
    QStringList name_filters_;
    bool folders_only_ = false;
    QString name_filter_spec_;  // the patterns joined with ; for PathMatchSpec
    qint64 free_bytes_ = -1;
    qint64 total_bytes_ = -1;
    bool show_hidden_ = false;
    bool show_system_ = false;
    bool show_extensions_ = false;
    bool loading_ = false;
    bool complete_ = true;
    QString error_;
    int batch_count_ = 0;

    quint64 generation_ = 0;     // bumped whenever the folder changes
    quint64 sort_generation_ = 0;
    quint64 mutations_ = 0;      // bumped whenever items_ changes, so a pool sort can tell it is stale
    quint64 folder_request_ = 0;
    sexton::CancelToken cancel_;
    std::unique_ptr<DirWatcher> watcher_;

    // Watcher changes gathered for a moment before they are looked up.
    QTimer change_timer_;
    QStringList pending_names_;
    bool pending_resync_ = false;
    bool stats_in_flight_ = false;
};

}  // namespace sexton::files
