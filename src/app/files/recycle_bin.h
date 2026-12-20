// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include <QObject>
#include <QString>
#include <QtQml/qqmlregistration.h>

namespace sexton::files {

// The Recycle Bin as a whole, across every drive: how much is in it, and
// emptying it. Restoring and deleting single items are FileOperations
// (restore, deletePermanently) on the bin's rows.
//
// empty() never shows Windows' confirmation, progress or sound: Files asks
// with its own dialog first. Both calls run on the app pool.
class RecycleBin : public QObject {
    Q_OBJECT
    QML_ELEMENT
    Q_PROPERTY(qint64 count READ count NOTIFY changed FINAL)
    Q_PROPERTY(qint64 bytes READ bytes NOTIFY changed FINAL)
    Q_PROPERTY(bool busy READ busy NOTIFY busyChanged FINAL)

public:
    explicit RecycleBin(QObject* parent = nullptr);

    [[nodiscard]] qint64 count() const { return count_; }
    [[nodiscard]] qint64 bytes() const { return bytes_; }
    [[nodiscard]] bool busy() const { return busy_; }

    Q_INVOKABLE void refresh();
    // Deletes everything in it for good. Answers with emptied.
    Q_INVOKABLE void empty();

    struct Totals {
        qint64 count = -1;
        qint64 bytes = -1;
    };
    // Pool thread; public for the tests, which only read.
    static Totals Query();

Q_SIGNALS:
    void changed();
    void busyChanged();
    void emptied(bool ok, const QString& error);

private:
    void setBusy(bool on);

    qint64 count_ = -1;
    qint64 bytes_ = -1;
    bool busy_ = false;
    quint64 generation_ = 0;
};

}  // namespace sexton::files
