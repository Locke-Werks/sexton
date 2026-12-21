// SPDX-License-Identifier: GPL-3.0-or-later
// Name search over a scratch tree: substring and wildcard matches at any
// depth, hidden items left out unless asked for, streaming and cancel.

#include "search_model.h"
#include "windows_search.h"
#include "test_util.h"

#include <QSignalSpy>
#include <QTemporaryDir>
#include <QtTest>

using namespace sexton::files;

namespace {

// Blocks until told to go on, so a cancel can land mid-search.
class GatedProvider final : public SearchProvider {
public:
    std::atomic_bool release{false};
    std::atomic_bool started{false};
    long run(const SearchQuery&, const sexton::CancelToken& cancel, const HitSink& sink) override
    {
        started.store(true);
        while (!release.load() && !cancel.cancelled()) {
            QThread::msleep(5);
        }
        if (cancel.cancelled()) {
            return E_ABORT;
        }
        // Qualified: shldisp.h has a FolderItem of its own.
        sexton::files::FolderItem item;
        item.name = QStringLiteral("late.txt");
        std::vector<SearchHit> hits;
        hits.push_back(SearchHit{item, QStringLiteral("C:\\x")});
        sink(std::move(hits), SearchProgress{1, QStringLiteral("C:\\x")});
        return S_OK;
    }
};

}  // namespace

class TestSearch : public QObject {
    Q_OBJECT

private Q_SLOTS:
    void initTestCase();
    void matches();
    void findsAtAnyDepth();
    void wildcards();
    void hidden();
    void cancel();
    void likePattern();
    void buildSql();
    void indexed();
    void perWordAndExtension();
    void regexMode();
    void meaningWithoutService();

private:
    QTemporaryDir tmp_;
    QString root_;
};

void TestSearch::initTestCase()
{
    QVERIFY(tmp_.isValid());
    root_ = sexton_test::Native(tmp_.path());
    QDir dir(root_);
    QVERIFY(dir.mkpath(QStringLiteral("a/b/c")));
    QVERIFY(dir.mkpath(QStringLiteral("match_dir")));
    for (int i = 0; i < 300; ++i) {
        QVERIFY(sexton_test::WriteFile(root_ + QStringLiteral("\\a\\filler%1.dat").arg(i), "f"));
    }
    QVERIFY(sexton_test::WriteFile(root_ + QStringLiteral("\\match_top.txt"), "m"));
    QVERIFY(sexton_test::WriteFile(root_ + QStringLiteral("\\a\\b\\c\\deep_MATCH.log"), "m"));
    QVERIFY(sexton_test::WriteFile(root_ + QStringLiteral("\\a\\b\\other.log"), "o"));
    QVERIFY(sexton_test::WriteFile(root_ + QStringLiteral("\\a\\hidden_match.txt"), "h"));
    QVERIFY(sexton_test::SetAttributes(root_ + QStringLiteral("\\a\\hidden_match.txt"), FILE_ATTRIBUTE_HIDDEN));
}

void TestSearch::matches()
{
    QVERIFY(NameMatches(QStringLiteral("Report.DOCX"), QStringLiteral("report")));
    QVERIFY(!NameMatches(QStringLiteral("Report.DOCX"), QStringLiteral("xlsx")));
    QVERIFY(NameMatches(QStringLiteral("a.log"), QStringLiteral("*.LOG")));
    QVERIFY(NameMatches(QStringLiteral("shot.PNG"), QStringLiteral("ext:jpg,png")));
    QVERIFY(!NameMatches(QStringLiteral("shot.png.txt"), QStringLiteral("ext:png")));
    QVERIFY(!NameMatches(QStringLiteral("README"), QStringLiteral("ext:md")));
    QVERIFY(NameMatches(QStringLiteral("Report.md"), QStringLiteral("ext:.md report")));
    QVERIFY(NameMatches(QStringLiteral("a1.txt"), QStringLiteral("a?.txt")));
    QVERIFY(!NameMatches(QStringLiteral("a12.txt"), QStringLiteral("a?.txt")));
    QVERIFY(!NameMatches(QStringLiteral("anything"), QString()));
}

void TestSearch::findsAtAnyDepth()
{
    FolderSearch s;
    s.setRoot(root_);
    s.setQuery(QStringLiteral("match"));
    QSignalSpy finished(&s, &FolderSearch::finished);
    s.start();
    QVERIFY(s.running());
    QVERIFY(finished.wait(30000));
    QVERIFY(!s.running());
    QStringList names;
    for (int r = 0; r < s.count(); ++r) {
        names << s.data(s.index(r, 0), FolderSearch::NameRole).toString();
    }
    names.sort();
    QCOMPARE(names, (QStringList{QStringLiteral("deep_MATCH.log"), QStringLiteral("match_dir"), QStringLiteral("match_top.txt")}));
    QVERIFY(s.foldersSearched() >= 5);
    // %TEMP% is outside the index's default scope, so this was the walk.
    sexton::ComScope com;
    if (!WindowsSearchProvider::Covers(root_)) {
        QVERIFY(!s.indexed());
    }
    for (int r = 0; r < s.count(); ++r) {
        if (s.data(s.index(r, 0), FolderSearch::NameRole).toString() == u"deep_MATCH.log") {
            QVERIFY(sexton_test::SamePath(s.data(s.index(r, 0), FolderSearch::FolderRole).toString(),
                                       root_ + QStringLiteral("\\a\\b\\c")));
            QVERIFY(sexton_test::SamePath(s.data(s.index(r, 0), FolderSearch::ParsingPathRole).toString(),
                                       root_ + QStringLiteral("\\a\\b\\c\\deep_MATCH.log")));
        }
    }
}

void TestSearch::wildcards()
{
    FolderSearch s;
    s.setRoot(root_);
    s.setQuery(QStringLiteral("*.log"));
    QSignalSpy finished(&s, &FolderSearch::finished);
    s.start();
    QVERIFY(finished.wait(30000));
    QCOMPARE(s.count(), 2);
}

void TestSearch::hidden()
{
    FolderSearch s;
    s.setRoot(root_);
    s.setQuery(QStringLiteral("hidden_match"));
    QSignalSpy finished(&s, &FolderSearch::finished);
    s.start();
    QVERIFY(finished.wait(30000));
    QCOMPARE(s.count(), 0);
    s.setIncludeHidden(true);
    s.start();
    QVERIFY(finished.wait(30000));
    QCOMPARE(s.count(), 1);
}

void TestSearch::cancel()
{
    FolderSearch s;
    auto gated = std::make_shared<GatedProvider>();
    s.setProvider(gated);
    s.setRoot(root_);
    s.setQuery(QStringLiteral("late"));
    s.start();
    QTRY_VERIFY_WITH_TIMEOUT(gated->started.load(), 10000);
    s.cancel();
    QVERIFY(!s.running());
    gated->release.store(true);
    QTest::qWait(200);
    // The cancelled search's hits never arrive.
    QCOMPARE(s.count(), 0);

    // A fresh search runs to the end.
    auto open = std::make_shared<GatedProvider>();
    open->release.store(true);
    s.setProvider(open);
    QSignalSpy finished(&s, &FolderSearch::finished);
    s.start();
    QVERIFY(finished.wait(10000));
    QCOMPARE(s.count(), 1);
}

void TestSearch::likePattern()
{
    QCOMPARE(WindowsSearchProvider::LikePattern(QStringLiteral("report")), QStringLiteral("%report%"));
    QCOMPARE(WindowsSearchProvider::LikePattern(QStringLiteral("*.log")), QStringLiteral("%.log"));
    QCOMPARE(WindowsSearchProvider::LikePattern(QStringLiteral("a?.txt")), QStringLiteral("a_.txt"));
    // LIKE's own wildcards and set brackets in a name are literal.
    QCOMPARE(WindowsSearchProvider::LikePattern(QStringLiteral("50%_[x]")), QStringLiteral("%50[%][_][[]x]%"));
}

void TestSearch::buildSql()
{
    const SearchQuery q{QStringLiteral("C:\\Users\\o'brien\\"), QStringLiteral("it's"), false, true};
    const QString sql = WindowsSearchProvider::BuildSql(q);
    QVERIFY2(sql.contains(QStringLiteral("SCOPE='file:C:/Users/o''brien'")), qPrintable(sql));
    QVERIFY2(sql.contains(QStringLiteral("System.FileName LIKE '%it''s%'")), qPrintable(sql));
    QVERIFY(sql.startsWith(QStringLiteral("SELECT System.ItemPathDisplay FROM SystemIndex")));
}

// Read-only against the real index: the Start Menu's shortcuts are in its
// default scope. Every hit the index returns must be one the walk finds too.
void TestSearch::indexed()
{
    sexton::ComScope com;
    const QString root = sexton_test::KnownFolderPath(FOLDERID_CommonPrograms);
    if (root.isEmpty() || !WindowsSearchProvider::Covers(root)) {
        QSKIP("Windows Search is off here, or does not cover the Start Menu");
    }
    const SearchQuery q{root, QStringLiteral("*.lnk"), false, true};
    QStringList fromIndex;
    bool indexed = false;
    WindowsSearchProvider provider;
    const long hr = provider.run(q, sexton::CancelToken(), [&](std::vector<SearchHit>&& hits, const SearchProgress& p) {
        indexed = indexed || p.indexed;
        for (const SearchHit& h : hits) {
            fromIndex << sexton_test::Native(h.item.fullPath(h.folder)).toLower();
        }
    });
    QCOMPARE(hr, 0L);
    QVERIFY(indexed);
    QVERIFY(!fromIndex.isEmpty());
    QStringList fromWalk;
    NameSearchProvider walker;
    walker.run(q, sexton::CancelToken(), [&](std::vector<SearchHit>&& hits, const SearchProgress&) {
        for (const SearchHit& h : hits) {
            fromWalk << sexton_test::Native(h.item.fullPath(h.folder)).toLower();
        }
    });
    for (const QString& path : fromIndex) {
        QVERIFY2(path.endsWith(QStringLiteral(".lnk")), qPrintable(path));
        QVERIFY2(fromWalk.contains(path), qPrintable(path));
    }
}

void TestSearch::perWordAndExtension()
{
    const QString n = QStringLiteral("Quarterly Report.pdf");
    QVERIFY(NameMatches(n, QStringLiteral("report pdf")));
    QVERIFY(NameMatches(n, QStringLiteral("PDF quarterly")));
    QVERIFY(NameMatches(n, QStringLiteral(".pdf")));
    QVERIFY(NameMatches(n, QStringLiteral(".pd report")));
    QVERIFY(!NameMatches(n, QStringLiteral(".txt")));
    QVERIFY(!NameMatches(QStringLiteral("old.pdf.bak"), QStringLiteral(".pdf")));
    QVERIFY(NameMatches(QStringLiteral("spec.md"), QStringLiteral("spec.md")));
    QVERIFY(!NameMatches(n, QStringLiteral("report zzz")));
}

void TestSearch::regexMode()
{
    RegexMatcher bad(QStringLiteral("(unclosed"));
    QVERIFY(bad.error.startsWith(QStringLiteral("pattern doesn't parse: ")));
    QCOMPARE(bad.error, bad.error.toLower());
    RegexMatcher name(QStringLiteral("^deep_match\\.log$"));
    QVERIFY(name.error.isEmpty() && !name.pathMode);
    QVERIFY(name.matches(QStringLiteral("C:\\x"), QStringLiteral("deep_MATCH.log")));
    RegexMatcher path(QStringLiteral("b/c/.*\\.log$"));
    QVERIFY(path.pathMode);
    QVERIFY(path.matches(QStringLiteral("C:\\a\\b\\c"), QStringLiteral("deep_MATCH.log")));
    QVERIFY(!path.matches(QStringLiteral("C:\\a\\b"), QStringLiteral("other.log")));

    FolderSearch s;
    s.setRoot(root_);
    s.setMode(QStringLiteral("regex"));
    s.setQuery(QStringLiteral("^(match|deep).*\\.(txt|log)$"));
    QSignalSpy finished(&s, &FolderSearch::finished);
    s.start();
    QVERIFY(finished.wait(30000));
    QCOMPARE(s.count(), 2);  // match_top.txt, deep_MATCH.log; not match_dir, not hidden
    QVERIFY(s.error().isEmpty());

    s.setQuery(QStringLiteral("([a-z"));
    s.start();
    QVERIFY(finished.wait(30000));
    QCOMPARE(s.count(), 0);
    QVERIFY(s.error().startsWith(QStringLiteral("pattern doesn't parse: ")));
}

void TestSearch::meaningWithoutService()
{
    FolderSearch s;
    s.setRoot(root_);
    s.setMode(QStringLiteral("meaning"));
    QCOMPARE(s.mode(), QStringLiteral("meaning"));
    s.setQuery(QStringLiteral("logs"));
    QSignalSpy finished(&s, &FolderSearch::finished);
    s.start();
    QVERIFY(finished.wait(30000));
    QCOMPARE(s.count(), 0);
    QVERIFY(s.error().contains(QStringLiteral("index service")));
}

QTEST_GUILESS_MAIN(TestSearch)
#include "tst_search.moc"
