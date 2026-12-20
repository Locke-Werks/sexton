// SPDX-License-Identifier: GPL-3.0-or-later
#include "sexton/history_model.h"

#include <QDir>
#include <QFileInfo>
#include <QtQml/qqml.h>

namespace sexton::history {

namespace {
QDateTime fromFileTime(std::uint64_t ft) {
    // FILETIME epoch is 1601; Unix epoch offset in 100 ns ticks.
    const qint64 ms = qint64((ft - 116444736000000000ull) / 10000);
    return QDateTime::fromMSecsSinceEpoch(ms, QTimeZone::UTC).toLocalTime();
}
QString q(const std::wstring& s) { return QString::fromStdWString(s); }
} // namespace

HistoryModel::HistoryModel(QObject* parent) : QAbstractListModel(parent) {}

void HistoryModel::setStore(Store* store) { store_ = store; }

Store& HistoryModel::store() {
    if (store_) return *store_;
    if (!own_) own_ = std::make_unique<Store>();
    return *own_;
}

int HistoryModel::rowCount(const QModelIndex& parent) const {
    return parent.isValid() ? 0 : int(rows_.size());
}

QVariant HistoryModel::data(const QModelIndex& index, int role) const {
    if (!index.isValid() || index.row() >= int(rows_.size())) return {};
    const Change& c = rows_[std::size_t(index.row())];
    switch (role) {
    case OpRole: return q(opName(c.op));
    case PidRole: return c.pid;
    case ImageRole: return q(c.image);
    case ProcessRole: return c.image.empty() ? QStringLiteral("pid %1").arg(c.pid)
                                             : QFileInfo(q(c.image)).fileName().toLower();
    case PathRole: return q(c.path);
    case NameRole: {
        QString n = QFileInfo(q(c.path)).fileName();
        if (!c.newPath.empty()) n += QStringLiteral(" \u2192 ") + QFileInfo(q(c.newPath)).fileName();
        return n;
    }
    case NewPathRole: return q(c.newPath);
    case TimeRole: return fromFileTime(c.time);
    case TimeTextRole: return formatTime(fromFileTime(c.time), QDateTime::currentDateTime());
    default: return {};
    }
}

QHash<int, QByteArray> HistoryModel::roleNames() const {
    return {{OpRole, "op"}, {PidRole, "pid"}, {ImageRole, "image"}, {ProcessRole, "process"},
            {PathRole, "path"}, {NameRole, "name"}, {NewPathRole, "newPath"}, {TimeRole, "time"},
            {TimeTextRole, "timeText"}};
}

QString HistoryModel::formatTime(const QDateTime& t, const QDateTime& now) {
    const QString hm = t.toString(QStringLiteral("HH:mm"));
    const qint64 days = t.date().daysTo(now.date());
    if (days == 0) return QStringLiteral("today ") + hm;
    if (days == 1) return QStringLiteral("yesterday ") + hm;
    return t.toString(QStringLiteral("yyyy-MM-dd HH:mm"));
}

void HistoryModel::reset(std::vector<Change> rows, QString subject) {
    beginResetModel();
    rows_ = std::move(rows);
    subject_ = std::move(subject);
    endResetModel();
    Q_EMIT countChanged();
}

void HistoryModel::showFile(const QString& path) {
    const QString native = QDir::toNativeSeparators(path);
    reset(store().lastWriters(native.toStdWString()), QFileInfo(native).fileName().toLower());
}

void HistoryModel::showFolder(const QString& folder, int days) {
    const QString native = QDir::toNativeSeparators(folder);
    const std::uint64_t since = nowFileTime() - std::uint64_t(std::max(days, 0)) * 864000000000ull;
    auto rows = store().folderTimeline(native.toStdWString(), since);
    std::reverse(rows.begin(), rows.end()); // newest at the top of the view
    reset(std::move(rows), QFileInfo(native).fileName().toLower());
}

void registerQmlTypes() {
    qmlRegisterType<HistoryModel>("Sexton.History", 1, 0, "HistoryModel");
}

} // namespace sexton::history
