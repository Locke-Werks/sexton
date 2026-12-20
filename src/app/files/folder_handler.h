// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include <QObject>
#include <QString>
#include <QtQml/qqmlregistration.h>

#include <windows.h>

class QQmlEngine;
class QJSEngine;

namespace sexton::files {

// Folders other programs open (ShellExecute with no verb, "Show in folder")
// landing in Files, per user, the Directory Opus and XYplorer way
//: a new default verb on Directory and Drive
// in HKCU\Software\Classes,
//
//   Directory\shell            (default) = sextonfiles
//   Directory\shell\sextonfiles          MUIVerb = Open in Files
//   Directory\shell\sextonfiles\command  "<exe>" --open "%1"
//
// and the same under Drive. Folder\shell\open is left alone, so virtual
// folders, an explicit "open" verb and navigation inside Explorer windows
// keep going to Explorer. The class's previous HKCU default is kept in the
// verb key and put back exactly by unregister.
//
// `classes` is the root to write under: null for HKCU\Software\Classes; the
// tests pass a scratch key so the real one is never touched. Only the real
// root announces the change with SHChangeNotify(SHCNE_ASSOCCHANGED).
inline constexpr wchar_t kFolderVerb[] = L"sextonfiles";

bool RegisterFolderHandler(const QString& exePath, HKEY classes = nullptr);
bool UnregisterFolderHandler(HKEY classes = nullptr);
[[nodiscard]] bool IsFolderHandlerRegistered(HKEY classes = nullptr);

// The command line the verb runs for `exePath`.
[[nodiscard]] QString FolderHandlerCommand(const QString& exePath);

// The same for QML (Settings): registers the running executable.
class FolderHandler : public QObject {
    Q_OBJECT
    QML_ELEMENT
    QML_SINGLETON
    Q_PROPERTY(bool registered READ registered NOTIFY registeredChanged FINAL)

public:
    // No default argument: QML must go through create(), or it would build
    // an instance of its own.
    explicit FolderHandler(QObject* parent);
    static FolderHandler* instance();
    static FolderHandler* create(QQmlEngine*, QJSEngine*);

    [[nodiscard]] bool registered() const;
    // Returns whether the registry now says what was asked.
    Q_INVOKABLE bool setRegistered(bool on);

Q_SIGNALS:
    void registeredChanged();
};

}  // namespace sexton::files
