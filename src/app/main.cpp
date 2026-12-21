// SPDX-License-Identifier: GPL-3.0-or-later
// sexton.exe: the file manager window and the Win-key launcher, one process
// per user session. Folders other programs open arrive here as
// `sexton.exe --open "<path>"` (see files/folder_handler.h); a second copy
// forwards its arguments to the first and exits.
//
//   sexton.exe [path]              open a files window (in the running copy)
//   sexton.exe --background        start the launcher with no window (Run key)
//   sexton.exe --quit              ask the running copy to exit
//   sexton.exe --autostart on|off  add or remove the per-user Run entry
//   sexton.exe --register-folders / --unregister-folders

#include <QCursor>
#include <QDir>
#include <QDirIterator>
#include <QFileInfo>
#include <QFontDatabase>
#include <QGuiApplication>
#include <QIcon>
#include <QImage>
#include <QPixmap>
#include <QQmlApplicationEngine>
#include <QQmlContext>
#include <QQuickItem>
#include <QQuickView>
#include <QQuickWindow>
#include <QScreen>
#include <QSGRendererInterface>
#include <QVariantMap>

#include <windows.h>
#include <shobjidl.h>

#include <cstring>

#include "app/app_windows.h"
#include "folder_handler.h"
#include "integration.h"
#include "sexton_index_search.h"
#include "single_instance.h"

#include "sexton/agentclient.h"
#include "sexton/archive.h"
#include "sexton/history_model.h"
#include "sexton/index_client.h"
#include "sexton/inspector.h"
#include "sexton/launcher.h"
#include "sexton/ops.h"

#include <QtQml/qqmlextensionplugin.h>

Q_IMPORT_QML_PLUGIN(Sexton_UiPlugin)
Q_IMPORT_QML_PLUGIN(Sexton_AppPlugin)
Q_IMPORT_QML_PLUGIN(Sexton_FilesPlugin)
Q_IMPORT_QML_PLUGIN(Sexton_OpsPlugin)
Q_IMPORT_QML_PLUGIN(Sexton_CollectionsPlugin)
Q_IMPORT_QML_PLUGIN(Sexton_InspectorPlugin)

namespace {

using namespace Qt::StringLiterals;

QString ExePath()
{
    wchar_t buffer[MAX_PATH * 2] = {};
    const DWORD n = GetModuleFileNameW(nullptr, buffer, static_cast<DWORD>(std::size(buffer)));
    return QString::fromWCharArray(buffer, static_cast<qsizetype>(n));
}

void LoadFonts()
{
    // Cascadia Mono ships with Windows Terminal but not with Windows itself,
    // so numbers would fall back to Consolas on a clean machine.
    QDirIterator it(QStringLiteral(":/sexton/fonts"), {QStringLiteral("*.woff2"), QStringLiteral("*.ttf")});
    while (it.hasNext()) {
        const QString path = it.next();
        if (QFontDatabase::addApplicationFont(path) < 0) {
            qInfo("sexton: font %s not loaded; using the system copy if any", qPrintable(path));
        }
    }
}

// HKCU Run, written by the user's own process: the installer runs this as
// the signed-in user, since an elevated write would land in the admin's hive.
int SetAutostart(bool on)
{
    HKEY key = nullptr;
    if (RegCreateKeyExW(HKEY_CURRENT_USER, L"Software\\Microsoft\\Windows\\CurrentVersion\\Run", 0, nullptr, 0,
                        KEY_SET_VALUE, nullptr, &key, nullptr) != ERROR_SUCCESS) {
        return 5;
    }
    LONG rc = ERROR_SUCCESS;
    if (on) {
        const std::wstring cmd = L"\"" + ExePath().toStdWString() + L"\" --background";
        rc = RegSetValueExW(key, L"Sexton", 0, REG_SZ, reinterpret_cast<const BYTE*>(cmd.c_str()),
                            static_cast<DWORD>((cmd.size() + 1) * sizeof(wchar_t)));
    } else {
        rc = RegDeleteValueW(key, L"Sexton");
        if (rc == ERROR_FILE_NOT_FOUND) {
            rc = ERROR_SUCCESS;
        }
    }
    RegCloseKey(key);
    return rc == ERROR_SUCCESS ? 0 : 5;
}

// The launcher's file results, from sexton-indexd.
class IndexFileProvider final : public sexton::launcher::FileProvider {
public:
    std::vector<sexton::launcher::Item> query(const QString& text, int limit) override
    {
        std::vector<sexton::launcher::Item> out;
        if (!client_.connected() && !client_.connect(200)) {
            return out;
        }
        // The launcher searches by name. A leading "/" makes the rest a regex
        // over the index ("/^readme\.md$", "/src/.*\.cpp$"): the one way into
        // regex mode from here, since there is no mode switch in the launcher.
        const bool regex = text.startsWith(u'/') && text.size() > 1;
        const std::wstring q = (regex ? text.mid(1) : text).toStdWString();
        auto reply = client_.search(q, regex ? sexton::index::ClientMode::regex : sexton::index::ClientMode::name,
                                    static_cast<uint32_t>(limit));
        if (!reply) {
            client_.disconnect();  // the service restarted; reconnect next time
            return out;
        }
        for (const sexton::index::ClientResult& r : reply->results) {
            sexton::launcher::Item item;
            item.target = QString::fromStdWString(r.path);
            const QFileInfo fi(item.target);
            item.name = fi.fileName();
            item.detail = QDir::toNativeSeparators(fi.absolutePath());
            sexton::launcher::ClassifyPath(item, (r.attributes & FILE_ATTRIBUTE_DIRECTORY) != 0);
            // The ranker scores names against the typed text, which a pattern
            // never resembles; the service already matched these, so they rank as exact.
            if (regex) {
                item.key = sexton::launcher::SearchKey(text);
            }
            out.push_back(std::move(item));
        }
        return out;
    }

private:
    sexton::index::IndexClient client_;
};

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

struct Args {
    QString path;
    bool background = false;
    bool quit = false;
};

Args Parse(const QStringList& args)
{
    Args a;
    for (qsizetype i = 1; i < args.size(); ++i) {
        if (args[i] == "--open"_L1 && i + 1 < args.size()) {
            a.path = args[++i];
        } else if (args[i] == "--background"_L1) {
            a.background = true;
        } else if (args[i] == "--quit"_L1) {
            a.quit = true;
        } else if (!args[i].startsWith("--"_L1)) {
            a.path = args[i];
        }
    }
    return a;
}

}  // namespace

int main(int argc, char* argv[])
{
    // Verbs that run without a window, for the installer.
    for (int i = 1; i < argc; ++i) {
        if (std::strcmp(argv[i], "--register-folders") == 0) {
            return sexton::files::RegisterFolderHandler(ExePath()) ? 0 : 4;
        }
        if (std::strcmp(argv[i], "--unregister-folders") == 0) {
            return sexton::files::UnregisterFolderHandler() ? 0 : 4;
        }
        if (std::strcmp(argv[i], "--autostart") == 0 && i + 1 < argc) {
            return SetAutostart(std::strcmp(argv[i + 1], "off") != 0);
        }
    }

    QQuickWindow::setGraphicsApi(QSGRendererInterface::Direct3D11);
    QGuiApplication app(argc, argv);
    QGuiApplication::setApplicationName(QStringLiteral("Sexton"));
    QGuiApplication::setOrganizationName(QStringLiteral("Locke Werks"));
    QGuiApplication::setApplicationVersion(QStringLiteral(SEXTON_VERSION_STRING));

    // Qt only draws an icon it was given; without this the taskbar button of
    // a running window shows the generic one, whatever the exe carries.
    {
        QIcon icon;
        for (const int px : {16, 20, 24, 32, 40, 48, 64, 256}) {
            if (HICON h = static_cast<HICON>(LoadImageW(GetModuleHandleW(nullptr), MAKEINTRESOURCEW(1), IMAGE_ICON, px, px, LR_DEFAULTCOLOR))) {
                icon.addPixmap(QPixmap::fromImage(QImage::fromHICON(h)));
                DestroyIcon(h);
            }
        }
        if (!icon.isNull())
            QGuiApplication::setWindowIcon(icon);
    }
    // The same identity the installer stamps on the Start menu shortcut, so
    // a running window groups with its pinned button.
    SetCurrentProcessExplicitAppUserModelID(L"LockeWerks.Sexton");

    const QStringList rawArgs = QGuiApplication::arguments();
    const Args args = Parse(rawArgs);

    if (sexton::SingleInstance::Forward(rawArgs)) {
        return 0;
    }
    if (args.quit) {
        return 0;  // nothing running
    }
    sexton::SingleInstance instance;
    if (!instance.listen()) {
        // Lost a start-up race to another copy; hand it the request instead.
        return sexton::SingleInstance::Forward(rawArgs, 5000) ? 0 : 6;
    }

    LoadFonts();

    // The agent for S:, started at launch so its mirrored index is warm by
    // the time anyone searches the share.
    sexton::agent::Client agent;
    agent.start();
    sexton::files::SextonIndexProvider::SetShareSearch(
        [&agent](const QString& root, const QString& text, int limit) {
            std::vector<QString> out;
            QMetaObject::invokeMethod(&agent, [&] {
                if (!agent.isOnline()) {
                    return;
                }
                for (const sexton::agent::Entry& e : agent.searchLocal(text, limit, root)) {
                    out.push_back(agent.toLocal(e.path));
                }
            }, Qt::BlockingQueuedConnection);
            return out;
        });

    sexton::archive::setEngineDllPath(std::filesystem::path(ExePath().toStdWString()).parent_path() / L"sexton-7z.dll");

    sexton::inspector::Inspector inspector;
    auto thumbs = new sexton::inspector::ThumbnailService(sexton::inspector::makeInProcessShellThumbnailSource());
    sexton::history::registerQmlTypes();
    sexton::history::HistoryModel history;
    sexton::core::Operations::instance();

    QQmlApplicationEngine engine;
    engine.addImageProvider(QStringLiteral("thumb"), new sexton::inspector::ThumbImageProvider(thumbs));
    sexton::Integration host(&agent, &inspector, thumbs, &history);
    engine.rootContext()->setContextProperty(QStringLiteral("Host"), &host);

    // After the engine, so it is destroyed first: its windows belong to the
    // engine's context.
    sexton::AppWindows windows(engine, nullptr);
    auto openFiles = [&windows](const QString& path) {
        QVariantMap open;
        if (!path.isEmpty()) {
            open.insert(QStringLiteral("path"), QDir::toNativeSeparators(path));
        }
        return windows.open(QStringLiteral("files"), open);
    };
    QObject::connect(&host, &sexton::Integration::openRequested, &app, [&](const QString& p) { openFiles(p); });

    // ------------------------------------------------------- launcher ---
    sexton::launcher::ShellLaunchSink sink;
    sexton::launcher::AppCatalog catalog;
    IndexFileProvider files;
    sexton::launcher::LauncherController controller(&sink);
    controller.setAppCatalog(&catalog);
    controller.setFileProvider(&files);
    controller.setBrowserName(sexton::launcher::DetectDefaultBrowser().name);

    QQuickView view;
    view.setFlags(Qt::FramelessWindowHint | Qt::Tool | Qt::WindowStaysOnTopHint);
    view.setColor(Qt::transparent);
    view.setResizeMode(QQuickView::SizeViewToRootObject);
    view.setInitialProperties({{u"controller"_s, QVariant::fromValue(static_cast<QObject*>(&controller))}});
    view.setSource(QUrl(u"qrc:/sexton/launcher/Launcher.qml"_s));
    const bool launcherReady = view.status() == QQuickView::Ready;
    if (!launcherReady) {
        qWarning("sexton: launcher view failed to load");
    }

    sexton::launcher::KeyHook hook;
    bool awaitingFocus = false;
    auto focused = [&] {
        if (awaitingFocus && QGuiApplication::focusWindow() == &view) {
            awaitingFocus = false;
            hook.endBuffering(quintptr(GetFocus() ? GetFocus() : reinterpret_cast<HWND>(view.winId())));
        }
    };
    QObject::connect(&app, &QGuiApplication::focusWindowChanged, &app, [&](QWindow*) { focused(); });
    QObject::connect(&hook, &sexton::launcher::KeyHook::startPressed, &app, [&] {
        if (view.isVisible() && QGuiApplication::focusWindow() == &view) {
            // Win again while open closes it, as Start does.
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
    QObject::connect(&controller, &sexton::launcher::LauncherController::closeRequested, &app, [&] { view.hide(); });
    QObject::connect(&view, &QWindow::activeChanged, &app, [&] {
        if (!view.isActive() && view.isVisible() && !awaitingFocus) {
            controller.reset();
            view.hide();
        }
    });
    QObject::connect(&controller, &sexton::launcher::LauncherController::openFolder, &app, [&](const QString& p) {
        view.hide();
        openFiles(p);
    });
    QObject::connect(&controller, &sexton::launcher::LauncherController::showInFolder, &app, [&](const QString& p) {
        view.hide();
        openFiles(QFileInfo(p).absolutePath());
    });

    const bool hooked = launcherReady && hook.start();
    if (hooked) {
        catalog.load();
        // The launcher outlives the last files window, as Start outlives Explorer's.
        QGuiApplication::setQuitOnLastWindowClosed(false);
    } else {
        qInfo("sexton: win-key launcher not active (ossuary is the shell, or the hook was refused)");
    }

    QObject::connect(&instance, &sexton::SingleInstance::received, &app, [&](const QStringList& forwarded) {
        const Args a = Parse(forwarded);
        if (a.quit) {
            QGuiApplication::quit();
            return;
        }
        if (!a.background) {
            openFiles(a.path);
        }
    });

    if (!args.background && !openFiles(args.path)) {
        return 1;
    }
    if (args.background && !hooked) {
        return 0;  // nothing to stay for
    }
    const int rc = QGuiApplication::exec();
    hook.stop();
    agent.stop();
    return rc;
}
