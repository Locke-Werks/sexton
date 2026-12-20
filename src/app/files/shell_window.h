// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include "location.h"

#include <QObject>
#include <QPointer>
#include <QString>
#include <QTimer>
#include <QWindow>
#include <QtQml/qqmlregistration.h>

#include <windows.h>

#include <memory>

namespace sexton::files {

class FolderBrowser;
struct ShellWindowEntry;

// A Files window's entry in IShellWindows, the list "Show in folder"
// (SHOpenFolderAndSelectItems), scripts and installers read to find folder
// windows.
//
// The window registers as a folder window (under both classes, see
// kWindowClasses) showing its folder's ID list, updated on every navigation
// and revoked when the window goes. Its object answers the calls that list's clients make:
// IWebBrowserApp (HWND, location, visibility, Navigate, Quit),
// IServiceProvider (every service falls through to QueryInterface) and
// IShellBrowser::QueryActiveShellView, whose IShellView::SelectItem is how
// "Show in folder" names the item to select.
//
// The object lives on the GUI thread, which is a message-pumping STA, and
// never blocks there: calls into the collection itself (Register,
// OnNavigate, Revoke), which cross into Explorer's process or the fallback
// host, run on a thread of their own, and the one piece of shell work an
// incoming call needs (naming the selected item) runs on the app pool.
class FolderWindowLink : public QObject {
    Q_OBJECT
    QML_ELEMENT
    Q_PROPERTY(QWindow* window READ window WRITE setWindow NOTIFY windowChanged FINAL)
    Q_PROPERTY(sexton::files::Location location READ location WRITE setLocation NOTIFY locationChanged FINAL)
    // The collection accepted the window (set asynchronously).
    Q_PROPERTY(bool registered READ registered NOTIFY registeredChanged FINAL)

public:
    explicit FolderWindowLink(QObject* parent = nullptr);
    ~FolderWindowLink() override;

    [[nodiscard]] QWindow* window() const { return window_; }
    void setWindow(QWindow* window);
    [[nodiscard]] Location location() const { return location_; }
    void setLocation(const Location& location);
    [[nodiscard]] bool registered() const { return registered_; }

    // For the tests: a plain Win32 window instead of a QWindow.
    void setHwnd(HWND hwnd);

    // For `ms` after a window opens on a path, it also answers lookups for
    // the folder above. SHOpenFolderAndSelectItems given a folder and no
    // items opens that folder by its verb but then looks for a window on
    // its parent, to select the folder in it; Explorer's own windows do the
    // same. A SelectItem through that entry names an item outside the
    // window's folder: selectRequested's parsingPath says where. Navigating
    // ends the offer.
    Q_INVOKABLE void offerParent(int ms);

    // The classes every Files window registers under, once each. Lookups
    // match the class exactly, and which one "Show in folder" asks for is
    // not documented: SWC_EXPLORER is Explorer's documented class, and
    // SWC_BROWSER is what the Files launcher registers and is known to be
    // found with. Both, until the VM shows which is needed.
    static constexpr int kWindowClasses[] = {0 /* SWC_EXPLORER */, 1 /* SWC_BROWSER */};

Q_SIGNALS:
    void windowChanged();
    void locationChanged();
    void registeredChanged();
    // SelectItem: `name` is the item's name in the folder (its file name on
    // disk). The flags are IShellView's: deselect the rest first, and start
    // a rename on it.
    void selectRequested(const QString& name, const QString& parsingPath, bool deselectOthers, bool edit);
    // IWebBrowserApp::Navigate to a path, put_Visible(true), Quit.
    void navigateRequested(const QString& address);
    void activateRequested();
    void closeRequested();

private:
    friend class FolderBrowser;

    // `moved`: the folder changed, so the entries follow it.
    void sync(bool moved);
    void unregister();
    void setRegistered(bool on);
    void registerParent();
    void dropParent();

    QPointer<QWindow> window_;
    HWND hwnd_ = nullptr;
    Location location_;
    FolderBrowser* browser_ = nullptr;
    FolderBrowser* parent_browser_ = nullptr;
    std::shared_ptr<ShellWindowEntry> entry_;
    bool registered_ = false;
    unsigned long long parent_until_ = 0;  // GetTickCount64 the parent offer ends at
    bool parent_resolving_ = false;
    QTimer parent_timer_;
};

}  // namespace sexton::files
