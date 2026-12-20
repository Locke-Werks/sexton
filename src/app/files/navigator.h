// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include "location.h"

#include "app/worker.h"

#include <QObject>
#include <QString>
#include <QVariantList>
#include <QtQml/qqmlregistration.h>

#include <functional>
#include <vector>

namespace sexton::files {

// Where one Files window is, and how it got there: the address bar, the
// breadcrumb bar and back/forward/up.
//
// Every move that needs the shell (resolving typed text, reading ancestor
// names, listing a crumb's subfolders) runs on the app pool; a newer request
// supersedes an older one still in flight. Back, forward and up to a crumb
// reuse what was already resolved, so they are instant.
class Navigator : public QObject {
    Q_OBJECT
    QML_ELEMENT
    Q_PROPERTY(sexton::files::Location location READ location NOTIFY locationChanged FINAL)
    Q_PROPERTY(QString title READ title NOTIFY locationChanged FINAL)
    Q_PROPERTY(QString addressText READ addressText NOTIFY locationChanged FINAL)
    // [{title, location, iconSource, index}], outermost first.
    Q_PROPERTY(QVariantList breadcrumbs READ breadcrumbs NOTIFY locationChanged FINAL)
    // A file the last typed address named: its folder is shown and the view
    // should select this name. Empty otherwise.
    Q_PROPERTY(QString pendingSelection READ pendingSelection NOTIFY locationChanged FINAL)
    Q_PROPERTY(bool busy READ busy NOTIFY busyChanged FINAL)
    // Why the last navigation failed, for the address bar; cleared by the next success.
    Q_PROPERTY(QString error READ error NOTIFY errorChanged FINAL)
    Q_PROPERTY(bool canGoBack READ canGoBack NOTIFY historyChanged FINAL)
    Q_PROPERTY(bool canGoForward READ canGoForward NOTIFY historyChanged FINAL)
    Q_PROPERTY(bool canGoUp READ canGoUp NOTIFY locationChanged FINAL)
    // [{title, iconSource, steps}], nearest first, for the back and forward
    // buttons' drop-downs; pass `steps` to goBack/goForward.
    Q_PROPERTY(QVariantList backHistory READ backHistory NOTIFY historyChanged FINAL)
    Q_PROPERTY(QVariantList forwardHistory READ forwardHistory NOTIFY historyChanged FINAL)

public:
    explicit Navigator(QObject* parent = nullptr);
    ~Navigator() override;

    [[nodiscard]] Location location() const { return current_.location; }
    [[nodiscard]] QString title() const { return current_.location.displayName(); }
    [[nodiscard]] QString addressText() const { return current_.location.addressText(); }
    [[nodiscard]] QVariantList breadcrumbs() const;
    [[nodiscard]] QString pendingSelection() const { return selection_; }
    [[nodiscard]] bool busy() const { return busy_; }
    [[nodiscard]] QString error() const { return error_; }
    [[nodiscard]] bool canGoBack() const { return !back_.empty(); }
    [[nodiscard]] bool canGoForward() const { return !forward_.empty(); }
    [[nodiscard]] bool canGoUp() const { return current_.crumbs.size() >= 2; }
    [[nodiscard]] QVariantList backHistory() const;
    [[nodiscard]] QVariantList forwardHistory() const;

    // Address bar text: a path, UNC, %VAR%, shell: name, ::{CLSID}, a known
    // folder's name, or a name relative to the current folder.
    Q_INVOKABLE void navigate(const QString& text);
    Q_INVOKABLE void navigateTo(const sexton::files::Location& location);
    Q_INVOKABLE void goBack(int steps = 1);
    Q_INVOKABLE void goForward(int steps = 1);
    Q_INVOKABLE void goUp();
    Q_INVOKABLE void goHome();
    Q_INVOKABLE void goToCrumb(int index);
    // The subfolders a crumb's arrow drops down to; answered by
    // crumbChildrenReady.
    Q_INVOKABLE void requestCrumbChildren(int index);
    // Opens a shortcut the way Explorer does: one to a folder goes there;
    // anything else is answered by linkNotFolder for the caller to open.
    Q_INVOKABLE void followLink(const QString& path);

Q_SIGNALS:
    void locationChanged();
    void busyChanged();
    void errorChanged();
    void historyChanged();
    void navigationFailed(const QString& text, const QString& error);
    // [{title, location, iconSource}]
    void crumbChildrenReady(int index, const QVariantList& children);
    // `target` is the file system path the shortcut points at, or empty
    // when it points nowhere on disk or is broken.
    void linkNotFolder(const QString& path, const QString& target);

private:
    struct Entry {
        Location location;
        std::vector<Location> crumbs;
    };
    struct Resolved {
        Entry entry;
        QString select;
        QString error;
    };

    void start(std::function<Resolved()> work, const QString& text);
    void commit(Entry entry, const QString& select, bool record);
    void setBusy(bool busy);
    void setError(const QString& error);

    Entry current_;
    std::vector<Entry> back_;
    std::vector<Entry> forward_;
    QString selection_;
    QString error_;
    bool busy_ = false;
    quint64 generation_ = 0;
    sexton::CancelToken crumb_cancel_;
};

}  // namespace sexton::files
