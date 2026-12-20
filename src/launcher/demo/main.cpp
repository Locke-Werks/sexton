// SPDX-License-Identifier: GPL-3.0-or-later
// sexton-launcher-demo: the launcher on its own. Press Win, type, Enter.
//
//   sexton-launcher-demo                 real launches (apps, files, web)
//   sexton-launcher-demo --test-log F    nothing launches; each Enter appends
//                                        the field's text as one line to F,
//                                        and "ready" is written once the hook
//                                        is up. Used by launcher_typing_stress.
#include "crt_quiet.h"
#include "sexton/launcher.h"

#include <QFile>
#include <QGuiApplication>
#include <QQuickItem>
#include <QQuickView>
#include <QScreen>

#include <windows.h>

using namespace sexton::launcher;
using namespace Qt::StringLiterals;

namespace {

class NullSink : public LaunchSink {
public:
    bool launchApp(const QString&, bool) override { return true; }
    bool openUri(const QString&) override { return true; }
    bool openFile(const QString&, bool) override { return true; }
    bool searchWeb(const QString&) override { return true; }
};

void AppendLine(const QString& path, const QString& line)
{
    QFile f(path);
    if (f.open(QIODevice::Append | QIODevice::Text)) {
        f.write(line.toUtf8() + '\n');
    }
}

// SetForegroundWindow is honoured for the process that sent the last input;
// the hook's mask key makes that us. The attach is the fallback when some
// other input slipped in between.
void BringToFront(HWND hwnd)
{
    if (SetForegroundWindow(hwnd) && GetForegroundWindow() == hwnd) {
        return;
    }
    const HWND fg = GetForegroundWindow();
    const DWORD fgThread = fg ? GetWindowThreadProcessId(fg, nullptr) : 0;
    const DWORD self = GetCurrentThreadId();
    if (fgThread && fgThread != self && AttachThreadInput(self, fgThread, TRUE)) {
        BringWindowToTop(hwnd);
        SetForegroundWindow(hwnd);
        AttachThreadInput(self, fgThread, FALSE);
    }
}

}  // namespace

int main(int argc, char** argv)
{
    QGuiApplication app(argc, argv);
    app.setQuitOnLastWindowClosed(false);

    QString testLog;
    const QStringList args = app.arguments();
    if (const qsizetype i = args.indexOf(u"--test-log"_s); i >= 0 && i + 1 < args.size()) {
        testLog = args.at(i + 1);
    }

    // --search <text>: one web search through the production path, then exit.
    if (const qsizetype i = args.indexOf(u"--search"_s); i >= 0 && i + 1 < args.size()) {
        const DefaultBrowser b = DetectDefaultBrowser();
        qInfo("default browser progid=%s edge=%d", qPrintable(b.progId), int(b.isEdge));
        return SearchWeb(args.at(i + 1)) ? 0 : 1;
    }

    NullSink nullSink;
    ShellLaunchSink shellSink;
    LaunchSink* sink = testLog.isEmpty() ? static_cast<LaunchSink*>(&shellSink) : &nullSink;

    AppCatalog catalog;
    LauncherController controller(sink);
    controller.setAppCatalog(&catalog);
    controller.setBrowserName(DetectDefaultBrowser().name);
    if (testLog.isEmpty()) {
        catalog.load();
    }

    QQuickView view;
    view.setFlags(Qt::FramelessWindowHint | Qt::Tool | Qt::WindowStaysOnTopHint);
    view.setColor(Qt::transparent);
    view.setResizeMode(QQuickView::SizeViewToRootObject);
    view.setInitialProperties({{u"controller"_s, QVariant::fromValue(static_cast<QObject*>(&controller))}});
    view.setSource(QUrl(u"qrc:/sexton/launcher/Launcher.qml"_s));
    if (view.status() != QQuickView::Ready) {
        return 2;
    }

    KeyHook hook;
    bool awaitingFocus = false;

    auto focused = [&] {
        if (awaitingFocus && QGuiApplication::focusWindow() == &view) {
            awaitingFocus = false;
            hook.endBuffering(quintptr(GetFocus() ? GetFocus() : reinterpret_cast<HWND>(view.winId())));
        }
    };
    QObject::connect(&app, &QGuiApplication::focusWindowChanged, &app, [&](QWindow*) { focused(); });

    QObject::connect(&hook, &KeyHook::startPressed, &app, [&] {
        if (view.isVisible() && QGuiApplication::focusWindow() == &view) {
            // Win again while open closes it, like Start.
            controller.reset();
            view.hide();
            hook.endBuffering();
            return;
        }
        controller.reset();
        QScreen* screen = QGuiApplication::screenAt(QCursor::pos());
        if (!screen) {
            screen = QGuiApplication::primaryScreen();
        }
        const QRect g = screen->availableGeometry();
        view.setPosition(g.x() + (g.width() - 680) / 2, g.y() + g.height() / 3);
        awaitingFocus = true;
        view.show();
        BringToFront(reinterpret_cast<HWND>(view.winId()));
        view.requestActivate();
        QMetaObject::invokeMethod(view.rootObject(), "focusField");
        focused();
    });

    QObject::connect(&controller, &LauncherController::closeRequested, &app, [&] { view.hide(); });
    QObject::connect(&view, &QWindow::activeChanged, &app, [&] {
        if (!view.isActive() && view.isVisible() && !awaitingFocus) {
            controller.reset();
            view.hide();
        }
    });
    if (!testLog.isEmpty()) {
        QObject::connect(&controller, &LauncherController::aboutToActivate, &app,
                         [&](const QString& text, int) { AppendLine(testLog, text); });
    }
    QObject::connect(&controller, &LauncherController::openFolder, &app,
                     [](const QString& p) { qInfo("openFolder %s", qPrintable(p)); });
    QObject::connect(&controller, &LauncherController::showInFolder, &app,
                     [](const QString& p) { qInfo("showInFolder %s", qPrintable(p)); });

    if (!hook.start()) {
        qWarning("keyboard hook not installed (Ossuary is the shell, or the hook was refused)");
        if (!testLog.isEmpty()) {
            AppendLine(testLog, u"nohook"_s);
        }
        return 3;
    }
    if (!testLog.isEmpty()) {
        AppendLine(testLog, u"ready"_s);
    }
    return app.exec();
}
