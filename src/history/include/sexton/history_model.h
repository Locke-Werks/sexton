// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

// QML-facing list of history rows. Register with sexton::history::registerQmlTypes()
// (module "Sexton.History" 1.0), then use History.qml from qrc:/qt/qml/Sexton/History/.
// Reads the store only; it never starts a trace.

#include <QAbstractListModel>
#include <QDateTime>
#include <memory>
#include <vector>

#include "sexton/history.h"

namespace sexton::history {

class HistoryModel : public QAbstractListModel {
    Q_OBJECT
    Q_PROPERTY(int count READ rowCount NOTIFY countChanged)
    Q_PROPERTY(QString subject READ subject NOTIFY countChanged)

public:
    enum Role { OpRole = Qt::UserRole + 1, PidRole, ImageRole, ProcessRole, PathRole, NameRole,
                NewPathRole, TimeRole, TimeTextRole };

    explicit HistoryModel(QObject* parent = nullptr);

    // Uses its own read-only Store on defaultRoot() unless one is supplied (not owned).
    void setStore(Store* store);

    int rowCount(const QModelIndex& parent = {}) const override;
    QVariant data(const QModelIndex& index, int role) const override;
    QHash<int, QByteArray> roleNames() const override;

    QString subject() const { return subject_; }

    Q_INVOKABLE void showFile(const QString& path);
    Q_INVOKABLE void showFolder(const QString& folder, int days = 7);

    // "today 20:14", "yesterday 09:02", otherwise "2026-12-17 09:02".
    static QString formatTime(const QDateTime& local, const QDateTime& now);

Q_SIGNALS:
    void countChanged();

private:
    void reset(std::vector<Change> rows, QString subject);
    Store& store();

    Store* store_ = nullptr;
    std::unique_ptr<Store> own_;
    std::vector<Change> rows_;
    QString subject_;
};

void registerQmlTypes();

} // namespace sexton::history
