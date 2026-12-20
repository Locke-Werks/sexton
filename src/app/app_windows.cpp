// SPDX-License-Identifier: GPL-3.0-or-later
#include "app/app_windows.h"

#include <QHash>
#include <QQmlComponent>
#include <QQmlEngine>
#include <QQuickWindow>

#include <utility>

namespace sexton {

namespace {

struct View {
    QString module;
    QString component;
};

QHash<QString, View>& Views()
{
    static QHash<QString, View> views{
        {QStringLiteral("files"), {QStringLiteral("Sexton.Files"), QStringLiteral("Main")}},
    };
    return views;
}

AppWindows* g_instance = nullptr;

}  // namespace

AppWindows::AppWindows(QQmlEngine& engine, QObject* parent) : QObject(parent), engine_(engine)
{
    g_instance = this;
}

AppWindows::~AppWindows()
{
    if (g_instance == this) {
        g_instance = nullptr;
    }
}

AppWindows* AppWindows::instance()
{
    return g_instance;
}

AppWindows* AppWindows::create(QQmlEngine* engine, QJSEngine*)
{
    // One per process: main() may have made it before QML asked, and QML
    // must not take ownership of an instance C++ also holds.
    if (g_instance) {
        QJSEngine::setObjectOwnership(g_instance, QJSEngine::CppOwnership);
        return g_instance;
    }
    auto* made = new AppWindows(*engine, engine);
    QJSEngine::setObjectOwnership(made, QJSEngine::CppOwnership);
    return made;
}

void AppWindows::RegisterView(const QString& id, const QString& module, const QString& component)
{
    Views().insert(id, {module, component});
}

bool AppWindows::open(const QString& id, const QVariantMap& args)
{
    const auto it = Views().constFind(id);
    if (it == Views().constEnd()) {
        qWarning("sexton: no view named %s", qPrintable(id));
        return false;
    }
    QQmlComponent component(&engine_);
    component.loadFromModule(it->module, it->component);
    if (component.isError()) {
        qWarning("sexton: %s failed to load: %s", qPrintable(id), qPrintable(component.errorString()));
        return false;
    }
    QObject* object = component.createWithInitialProperties({{QStringLiteral("appArgs"), args}});
    auto* window = qobject_cast<QQuickWindow*>(object);
    if (!window) {
        qWarning("sexton: %s did not make a window: %s", qPrintable(id), qPrintable(component.errorString()));
        delete object;
        return false;
    }
    QQmlEngine::setObjectOwnership(window, QQmlEngine::CppOwnership);
    // Closing a window ends it; the app quits when the last one goes.
    connect(window, &QWindow::visibleChanged, this, [this, window](bool visible) {
        if (!visible) {
            windows_.removeAll(window);
            window->deleteLater();
            Q_EMIT windowsChanged();
        }
    });
    windows_.append(window);
    window->show();
    window->raise();
    window->requestActivate();
    Q_EMIT windowsChanged();
    return true;
}

QList<QQuickWindow*> AppWindows::windows() const
{
    QList<QQuickWindow*> out;
    for (const auto& w : windows_) {
        if (w) {
            out.append(w.data());
        }
    }
    return out;
}

}  // namespace sexton
