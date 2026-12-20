// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include "app/worker.h"

#include <QObject>
#include <QString>
#include <QStringList>
#include <QtQml/qqmlregistration.h>

#include <functional>

namespace sexton::files {

// What Files' own Properties shows for several items at once: how many,
// how much they hold (every file and folder inside, measured on the app
// pool and reported as it goes), what type and where, and the read-only and
// hidden attributes, which it can change. A single item's Properties stays
// the shell's own sheet, shown by sexton-shellhost.exe.
class SelectionInfo : public QObject {
    Q_OBJECT
    QML_ELEMENT
    // Parsing paths of items on disk; setting them starts measuring.
    Q_PROPERTY(QStringList paths READ paths WRITE setPaths NOTIFY pathsChanged FINAL)
    Q_PROPERTY(bool running READ running NOTIFY changed FINAL)
    // Files and folders within the selection, the selected ones included.
    Q_PROPERTY(int files READ files NOTIFY changed FINAL)
    Q_PROPERTY(int folders READ folders NOTIFY changed FINAL)
    Q_PROPERTY(qint64 bytes READ bytes NOTIFY changed FINAL)
    // The type all the selected items share, or empty when they differ.
    Q_PROPERTY(QString typeText READ typeText NOTIFY changed FINAL)
    // The folder they all sit in, or empty when they are in several.
    Q_PROPERTY(QString location READ location NOTIFY changed FINAL)
    // Of the selected items themselves: 0 none, 1 all, 2 some.
    Q_PROPERTY(int readOnly READ readOnly NOTIFY changed FINAL)
    Q_PROPERTY(int hidden READ hidden NOTIFY changed FINAL)

public:
    explicit SelectionInfo(QObject* parent = nullptr);
    ~SelectionInfo() override;

    [[nodiscard]] QStringList paths() const { return paths_; }
    void setPaths(const QStringList& paths);
    [[nodiscard]] bool running() const { return running_; }
    [[nodiscard]] int files() const { return s_.files; }
    [[nodiscard]] int folders() const { return s_.folders; }
    [[nodiscard]] qint64 bytes() const { return s_.bytes; }
    [[nodiscard]] QString typeText() const { return s_.typeText; }
    [[nodiscard]] QString location() const { return s_.location; }
    [[nodiscard]] int readOnly() const { return s_.readOnly; }
    [[nodiscard]] int hidden() const { return s_.hidden; }

    Q_INVOKABLE void refresh();
    Q_INVOKABLE void cancel();
    // Each of -1 (leave as it is), 0 (clear) or 1 (set), on the selected
    // items only. Answers with attributesApplied, then measures again.
    Q_INVOKABLE void setAttributes(int readOnly, int hidden);

    struct Summary {
        int files = 0;
        int folders = 0;
        qint64 bytes = 0;
        QString typeText;
        QString location;
        int readOnly = 0;
        int hidden = 0;
    };
    // Pool thread; public for the tests. `progress` sees the running
    // totals now and then.
    static Summary Measure(const QStringList& paths, const sexton::CancelToken& cancel,
                           const std::function<void(const Summary&)>& progress = {});
    // Pool thread. The paths that could not be changed, with why.
    static QStringList ApplyAttributes(const QStringList& paths, int readOnly, int hidden);

Q_SIGNALS:
    void pathsChanged();
    void changed();
    void attributesApplied(bool ok, const QStringList& errors);

private:
    QStringList paths_;
    Summary s_;
    bool running_ = false;
    sexton::CancelToken cancel_;
    quint64 generation_ = 0;
};

}  // namespace sexton::files
