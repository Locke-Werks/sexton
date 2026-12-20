// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include <QObject>
#include <QPoint>
#include <QString>
#include <QStringList>
#include <QVariantList>
#include <QtQml/qqmlparserstatus.h>
#include <QtQml/qqmlregistration.h>

#include <cstdint>
#include <vector>

namespace sexton::files {

class ShellHostClient;

// What Explorer's shell extensions offer for a selection, fetched from and
// carried out by sexton-shellhost.exe: the context menu (as data, for
// Files to draw with the kit's Menu), Open with, Properties, and opening an
// item with its default or a named verb.
//
// Every call returns at once and answers by signal. Menus are data; the
// helper keeps the live menu until releaseMenu() or until it has built a few
// newer ones.
//
// Items carry the handler's canonical verb where it gives one ("open",
// "delete", "rename", "copy", "cut", "paste", "properties"). Files should
// route those to its own implementations (FileOperations, its rename
// editor, its clipboard) and send only the rest to invokeMenuItem, so a
// delete never raises the shell's confirmation dialog.
class ShellActions : public QObject, public QQmlParserStatus {
    Q_OBJECT
    QML_ELEMENT
    Q_INTERFACES(QQmlParserStatus)
    Q_PROPERTY(bool hostRunning READ hostRunning NOTIFY hostChanged FINAL)

public:
    explicit ShellActions(QObject* parent = nullptr);

    void classBegin() override;
    void componentComplete() override {}

    [[nodiscard]] bool hostRunning() const;

    // The menu for items that share a folder (paths are parsing paths).
    // Shift held: extended verbs too. Answered by menuReady or menuFailed.
    Q_INVOKABLE void requestMenu(const QStringList& paths, bool extended = false);
    // The menu for a folder's empty space (New, Paste, and what vendors add).
    Q_INVOKABLE void requestBackgroundMenu(const QString& folder, bool extended = false);
    Q_INVOKABLE void invokeMenuItem(const QString& token, int id, const QPoint& screenPos = {});
    Q_INVOKABLE void releaseMenu(const QString& token);

    // Answered by openWithReady: [{index, name, id, recommended, iconSource}].
    Q_INVOKABLE void requestOpenWith(const QString& path);
    Q_INVOKABLE void openWith(const QString& token, int index, const QStringList& paths);
    // Windows' own "choose an app" window, shown by the helper.
    Q_INVOKABLE void chooseApp(const QString& path);
    // The Properties sheet, shown by the helper as its own window.
    Q_INVOKABLE void showProperties(const QStringList& paths);
    // Opens with the default verb, or `verb` ("edit", "print", "runas").
    Q_INVOKABLE void open(const QString& path, const QString& verb = {});
    // Runs a context menu verb on items sharing a folder without showing the
    // menu: "pintohome", "unpinfromhome". Answers as action "verb:<verb>".
    Q_INVOKABLE void invokeVerb(const QStringList& paths, const QString& verb);
    // A drop onto a place Files cannot write itself (a zip, a phone, any
    // virtual folder), or of items with no path, carried out by the target's
    // own IDropTarget in the helper. `idList` is the source's Shell IDList
    // Array, used when there are no paths. Answers as action "drop".
    Q_INVOKABLE void dropInto(const QString& target, const QStringList& paths, const QByteArray& idList, int effect);

    // For the tests: a client other than the process-wide one.
    void setClient(ShellHostClient* client) { client_ = client; }

Q_SIGNALS:
    void hostChanged();
    // [{id, text, verb, separator, disabled, checked, radio, isDefault,
    //   iconSource, children}]; text keeps its & mnemonic marker.
    void menuReady(const QString& token, const QVariantList& items);
    void menuFailed(const QString& error);
    void openWithReady(const QString& token, const QVariantList& handlers);
    // action: "invoke", "openWith", "chooseApp", "properties", "open",
    // "verb:<verb>", "drop".
    // noAssociation: nothing is registered to open it; offer chooseApp.
    void actionFailed(const QString& action, const QString& error, bool noAssociation);
    void actionDone(const QString& action);

private:
    ShellHostClient& client() const;
    void fetchMenu(std::vector<std::uint8_t> payload);
    void simple(const QString& action, int op, std::vector<std::uint8_t> payload);

    ShellHostClient* client_ = nullptr;
};

}  // namespace sexton::files
