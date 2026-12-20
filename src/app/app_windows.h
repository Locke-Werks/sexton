// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include <QList>
#include <QObject>
#include <QPointer>
#include <QString>
#include <QVariantMap>
#include <QtQml/qqmlregistration.h>

class QQmlEngine;
class QJSEngine;
class QQuickWindow;

namespace sexton {

// Opens Sexton's top-level windows by view id. Each id names a QML module
// and a component whose root is an AppWindow (it takes `appArgs`). "files"
// is registered by default; later views (launcher, operations) register
// their own id with RegisterView() before the first open().
//
// QML: `import Sexton.App` then `Apps.open("files", { path: "C:\\" })`.
class AppWindows : public QObject {
    Q_OBJECT
    QML_NAMED_ELEMENT(Apps)
    QML_SINGLETON

public:
    AppWindows(QQmlEngine& engine, QObject* parent);
    ~AppWindows() override;

    // The one instance, once the engine has made it (main() makes it eagerly).
    static AppWindows* instance();
    static AppWindows* create(QQmlEngine* engine, QJSEngine*);

    // Maps `id` to module/component. A later call for the same id replaces it.
    static void RegisterView(const QString& id, const QString& module, const QString& component);

    // Creates a window for `id` with `args` as its appArgs and shows it.
    // False if the id is unknown or its QML failed to load (reason logged).
    Q_INVOKABLE bool open(const QString& id, const QVariantMap& args = {});

    [[nodiscard]] QList<QQuickWindow*> windows() const;

Q_SIGNALS:
    void windowsChanged();

private:
    QQmlEngine& engine_;
    QList<QPointer<QQuickWindow>> windows_;
};

}  // namespace sexton
