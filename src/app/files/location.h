// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include <QByteArray>
#include <QMetaType>
#include <QString>
#include <QtQml/qqmlregistration.h>

namespace sexton::files {

// A place in the shell namespace: a folder on disk, a drive, This PC, the
// Recycle Bin, a library, a network server. Backed by the item's absolute ID
// list, which is what the shell itself navigates by, so a virtual folder
// with no path is as addressable as C:\Windows.
//
// A value type: cheap to copy, safe to hold on the GUI thread. Creating one
// (resolving a path, reading display names) is shell work and happens on a
// pool thread; see shell_namespace.h.
class Location {
    Q_GADGET
    QML_VALUE_TYPE(location)
    Q_PROPERTY(bool valid READ valid FINAL)
    // SIGDN_DESKTOPABSOLUTEPARSING: a path for file system items,
    // "::{CLSID}" forms for virtual ones. Parses back to the same item.
    Q_PROPERTY(QString parsingName READ parsingName FINAL)
    // What Explorer shows: "Local Disk (C:)", "Downloads", "Recycle Bin".
    Q_PROPERTY(QString displayName READ displayName FINAL)
    // The file system path, or empty for a virtual folder.
    Q_PROPERTY(QString path READ path FINAL)
    // What the address bar shows while editing: the path when there is one,
    // else the display name, which parses back to the same place.
    Q_PROPERTY(QString addressText READ addressText FINAL)
    // folder, drive, archive (a zip), file, desktop, thispc, home, library,
    // libraries, network, recyclebin, virtual
    Q_PROPERTY(QString kind READ kind FINAL)
    Q_PROPERTY(bool isFileSystem READ isFileSystem FINAL)
    Q_PROPERTY(QString iconSource READ iconSource FINAL)

public:
    Location() = default;

    [[nodiscard]] bool valid() const { return !id_list_.isEmpty(); }
    [[nodiscard]] QString parsingName() const { return parsing_; }
    [[nodiscard]] QString displayName() const { return display_; }
    [[nodiscard]] QString path() const { return path_; }
    [[nodiscard]] QString addressText() const { return path_.isEmpty() ? display_ : path_; }
    [[nodiscard]] QString kind() const { return kind_; }
    [[nodiscard]] bool isFileSystem() const { return !path_.isEmpty(); }
    [[nodiscard]] QString iconSource() const;
    [[nodiscard]] QByteArray idList() const { return id_list_; }
    // SFGAO_* bits read when the location was made.
    [[nodiscard]] quint32 attributes() const { return attributes_; }

    // The same place: parsing names compare without case, as the shell
    // compares them.
    Q_INVOKABLE [[nodiscard]] bool equals(const sexton::files::Location& other) const;
    friend bool operator==(const Location& a, const Location& b) { return a.equals(b); }

    // For the COM-side factory only.
    static Location make(QByteArray id_list, QString parsing, QString display, QString path, QString kind,
                         quint32 attributes);

private:
    QByteArray id_list_;
    QString parsing_;
    QString display_;
    QString path_;
    QString kind_;
    quint32 attributes_ = 0;
};

}  // namespace sexton::files
