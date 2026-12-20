// SPDX-License-Identifier: GPL-3.0-or-later
// QML-facing models for the Sexton.Collections module. Each is a QML_ELEMENT;
// the views in qml/ instantiate them directly.
#pragma once

#include "sexton/collections.h"

#include <QAbstractListModel>
#include <QQmlEngine>
#include <QUrl>

#include <memory>

namespace sexton::collections {

class ShelfModel : public QAbstractListModel {
    Q_OBJECT
    QML_ELEMENT
    Q_PROPERTY(int count READ count NOTIFY countChanged)
    Q_PROPERTY(int missingCount READ missingCount NOTIFY countChanged)
public:
    enum Role { PathRole = Qt::UserRole + 1, NameRole, DirRole, MissingRole, UrlRole };
    explicit ShelfModel(QObject *parent = nullptr);
    // For tests and for the app to point at a non-default store.
    void setStorePath(const QString &path);

    int rowCount(const QModelIndex & = {}) const override { return int(m_shelf.entries().size()); }
    QVariant data(const QModelIndex &index, int role) const override;
    QHash<int, QByteArray> roleNames() const override;
    int count() const { return rowCount(); }
    int missingCount() const;

    Q_INVOKABLE int addUrls(const QList<QUrl> &urls);
    Q_INVOKABLE int addPaths(const QStringList &paths);
    Q_INVOKABLE void removeAt(int row);
    Q_INVOKABLE void removeMissing();
    Q_INVOKABLE void clear();
    Q_INVOKABLE void refresh();
    Q_INVOKABLE QStringList presentPaths() const { return m_shelf.presentPaths(); }
    Q_INVOKABLE QList<QUrl> presentUrls() const;
    // The shelf never moves files itself: the app connects this to the
    // operation queue. op is "copy" or "move"; dest is a folder.
    Q_INVOKABLE void transferTo(const QString &op, const QString &dest);

Q_SIGNALS:
    void countChanged();
    void transferRequested(const QStringList &paths, const QString &op, const QString &dest);

private:
    void reset();
    Shelf m_shelf;
};

class DuplicatesModel : public QAbstractListModel {
    Q_OBJECT
    QML_ELEMENT
    Q_PROPERTY(bool running READ running NOTIFY runningChanged)
    Q_PROPERTY(qulonglong reclaimable READ reclaimable NOTIFY finished)
    Q_PROPERTY(qulonglong filesSeen READ filesSeen NOTIFY finished)
    Q_PROPERTY(qulonglong hashed READ hashed NOTIFY finished)
public:
    enum Role { SizeRole = Qt::UserRole + 1, CountRole, ReclaimableRole, PathsRole };
    explicit DuplicatesModel(QObject *parent = nullptr);
    ~DuplicatesModel() override;

    int rowCount(const QModelIndex & = {}) const override { return int(m_result.groups.size()); }
    QVariant data(const QModelIndex &index, int role) const override;
    QHash<int, QByteArray> roleNames() const override;
    bool running() const { return m_running; }
    qulonglong reclaimable() const { return m_result.reclaimableBytes; }
    qulonglong filesSeen() const { return m_result.stats.filesSeen; }
    qulonglong hashed() const { return m_result.stats.partialHashes; }

    Q_INVOKABLE void scan(const QStringList &roots);
    Q_INVOKABLE void cancel();

Q_SIGNALS:
    void runningChanged();
    void finished();

private:
    DuplicateResult m_result;
    bool m_running = false;
    std::shared_ptr<std::atomic_bool> m_cancel;
};

class CompareModel : public QAbstractListModel {
    Q_OBJECT
    QML_ELEMENT
    Q_PROPERTY(bool running READ running NOTIFY runningChanged)
    Q_PROPERTY(QString left READ left NOTIFY finished)
    Q_PROPERTY(QString right READ right NOTIFY finished)
    Q_PROPERTY(QVariantMap counts READ counts NOTIFY finished)
public:
    enum Role { RelPathRole = Qt::UserRole + 1, StatusRole, DirRole, LeftSizeRole, RightSizeRole, LeftTimeRole, RightTimeRole };
    explicit CompareModel(QObject *parent = nullptr);
    ~CompareModel() override;

    int rowCount(const QModelIndex & = {}) const override { return int(m_entries.size()); }
    QVariant data(const QModelIndex &index, int role) const override;
    QHash<int, QByteArray> roleNames() const override;
    bool running() const { return m_running; }
    QString left() const { return m_left; }
    QString right() const { return m_right; }
    QVariantMap counts() const;

    Q_INVOKABLE void compare(const QString &left, const QString &right, bool hashContents);
    Q_INVOKABLE void cancel();
    // {operations, copies, deletes, dirs, bytes, conflicts}
    Q_INVOKABLE QVariantMap preview(const QString &mode) const;
    // Emits syncRequested with the plan; nothing runs here.
    Q_INVOKABLE void sync(const QString &mode);

    SyncPlan plan(SyncMode mode) const { return planSync(m_entries, m_left, m_right, mode); }
    static SyncMode modeFromString(const QString &mode);

Q_SIGNALS:
    void runningChanged();
    void finished();
    void syncRequested(const sexton::collections::SyncPlan &plan);

private:
    std::vector<CompareEntry> m_entries;
    QString m_left, m_right;
    bool m_running = false;
    std::shared_ptr<std::atomic_bool> m_cancel;
};

class ActionsModel : public QAbstractListModel {
    Q_OBJECT
    QML_ELEMENT
    Q_PROPERTY(int count READ count NOTIFY countChanged)
public:
    enum Role { NameRole = Qt::UserRole + 1, ProgramRole, ArgumentsRole, PerItemRole, WorkingDirRole };
    explicit ActionsModel(QObject *parent = nullptr);
    void setStorePath(const QString &path);

    int rowCount(const QModelIndex & = {}) const override { return int(m_store->actions.size()); }
    QVariant data(const QModelIndex &index, int role) const override;
    QHash<int, QByteArray> roleNames() const override;
    int count() const { return rowCount(); }

    Q_INVOKABLE void upsert(int row, const QString &name, const QString &program, const QString &arguments,
                            bool perItem, const QString &workingDir);
    Q_INVOKABLE void removeAt(int row);
    Q_INVOKABLE QString preview(int row, const QStringList &paths) const;  // first command line
    Q_INVOKABLE QStringList run(int row, const QStringList &paths);       // returns errors

Q_SIGNALS:
    void countChanged();

private:
    std::unique_ptr<ActionStore> m_store;
};

} // namespace sexton::collections

Q_DECLARE_METATYPE(sexton::collections::SyncPlan)
