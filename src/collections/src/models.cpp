// SPDX-License-Identifier: GPL-3.0-or-later
#include "sexton/collections_models.h"

#include <QCoreApplication>
#include <QFileInfo>
#include <QPointer>
#include <QThreadPool>

namespace sexton::collections {

// ---------------------------------------------------------------- shelf

ShelfModel::ShelfModel(QObject *parent) : QAbstractListModel(parent) { m_shelf.load(); }

void ShelfModel::setStorePath(const QString &path)
{
    beginResetModel();
    m_shelf = Shelf(path);
    m_shelf.load();
    endResetModel();
    Q_EMIT countChanged();
}

QVariant ShelfModel::data(const QModelIndex &index, int role) const
{
    if (!index.isValid() || index.row() >= rowCount())
        return {};
    const auto &e = m_shelf.entries()[size_t(index.row())];
    switch (role) {
    case PathRole: return e.path;
    case NameRole: return QFileInfo(e.path).fileName();
    case DirRole: return e.isDir;
    case MissingRole: return e.missing;
    case UrlRole: return QUrl::fromLocalFile(e.path);
    }
    return {};
}

QHash<int, QByteArray> ShelfModel::roleNames() const
{
    return {{PathRole, "path"}, {NameRole, "name"}, {DirRole, "isDir"}, {MissingRole, "missing"}, {UrlRole, "url"}};
}

int ShelfModel::missingCount() const
{
    return int(std::count_if(m_shelf.entries().begin(), m_shelf.entries().end(), [](const auto &e) { return e.missing; }));
}

void ShelfModel::reset()
{
    beginResetModel();
    endResetModel();
    m_shelf.save();
    Q_EMIT countChanged();
}

int ShelfModel::addUrls(const QList<QUrl> &urls)
{
    QStringList paths;
    for (const auto &u : urls)
        if (u.isLocalFile())
            paths << u.toLocalFile();
    return addPaths(paths);
}

int ShelfModel::addPaths(const QStringList &paths)
{
    beginResetModel();
    const int n = m_shelf.add(paths);
    endResetModel();
    if (n) {
        m_shelf.save();
        Q_EMIT countChanged();
    }
    return n;
}

void ShelfModel::removeAt(int row)
{
    if (row < 0 || row >= rowCount())
        return;
    beginRemoveRows({}, row, row);
    m_shelf.remove(m_shelf.entries()[size_t(row)].path);
    endRemoveRows();
    m_shelf.save();
    Q_EMIT countChanged();
}

void ShelfModel::removeMissing() { beginResetModel(); m_shelf.removeMissing(); endResetModel(); m_shelf.save(); Q_EMIT countChanged(); }
void ShelfModel::clear() { beginResetModel(); m_shelf.clear(); endResetModel(); m_shelf.save(); Q_EMIT countChanged(); }
void ShelfModel::refresh() { m_shelf.refresh(); reset(); }

QList<QUrl> ShelfModel::presentUrls() const
{
    QList<QUrl> out;
    for (const auto &p : m_shelf.presentPaths())
        out << QUrl::fromLocalFile(p);
    return out;
}

void ShelfModel::transferTo(const QString &op, const QString &dest)
{
    const auto paths = m_shelf.presentPaths();
    if (!paths.isEmpty() && (op == QLatin1String("copy") || op == QLatin1String("move")))
        Q_EMIT transferRequested(paths, op, dest);
}

// ---------------------------------------------------------------- duplicates

DuplicatesModel::DuplicatesModel(QObject *parent) : QAbstractListModel(parent) {}
DuplicatesModel::~DuplicatesModel() { cancel(); }

QVariant DuplicatesModel::data(const QModelIndex &index, int role) const
{
    if (!index.isValid() || index.row() >= rowCount())
        return {};
    const auto &g = m_result.groups[size_t(index.row())];
    switch (role) {
    case SizeRole: return qulonglong(g.size);
    case CountRole: return int(g.paths.size());
    case ReclaimableRole: return qulonglong(g.reclaimable());
    case PathsRole: return g.paths;
    }
    return {};
}

QHash<int, QByteArray> DuplicatesModel::roleNames() const
{
    return {{SizeRole, "size"}, {CountRole, "count"}, {ReclaimableRole, "reclaimable"}, {PathsRole, "paths"}};
}

void DuplicatesModel::scan(const QStringList &roots)
{
    cancel();
    auto flag = std::make_shared<std::atomic_bool>(false);
    m_cancel = flag;
    m_running = true;
    Q_EMIT runningChanged();
    QPointer<DuplicatesModel> self(this);
    QThreadPool::globalInstance()->start([self, flag, roots] {
        Xxh3Hasher hasher;
        DuplicateOptions opt;
        opt.cancel = flag.get();
        auto res = findDuplicates(listFiles(roots, flag.get()), hasher, opt);
        QMetaObject::invokeMethod(qApp, [self, flag, res = std::move(res)]() mutable {
            if (!self || flag->load())
                return;
            self->beginResetModel();
            self->m_result = std::move(res);
            self->endResetModel();
            self->m_running = false;
            Q_EMIT self->runningChanged();
            Q_EMIT self->finished();
        });
    });
}

void DuplicatesModel::cancel()
{
    if (m_cancel)
        m_cancel->store(true);
    if (m_running) {
        m_running = false;
        Q_EMIT runningChanged();
    }
}

// ---------------------------------------------------------------- compare

namespace {
QString statusName(CompareStatus s)
{
    switch (s) {
    case CompareStatus::LeftOnly: return QStringLiteral("left only");
    case CompareStatus::RightOnly: return QStringLiteral("right only");
    case CompareStatus::LeftNewer: return QStringLiteral("left newer");
    case CompareStatus::RightNewer: return QStringLiteral("right newer");
    case CompareStatus::Differ: return QStringLiteral("differ");
    case CompareStatus::Same: return QStringLiteral("same");
    }
    return {};
}
} // namespace

CompareModel::CompareModel(QObject *parent) : QAbstractListModel(parent) { qRegisterMetaType<SyncPlan>(); }
CompareModel::~CompareModel() { cancel(); }

QVariant CompareModel::data(const QModelIndex &index, int role) const
{
    if (!index.isValid() || index.row() >= rowCount())
        return {};
    const auto &e = m_entries[size_t(index.row())];
    switch (role) {
    case RelPathRole: return e.relPath;
    case StatusRole: return statusName(e.status);
    case DirRole: return e.isDir;
    case LeftSizeRole: return e.left ? QVariant(qulonglong(e.left->size)) : QVariant();
    case RightSizeRole: return e.right ? QVariant(qulonglong(e.right->size)) : QVariant();
    case LeftTimeRole: return e.left ? QVariant(e.left->modified.toLocalTime()) : QVariant();
    case RightTimeRole: return e.right ? QVariant(e.right->modified.toLocalTime()) : QVariant();
    }
    return {};
}

QHash<int, QByteArray> CompareModel::roleNames() const
{
    return {{RelPathRole, "relPath"}, {StatusRole, "status"}, {DirRole, "isDir"}, {LeftSizeRole, "leftSize"},
            {RightSizeRole, "rightSize"}, {LeftTimeRole, "leftTime"}, {RightTimeRole, "rightTime"}};
}

QVariantMap CompareModel::counts() const
{
    QVariantMap m;
    for (const auto &e : m_entries) {
        const auto k = statusName(e.status);
        m[k] = m.value(k).toInt() + 1;
    }
    return m;
}

void CompareModel::compare(const QString &left, const QString &right, bool hashContents)
{
    cancel();
    auto flag = std::make_shared<std::atomic_bool>(false);
    m_cancel = flag;
    m_running = true;
    Q_EMIT runningChanged();
    QPointer<CompareModel> self(this);
    QThreadPool::globalInstance()->start([self, flag, left, right, hashContents] {
        Xxh3Hasher hasher;
        CompareOptions opt;
        opt.hashContents = hashContents;
        opt.cancel = flag.get();
        auto entries = compareFolders(left, right, hasher, opt);
        QMetaObject::invokeMethod(qApp, [self, flag, left, right, entries = std::move(entries)]() mutable {
            if (!self || flag->load())
                return;
            self->beginResetModel();
            self->m_entries = std::move(entries);
            self->m_left = left;
            self->m_right = right;
            self->endResetModel();
            self->m_running = false;
            Q_EMIT self->runningChanged();
            Q_EMIT self->finished();
        });
    });
}

void CompareModel::cancel()
{
    if (m_cancel)
        m_cancel->store(true);
    if (m_running) {
        m_running = false;
        Q_EMIT runningChanged();
    }
}

SyncMode CompareModel::modeFromString(const QString &mode)
{
    if (mode == QLatin1String("mirror"))
        return SyncMode::Mirror;
    if (mode == QLatin1String("two-way"))
        return SyncMode::TwoWay;
    return SyncMode::Update;
}

QVariantMap CompareModel::preview(const QString &mode) const
{
    const auto p = plan(modeFromString(mode));
    int copies = 0, deletes = 0, dirs = 0;
    for (const auto &op : p.operations) {
        copies += op.kind == SyncOperation::Kind::Copy;
        deletes += op.kind == SyncOperation::Kind::Delete;
        dirs += op.kind == SyncOperation::Kind::MakeDir;
    }
    return {{QStringLiteral("operations"), int(p.operations.size())}, {QStringLiteral("copies"), copies},
            {QStringLiteral("deletes"), deletes}, {QStringLiteral("dirs"), dirs},
            {QStringLiteral("bytes"), qulonglong(p.bytesToCopy)}, {QStringLiteral("conflicts"), int(p.conflicts.size())}};
}

void CompareModel::sync(const QString &mode)
{
    if (!m_left.isEmpty())
        Q_EMIT syncRequested(plan(modeFromString(mode)));
}

// ---------------------------------------------------------------- actions

ActionsModel::ActionsModel(QObject *parent) : QAbstractListModel(parent), m_store(std::make_unique<ActionStore>())
{
    m_store->load();
}

void ActionsModel::setStorePath(const QString &path)
{
    beginResetModel();
    m_store = std::make_unique<ActionStore>(path);
    m_store->load();
    endResetModel();
    Q_EMIT countChanged();
}

QVariant ActionsModel::data(const QModelIndex &index, int role) const
{
    if (!index.isValid() || index.row() >= rowCount())
        return {};
    const auto &a = m_store->actions[size_t(index.row())];
    switch (role) {
    case NameRole: return a.name;
    case ProgramRole: return a.program;
    case ArgumentsRole: return a.arguments;
    case PerItemRole: return a.perItem;
    case WorkingDirRole: return a.workingDir;
    }
    return {};
}

QHash<int, QByteArray> ActionsModel::roleNames() const
{
    return {{NameRole, "name"}, {ProgramRole, "program"}, {ArgumentsRole, "arguments"},
            {PerItemRole, "perItem"}, {WorkingDirRole, "workingDir"}};
}

void ActionsModel::upsert(int row, const QString &name, const QString &program, const QString &arguments,
                          bool perItem, const QString &workingDir)
{
    CustomAction a{name, program, arguments, perItem, workingDir};
    if (row >= 0 && row < rowCount()) {
        m_store->actions[size_t(row)] = a;
        Q_EMIT dataChanged(index(row), index(row));
    } else {
        beginInsertRows({}, rowCount(), rowCount());
        m_store->actions.push_back(a);
        endInsertRows();
        Q_EMIT countChanged();
    }
    m_store->save();
}

void ActionsModel::removeAt(int row)
{
    if (row < 0 || row >= rowCount())
        return;
    beginRemoveRows({}, row, row);
    m_store->actions.erase(m_store->actions.begin() + row);
    endRemoveRows();
    m_store->save();
    Q_EMIT countChanged();
}

QString ActionsModel::preview(int row, const QStringList &paths) const
{
    if (row < 0 || row >= rowCount())
        return {};
    const auto inv = buildInvocations(m_store->actions[size_t(row)], paths);
    return inv.empty() ? QString() : inv.front().commandLine;
}

QStringList ActionsModel::run(int row, const QStringList &paths)
{
    QStringList errors;
    if (row >= 0 && row < rowCount())
        launch(m_store->actions[size_t(row)], paths, &errors);
    return errors;
}

} // namespace sexton::collections
