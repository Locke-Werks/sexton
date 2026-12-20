// SPDX-License-Identifier: GPL-3.0-or-later
// The per-folder view store (keys, merging, the cap, a round trip through
// settings kept in an INI file in the test's temporary directory) and the
// measuring and attribute changes behind Files' own multi-item Properties,
// in a scratch tree.

#include "folder_views.h"
#include "selection_info.h"
#include "test_util.h"

#include <QSettings>
#include <QSignalSpy>
#include <QTemporaryDir>
#include <QtTest>

using namespace sexton::files;

class TestFolderViews : public QObject {
    Q_OBJECT

private Q_SLOTS:
    void initTestCase();
    void keys();
    void putGetAndCap();
    void roundTrip();
    void measure();
    void attributes();
    void element();

private:
    QString path(const QString& relative) const { return root_ + u'\\' + QString(relative).replace(u'/', u'\\'); }

    QTemporaryDir tmp_;
    QString root_;
};

void TestFolderViews::initTestCase()
{
    QVERIFY(tmp_.isValid());
    QCoreApplication::setOrganizationName(QStringLiteral("Sexton Test"));
    QCoreApplication::setApplicationName(QStringLiteral("files-views"));
    QSettings::setDefaultFormat(QSettings::IniFormat);
    QSettings::setPath(QSettings::IniFormat, QSettings::UserScope, tmp_.filePath(QStringLiteral("settings")));
    root_ = sexton_test::Native(tmp_.filePath(QStringLiteral("tree")));
    QVERIFY(QDir().mkpath(root_ + QStringLiteral("\\docs\\deep")));
    QVERIFY(QDir().mkpath(root_ + QStringLiteral("\\pics")));
    QVERIFY(sexton_test::WriteFile(path(QStringLiteral("docs/a.txt")), QByteArray(100, 'a')));
    QVERIFY(sexton_test::WriteFile(path(QStringLiteral("docs/deep/b.txt")), QByteArray(250, 'b')));
    QVERIFY(sexton_test::WriteFile(path(QStringLiteral("pics/c.png")), QByteArray(50, 'c')));
    QVERIFY(sexton_test::WriteFile(path(QStringLiteral("one.txt")), QByteArray(7, '1')));
    QVERIFY(sexton_test::WriteFile(path(QStringLiteral("two.txt")), QByteArray(3, '2')));
}

void TestFolderViews::keys()
{
    QCOMPARE(FolderViews::Key(QStringLiteral("C:\\Users\\Me\\")), FolderViews::Key(QStringLiteral("c:/users/me")));
    QCOMPARE(FolderViews::Key(QStringLiteral("C:\\")), FolderViews::Key(QStringLiteral("c:\\")));
    QVERIFY(FolderViews::Key(QStringLiteral("C:\\")) != FolderViews::Key(QStringLiteral("C:")));
    QVERIFY(FolderViews::Key(QStringLiteral("C:\\a")) != FolderViews::Key(QStringLiteral("C:\\b")));
}

void TestFolderViews::putGetAndCap()
{
    FolderViews views(nullptr);
    QTRY_VERIFY(views.ready());
    QVERIFY(views.get(QStringLiteral("C:\\Nowhere")).isEmpty());
    views.put(QStringLiteral("C:\\Data"), {{QStringLiteral("iconView"), true}});
    views.put(QStringLiteral("c:\\data\\"), {{QStringLiteral("width"), 900}});
    const QVariantMap v = views.get(QStringLiteral("C:\\DATA"));
    QCOMPARE(v.value(QStringLiteral("iconView")).toBool(), true);
    QCOMPARE(v.value(QStringLiteral("width")).toInt(), 900);

    // Past the cap, the least recently used go first.
    for (int i = 0; i < FolderViews::kCap + 10; ++i) {
        views.put(QStringLiteral("C:\\Many\\%1").arg(i), {{QStringLiteral("sortColumn"), i}});
        if (i % 50 == 0) {
            views.put(QStringLiteral("C:\\Data"), {{QStringLiteral("iconView"), true}});
        }
    }
    QCOMPARE(views.count(), FolderViews::kCap);
    QVERIFY(!views.get(QStringLiteral("C:\\Data")).isEmpty());
    QVERIFY(views.get(QStringLiteral("C:\\Many\\0")).isEmpty());
    QCOMPARE(views.get(QStringLiteral("C:\\Many\\%1").arg(FolderViews::kCap + 9)).value(QStringLiteral("sortColumn")).toInt(),
             FolderViews::kCap + 9);
}

void TestFolderViews::roundTrip()
{
    {
        FolderViews views(nullptr);
        QTRY_VERIFY(views.ready());
        views.put(QStringLiteral("D:\\Kept"), {{QStringLiteral("iconView"), false},
                                                {QStringLiteral("sortColumn"), 3},
                                                {QStringLiteral("height"), 640}});
        views.saveNow();
    }
    FolderViews again(nullptr);
    again.reloadNow();
    const QVariantMap v = again.get(QStringLiteral("d:\\kept"));
    QCOMPARE(v.value(QStringLiteral("sortColumn")).toInt(), 3);
    QCOMPARE(v.value(QStringLiteral("height")).toInt(), 640);
    QCOMPARE(v.value(QStringLiteral("iconView")).toBool(), false);
}

void TestFolderViews::measure()
{
    const SelectionInfo::Summary s = SelectionInfo::Measure(
        {path(QStringLiteral("docs")), path(QStringLiteral("pics")), path(QStringLiteral("one.txt"))},
        sexton::CancelToken());
    QCOMPARE(s.files, 4);    // a.txt, b.txt, c.png, one.txt
    QCOMPARE(s.folders, 3);  // docs, deep, pics
    QCOMPARE(s.bytes, 100 + 250 + 50 + 7);
    QVERIFY(s.typeText.isEmpty());  // folders and a file
    QVERIFY(sexton_test::SamePath(s.location, root_));

    const SelectionInfo::Summary files =
        SelectionInfo::Measure({path(QStringLiteral("one.txt")), path(QStringLiteral("two.txt"))}, sexton::CancelToken());
    QCOMPARE(files.files, 2);
    QCOMPARE(files.folders, 0);
    QVERIFY(!files.typeText.isEmpty());  // both .txt

    // Items in different folders have no one location.
    const SelectionInfo::Summary spread = SelectionInfo::Measure(
        {path(QStringLiteral("one.txt")), path(QStringLiteral("docs/a.txt"))}, sexton::CancelToken());
    QVERIFY(spread.location.isEmpty());

    // A cancelled measure stops without walking.
    sexton::CancelToken cancel;
    cancel.cancel();
    const SelectionInfo::Summary stopped = SelectionInfo::Measure({path(QStringLiteral("docs"))}, cancel);
    QCOMPARE(stopped.files, 0);
}

void TestFolderViews::attributes()
{
    const QStringList both{path(QStringLiteral("one.txt")), path(QStringLiteral("two.txt"))};
    QVERIFY(SelectionInfo::ApplyAttributes({both[0]}, 1, -1).isEmpty());
    SelectionInfo::Summary s = SelectionInfo::Measure(both, sexton::CancelToken());
    QCOMPARE(s.readOnly, 2);  // one of two
    QCOMPARE(s.hidden, 0);

    QVERIFY(SelectionInfo::ApplyAttributes(both, 1, 1).isEmpty());
    s = SelectionInfo::Measure(both, sexton::CancelToken());
    QCOMPARE(s.readOnly, 1);
    QCOMPARE(s.hidden, 1);

    QVERIFY(SelectionInfo::ApplyAttributes(both, 0, 0).isEmpty());
    s = SelectionInfo::Measure(both, sexton::CancelToken());
    QCOMPARE(s.readOnly, 0);
    QCOMPARE(s.hidden, 0);

    const QStringList errors = SelectionInfo::ApplyAttributes({path(QStringLiteral("missing.txt"))}, 1, -1);
    QCOMPARE(errors.size(), 1);
}

void TestFolderViews::element()
{
    SelectionInfo info;
    QSignalSpy changed(&info, &SelectionInfo::changed);
    info.setPaths({path(QStringLiteral("docs")), path(QStringLiteral("two.txt"))});
    QVERIFY(info.running());
    QTRY_VERIFY_WITH_TIMEOUT(!info.running(), 10000);
    QCOMPARE(info.files(), 3);
    QCOMPARE(info.bytes(), 100 + 250 + 3);

    QSignalSpy applied(&info, &SelectionInfo::attributesApplied);
    info.setAttributes(-1, 1);
    QVERIFY(applied.wait(10000));
    QVERIFY(applied.first().at(0).toBool());
    QTRY_VERIFY_WITH_TIMEOUT(!info.running() && info.hidden() == 1, 10000);
    info.setAttributes(-1, 0);
    QVERIFY(applied.wait(10000));
    QTRY_VERIFY_WITH_TIMEOUT(!info.running() && info.hidden() == 0, 10000);
}

QTEST_GUILESS_MAIN(TestFolderViews)
#include "tst_folder_views.moc"
