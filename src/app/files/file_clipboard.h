// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include <QObject>
#include <QStringList>
#include <QUrl>
#include <QtQml/qqmlregistration.h>

class QMimeData;
class QQmlEngine;
class QJSEngine;

namespace sexton::files {

// Files on the system clipboard, the way Explorer puts them there, so a copy
// in Files pastes in Explorer and in any other app, and the other way round.
//
// Qt writes a QMimeData with URLs as CF_HDROP. A cut also sets "Preferred
// DropEffect" to DROPEFFECT_MOVE, which is how Explorer marks one; pasting a
// cut moves and then empties the clipboard, as Explorer does.
//
// Also the URL helpers drag and drop needs: text/uri-list for a drag's
// mimeData, and paths back out of a drop's urls.
class FileClipboard : public QObject {
    Q_OBJECT
    QML_ELEMENT
    QML_SINGLETON
    Q_PROPERTY(bool hasFiles READ hasFiles NOTIFY changed FINAL)
    Q_PROPERTY(bool isCut READ isCut NOTIFY changed FINAL)

public:
    explicit FileClipboard(QObject* parent);

    static FileClipboard* instance();
    static FileClipboard* create(QQmlEngine*, QJSEngine*);

    [[nodiscard]] bool hasFiles() const;
    [[nodiscard]] bool isCut() const;

    Q_INVOKABLE void copy(const QStringList& paths);
    Q_INVOKABLE void cut(const QStringList& paths);
    // The file system paths on the clipboard, from Files, Explorer or anyone.
    Q_INVOKABLE QStringList paths() const;
    // After a cut has been pasted.
    Q_INVOKABLE void clear();

    // For Drag.mimeData: { "text/uri-list": uriList(paths) }.
    Q_INVOKABLE static QString uriList(const QStringList& paths);
    // A drop's urls as local paths; anything not a local file is left out.
    Q_INVOKABLE static QStringList localPaths(const QList<QUrl>& urls);

    // The pieces, for the tests.
    static QMimeData* MakeMimeData(const QStringList& paths, bool cut);
    static bool IsCut(const QMimeData* data);

Q_SIGNALS:
    void changed();
};

}  // namespace sexton::files
