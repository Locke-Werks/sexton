// SPDX-License-Identifier: GPL-3.0-or-later
#include "crt_quiet.h"
#include "sexton/launcher.h"

#include <QSignalSpy>
#include <QTest>

using namespace sexton::launcher;
using namespace Qt::StringLiterals;

namespace {

struct Call {
    QString what;
    QString target;
    bool admin = false;
};

class FakeSink : public LaunchSink {
public:
    std::vector<Call> calls;
    bool launchApp(const QString& id, bool admin) override { calls.push_back({u"app"_s, id, admin}); return true; }
    bool openUri(const QString& uri) override { calls.push_back({u"uri"_s, uri, false}); return true; }
    bool openFile(const QString& p, bool admin) override { calls.push_back({u"file"_s, p, admin}); return true; }
    bool searchWeb(const QString& q) override { calls.push_back({u"web"_s, q, false}); return true; }
};

class FakeFiles : public FileProvider {
public:
    struct Entry {
        QString path;
        bool dir;
    };
    std::vector<Entry> entries;
    int queries = 0;
    std::vector<Item> query(const QString& text, int) override
    {
        ++queries;
        const QString needle = SearchKey(text);
        std::vector<Item> out;
        for (const Entry& e : entries) {
            Item i;
            i.kind = e.dir ? ItemKind::Folder : ItemKind::File;
            i.target = e.path;
            i.name = e.path.section(u'\\', -1);
            i.detail = e.path.section(u'\\', 0, -2);
            if (MatchScore(SearchKey(i.name), needle) >= 0) {
                out.push_back(i);
            }
        }
        return out;
    }
};

Item App(const QString& name, const QString& id)
{
    Item i;
    i.kind = ItemKind::App;
    i.name = name;
    i.target = id;
    i.key = SearchKey(name);
    return i;
}

}  // namespace

class TestLauncher : public QObject {
    Q_OBJECT

    FakeSink sink;
    FakeFiles files;
    AppCatalog* catalog = nullptr;
    LauncherController* ctl = nullptr;

private Q_SLOTS:
    void init()
    {
        sink.calls.clear();
        files.entries = {
            {u"C:\\Users\\me\\Documents\\sexton-spec.md"_s, false},
            {u"C:\\Users\\me\\Downloads\\notepad.exe"_s, false},
            {u"C:\\Users\\me\\Documents\\notes-dec.md"_s, false},
            {u"S:\\files\\Notes"_s, true},
            {u"C:\\Users\\me\\Downloads\\backup.zip"_s, false},
            {u"F:\\archive\\resize-partition-notes.txt"_s, false},
        };
        catalog = new AppCatalog(this);
        catalog->setApps({App(u"Notepad"_s, u"notepad.id"_s), App(u"Visual Studio Code"_s, u"vscode.id"_s),
                          App(u"Calculator"_s, u"calc!App"_s)});
        ctl = new LauncherController(&sink, this);
        ctl->setAppCatalog(catalog);
        ctl->setFileProvider(&files);
        ctl->setBrowserName(u"edge"_s);
    }
    void cleanup()
    {
        delete ctl;
        delete catalog;
    }

    void questionDetection_data()
    {
        QTest::addColumn<QString>("text");
        QTest::addColumn<bool>("question");
        QTest::newRow("how") << u"how do i resize a partition"_s << true;
        QTest::newRow("what") << u"What is a symlink"_s << true;
        QTest::newRow("is") << u"is it raining"_s << true;
        QTest::newRow("does") << u"does ntfs compress"_s << true;
        QTest::newRow("qmark") << u"partition size?"_s << true;
        QTest::newRow("name") << u"notepad"_s << false;
        QTest::newRow("prefix-is") << u"isolate"_s << false;
        QTest::newRow("whowhat-in-middle") << u"notes how"_s << false;
        QTest::newRow("lone-word") << u"how"_s << false;
    }
    void questionDetection()
    {
        QFETCH(QString, text);
        QFETCH(bool, question);
        QCOMPARE(LooksLikeQuestion(text), question);
    }

    void strongMatch()
    {
        QVERIFY(IsStrongMatch(SearchKey(u"Notepad"_s), u"note"_s));
        QVERIFY(IsStrongMatch(SearchKey(u"sexton-spec.md"_s), u"sexton spec"_s));
        QVERIFY(IsStrongMatch(SearchKey(u"Visual Studio Code"_s), u"stu code"_s));
        QVERIFY(!IsStrongMatch(SearchKey(u"Notepad"_s), u"pad"_s));
        QVERIFY(!IsStrongMatch(SearchKey(u"resize-partition-notes.txt"_s), u"how do i resize a partition"_s));
    }

    void webAddress()
    {
        QCOMPARE(AsWebAddress(u"https://example.com/x"_s), u"https://example.com/x"_s);
        QCOMPARE(AsWebAddress(u"example.com"_s), u"https://example.com"_s);
        QCOMPARE(AsWebAddress(u"  lockewerks.com/path  "_s), u"https://lockewerks.com/path"_s);
        QVERIFY(AsWebAddress(u"notes.md"_s).isEmpty());
        QVERIFY(AsWebAddress(u"how are you"_s).isEmpty());
        QVERIFY(AsWebAddress(u"notepad"_s).isEmpty());
    }

    void noteOpensNotepad()
    {
        ctl->setText(u"note"_s);
        ctl->refreshNow();
        const auto& items = ctl->results()->items();
        QVERIFY(!items.empty());
        QCOMPARE(items.front().name, u"Notepad"_s);
        QCOMPARE(items.back().kind, ItemKind::Web);  // web row last
        QCOMPARE(ctl->selectedIndex(), 0);
        ctl->activate(Qt::NoModifier);
        QCOMPARE(sink.calls.size(), size_t(1));
        QCOMPARE(sink.calls[0].what, u"app"_s);
        QCOMPARE(sink.calls[0].target, u"notepad.id"_s);
    }

    void installedAppAboveProgramFile()
    {
        ctl->setText(u"notepad"_s);
        ctl->refreshNow();
        const auto& items = ctl->results()->items();
        int app = -1, exe = -1;
        for (int i = 0; i < int(items.size()); ++i) {
            if (items[size_t(i)].kind == ItemKind::App && items[size_t(i)].name == u"Notepad"_s) app = i;
            if (items[size_t(i)].target.endsWith(u"notepad.exe"_s)) exe = i;
        }
        QVERIFY(app >= 0 && exe >= 0);
        QVERIFY(app < exe);
        // Even when the file's name matches better than the app's.
        catalog->setApps({App(u"Notepad Classic Edition"_s, u"np2"_s)});
        ctl->setText(u"notepad.exe"_s);
        ctl->refreshNow();
        QVERIFY(ctl->results()->items().front().target.endsWith(u"notepad.exe"_s) ||
                ctl->results()->items().front().kind == ItemKind::Web);
        ctl->setText(u"notepad"_s);
        ctl->refreshNow();
        QCOMPARE(ctl->results()->items().front().kind, ItemKind::App);
    }

    void sextonSpecOpensFile()
    {
        ctl->setText(u"sexton spec"_s);
        ctl->refreshNow();
        QCOMPARE(ctl->results()->items().front().target, u"C:\\Users\\me\\Documents\\sexton-spec.md"_s);
        ctl->activate(Qt::NoModifier);
        QCOMPARE(sink.calls.size(), size_t(1));
        QCOMPARE(sink.calls[0].what, u"file"_s);
        QCOMPARE(sink.calls[0].target, u"C:\\Users\\me\\Documents\\sexton-spec.md"_s);
        QCOMPARE(sink.calls[0].admin, false);
    }

    void questionGoesToWeb()
    {
        ctl->setText(u"how do i resize a partition"_s);
        ctl->refreshNow();
        QCOMPARE(ctl->results()->items().front().kind, ItemKind::Web);
        QCOMPARE(ctl->selectedIndex(), 0);
        ctl->activate(Qt::NoModifier);
        QCOMPARE(sink.calls.size(), size_t(1));
        QCOMPARE(sink.calls[0].what, u"web"_s);
        QCOMPARE(sink.calls[0].target, u"how do i resize a partition"_s);
    }

    void questionMatchingWholePhraseStaysLocal()
    {
        catalog->setApps({App(u"What is my IP"_s, u"ip.id"_s)});
        ctl->setText(u"what is my"_s);
        ctl->refreshNow();
        QCOMPARE(ctl->results()->items().front().kind, ItemKind::App);
    }

    void weakMatchPutsWebFirst()
    {
        ctl->setText(u"pad"_s);  // substring of Notepad, not a word start
        ctl->refreshNow();
        QCOMPARE(ctl->results()->items().front().kind, ItemKind::Web);
        ctl->setText(u"zzzqqq"_s);
        ctl->refreshNow();
        QCOMPARE(ctl->results()->items().size(), size_t(1));
        QCOMPARE(ctl->results()->items().front().kind, ItemKind::Web);
    }

    void webQueryTrimmedExactly()
    {
        ctl->setText(u"   Weird CASE  query "_s);
        ctl->activate(Qt::NoModifier);
        QCOMPARE(sink.calls.back().what, u"web"_s);
        QCOMPARE(sink.calls.back().target, u"Weird CASE  query"_s);
    }

    void addressOpensAsAddress()
    {
        ctl->setText(u"example.com"_s);
        ctl->activate(Qt::NoModifier);
        QCOMPARE(sink.calls.back().what, u"uri"_s);
        QCOMPARE(sink.calls.back().target, u"https://example.com"_s);
    }

    void modifierDispatch()
    {
        QSignalSpy folder(ctl, &LauncherController::openFolder);
        QSignalSpy show(ctl, &LauncherController::showInFolder);

        // Ctrl+Enter: always web, even with a strong app match.
        ctl->setText(u"note"_s);
        ctl->activate(Qt::ControlModifier);
        QCOMPARE(sink.calls.back().what, u"web"_s);
        QCOMPARE(sink.calls.back().target, u"note"_s);

        // Ctrl+Shift+Enter on an app: runas.
        ctl->setText(u"note"_s);
        ctl->activate(Qt::ControlModifier | Qt::ShiftModifier);
        QCOMPARE(sink.calls.back().what, u"app"_s);
        QVERIFY(sink.calls.back().admin);

        // Shift+Enter on a file: shown in Sexton, not opened.
        const size_t before = sink.calls.size();
        ctl->setText(u"sexton spec"_s);
        ctl->activate(Qt::ShiftModifier);
        QCOMPARE(sink.calls.size(), before);
        QCOMPARE(show.count(), 1);

        // Folder: opens in Sexton.
        ctl->setText(u"Notes"_s);
        ctl->refreshNow();
        int row = -1;
        for (int i = 0; i < ctl->results()->rowCount(); ++i)
            if (ctl->results()->items()[size_t(i)].kind == ItemKind::Folder) row = i;
        QVERIFY(row >= 0);
        ctl->moveSelection(row - ctl->selectedIndex());
        ctl->activate(Qt::NoModifier);
        QCOMPARE(folder.count(), 1);

        // Archive: shown, never extracted or opened.
        const size_t before2 = sink.calls.size();
        ctl->setText(u"backup"_s);
        ctl->activate(Qt::NoModifier);
        QCOMPARE(sink.calls.size(), before2);
        QCOMPARE(show.count(), 2);
        QCOMPARE(show.last().at(0).toString(), u"C:\\Users\\me\\Downloads\\backup.zip"_s);
    }

    void escClearsThenCloses()
    {
        QSignalSpy close(ctl, &LauncherController::closeRequested);
        ctl->setText(u"abc"_s);
        ctl->escape();
        QCOMPARE(ctl->text(), QString());
        QCOMPARE(close.count(), 0);
        ctl->escape();
        QCOMPARE(close.count(), 1);
    }

    void enterNeverUsesStaleResults()
    {
        // Results computed for "calc", then the text changes with no event
        // loop turn: Enter must act on "note", not on Calculator.
        ctl->setText(u"calc"_s);
        ctl->refreshNow();
        QCOMPARE(ctl->results()->items().front().name, u"Calculator"_s);
        ctl->setText(u"note"_s);
        QVERIFY(ctl->resultsGeneration() != ctl->textGeneration());
        ctl->activate(Qt::NoModifier);
        QCOMPARE(sink.calls.back().target, u"notepad.id"_s);
    }

    void arrowLocksSelection()
    {
        ctl->setText(u"note"_s);
        ctl->refreshNow();
        ctl->moveSelection(1);
        const int sel = ctl->selectedIndex();
        const QString target = ctl->results()->items()[size_t(sel)].target;
        // More files arrive; the chosen row must stay chosen.
        files.entries.insert(files.entries.begin(), {u"C:\\a\\note.txt"_s, false});
        ctl->setText(u"note "_s);  // same query after trim, new generation
        ctl->refreshNow();
        QCOMPARE(ctl->results()->items()[size_t(ctl->selectedIndex())].target, target);
    }

    void nothingLeavesBeforeEnter()
    {
        ctl->setText(u"how do i resize a partition"_s);
        ctl->refreshNow();
        QTest::qWait(10);
        QVERIFY(sink.calls.empty());
    }

    void winKeyFilter()
    {
        using K = WinKeyFilter::Kind;
        WinKeyFilter f;
        QVERIFY(!f.onKey(K::LeftWin, true).swallow);
        auto d = f.onKey(K::LeftWin, false);
        QVERIFY(d.start && d.swallow && d.replayWinUp);
        // Win+E passes whole, no launcher.
        f.onKey(K::LeftWin, true);
        QVERIFY(!f.onKey(K::Other, true).swallow);
        QVERIFY(!f.onKey(K::Other, false).swallow);
        d = f.onKey(K::LeftWin, false);
        QVERIFY(!d.start && !d.swallow);
        // Elevated foreground: release passes, no launcher, Win not stuck.
        f.onKey(K::RightWin, true);
        d = f.onKey(K::RightWin, false, false);
        QVERIFY(!d.start && !d.swallow);
        // Auto-repeat does not reset a chord.
        f.onKey(K::LeftWin, true);
        f.onKey(K::Other, true);
        f.onKey(K::LeftWin, true);
        QVERIFY(!f.onKey(K::LeftWin, false).start);
    }

    void settingsPagesPresent()
    {
        ctl->setText(u"display"_s);
        ctl->refreshNow();
        QCOMPARE(ctl->results()->items().front().kind, ItemKind::Setting);
        ctl->activate(Qt::NoModifier);
        QCOMPARE(sink.calls.back().what, u"uri"_s);
        QCOMPARE(sink.calls.back().target, u"ms-settings:display"_s);
    }
};

QTEST_GUILESS_MAIN(TestLauncher)
#include "tst_launcher.moc"
