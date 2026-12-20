// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include <QHash>
#include <QObject>
#include <QQmlEngine>
#include <QString>
#include <QVariantMap>
#include <QtQml/qqmlregistration.h>

namespace sexton::files {

// How each folder was last shown, as Explorer keeps it in its bags: the
// view (details or icons), the sort, and the size of a window opened on it.
// One store per process, kept in the user's settings (QSettings, key
// apps/files/folderViews) as one JSON value, capped at the most recently
// used kCap folders.
//
// Read once on the app pool at startup and written back on the pool a
// moment after a change, so no registry access happens on the GUI thread.
// Until the read is in, get() answers {} and `ready` is false; `readyChanged`
// says when to look again.
class FolderViews : public QObject {
    Q_OBJECT
    QML_ELEMENT
    QML_SINGLETON
    Q_PROPERTY(bool ready READ ready NOTIFY readyChanged FINAL)

public:
    static constexpr int kCap = 400;

    explicit FolderViews(QObject* parent);
    ~FolderViews() override;

    static FolderViews* instance();
    static FolderViews* create(QQmlEngine*, QJSEngine*);

    [[nodiscard]] bool ready() const { return ready_; }

    // {iconView, sortColumn, sortOrder, width, height}, each only when it
    // was recorded; {} for a folder never recorded.
    Q_INVOKABLE QVariantMap get(const QString& folder) const;
    // Merges `values` into the folder's record and makes it the most
    // recently used.
    Q_INVOKABLE void put(const QString& folder, const QVariantMap& values);
    [[nodiscard]] int count() const { return static_cast<int>(views_.size()); }

    // The key a folder is filed under: its parsing name, case folded, with
    // no trailing separator except on a drive root. Public for the tests.
    static QString Key(const QString& folder);
    // For the tests: forget what is loaded and read the settings again,
    // synchronously, on the calling thread.
    void reloadNow();
    // For the tests: write now, on the calling thread.
    void saveNow();

Q_SIGNALS:
    void readyChanged();

private:
    struct View {
        QVariantMap values;
        qint64 used = 0;
    };
    static QHash<QString, View> Load();
    // `generation` orders snapshots: an older one never overwrites a newer.
    static void Save(const QHash<QString, View>& views, quint64 generation);
    void scheduleSave();

    QHash<QString, View> views_;
    bool ready_ = false;
    bool save_pending_ = false;
    qint64 clock_ = 0;
};

}  // namespace sexton::files
