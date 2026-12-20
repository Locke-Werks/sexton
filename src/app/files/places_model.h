// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include "location.h"

#include <QAbstractListModel>
#include <QtQml/qqmlparserstatus.h>
#include <QtQml/qqmlregistration.h>

#include <vector>

namespace sexton::files {

// The navigation pane's roots, in Explorer's groups and order:
//
//   quick      Home, then the folders pinned to Quick access (the list
//              Explorer keeps); the standard folders when that list cannot
//              be read
//   cloud      OneDrive and every other registered sync root (Dropbox, ...)
//   thispc     This PC, then each drive
//   libraries  the user's libraries
//   network    Network
//   recyclebin Recycle Bin
//
// Read on the app pool when created and on refresh(): drive letters and free
// space come from the volumes, which for a disconnected network drive can
// take a while.
class PlacesModel : public QAbstractListModel, public QQmlParserStatus {
    Q_OBJECT
    QML_ELEMENT
    Q_INTERFACES(QQmlParserStatus)
    Q_PROPERTY(bool loading READ loading NOTIFY loadingChanged FINAL)
    Q_PROPERTY(int count READ count NOTIFY countChanged FINAL)

public:
    enum Role {
        NameRole = Qt::UserRole + 1,
        LocationRole,
        GroupRole,
        KindRole,
        IconSourceRole,
        PathRole,
        ParsingNameRole,
        TotalBytesRole,  // drives only; -1 otherwise
        FreeBytesRole,
        DriveTypeRole,   // fixed, removable, network, optical, ram; empty for non-drives
        PinnedRole,      // pinned to Quick access
    };
    Q_ENUM(Role)

    struct Place {
        Location location;
        QString group;
        qint64 total = -1;
        qint64 free = -1;
        QString driveType;
        bool pinned = false;
    };

    explicit PlacesModel(QObject* parent = nullptr);
    ~PlacesModel() override;

    int rowCount(const QModelIndex& parent = {}) const override;
    QVariant data(const QModelIndex& index, int role) const override;
    QHash<int, QByteArray> roleNames() const override;

    void classBegin() override;
    void componentComplete() override {}

    [[nodiscard]] bool loading() const { return loading_; }
    [[nodiscard]] int count() const { return static_cast<int>(places_.size()); }

    Q_INVOKABLE void refresh();
    Q_INVOKABLE sexton::files::Location locationAt(int row) const;
    // Every PlacesModel in the process reads again, as after a pin or unpin.
    // Changes Explorer makes arrive by themselves: the pinned list's file is
    // watched.
    Q_INVOKABLE static void refreshAll();

    // Pool thread; public for the tests.
    static std::vector<Place> Read();
    // The folders pinned to Quick access, in Explorer's order, as parsing
    // names. False when the list could not be read at all. Pool thread.
    // With `locations`, each as a Location too: the folder itself, or the
    // Quick access entry standing for it when the folder cannot be reached
    // now (a drive that is not connected), which Explorer still lists.
    static bool PinnedFolders(QStringList& out, std::vector<Location>* locations = nullptr);

Q_SIGNALS:
    void loadingChanged();
    void countChanged();

private:
    std::vector<Place> places_;
    bool loading_ = false;
    quint64 generation_ = 0;
};

}  // namespace sexton::files
