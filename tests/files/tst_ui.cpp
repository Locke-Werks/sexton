// SPDX-License-Identifier: GPL-3.0-or-later
// The Files window loaded offscreen against a stand-in Theme, over a scratch
// tree: tabs (open, switch, move, close, a folder opened in a background
// tab), the IShellWindows link following the current tab, the preview pane
// reading the selected file, and a search answered by the walk. Every step
// must pass without a single QML warning.
//
// With SEXTON_FILES_SHOTS set to a directory, steps are saved there as PNGs.
//
// Offscreen, the window has no real handle, so its IShellWindows link keeps
// the location without registering anything. Settings go to an INI file in
// the scratch directory, never the registry.

#include <QDir>
#include <QGuiApplication>
#include <QMutex>
#include <QQmlComponent>
#include <QQmlEngine>
#include <QQuickItem>
#include <QQuickWindow>
#include <QSettings>
#include <QTemporaryDir>
#include <QTest>
#include <QVariantMap>
#include <QJSValue>

#include <windows.h>
#include <QtQml/qqmlextensionplugin.h>

#include <memory>

#include "file_preview.h"
#include "folder_model.h"
#include "folder_views.h"
#include "selection_info.h"
#include "zip_writer.h"
#include "location.h"
#include "test_util.h"
#include "integration.h"

#include "sexton/history_model.h"
#include "sexton/ops.h"
#include "sexton/inspector.h"

#include <QQmlContext>

Q_IMPORT_QML_PLUGIN(Sexton_UiPlugin)
Q_IMPORT_QML_PLUGIN(Sexton_AppPlugin)
Q_IMPORT_QML_PLUGIN(Sexton_FilesPlugin)
Q_IMPORT_QML_PLUGIN(Sexton_OpsPlugin)
Q_IMPORT_QML_PLUGIN(Sexton_CollectionsPlugin)
Q_IMPORT_QML_PLUGIN(Sexton_InspectorPlugin)

using namespace sexton::files;
using namespace Qt::StringLiterals;

namespace {

QMutex g_lock;
QStringList g_warnings;
QtMessageHandler g_previous = nullptr;

void Collect(QtMsgType type, const QMessageLogContext& context, const QString& message)
{
    if (type != QtDebugMsg && type != QtInfoMsg && message.contains(QLatin1String(".qml"))) {
        QMutexLocker lock(&g_lock);
        g_warnings << message;
    }
    if (g_previous) {
        g_previous(type, context, message);
    }
}

QStringList TakeWarnings()
{
    QMutexLocker lock(&g_lock);
    QStringList out = g_warnings;
    g_warnings.clear();
    return out;
}

}  // namespace

class TestUi : public QObject {
    Q_OBJECT

private:
    std::unique_ptr<QObject> load(const QVariantMap& args)
    {
        QQmlComponent component(engine_.get());
        component.loadFromModule("Sexton.Files", "Main");
        if (!component.isReady()) {
            qWarning("%s", qPrintable(component.errorString()));
            return nullptr;
        }
        std::unique_ptr<QObject> win(component.createWithInitialProperties({{u"appArgs"_s, args}}));
        if (!win) {
            return nullptr;
        }
        win->setProperty("visible", true);
        return win;
    }

    static QObject* tab(QObject* win) { return win->property("tab").value<QObject*>(); }

    static QList<QObject*> tabList(QObject* win)
    {
        QList<QObject*> out;
        for (const QVariant& v : win->property("tabs").toList()) {
            out << v.value<QObject*>();
        }
        return out;
    }

    static QObject* child(QObject* o, const char* property) { return o->property(property).value<QObject*>(); }

    static QString here(QObject* t) { return t ? t->property("here").toString() : QString(); }

    static QVariant call(QObject* target, const char* method, const QVariantList& args = {})
    {
        QVariant ret;
        bool ok = false;
        switch (args.size()) {
        case 0:
            ok = QMetaObject::invokeMethod(target, method, Q_RETURN_ARG(QVariant, ret));
            break;
        case 1:
            ok = QMetaObject::invokeMethod(target, method, Q_RETURN_ARG(QVariant, ret), Q_ARG(QVariant, args[0]));
            break;
        case 2:
            ok = QMetaObject::invokeMethod(target, method, Q_RETURN_ARG(QVariant, ret), Q_ARG(QVariant, args[0]),
                                           Q_ARG(QVariant, args[1]));
            break;
        case 3:
            ok = QMetaObject::invokeMethod(target, method, Q_RETURN_ARG(QVariant, ret), Q_ARG(QVariant, args[0]),
                                           Q_ARG(QVariant, args[1]), Q_ARG(QVariant, args[2]));
            break;
        case 4:
            ok = QMetaObject::invokeMethod(target, method, Q_RETURN_ARG(QVariant, ret), Q_ARG(QVariant, args[0]),
                                           Q_ARG(QVariant, args[1]), Q_ARG(QVariant, args[2]), Q_ARG(QVariant, args[3]));
            break;
        case 5:
            ok = QMetaObject::invokeMethod(target, method, Q_RETURN_ARG(QVariant, ret), Q_ARG(QVariant, args[0]),
                                           Q_ARG(QVariant, args[1]), Q_ARG(QVariant, args[2]), Q_ARG(QVariant, args[3]),
                                           Q_ARG(QVariant, args[4]));
            break;
        default:
            break;
        }
        if (!ok) {
            qWarning("invoke failed: %s", method);
        }
        return ret;
    }

    // With SEXTON_FILES_SHOTS set to a directory, a step is saved there as a
    // PNG, for looking at the layout without the shell.
    static void shoot(QObject* win, const char* name)
    {
        const QString dir = qEnvironmentVariable("SEXTON_FILES_SHOTS");
        auto* window = qobject_cast<QQuickWindow*>(win);
        if (dir.isEmpty() || !window) {
            return;
        }
        QTest::qWait(300);
        QDir().mkpath(dir);
        window->grabWindow().save(QStringLiteral("%1/%2.png").arg(dir, QString::fromLatin1(name)));
    }

    // A tab's listing is in once its model has every entry of the folder.
    static bool listed(QObject* t, int count)
    {
        QObject* folder = t ? child(t, "folder") : nullptr;
        return folder && !folder->property("loading").toBool() && folder->property("count").toInt() == count;
    }

    std::unique_ptr<QTemporaryDir> dir_;
    std::unique_ptr<sexton::inspector::Inspector> inspector_;
    std::unique_ptr<sexton::inspector::ThumbnailService> thumbs_;
    std::unique_ptr<sexton::history::HistoryModel> history_;
    std::unique_ptr<sexton::Integration> host_;
    std::unique_ptr<QQmlEngine> engine_;
    QString root_;
    QStringList* picked_ = nullptr;

private Q_SLOTS:
    void initTestCase()
    {
        g_previous = qInstallMessageHandler(Collect);
        dir_ = std::make_unique<QTemporaryDir>();
        QVERIFY(dir_->isValid());
        QCoreApplication::setOrganizationName(u"Sexton Test"_s);
        QCoreApplication::setApplicationName(u"files-ui"_s);
        QSettings::setDefaultFormat(QSettings::IniFormat);
        QSettings::setPath(QSettings::IniFormat, QSettings::UserScope, dir_->filePath(u"settings"_s));
        root_ = sexton_test::Native(dir_->filePath(u"tree"_s));
        QDir tree;
        QVERIFY(tree.mkpath(root_ + u"\\alpha\\inner"_s));
        QVERIFY(tree.mkpath(root_ + u"\\beta"_s));
        QVERIFY(sexton_test::WriteFile(root_ + u"\\notes.txt"_s, "line one\nline two\n"));
        QVERIFY(sexton_test::WriteFile(root_ + u"\\alpha\\inner\\deep notes.md"_s, "deep\n"));
        engine_ = std::make_unique<QQmlEngine>();
        // The same Host sexton.exe gives Main.qml, minus the agent (no ssh in a test).
        sexton::history::registerQmlTypes();
        inspector_ = std::make_unique<sexton::inspector::Inspector>();
        thumbs_ = std::make_unique<sexton::inspector::ThumbnailService>(sexton::inspector::makeInProcessShellThumbnailSource());
        history_ = std::make_unique<sexton::history::HistoryModel>();
        host_ = std::make_unique<sexton::Integration>(nullptr, inspector_.get(), thumbs_.get(), history_.get());
        engine_->rootContext()->setContextProperty(u"Host"_s, host_.get());
    }

    void cleanupTestCase()
    {
        engine_.reset();
        qInstallMessageHandler(g_previous);
        const QStringList warnings = TakeWarnings();
        for (const QString& w : warnings) {
            qWarning("%s", qPrintable(w));
        }
        QVERIFY2(warnings.isEmpty(), qPrintable(u"%1 QML warnings"_s.arg(warnings.size())));
    }

    void tabs()
    {
        std::unique_ptr<QObject> win = load({{u"path"_s, root_}});
        QVERIFY(win);
        QTRY_VERIFY_WITH_TIMEOUT(sexton_test::SamePath(here(tab(win.get())), root_), 10000);
        QObject* first = tab(win.get());
        QTRY_VERIFY_WITH_TIMEOUT(listed(first, 3), 10000);
        QCOMPARE(tabList(win.get()).size(), 1);

        // A second tab, shown at once, on its own navigator.
        QObject* second = call(win.get(), "openTab", {root_ + u"\\alpha"_s, QVariant(), true}).value<QObject*>();
        QVERIFY(second);
        QCOMPARE(tab(win.get()), second);
        QTRY_VERIFY_WITH_TIMEOUT(sexton_test::SamePath(here(second), root_ + u"\\alpha"_s), 10000);
        QVERIFY(child(second, "nav") != child(first, "nav"));
        QTRY_COMPARE(win->property("title").toString(), u"alpha · sexton"_s);
        QCOMPARE(tabList(win.get()), (QList<QObject*>{first, second}));

        // The window's one IShellWindows entry follows the current tab.
        QObject* link = win->findChild<QObject*>(u"shellLink"_s);
        QVERIFY(link);
        QTRY_VERIFY(sexton_test::SamePath(link->property("location").value<Location>().path(), root_ + u"\\alpha"_s));

        // A folder opened by middle-click goes to a tab behind this one.
        QVERIFY(QMetaObject::invokeMethod(second, "openInNewTab", Q_ARG(QString, root_ + u"\\beta"_s)));
        QCOMPARE(tabList(win.get()).size(), 3);
        QCOMPARE(tab(win.get()), second);
        QObject* third = tabList(win.get()).at(2);
        QTRY_VERIFY_WITH_TIMEOUT(sexton_test::SamePath(here(third), root_ + u"\\beta"_s), 10000);
        shoot(win.get(), "tabs");

        // Ctrl+Tab order, wrapping.
        call(win.get(), "cycleTab", {1});
        QCOMPARE(tab(win.get()), third);
        call(win.get(), "cycleTab", {1});
        QCOMPARE(tab(win.get()), first);
        QTRY_VERIFY(sexton_test::SamePath(link->property("location").value<Location>().path(), root_));
        call(win.get(), "cycleTab", {-1});
        QCOMPARE(tab(win.get()), third);

        // Moving keeps the tab current; the strip shows the new order.
        call(win.get(), "moveTab", {QVariant::fromValue(third), 0});
        QCOMPARE(tabList(win.get()), (QList<QObject*>{third, first, second}));
        QCOMPARE(tab(win.get()), third);

        // Closing the current tab shows its neighbour; the others keep their
        // folders.
        call(win.get(), "closeTab", {QVariant::fromValue(third)});
        QCOMPARE(tabList(win.get()), (QList<QObject*>{first, second}));
        QCOMPARE(tab(win.get()), first);
        QVERIFY(sexton_test::SamePath(here(second), root_ + u"\\alpha"_s));

        // Each tab navigates on its own.
        QVERIFY(QMetaObject::invokeMethod(child(first, "nav"), "navigate", Q_ARG(QString, root_ + u"\\beta"_s)));
        QTRY_VERIFY_WITH_TIMEOUT(sexton_test::SamePath(here(first), root_ + u"\\beta"_s), 10000);
        QVERIFY(sexton_test::SamePath(here(second), root_ + u"\\alpha"_s));
        QVERIFY(child(first, "nav")->property("canGoBack").toBool());
        QVERIFY(!child(second, "nav")->property("canGoBack").toBool());
        QTRY_VERIFY(sexton_test::SamePath(link->property("location").value<Location>().path(), root_ + u"\\beta"_s));
    }

    void preview()
    {
        std::unique_ptr<QObject> win = load({{u"path"_s, root_}});
        QVERIFY(win);
        QObject* t = nullptr;
        QTRY_VERIFY_WITH_TIMEOUT(listed(tab(win.get()), 3), 10000);
        t = tab(win.get());
        win->setProperty("showPreview", true);
        // The inspector column: the selected file goes to the Inspector.
        QObject* folder = child(t, "folder");
        int row = -1;
        QVERIFY(QMetaObject::invokeMethod(folder, "indexOfName", Q_RETURN_ARG(int, row), Q_ARG(QString, u"notes.txt"_s)));
        QVERIFY(row >= 0);
        call(t, "selectRow", {row});
        QTRY_VERIFY_WITH_TIMEOUT(sexton_test::SamePath(inspector_->path(), root_ + u"\\notes.txt"_s), 10000);
        QTRY_VERIFY_WITH_TIMEOUT(!inspector_->busy(), 10000);
        shoot(win.get(), "preview-text");
        win->setProperty("showPreview", false);
    }

    void search()
    {
        std::unique_ptr<QObject> win = load({{u"path"_s, root_}});
        QVERIFY(win);
        QObject* t = nullptr;
        QTRY_VERIFY_WITH_TIMEOUT(listed(tab(win.get()), 3), 10000);
        t = tab(win.get());
        call(t, "runSearch", {u"notes"_s, u"name"_s});
        QObject* search = child(t, "search");
        QVERIFY(t->property("searching").toBool());
        QTRY_VERIFY_WITH_TIMEOUT(!search->property("running").toBool(), 30000);
        QCOMPARE(search->property("count").toInt(), 2);
        // Another tab has its own search, and none running.
        QObject* other = call(win.get(), "openTab", {root_, QVariant(), true}).value<QObject*>();
        QVERIFY(other);
        QVERIFY(!other->property("searching").toBool());
        call(win.get(), "setTab", {QVariant::fromValue(t)});
        QVERIFY(t->property("searching").toBool());
        call(t, "clearSearch");
        QVERIFY(!t->property("searching").toBool());
    }

    // Keys, not invokes: typing in the field runs a search in place, and
    // Backspace edits text (the field's, or pending type-to-find) instead of
    // navigating back.
    void searchFieldKeys()
    {
        std::unique_ptr<QObject> win = load({{u"path"_s, root_}});
        QVERIFY(win);
        auto* window = qobject_cast<QQuickWindow*>(win.get());
        QVERIFY(window);
        QObject* t = tab(win.get());
        QTRY_VERIFY_WITH_TIMEOUT(listed(t, 3), 10000);
        // History to go back to, so a stray goBack is visible.
        const QString alpha = root_ + u"\\alpha"_s;
        QVERIFY(QMetaObject::invokeMethod(child(t, "nav"), "navigate", Q_ARG(QString, alpha)));
        QTRY_VERIFY_WITH_TIMEOUT(sexton_test::SamePath(here(t), alpha), 10000);
        QTRY_VERIFY_WITH_TIMEOUT(listed(t, 1), 10000);

        QObject* field = win->findChild<QObject*>(u"searchField"_s);
        QVERIFY(field);
        window->requestActivate();
        QVERIFY(QMetaObject::invokeMethod(field, "forceActiveFocus"));
        QTRY_VERIFY(field->property("activeFocus").toBool());
        for (char c : std::string_view("notesx")) {
            QTest::keyClick(window, c);
        }
        QTest::keyClick(window, Qt::Key_Backspace);
        QCOMPARE(field->property("text").toString(), u"notes"_s);
        QVERIFY(sexton_test::SamePath(here(t), alpha));  // Backspace in the field never navigates
        QTRY_VERIFY_WITH_TIMEOUT(t->property("searching").toBool(), 5000);
        QObject* search = child(t, "search");
        QTRY_VERIFY_WITH_TIMEOUT(!search->property("running").toBool(), 30000);
        QCOMPARE(search->property("query").toString(), u"notes"_s);
        QCOMPARE(search->property("count").toInt(), 1);  // alpha/inner/deep notes.md
        QVERIFY(sexton_test::SamePath(here(t), alpha));

        // Cleared, then type-to-find in the list: Backspace eats the typed letter first.
        field->setProperty("text", QString());
        QTRY_VERIFY_WITH_TIMEOUT(!t->property("searching").toBool(), 5000);
        call(t, "focusView");
        QTest::keyClick(window, Qt::Key_I);
        QCOMPARE(t->property("typed").toString(), u"i"_s);
        QTest::keyClick(window, Qt::Key_Backspace);
        QCOMPARE(t->property("typed").toString(), QString());
        QVERIFY(sexton_test::SamePath(here(t), alpha));
        // Nothing pending and no field focused: now Backspace is back.
        QTest::keyClick(window, Qt::Key_Backspace);
        QTRY_VERIFY_WITH_TIMEOUT(sexton_test::SamePath(here(t), root_), 5000);
    }

    // The mode switch: alt+r and alt+m toggle, the placeholder says which,
    // the search runs in that mode, and a bad pattern shows under the box.
    void searchModes()
    {
        std::unique_ptr<QObject> win = load({{u"path"_s, root_}});
        QVERIFY(win);
        auto* window = qobject_cast<QQuickWindow*>(win.get());
        QObject* t = tab(win.get());
        QTRY_VERIFY_WITH_TIMEOUT(listed(t, 3), 10000);
        QObject* field = win->findChild<QObject*>(u"searchField"_s);
        QVERIFY(field);
        QCOMPARE(field->property("mode").toString(), u"name"_s);
        window->requestActivate();
        QVERIFY(QMetaObject::invokeMethod(field, "forceActiveFocus"));
        QTest::keyClick(window, Qt::Key_R, Qt::AltModifier);
        QCOMPARE(field->property("mode").toString(), u"regex"_s);
        QVERIFY(field->property("placeholderText").toString().endsWith(u"by regex"_s));
        for (char c : std::string_view("^notes\\.txt$")) {
            QTest::keyClick(window, c);
        }
        QObject* search = child(t, "search");
        QTRY_VERIFY_WITH_TIMEOUT(t->property("searching").toBool(), 5000);
        QTRY_VERIFY_WITH_TIMEOUT(!search->property("running").toBool(), 30000);
        QCOMPARE(search->property("mode").toString(), u"regex"_s);
        QCOMPARE(search->property("count").toInt(), 1);  // notes.txt, not "deep notes.md"
        // alt+m: meaning, re-run at once; the walk cannot do it and says so.
        QTest::keyClick(window, Qt::Key_M, Qt::AltModifier);
        QCOMPARE(field->property("mode").toString(), u"meaning"_s);
        QTRY_VERIFY_WITH_TIMEOUT(search->property("mode").toString() == u"meaning"_s, 5000);
        QTRY_VERIFY_WITH_TIMEOUT(!search->property("running").toBool(), 30000);
        QObject* errorText = win->findChild<QObject*>(u"searchError"_s);
        QVERIFY(errorText);
        // Only the fallback walk refuses meaning; with the service installed
        // on this machine the query goes to it instead.
        const bool serviceUp = WaitNamedPipeW(LR"(\\.\pipe\sexton-index)", 0) != 0
                               || GetLastError() == ERROR_SEM_TIMEOUT;
        if (!serviceUp)
            QTRY_VERIFY_WITH_TIMEOUT(errorText->property("text").toString().contains(u"index service"_s), 5000);
        // Back to regex, then a pattern that does not parse.
        QTest::keyClick(window, Qt::Key_R, Qt::AltModifier);
        field->setProperty("text", u"(unclosed"_s);
        QTRY_VERIFY_WITH_TIMEOUT(errorText->property("text").toString().startsWith(u"pattern doesn't parse: "_s), 5000);
        QVERIFY(errorText->property("visible").toBool());
        shoot(win.get(), "search-regex-error");
        // alt+r again toggles back to name; the mode belongs to the window.
        QTest::keyClick(window, Qt::Key_R, Qt::AltModifier);
        QCOMPARE(field->property("mode").toString(), u"name"_s);
        field->setProperty("text", QString());
    }

    // Into a zip as a folder, its Extract all strip, and extracting it with
    // the result shown in a new tab.
    void archive()
    {
        const QString folder = sexton_test::Native(dir_->filePath(u"zips"_s));
        QVERIFY(QDir().mkpath(folder + u"\\src"_s));
        QVERIFY(sexton_test::WriteFile(folder + u"\\src\\inside.txt"_s, "packed"));
        const QString zip = folder + u"\\packed.zip"_s;
        {
            ZipWriter writer(zip);
            QCOMPARE(writer.open(), S_OK);
            std::atomic_bool cancel{false};
            QCOMPARE(writer.add(folder + u"\\src\\inside.txt"_s, u"inside.txt"_s, cancel, nullptr), S_OK);
            QCOMPARE(writer.finish(), S_OK);
        }
        std::unique_ptr<QObject> win = load({{u"path"_s, zip}});
        QVERIFY(win);
        QTRY_VERIFY_WITH_TIMEOUT(tab(win.get()) && tab(win.get())->property("inArchive").toBool(), 10000);
        QObject* t = tab(win.get());
        QTRY_VERIFY_WITH_TIMEOUT(listed(t, 1), 10000);
        QVERIFY(!t->property("inBin").toBool());
        shoot(win.get(), "archive");

        const QString out = folder + u"\\out"_s;
        call(win.get(), "extract", {zip, out, true});
        QTRY_COMPARE_WITH_TIMEOUT(tabList(win.get()).size(), 2, 20000);
        QCOMPARE(sexton_test::ReadFile(out + u"\\inside.txt"_s), QByteArray("packed"));
        QTRY_VERIFY_WITH_TIMEOUT(sexton_test::SamePath(here(tab(win.get())), out), 10000);
    }

    // The Recycle Bin's own view, read only: its columns and strip. Nothing
    // in the bin is touched.
    void recycleBinView()
    {
        std::unique_ptr<QObject> win = load({{u"path"_s, u"::{645FF040-5081-101B-9F08-00AA002F954E}"_s}});
        QVERIFY(win);
        QTRY_VERIFY_WITH_TIMEOUT(tab(win.get()) && tab(win.get())->property("inBin").toBool(), 10000);
        QObject* t = tab(win.get());
        QTRY_VERIFY_WITH_TIMEOUT(!child(t, "folder")->property("loading").toBool(), 20000);
        // Details only, with the bin's columns.
        QVERIFY(t->property("activeView").value<QObject*>()->property("recycleBin").toBool());
        win->setProperty("iconView", true);
        QVERIFY(t->property("activeView").value<QObject*>()->property("recycleBin").toBool());
        win->setProperty("iconView", false);
        shoot(win.get(), "recycle-bin");
        // Its background menu is Files' own; with no helper here, nothing
        // is asked of the shell.
        call(t, "contextMenu", {-1, QPointF(200, 200), 0});
        QTest::qWait(200);
    }

    // Each folder keeps its own view and sort; one never seen takes the
    // last view chosen and sorts by name. A window reopens at the size it
    // had on its folder.
    void viewPerFolder()
    {
        auto* views = engine_->singletonInstance<FolderViews*>(u"Sexton.Files"_s, u"FolderViews"_s);
        QVERIFY(views);
        QTRY_VERIFY_WITH_TIMEOUT(views->ready(), 10000);
        std::unique_ptr<QObject> win = load({{u"path"_s, root_}});
        QVERIFY(win);
        QTRY_VERIFY_WITH_TIMEOUT(listed(tab(win.get()), 3), 10000);
        QObject* t = tab(win.get());
        auto* folder = qobject_cast<FolderModel*>(child(t, "folder"));
        QObject* nav = child(t, "nav");
        auto go = [&](const QString& where) {
            QVERIFY(QMetaObject::invokeMethod(nav, "navigate", Q_ARG(QString, where)));
            QTRY_VERIFY_WITH_TIMEOUT(sexton_test::SamePath(here(t), where), 10000);
        };

        call(t, "setView", {true});
        folder->setSortColumn(FolderModel::Size);
        go(root_ + u"\\alpha"_s);
        QVERIFY(t->property("iconView").toBool());  // the last view chosen
        QCOMPARE(folder->sortColumn(), FolderModel::Name);
        call(t, "setView", {false});
        go(root_);
        QVERIFY(t->property("iconView").toBool());
        QCOMPARE(folder->sortColumn(), FolderModel::Size);
        go(root_ + u"\\beta"_s);
        QVERIFY(!t->property("iconView").toBool());
        go(root_ + u"\\alpha"_s);
        QVERIFY(!t->property("iconView").toBool());

        // Closed at a size on a folder, opened there again at that size (the
        // offscreen screen is 800 by 600, and sizes are kept on the screen).
        go(root_);
        auto* window = qobject_cast<QQuickWindow*>(win.get());
        window->resize(712, 434);
        QTRY_COMPARE(window->width(), 712);
        window->close();
        QCOMPARE(views->get(root_).value(u"width"_s).toInt(), 712);
        win.reset();
        std::unique_ptr<QObject> again = load({{u"path"_s, root_}});
        QVERIFY(again);
        auto* second = qobject_cast<QQuickWindow*>(again.get());
        QTRY_COMPARE_WITH_TIMEOUT(second->width(), 712, 10000);
        QCOMPARE(second->height(), 434);

        // Back as the other tests expect it.
        call(tab(again.get()), "setView", {false});
        tab(again.get())->property("folder").value<FolderModel*>()->setSortColumn(FolderModel::Name);
    }

    // What a drop would land in, worked out from a point in the window, and
    // a drop carried out through the same path the DropSite uses.
    void dropTargets()
    {
        std::unique_ptr<QObject> win = load({{u"path"_s, root_}});
        QVERIFY(win);
        QTRY_VERIFY_WITH_TIMEOUT(listed(tab(win.get()), 3), 10000);
        auto* t = qobject_cast<QQuickItem*>(tab(win.get()));
        QVERIFY(t);
        QTest::qWait(100);

        // Empty space low in the view: the folder shown.
        const QPointF low = t->mapToScene(QPointF(t->width() / 2, t->height() - 10));
        QVariantMap target = call(win.get(), "dropTargetAt", {low.x(), low.y()}).toMap();
        QCOMPARE(target.value(u"kind"_s).toString(), u"folder"_s);
        QVERIFY(sexton_test::SamePath(target.value(u"folder"_s).toString(), root_));

        // Far outside everything: no target.
        target = call(win.get(), "dropTargetAt", {-50, -50}).toMap();
        QVERIFY(target.value(u"kind"_s).toString().isEmpty());

        const QString copied = root_ + u"\\beta\\notes.txt"_s;
        call(win.get(), "performDrop", {QStringList{root_ + u"\\notes.txt"_s}, root_ + u"\\beta"_s, u"folder"_s, 1, QByteArray()});
        QTRY_VERIFY_WITH_TIMEOUT(QFileInfo::exists(copied), 10000);
        // The file is there from the start of the copy, which holds it open
        // until it has been written and read back.
        using sexton::core::OpQueue;
        const OpQueue* queue = sexton::core::Operations::instance()->queue();
        const auto copyDone = [queue] {
            for (int row = 0; row < queue->rowCount(); ++row) {
                if (queue->data(queue->index(row), OpQueue::StateRole).toString() != u"done"_s) {
                    return false;
                }
            }
            return true;
        };
        QTRY_VERIFY_WITH_TIMEOUT(copyDone(), 10000);
        QVERIFY(QFile::remove(copied));
        call(win.get(), "clearDropHighlight");
    }

    // The selection follows its items: through a sort, past items arriving
    // ahead of it, and out of the view when they go.
    void selectionFollowsItems()
    {
        const QString base = sexton_test::Native(dir_->filePath(u"select"_s));
        QVERIFY(QDir().mkpath(base));
        QVERIFY(sexton_test::WriteFile(base + u"\\m.txt"_s, "mmmm"));
        QVERIFY(sexton_test::WriteFile(base + u"\\z.txt"_s, "zz"));
        std::unique_ptr<QObject> win = load({{u"path"_s, base}});
        QVERIFY(win);
        QTRY_VERIFY_WITH_TIMEOUT(listed(tab(win.get()), 2), 10000);
        QObject* t = tab(win.get());
        auto* folder = qobject_cast<FolderModel*>(child(t, "folder"));
        auto selected = [&] {
            QStringList names;
            for (const QVariant& r : t->property("selection").toList()) {
                names << folder->get(r.toInt()).value(u"name"_s).toString();
            }
            return names;
        };
        call(t, "selectRow", {folder->indexOfName(u"z.txt"_s)});
        QCOMPARE(selected(), QStringList{u"z.txt"_s});

        // A sort that moves it.
        folder->setSortOrder(Qt::DescendingOrder);
        QTRY_COMPARE(folder->indexOfName(u"z.txt"_s), 0);
        QCOMPARE(selected(), QStringList{u"z.txt"_s});
        folder->setSortOrder(Qt::AscendingOrder);
        QTRY_COMPARE(folder->indexOfName(u"z.txt"_s), 1);
        QCOMPARE(selected(), QStringList{u"z.txt"_s});

        // An item arriving ahead of it (the folder is watched).
        QVERIFY(sexton_test::WriteFile(base + u"\\a.txt"_s, "a"));
        QTRY_VERIFY_WITH_TIMEOUT(folder->indexOfName(u"a.txt"_s) >= 0, 10000);
        QCOMPARE(selected(), QStringList{u"z.txt"_s});

        // Gone from disk: gone from the selection too.
        QVERIFY(QFile::remove(base + u"\\z.txt"_s));
        QTRY_VERIFY_WITH_TIMEOUT(folder->indexOfName(u"z.txt"_s) < 0, 10000);
        QTRY_VERIFY(t->property("selection").toList().isEmpty());
    }

    // Several items: Files' own Properties, counted on the pool.
    void selectionProperties()
    {
        std::unique_ptr<QObject> win = load({{u"path"_s, root_}});
        QVERIFY(win);
        QTRY_VERIFY_WITH_TIMEOUT(listed(tab(win.get()), 3), 10000);
        QObject* t = tab(win.get());
        auto* folder = qobject_cast<FolderModel*>(child(t, "folder"));
        const int alpha = folder->indexOfName(u"alpha"_s);
        const int notes = folder->indexOfName(u"notes.txt"_s);
        t->property("activeView").value<QObject*>()->setProperty("selection", QVariantList{alpha, notes});
        QCOMPARE(t->property("selection").toList().size(), 2);
        call(t, "showProperties");
        auto* info = win->findChild<SelectionInfo*>();
        QVERIFY(info);
        QTRY_VERIFY_WITH_TIMEOUT(!info->running() && info->paths().size() == 2, 10000);
        QCOMPARE(info->files(), 2);    // notes.txt and alpha\inner\deep notes.md
        QCOMPARE(info->folders(), 2);  // alpha and alpha\inner
        QCOMPARE(info->bytes(), qint64(18 + 5));
        QVERIFY(sexton_test::SamePath(info->location(), root_));
        shoot(win.get(), "selection-properties");
    }

    // The picker's folder mode, in a plain window of its own: folders only,
    // each way of naming the folder to take, New folder, and refusing
    // what is not a folder on disk.
    void folderPicker()
    {
        const QString base = sexton_test::Native(dir_->filePath(u"pick"_s));
        QVERIFY(QDir().mkpath(base + u"\\first"_s));
        QVERIFY(QDir().mkpath(base + u"\\second"_s));
        QVERIFY(sexton_test::WriteFile(base + u"\\not a folder.txt"_s, "x"));

        QQmlComponent component(engine_.get());
        component.setData("import QtQuick\nimport Sexton.Files\n"
                          "Window { width: 1000; height: 700; visible: true\n"
                          "  property alias picker: p\n"
                          "  FilePicker { id: p; mode: \"folder\" } }",
                          QUrl(u"picker.qml"_s));
        std::unique_ptr<QObject> win(component.create());
        QVERIFY2(win, qPrintable(component.errorString()));
        QObject* picker = win->property("picker").value<QObject*>();
        QVERIFY(picker);
        auto* model = picker->findChild<FolderModel*>();
        QVERIFY(model);

        QStringList picked;
        QObject::connect(picker, SIGNAL(picked(QVariant)), this, SLOT(onPicked(QVariant)));
        picked_ = &picked;
        auto open = [&] {
            picker->setProperty("folder", base);
            QVERIFY(QMetaObject::invokeMethod(picker, "open"));
            QTRY_VERIFY_WITH_TIMEOUT(sexton_test::SamePath(model->location().path(), base) && !model->loading(), 10000);
        };

        // Only the two folders are listed.
        open();
        QTRY_COMPARE(model->count(), 2);
        shoot(win.get(), "folder-picker");

        // Nothing selected, nothing typed: the folder shown.
        call(picker, "acceptFolder", {QString()});
        QCOMPARE(picked.size(), 1);
        QVERIFY(sexton_test::SamePath(picked.takeFirst(), base));

        // A name typed in this folder.
        open();
        call(picker, "acceptFolder", {u"second"_s});
        QCOMPARE(picked.size(), 1);
        QVERIFY(sexton_test::SamePath(picked.takeFirst(), base + u"\\second"_s));

        // A file's name is not a folder, and nothing is picked.
        open();
        call(picker, "acceptFolder", {u"not a folder.txt"_s});
        QVERIFY(picked.isEmpty());
        QVERIFY(!picker->property("_error").toString().isEmpty());

        // A path typed: gone to, then taken.
        call(picker, "acceptFolder", {base + u"\\first"_s});
        QTRY_COMPARE_WITH_TIMEOUT(picked.size(), 1, 10000);
        QVERIFY(sexton_test::SamePath(picked.takeFirst(), base + u"\\first"_s));

        // New folder: made, selected, and taken as the selection.
        open();
        call(picker, "makeFolder", {u"Made here"_s});
        QTRY_VERIFY_WITH_TIMEOUT(QFileInfo(base + u"\\Made here"_s).isDir(), 10000);
        // The pending name is empty before the operation reports too, so the
        // test waits for the selection itself: the new folder, alone.
        QObject* table = picker->findChild<QObject*>(u"pickerTable"_s);
        QVERIFY(table);
        QTRY_VERIFY_WITH_TIMEOUT(
            [&] {
                const QVariantList rows = table->property("selection").toList();
                const int made = model->indexOfName(u"Made here"_s);
                return made >= 0 && rows.size() == 1 && rows.first().toInt() == made;
            }(),
            10000);
        call(picker, "acceptFolder", {QString()});
        QCOMPARE(picked.size(), 1);
        QVERIFY(sexton_test::SamePath(picked.takeFirst(), base + u"\\Made here"_s));

        // This PC is not somewhere to keep anything.
        picker->setProperty("folder", u"::{20D04FE0-3AEA-1069-A2D8-08002B30309D}"_s);
        QVERIFY(QMetaObject::invokeMethod(picker, "open"));
        QTRY_VERIFY_WITH_TIMEOUT(model->location().kind() == u"thispc", 10000);
        call(picker, "takeFolder", {model->location().path()});
        QVERIFY(picked.isEmpty());
        QVERIFY(!picker->property("_error").toString().isEmpty());
        QVERIFY(QMetaObject::invokeMethod(picker, "close"));
        picked_ = nullptr;
    }

    // A full path typed into the name field, to a file in another folder,
    // accepted in one step: the name is looked up only once that folder's
    // own listing is in, never in the folder shown before.
    void pickerTypedPath()
    {
        const QString start = sexton_test::Native(dir_->filePath(u"typed/start"_s));
        const QString other = sexton_test::Native(dir_->filePath(u"typed/other"_s));
        QVERIFY(QDir().mkpath(start));
        QVERIFY(QDir().mkpath(other));
        for (int i = 0; i < 300; ++i) {
            QVERIFY(sexton_test::WriteFile(other + u"\\filler %1.txt"_s.arg(i), "f"));
        }
        const QString target = other + u"\\sexton-test-root.cer"_s;
        QVERIFY(sexton_test::WriteFile(target, "cert"));

        QQmlComponent component(engine_.get());
        component.setData("import QtQuick\nimport Sexton.Files\n"
                          "Window { width: 1000; height: 700; visible: true\n"
                          "  property alias picker: p\n"
                          "  FilePicker { id: p } }",
                          QUrl(u"typed.qml"_s));
        std::unique_ptr<QObject> win(component.create());
        QVERIFY2(win, qPrintable(component.errorString()));
        QObject* picker = win->property("picker").value<QObject*>();
        auto* model = picker->findChild<FolderModel*>();
        QObject* field = picker->findChild<QObject*>(u"nameField"_s);
        QVERIFY(picker && model && field);
        QStringList picked;
        QObject::connect(picker, SIGNAL(picked(QVariant)), this, SLOT(onPicked(QVariant)));
        picked_ = &picked;

        for (const QString& mode : {u"open"_s, u"save"_s}) {
            picker->setProperty("mode", mode);
            picker->setProperty("folder", start);
            QVERIFY(QMetaObject::invokeMethod(picker, "open"));
            QTRY_VERIFY_WITH_TIMEOUT(sexton_test::SamePath(model->location().path(), start) && !model->loading(), 10000);
            const QString typed = mode == u"open" ? target : other + u"\\a new name.txt"_s;
            field->setProperty("text", typed);
            call(picker, "accept");
            QTRY_COMPARE_WITH_TIMEOUT(picked.size(), 1, 10000);
            QVERIFY2(sexton_test::SamePath(picked.takeFirst(), typed), qPrintable(mode));
            QVERIFY2(picker->property("_error").toString().isEmpty(), qPrintable(picker->property("_error").toString()));
        }
        picked_ = nullptr;
    }

    void onPicked(const QVariant& paths)
    {
        if (!picked_) {
            return;
        }
        const QVariant v = paths.canConvert<QJSValue>() ? paths.value<QJSValue>().toVariant() : paths;
        *picked_ += v.toStringList();
    }

    // The queue panel: a failed job says so in the message bar, can be closed
    // by hand at once, and otherwise leaves by itself. So does a job cancelled
    // before it ran. Pause, resume and cancel are drawn while they apply, and
    // work.
    void queuePanel()
    {
        using namespace sexton::core;
        std::unique_ptr<QObject> win = load({{u"path"_s, root_}});
        QVERIFY(win);
        QTRY_VERIFY_WITH_TIMEOUT(listed(tab(win.get()), 3), 10000);
        auto* window = qobject_cast<QQuickWindow*>(win.get());
        QVERIFY(window);
        OpQueue* queue = Operations::instance()->queue();
        queue->clearFinished();  // the queue outlives each test's window
        const auto state = [queue](int row) { return queue->data(queue->index(row), OpQueue::StateRole).toString(); };

        // Planned while the source exists, run after it has gone.
        QTemporaryDir scratch;
        const QString source = scratch.filePath(u"gone.txt"_s);
        const auto enqueueCopy = [&](bool fails) {
            QVERIFY(sexton_test::WriteFile(source, "sexton"));
            Plan plan = buildPlan(OpKind::Copy, {source}, scratch.path() + u"/to"_s);
            QVERIFY(!plan.needsReview());
            if (fails) {
                QVERIFY(QFile::remove(source));
            }
            queue->enqueue(std::move(plan));
        };
        QVERIFY(QDir().mkpath(scratch.path() + u"/to"_s));

        // A button of the panel by its object name, while it shows.
        const auto button = [&](QLatin1StringView name) -> QQuickItem* {
            QList<QQuickItem*> items{window->contentItem()};
            while (!items.isEmpty()) {
                QQuickItem* i = items.takeFirst();
                if (i->objectName() == name && i->isVisible() && i->width() > 0) {
                    return i;
                }
                items += i->childItems();
            }
            return nullptr;
        };
        // Whether the button puts ink on the window: pixels inside it that
        // stand out from its own middle-left edge. A shot is kept if asked.
        const auto drawn = [&](QLatin1StringView name, const char* shot = nullptr) {
            const QImage image = window->grabWindow();
            const QString dir = qEnvironmentVariable("SEXTON_FILES_SHOTS");
            if (shot && !dir.isEmpty()) {
                QDir().mkpath(dir);
                image.save(QStringLiteral("%1/%2.png").arg(dir, QString::fromLatin1(shot)));
            }
            const QQuickItem* item = button(name);
            if (!item || image.isNull()) {
                return false;
            }
            const qreal ratio = qreal(image.width()) / window->width();
            const QPointF at = item->mapToScene(QPointF(0, 0)) * ratio;
            // Inset past the border and the rounded corners.
            const QRect box = QRectF(at, item->size() * ratio).toRect().adjusted(5, 5, -5, -5) & image.rect();
            if (box.isEmpty()) {
                return false;
            }
            const int ground = qGray(image.pixel(box.left(), box.center().y()));
            int ink = 0;
            for (int y = box.top(); y <= box.bottom(); ++y) {
                for (int x = box.left(); x <= box.right(); ++x) {
                    ink += qAbs(qGray(image.pixel(x, y)) - ground) > 50;
                }
            }
            return ink >= 8;
        };
        const auto click = [&](QLatin1StringView name) {
            QQuickItem* item = button(name);
            QVERIFY2(item, name.data());
            QTest::mouseClick(window, Qt::LeftButton, Qt::NoModifier,
                              item->mapToScene(QPointF(item->width() / 2, item->height() / 2)).toPoint());
        };

        enqueueCopy(true);
        QTRY_COMPARE_WITH_TIMEOUT(win->property("messageKind").toString(), u"error"_s, 10000);
        QTRY_COMPARE_WITH_TIMEOUT(win->property("message").toString(), u"copied 0 items, 1 failed"_s, 10000);
        QCOMPARE(queue->rowCount(), 1);
        QCOMPARE(state(0), u"failed"_s);
        // Well inside the 2.5 s the sweep waits, so the click is what removes it.
        QTRY_VERIFY_WITH_TIMEOUT(drawn("dismissJob"_L1), 1500);
        QVERIFY(!button("pauseJob"_L1));
        QVERIFY(!button("cancelJob"_L1));
        click("dismissJob"_L1);
        QCOMPARE(queue->rowCount(), 0);
        // Closing the row leaves the message.
        QCOMPARE(win->property("message").toString(), u"copied 0 items, 1 failed"_s);

        // Left alone, the row goes by itself.
        enqueueCopy(true);
        QTRY_COMPARE_WITH_TIMEOUT(state(0), u"failed"_s, 10000);
        shoot(win.get(), "queue-failed");
        QTRY_COMPARE_WITH_TIMEOUT(queue->rowCount(), 0, 10000);

        queue->setPaused(true);
        enqueueCopy(false);
        QCOMPARE(state(0), u"queued"_s);
        QTRY_VERIFY_WITH_TIMEOUT(drawn("cancelJob"_L1, "queue-queued"), 2000);
        QVERIFY(drawn("pauseAll"_L1));  // "resume all"
        QVERIFY(!button("pauseJob"_L1));
        QVERIFY(!button("dismissJob"_L1));
        click("cancelJob"_L1);
        QCOMPARE(state(0), u"cancelled"_s);
        QTRY_COMPARE_WITH_TIMEOUT(queue->rowCount(), 0, 10000);
        queue->setPaused(false);

        // A copy long enough to be paused, resumed and cancelled on its way.
        const QString big = scratch.filePath(u"big.bin"_s);
        {
            QFile f(big);
            QVERIFY(f.open(QIODevice::WriteOnly));
            QVERIFY(f.resize(qint64(512) << 20));
        }
        queue->enqueue(buildPlan(OpKind::Copy, {big}, scratch.path() + u"/to"_s));
        queue->pause(0);
        QTRY_COMPARE_WITH_TIMEOUT(state(0), u"paused"_s, 10000);
        QTRY_VERIFY_WITH_TIMEOUT(drawn("pauseJob"_L1, "queue-paused"), 2000);
        QVERIFY(drawn("cancelJob"_L1));
        click("pauseJob"_L1);
        QCOMPARE(state(0), u"running"_s);
        QVERIFY(drawn("pauseJob"_L1, "queue-running"));
        QVERIFY(drawn("cancelJob"_L1));
        QVERIFY(drawn("pauseAll"_L1));
        click("pauseJob"_L1);
        QCOMPARE(state(0), u"paused"_s);
        click("cancelJob"_L1);
        QTRY_COMPARE_WITH_TIMEOUT(state(0), u"cancelled"_s, 10000);
        QVERIFY(!QFileInfo::exists(scratch.filePath(u"to/big.bin"_s)));
        QTRY_COMPARE_WITH_TIMEOUT(queue->rowCount(), 0, 10000);

        // A window closed before its sweep: the next one clears the row.
        enqueueCopy(true);
        QTRY_COMPARE_WITH_TIMEOUT(state(0), u"failed"_s, 10000);
        QCoreApplication::processEvents();
        win.reset();
        QCOMPARE(queue->rowCount(), 1);
        win = load({{u"path"_s, root_}});
        QVERIFY(win);
        QTRY_COMPARE_WITH_TIMEOUT(queue->rowCount(), 0, 10000);
    }

    // An item's menu with no helper running: Files' own entries, the Open
    // with submenu with only the chooser, and the zip entries.
    void itemMenu()
    {
        std::unique_ptr<QObject> win = load({{u"path"_s, root_}});
        QVERIFY(win);
        QTRY_VERIFY_WITH_TIMEOUT(listed(tab(win.get()), 3), 10000);
        QObject* t = tab(win.get());
        int row = -1;
        QVERIFY(QMetaObject::invokeMethod(child(t, "folder"), "indexOfName", Q_RETURN_ARG(int, row),
                                          Q_ARG(QString, u"notes.txt"_s)));
        call(t, "selectRow", {row});
        call(t, "contextMenu", {row, QPointF(200, 200), 0});
        // The shell may spell the Windows folder C:\WINDOWS in a path under
        // it (a service's profile is there), so compare as paths.
        QVERIFY(sexton_test::SamePath(t->property("menuFile").toString(), root_ + u"\\notes.txt"_s));
        // The menu waits for the handler list, then shows without it.
        QTRY_VERIFY_WITH_TIMEOUT(t->property("pendingMenu").isNull() || !t->property("pendingMenu").isValid()
                                     || t->property("pendingMenu").toMap().isEmpty(), 10000);
        shoot(win.get(), "item-menu");
    }
};

QTEST_MAIN(TestUi)
#include "tst_ui.moc"
