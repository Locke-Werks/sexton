// SPDX-License-Identifier: GPL-3.0-or-later
// FolderModel against a generated scratch tree: streaming in batches,
// sorting (on the GUI thread and on the pool), filtering, hidden and system
// items, and live updates as files appear, change, move and go. Also the
// places list, read against this machine.

#include "com_util.h"
#include "file_clipboard.h"
#include "folder_model.h"
#include "places_model.h"
#include "test_util.h"

#include "app/worker.h"

#include <QMimeData>
#include <QSignalSpy>
#include <QTemporaryDir>
#include <QtTest>

using namespace sexton::files;

namespace {

// Past FolderModel's synchronous sort limit, so a sort change runs on the
// pool, and large enough that loading takes several batches.
constexpr int kFiles = 6000;
constexpr int kFolders = 20;
constexpr int kLoadTimeoutMs = 60000;

QStringList NamesInOrder(const FolderModel& m, int from, int count)
{
    QStringList out;
    for (int r = from; r < from + count && r < m.count(); ++r) {
        out << m.data(m.index(r, 0), FolderModel::NameRole).toString();
    }
    return out;
}

}  // namespace

class TestFolderModel : public QObject {
    Q_OBJECT

private Q_SLOTS:
    void initTestCase();
    void streamsInBatches();
    void sortsFoldersFirstAndNaturally();
    void sortsOnThePool();
    void filters();
    void nameFiltersAndFind();
    void clipboardData();
    void hiddenAndSystem();
    void extensions();
    void liveUpdates();
    void refreshKeepsRows();
    void movingCancelsTheLoad();
    void virtualFolder();
    void places();

private:
    void load(FolderModel& m, const QString& folder);

    QTemporaryDir tmp_;
    QString root_;
    int visible_ = 0;  // files and folders shown with hidden items off
};

void TestFolderModel::initTestCase()
{
    QVERIFY(tmp_.isValid());
    root_ = sexton_test::Native(tmp_.path());
    QDir dir(root_);
    for (int i = 1; i <= kFolders; ++i) {
        QVERIFY(dir.mkdir(QStringLiteral("dir%1").arg(i)));
    }
    QVERIFY(sexton_test::WriteFile(root_ + QStringLiteral("\\dir1\\inside.txt"), "in"));
    for (int i = 1; i <= kFiles; ++i) {
        // Sizes cycle 0..99 so size sorting has ties to break by name.
        QVERIFY(sexton_test::WriteFile(root_ + QStringLiteral("\\file%1.txt").arg(i), QByteArray(i % 100, 'x')));
    }
    QVERIFY(sexton_test::WriteFile(root_ + QStringLiteral("\\big.bin"), QByteArray(50000, 'b')));
    QVERIFY(sexton_test::WriteFile(root_ + QStringLiteral("\\small.bin"), QByteArray(1, 'b')));
    QVERIFY(sexton_test::WriteFile(root_ + QStringLiteral("\\.hidden"), "h"));
    QVERIFY(sexton_test::SetAttributes(root_ + QStringLiteral("\\.hidden"), FILE_ATTRIBUTE_HIDDEN));
    QVERIFY(sexton_test::WriteFile(root_ + QStringLiteral("\\sys.dat"), "s"));
    QVERIFY(sexton_test::SetAttributes(root_ + QStringLiteral("\\sys.dat"), FILE_ATTRIBUTE_HIDDEN | FILE_ATTRIBUTE_SYSTEM));
    visible_ = kFolders + kFiles + 2;
}

void TestFolderModel::load(FolderModel& m, const QString& folder)
{
    QSignalSpy loaded(&m, &FolderModel::loaded);
    m.setFolder(folder);
    QVERIFY(loaded.wait(kLoadTimeoutMs));
    QVERIFY2(m.error().isEmpty(), qPrintable(m.error()));
    QVERIFY(!m.loading());
}

void TestFolderModel::streamsInBatches()
{
    FolderModel m;
    m.setShowHidden(false);
    m.setShowSystem(false);
    int first_insert = -1;
    connect(&m, &QAbstractItemModel::rowsInserted, this, [&](const QModelIndex&, int a, int b) {
        if (first_insert < 0) {
            first_insert = b - a + 1;
        }
    });
    load(m, root_);
    QCOMPARE(m.count(), visible_);
    QCOMPARE(m.totalCount(), visible_ + 2);
    QVERIFY2(m.batchCount() > 3, qPrintable(QString::number(m.batchCount())));
    // The first rows came in a small batch, long before the listing ended.
    QVERIFY(first_insert > 0);
    QVERIFY2(first_insert <= 200, qPrintable(QString::number(first_insert)));
    QVERIFY(m.live());

    const QVariantMap big = m.get(m.indexOfName(QStringLiteral("big.bin")));
    QCOMPARE(big.value(QStringLiteral("size")).toLongLong(), 50000);
    QVERIFY(!big.value(QStringLiteral("isFolder")).toBool());
    QVERIFY(sexton_test::SamePath(big.value(QStringLiteral("parsingPath")).toString(), root_ + QStringLiteral("\\big.bin")));
    QVERIFY(big.value(QStringLiteral("dateModified")).toDateTime().isValid());
    QVERIFY(!big.value(QStringLiteral("typeText")).toString().isEmpty());
    QCOMPARE(big.value(QStringLiteral("iconSource")).toString(), QStringLiteral("image://ossfiles/type/.bin"));
    const QVariantMap folder = m.get(m.indexOfName(QStringLiteral("dir1")));
    QVERIFY(folder.value(QStringLiteral("isFolder")).toBool());
    QCOMPARE(folder.value(QStringLiteral("size")).toLongLong(), -1);
}

void TestFolderModel::sortsFoldersFirstAndNaturally()
{
    FolderModel m;
    m.setShowHidden(false);
    load(m, root_);
    // Folders first, in natural order: dir2 before dir10.
    QCOMPARE(NamesInOrder(m, 0, 3), (QStringList{QStringLiteral("dir1"), QStringLiteral("dir2"), QStringLiteral("dir3")}));
    QCOMPARE(m.data(m.index(kFolders - 1, 0), FolderModel::NameRole).toString(), QStringLiteral("dir%1").arg(kFolders));
    // Then files: big.bin, file1..., small.bin last.
    QCOMPARE(NamesInOrder(m, kFolders, 4),
             (QStringList{QStringLiteral("big.bin"), QStringLiteral("file1.txt"), QStringLiteral("file2.txt"),
                          QStringLiteral("file3.txt")}));
    QCOMPARE(m.data(m.index(kFolders + 10, 0), FolderModel::NameRole).toString(), QStringLiteral("file10.txt"));
    QCOMPARE(m.data(m.index(m.count() - 1, 0), FolderModel::NameRole).toString(), QStringLiteral("small.bin"));

    // Every adjacent pair is in order under the model's own comparison.
    FolderModel::Sort sort;
    for (int r = 1; r < m.count(); ++r) {
        const bool fa = m.data(m.index(r - 1, 0), FolderModel::IsFolderRole).toBool();
        const bool fb = m.data(m.index(r, 0), FolderModel::IsFolderRole).toBool();
        if (fa != fb) {
            QVERIFY(fa && !fb);
            continue;
        }
        const QString a = m.data(m.index(r - 1, 0), FolderModel::NameRole).toString();
        const QString b = m.data(m.index(r, 0), FolderModel::NameRole).toString();
        QVERIFY2(CompareNames(a, b) < 0, qPrintable(a + u" / " + b));
    }
}

void TestFolderModel::sortsOnThePool()
{
    FolderModel m;
    m.setShowHidden(false);
    load(m, root_);
    QSignalSpy layout(&m, &QAbstractItemModel::layoutChanged);
    m.setSortColumn(FolderModel::Size);
    // Over the synchronous limit: the order changes when the pool answers.
    // Smallest first; ties by name, and file100 is the first empty file.
    QTRY_VERIFY_WITH_TIMEOUT(m.data(m.index(kFolders, 0), FolderModel::NameRole).toString() == u"file100.txt", 20000);
    QCOMPARE(layout.size(), 1);
    m.setSortOrder(Qt::DescendingOrder);
    QTRY_COMPARE_WITH_TIMEOUT(layout.size(), 2, 20000);
    QCOMPARE(m.data(m.index(kFolders, 0), FolderModel::NameRole).toString(), QStringLiteral("big.bin"));
    // Folders stay first whichever way the sort runs.
    QVERIFY(m.data(m.index(0, 0), FolderModel::IsFolderRole).toBool());
    qint64 previous = std::numeric_limits<qint64>::max();
    for (int r = kFolders; r < m.count(); ++r) {
        const qint64 size = m.data(m.index(r, 0), FolderModel::SizeRole).toLongLong();
        QVERIFY(size <= previous);
        previous = size;
    }

    m.setFoldersFirst(false);
    m.setSortColumn(FolderModel::Name);
    m.setSortOrder(Qt::AscendingOrder);
    QTRY_VERIFY_WITH_TIMEOUT(m.data(m.index(0, 0), FolderModel::NameRole).toString() == u"big.bin", 20000);
}

void TestFolderModel::filters()
{
    FolderModel m;
    m.setShowHidden(false);
    load(m, root_);
    int expected = 0;
    for (int i = 1; i <= kFiles; ++i) {
        expected += QStringLiteral("file%1.txt").arg(i).contains(QStringLiteral("file12")) ? 1 : 0;
    }
    m.setFilterText(QStringLiteral("FILE12"));
    QCOMPARE(m.count(), expected);
    m.setFilterText(QStringLiteral("*.bin"));
    QCOMPARE(m.count(), 2);
    m.setFilterText(QStringLiteral("dir?"));
    QCOMPARE(m.count(), 9);
    m.setFilterText(QString());
    QCOMPARE(m.count(), visible_);
}

void TestFolderModel::nameFiltersAndFind()
{
    FolderModel m;
    m.setShowHidden(false);
    load(m, root_);
    QVERIFY(m.freeBytes() > 0 || QTest::qWaitFor([&] { return m.freeBytes() > 0; }, 10000));
    QVERIFY(m.totalBytes() >= m.freeBytes());

    // A picker's type filter keeps every folder and the matching files.
    m.setNameFilters({QStringLiteral("*.bin"), QStringLiteral("*.nothing")});
    QCOMPARE(m.count(), kFolders + 2);
    m.setNameFilters({QStringLiteral("*")});
    QVERIFY(m.nameFilters().isEmpty());
    QCOMPARE(m.count(), visible_);

    // find() sees what the filters hide.
    m.setNameFilters({QStringLiteral("*.bin")});
    QVariantMap f = m.find(QStringLiteral("FILE12.TXT"));
    QVERIFY(f.value(QStringLiteral("exists")).toBool());
    QVERIFY(!f.value(QStringLiteral("isFolder")).toBool());
    QVERIFY(sexton_test::SamePath(f.value(QStringLiteral("parsingPath")).toString(), root_ + QStringLiteral("\\file12.txt")));
    QVERIFY(m.find(QStringLiteral(".hidden")).value(QStringLiteral("exists")).toBool());
    QVERIFY(m.find(QStringLiteral("dir3")).value(QStringLiteral("isFolder")).toBool());
    QVERIFY(!m.find(QStringLiteral("absent.txt")).value(QStringLiteral("exists")).toBool());
}

void TestFolderModel::clipboardData()
{
    // The clipboard itself belongs to the user's session; only the data
    // Files would put there is checked.
    const QStringList paths{root_ + QStringLiteral("\\file1.txt"), root_ + QStringLiteral("\\dir with space")};
    std::unique_ptr<QMimeData> copy(FileClipboard::MakeMimeData(paths, false));
    std::unique_ptr<QMimeData> cut(FileClipboard::MakeMimeData(paths, true));
    QVERIFY(copy->hasUrls());
    QVERIFY(!FileClipboard::IsCut(copy.get()));
    QVERIFY(FileClipboard::IsCut(cut.get()));
    QCOMPARE(FileClipboard::localPaths(cut->urls()), paths);

    const QString list = FileClipboard::uriList(paths);
    QVERIFY(list.contains(QStringLiteral("dir%20with%20space")));
    QList<QUrl> urls;
    for (const QString& line : list.split(QStringLiteral("\r\n"))) {
        urls << QUrl(line);
    }
    urls << QUrl(QStringLiteral("https://example.com/x"));
    QCOMPARE(FileClipboard::localPaths(urls), paths);
}

void TestFolderModel::hiddenAndSystem()
{
    FolderModel m;
    m.setShowHidden(false);
    m.setShowSystem(false);
    load(m, root_);
    QCOMPARE(m.indexOfName(QStringLiteral(".hidden")), -1);
    QCOMPARE(m.indexOfName(QStringLiteral("sys.dat")), -1);
    m.setShowHidden(true);
    QVERIFY(m.indexOfName(QStringLiteral(".hidden")) >= 0);
    // Hidden and system together stay out until system files are shown.
    QCOMPARE(m.indexOfName(QStringLiteral("sys.dat")), -1);
    m.setShowSystem(true);
    const int row = m.indexOfName(QStringLiteral("sys.dat"));
    QVERIFY(row >= 0);
    QVERIFY(m.data(m.index(row, 0), FolderModel::IsSystemRole).toBool());
    QVERIFY(m.data(m.index(row, 0), FolderModel::IsHiddenRole).toBool());
    QCOMPARE(m.count(), visible_ + 2);
    m.setShowHidden(false);
    QCOMPARE(m.count(), visible_);
}

void TestFolderModel::extensions()
{
    FolderModel m;
    m.setShowExtensions(false);
    load(m, root_);
    const int row = m.indexOfName(QStringLiteral("file7.txt"));
    QVERIFY(row >= 0);
    QCOMPARE(m.data(m.index(row, 0), FolderModel::DisplayNameRole).toString(), QStringLiteral("file7"));
    QSignalSpy changed(&m, &QAbstractItemModel::dataChanged);
    m.setShowExtensions(true);
    QCOMPARE(changed.size(), 1);
    QCOMPARE(m.data(m.index(row, 0), FolderModel::DisplayNameRole).toString(), QStringLiteral("file7.txt"));
    QCOMPARE(m.data(m.index(row, 0), FolderModel::ExtensionRole).toString(), QStringLiteral(".txt"));
}

void TestFolderModel::liveUpdates()
{
    QTemporaryDir live;
    QVERIFY(live.isValid());
    const QString dir = sexton_test::Native(live.path());
    QVERIFY(sexton_test::WriteFile(dir + QStringLiteral("\\keep.txt"), "k"));
    FolderModel m;
    load(m, dir);
    QCOMPARE(m.count(), 1);
    QVERIFY(m.live());

    QVERIFY(sexton_test::WriteFile(dir + QStringLiteral("\\new_file.txt"), "new"));
    QTRY_VERIFY_WITH_TIMEOUT(m.indexOfName(QStringLiteral("new_file.txt")) >= 0, 10000);
    QCOMPARE(m.count(), 2);

    QVERIFY(sexton_test::WriteFile(dir + QStringLiteral("\\new_file.txt"), QByteArray(1234, 'n')));
    QTRY_COMPARE_WITH_TIMEOUT(
        m.data(m.index(m.indexOfName(QStringLiteral("new_file.txt")), 0), FolderModel::SizeRole).toLongLong(), 1234,
        10000);

    QVERIFY(QFile::rename(dir + QStringLiteral("\\new_file.txt"), dir + QStringLiteral("\\renamed.txt")));
    QTRY_VERIFY_WITH_TIMEOUT(m.indexOfName(QStringLiteral("renamed.txt")) >= 0, 10000);
    QTRY_COMPARE_WITH_TIMEOUT(m.indexOfName(QStringLiteral("new_file.txt")), -1, 10000);
    QCOMPARE(m.count(), 2);

    QVERIFY(QDir(dir).mkdir(QStringLiteral("made")));
    QTRY_VERIFY_WITH_TIMEOUT(m.indexOfName(QStringLiteral("made")) == 0, 10000);  // folders first

    QVERIFY(QFile::remove(dir + QStringLiteral("\\renamed.txt")));
    QTRY_COMPARE_WITH_TIMEOUT(m.indexOfName(QStringLiteral("renamed.txt")), -1, 10000);
    QTRY_COMPARE_WITH_TIMEOUT(m.count(), 2, 10000);
}

void TestFolderModel::refreshKeepsRows()
{
    QTemporaryDir d;
    QVERIFY(d.isValid());
    const QString dir = sexton_test::Native(d.path());
    for (int i = 0; i < 10; ++i) {
        QVERIFY(sexton_test::WriteFile(dir + QStringLiteral("\\f%1.txt").arg(i), "x"));
    }
    FolderModel m;
    load(m, dir);
    QCOMPARE(m.count(), 10);
    QSignalSpy reset(&m, &QAbstractItemModel::modelReset);
    QSignalSpy loaded(&m, &FolderModel::loaded);
    m.refresh();
    QVERIFY(loaded.wait(10000));
    // A refresh with nothing changed is not a reset.
    QCOMPARE(reset.size(), 0);
    QCOMPARE(m.count(), 10);
}

void TestFolderModel::movingCancelsTheLoad()
{
    FolderModel m;
    m.setShowHidden(false);
    QSignalSpy loaded(&m, &FolderModel::loaded);
    m.setFolder(root_);
    // Move on as soon as the first rows land.
    QTRY_VERIFY_WITH_TIMEOUT(m.count() > 0 || loaded.size() > 0, kLoadTimeoutMs);
    m.setFolder(root_ + QStringLiteral("\\dir1"));
    QTRY_VERIFY_WITH_TIMEOUT(sexton_test::SamePath(m.location().path(), root_ + QStringLiteral("\\dir1")), 10000);
    QTRY_VERIFY_WITH_TIMEOUT(!m.loading(), kLoadTimeoutMs);
    // Give any stale batch a chance to arrive; none may apply.
    QTest::qWait(300);
    QCOMPARE(m.count(), 1);
    QCOMPARE(m.data(m.index(0, 0), FolderModel::NameRole).toString(), QStringLiteral("inside.txt"));
}

void TestFolderModel::virtualFolder()
{
    FolderModel m;
    load(m, QStringLiteral("shell:::{20D04FE0-3AEA-1069-A2D8-08002B30309D}"));
    QCOMPARE(m.location().kind(), QStringLiteral("thispc"));
    QVERIFY(!m.live());
    // This PC lists at least the system drive.
    bool found = false;
    const QString system = qEnvironmentVariable("SystemDrive") + u'\\';
    for (int r = 0; r < m.count(); ++r) {
        if (sexton_test::SamePath(m.data(m.index(r, 0), FolderModel::ParsingPathRole).toString(), system)) {
            found = true;
            QVERIFY(m.data(m.index(r, 0), FolderModel::IconSourceRole).toString().startsWith(
                QStringLiteral("image://ossfiles/item/drive/")));
        }
    }
    QVERIFY(found);
}

void TestFolderModel::places()
{
    sexton::ComScope com;
    const std::vector<PlacesModel::Place> places = PlacesModel::Read();
    auto has = [&](const QString& kind) {
        return std::any_of(places.begin(), places.end(), [&](const PlacesModel::Place& p) { return p.location.kind() == kind; });
    };
    QVERIFY(has(QStringLiteral("thispc")));
    QVERIFY(has(QStringLiteral("recyclebin")));
    QVERIFY(has(QStringLiteral("network")));
    QVERIFY(has(QStringLiteral("drive")));
    // Quick access is Home and then the pinned list, read-only here; where
    // the list cannot be read, the standard folders stand in.
    QStringList pinned;
    const bool read = PlacesModel::PinnedFolders(pinned);
    std::vector<const PlacesModel::Place*> quick;
    for (const auto& p : places) {
        if (p.group == u"quick") {
            quick.push_back(&p);
        }
    }
    QVERIFY(!quick.empty());
    QCOMPARE(quick.front()->location.kind(), QStringLiteral("home"));
    if (read) {
        QCOMPARE(static_cast<qsizetype>(quick.size() - 1), pinned.size());
        for (std::size_t i = 1; i < quick.size(); ++i) {
            QVERIFY(quick[i]->pinned);
            QVERIFY2(SameName(quick[i]->location.parsingName(), pinned[static_cast<qsizetype>(i - 1)])
                         || sexton_test::SamePath(quick[i]->location.path(), pinned[static_cast<qsizetype>(i - 1)]),
                     qPrintable(pinned[static_cast<qsizetype>(i - 1)]));
        }
    } else {
        const QString downloads = sexton_test::KnownFolderPath(FOLDERID_Downloads);
        QVERIFY(std::any_of(quick.begin(), quick.end(), [&](const PlacesModel::Place* p) {
            return sexton_test::SamePath(p->location.path(), downloads);
        }));
    }
    const auto drive = std::find_if(places.begin(), places.end(), [](const PlacesModel::Place& p) {
        return p.location.kind() == u"drive" && p.driveType == u"fixed";
    });
    QVERIFY(drive != places.end());
    QVERIFY(drive->total > 0 && drive->free >= 0 && drive->free <= drive->total);
    // Groups come in Explorer's order.
    QCOMPARE(places.front().group, QStringLiteral("quick"));
    QCOMPARE(places.back().group, QStringLiteral("recyclebin"));

    PlacesModel model;
    QTRY_VERIFY_WITH_TIMEOUT(!model.loading() && model.count() > 0, 20000);
}

QTEST_GUILESS_MAIN(TestFolderModel)
#include "tst_folder_model.moc"
