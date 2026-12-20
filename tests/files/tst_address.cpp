// SPDX-License-Identifier: GPL-3.0-or-later
// Address bar parsing, shell: names, known folder names, and the navigator's
// history, against the real shell namespace and a scratch tree.

#include "address.h"
#include "com_util.h"
#include "navigator.h"
#include "shell_namespace.h"
#include "test_util.h"

#include "app/worker.h"

#include <QSignalSpy>
#include <QTemporaryDir>
#include <QtTest>

#include <knownfolders.h>
#include <shlobj.h>
#include <wrl/client.h>

using namespace sexton::files;
using address::Kind;

Q_DECLARE_METATYPE(address::Kind)

namespace {

QString KnownDisplayName(REFKNOWNFOLDERID id)
{
    Microsoft::WRL::ComPtr<IShellItem> item;
    if (FAILED(SHGetKnownFolderItem(id, KF_FLAG_DEFAULT, nullptr, IID_PPV_ARGS(&item)))) {
        return {};
    }
    return DisplayName(item.Get(), SIGDN_NORMALDISPLAY);
}

}  // namespace

class TestAddress : public QObject {
    Q_OBJECT

private Q_SLOTS:
    void initTestCase();
    void classify_data();
    void classify();
    void unsetVariable();
    void environment();
    void joinRelative();
    void pathHelpers();
    void resolveShellNames();
    void resolveKnownNames();
    void resolvePaths();
    void ancestors();
    void navigator();
    void followsLinks();

private:
    std::unique_ptr<sexton::ComScope> com_;
    QTemporaryDir tmp_;
    QString root_;
};

void TestAddress::initTestCase()
{
    com_ = std::make_unique<sexton::ComScope>();
    QVERIFY(com_->ok());
    QVERIFY(tmp_.isValid());
    root_ = sexton_test::Native(tmp_.path());
    QVERIFY(QDir(root_).mkpath(QStringLiteral("sub/deeper")));
    QVERIFY(sexton_test::WriteFile(root_ + QStringLiteral("\\file.txt"), "x"));
}

void TestAddress::classify_data()
{
    QTest::addColumn<QString>("input");
    QTest::addColumn<Kind>("kind");
    QTest::addColumn<QString>("text");

    QTest::newRow("empty") << QString() << Kind::Empty << QString();
    QTest::newRow("blank") << QStringLiteral("   ") << Kind::Empty << QString();
    QTest::newRow("quoted, forward slashes") << QStringLiteral("  \"C:/Windows/\"  ") << Kind::DrivePath
                                             << QStringLiteral("C:\\Windows");
    QTest::newRow("bare drive") << QStringLiteral("c:") << Kind::DrivePath << QStringLiteral("C:\\");
    QTest::newRow("drive relative") << QStringLiteral("d:games") << Kind::DrivePath << QStringLiteral("D:\\games");
    QTest::newRow("dots and doubles") << QStringLiteral("C:\\a\\\\b\\.\\c\\..\\d") << Kind::DrivePath
                                      << QStringLiteral("C:\\a\\b\\d");
    QTest::newRow("dots above root") << QStringLiteral("C:\\..\\..\\x") << Kind::DrivePath << QStringLiteral("C:\\x");
    QTest::newRow("unc") << QStringLiteral("\\\\server\\share\\dir\\..\\x") << Kind::Unc
                         << QStringLiteral("\\\\server\\share\\x");
    QTest::newRow("unc server") << QStringLiteral("\\\\server") << Kind::Unc << QStringLiteral("\\\\server");
    QTest::newRow("unc slashes") << QStringLiteral("//server/share/") << Kind::Unc << QStringLiteral("\\\\server\\share");
    QTest::newRow("unc dots stay in share") << QStringLiteral("\\\\s\\sh\\..\\..") << Kind::Unc
                                            << QStringLiteral("\\\\s\\sh");
    QTest::newRow("long path prefix") << QStringLiteral("\\\\?\\C:\\Temp") << Kind::DrivePath << QStringLiteral("C:\\Temp");
    QTest::newRow("long unc prefix") << QStringLiteral("\\\\?\\UNC\\srv\\sh\\x") << Kind::Unc
                                     << QStringLiteral("\\\\srv\\sh\\x");
    QTest::newRow("shell downloads") << QStringLiteral("shell:downloads") << Kind::ShellName
                                     << QStringLiteral("shell:downloads");
    QTest::newRow("shell apps") << QStringLiteral("shell:AppsFolder") << Kind::ShellName << QStringLiteral("shell:AppsFolder");
    QTest::newRow("shell case") << QStringLiteral("Shell:RecycleBinFolder") << Kind::ShellName
                                << QStringLiteral("Shell:RecycleBinFolder");
    QTest::newRow("shell subpath") << QStringLiteral("shell:downloads/sub") << Kind::ShellName
                                   << QStringLiteral("shell:downloads\\sub");
    QTest::newRow("shell clsid") << QStringLiteral("shell:::{20D04FE0-3AEA-1069-A2D8-08002B30309D}") << Kind::ShellName
                                 << QStringLiteral("shell:::{20D04FE0-3AEA-1069-A2D8-08002B30309D}");
    QTest::newRow("clsid") << QStringLiteral("::{645FF040-5081-101B-9F08-00AA002F954E}") << Kind::Clsid
                           << QStringLiteral("::{645FF040-5081-101B-9F08-00AA002F954E}");
    QTest::newRow("file url") << QStringLiteral("file:///C:/Users/Public") << Kind::DrivePath
                              << QStringLiteral("C:\\Users\\Public");
    QTest::newRow("file url unc") << QStringLiteral("file://server/share/x") << Kind::Unc
                                  << QStringLiteral("\\\\server\\share\\x");
    QTest::newRow("parent") << QStringLiteral("..") << Kind::Relative << QStringLiteral("..");
    QTest::newRow("relative") << QStringLiteral("sub/dir") << Kind::Relative << QStringLiteral("sub\\dir");
    QTest::newRow("rooted") << QStringLiteral("\\Windows") << Kind::Relative << QStringLiteral("\\Windows");
    QTest::newRow("name") << QStringLiteral("Downloads") << Kind::Name << QStringLiteral("Downloads");
    QTest::newRow("name with space") << QStringLiteral(" This PC ") << Kind::Name << QStringLiteral("This PC");
}

void TestAddress::classify()
{
    QFETCH(QString, input);
    QFETCH(Kind, kind);
    QFETCH(QString, text);
    const address::Parsed p = address::Classify(input);
    QCOMPARE(p.kind, kind);
    QCOMPARE(p.text, text);
    QVERIFY(!p.unresolvedVariable);
}

void TestAddress::unsetVariable()
{
    const address::Parsed p = address::Classify(QStringLiteral("%SEXTON_FILES_SURELY_UNSET_1234%\\x"));
    QVERIFY(p.unresolvedVariable);
    const address::Resolution r = address::Resolve(QStringLiteral("%SEXTON_FILES_SURELY_UNSET_1234%"), Location());
    QVERIFY(!r.error.isEmpty());
    QVERIFY(!r.location.valid());
    // A percent that is not a variable is just a character.
    QVERIFY(!address::Classify(QStringLiteral("C:\\100% done")).unresolvedVariable);
}

void TestAddress::environment()
{
    qputenv("SEXTON_FILES_TEST_DIR", "C:\\Temp\\oss");
    address::Parsed p = address::Classify(QStringLiteral("%SEXTON_FILES_TEST_DIR%\\y\\..\\z"));
    QCOMPARE(p.kind, Kind::DrivePath);
    QCOMPARE(p.text, QStringLiteral("C:\\Temp\\oss\\z"));

    p = address::Classify(QStringLiteral("%SystemRoot%"));
    QCOMPARE(p.kind, Kind::DrivePath);
    QVERIFY(sexton_test::SamePath(p.text, qEnvironmentVariable("SystemRoot")));
    qunsetenv("SEXTON_FILES_TEST_DIR");
}

void TestAddress::joinRelative()
{
    QCOMPARE(address::JoinRelative(QStringLiteral("C:\\a\\b"), QStringLiteral("..\\c")), QStringLiteral("C:\\a\\c"));
    QCOMPARE(address::JoinRelative(QStringLiteral("C:\\a\\b"), QStringLiteral("\\x")), QStringLiteral("C:\\x"));
    QCOMPARE(address::JoinRelative(QStringLiteral("C:\\"), QStringLiteral("x/y")), QStringLiteral("C:\\x\\y"));
    QCOMPARE(address::JoinRelative(QStringLiteral("\\\\s\\sh\\d"), QStringLiteral("\\e")), QStringLiteral("\\\\s\\sh\\e"));
    QCOMPARE(address::JoinRelative(QStringLiteral("\\\\s\\sh\\d"), QStringLiteral("..\\..\\..")), QStringLiteral("\\\\s\\sh"));
}

void TestAddress::pathHelpers()
{
    QCOMPARE(ParentPath(QStringLiteral("C:\\a\\b")), QStringLiteral("C:\\a"));
    QCOMPARE(ParentPath(QStringLiteral("C:\\a")), QStringLiteral("C:\\"));
    QCOMPARE(ParentPath(QStringLiteral("C:\\")), QString());
    QCOMPARE(ParentPath(QStringLiteral("\\\\s\\sh\\x")), QStringLiteral("\\\\s\\sh"));
    QCOMPARE(ParentPath(QStringLiteral("\\\\s\\sh")), QString());
    QCOMPARE(LeafName(QStringLiteral("C:\\a\\b.txt")), QStringLiteral("b.txt"));
    QCOMPARE(JoinPath(QStringLiteral("C:\\"), QStringLiteral("x")), QStringLiteral("C:\\x"));
    QCOMPARE(JoinPath(QStringLiteral("C:\\a"), QStringLiteral("x")), QStringLiteral("C:\\a\\x"));
    const QString odd = QStringLiteral("C:\\dir with spaces\\%20+?#\u00e9\u6f22.txt");
    QCOMPARE(DecodeId(EncodeId(odd)), odd);
    QVERIFY(!EncodeId(odd).contains(u'/'));
    QVERIFY(SameName(QStringLiteral("ABC.txt"), QStringLiteral("abc.TXT")));
    QCOMPARE(NameKey(QStringLiteral("abc")), NameKey(QStringLiteral("ABC")));
}

void TestAddress::resolveShellNames()
{
    const QString downloads = sexton_test::KnownFolderPath(FOLDERID_Downloads);
    address::Resolution r = address::Resolve(QStringLiteral("shell:downloads"), Location());
    QVERIFY2(r.error.isEmpty(), qPrintable(r.error));
    QVERIFY(sexton_test::SamePath(r.location.path(), downloads));
    QCOMPARE(r.location.kind(), QStringLiteral("folder"));

    r = address::Resolve(QStringLiteral("shell:RecycleBinFolder"), Location());
    QVERIFY2(r.error.isEmpty(), qPrintable(r.error));
    QCOMPARE(r.location.kind(), QStringLiteral("recyclebin"));
    QVERIFY(!r.location.isFileSystem());

    r = address::Resolve(QStringLiteral("shell:AppsFolder"), Location());
    QVERIFY2(r.error.isEmpty(), qPrintable(r.error));
    QVERIFY(r.location.parsingName().contains(QStringLiteral("4234d49b"), Qt::CaseInsensitive));

    r = address::Resolve(QStringLiteral("shell:::{20D04FE0-3AEA-1069-A2D8-08002B30309D}"), Location());
    QVERIFY2(r.error.isEmpty(), qPrintable(r.error));
    QCOMPARE(r.location.kind(), QStringLiteral("thispc"));

    r = address::Resolve(QStringLiteral("::{645FF040-5081-101B-9F08-00AA002F954E}"), Location());
    QCOMPARE(r.location.kind(), QStringLiteral("recyclebin"));

    r = address::Resolve(QStringLiteral("shell:no-such-folder-name"), Location());
    QVERIFY(!r.error.isEmpty());
}

void TestAddress::resolveKnownNames()
{
    // By their display names as this machine shows them, localized or not.
    const QString downloads = KnownDisplayName(FOLDERID_Downloads);
    QVERIFY(!downloads.isEmpty());
    address::Resolution r = address::Resolve(downloads.toUpper(), Location());
    QVERIFY2(r.error.isEmpty(), qPrintable(r.error));
    QVERIFY(sexton_test::SamePath(r.location.path(), sexton_test::KnownFolderPath(FOLDERID_Downloads)));

    // "Documents" names both the folder and the library; the folder wins.
    const QString documents = KnownDisplayName(FOLDERID_Documents);
    r = address::Resolve(documents, Location());
    QVERIFY2(r.error.isEmpty(), qPrintable(r.error));
    QVERIFY(sexton_test::SamePath(r.location.path(), sexton_test::KnownFolderPath(FOLDERID_Documents)));

    r = address::Resolve(KnownDisplayName(FOLDERID_ComputerFolder), Location());
    QCOMPARE(r.location.kind(), QStringLiteral("thispc"));
    r = address::Resolve(KnownDisplayName(FOLDERID_RecycleBinFolder), Location());
    QCOMPARE(r.location.kind(), QStringLiteral("recyclebin"));

    // Canonical names work too.
    r = address::Resolve(QStringLiteral("Personal"), Location());
    QVERIFY(sexton_test::SamePath(r.location.path(), sexton_test::KnownFolderPath(FOLDERID_Documents)));

    r = address::Resolve(QStringLiteral("home"), Location());
    QVERIFY2(r.error.isEmpty(), qPrintable(r.error));
    QCOMPARE(r.location.kind(), QStringLiteral("home"));

    r = address::Resolve(QStringLiteral("Surely Not A Known Folder 1234"), Location());
    QVERIFY(!r.error.isEmpty());
}

void TestAddress::resolvePaths()
{
    address::Resolution r = address::Resolve(QDir::fromNativeSeparators(root_) + QStringLiteral("/sub/"), Location());
    QVERIFY2(r.error.isEmpty(), qPrintable(r.error));
    QVERIFY(sexton_test::SamePath(r.location.path(), root_ + QStringLiteral("\\sub")));
    QCOMPARE(r.location.kind(), QStringLiteral("folder"));
    QVERIFY(r.select.isEmpty());

    // A file opens its folder with the file selected.
    r = address::Resolve(root_ + QStringLiteral("\\file.txt"), Location());
    QVERIFY2(r.error.isEmpty(), qPrintable(r.error));
    QVERIFY(sexton_test::SamePath(r.location.path(), root_));
    QCOMPARE(r.select, QStringLiteral("file.txt"));

    const Location root = shell::FromParsingName(root_);
    QVERIFY(root.valid());
    const Location sub = shell::FromParsingName(root_ + QStringLiteral("\\sub"));

    // A bare name is a child of the current folder first.
    r = address::Resolve(QStringLiteral("sub"), root);
    QVERIFY(sexton_test::SamePath(r.location.path(), root_ + QStringLiteral("\\sub")));
    r = address::Resolve(QStringLiteral("sub\\deeper"), root);
    QVERIFY(sexton_test::SamePath(r.location.path(), root_ + QStringLiteral("\\sub\\deeper")));
    r = address::Resolve(QStringLiteral(".."), sub);
    QVERIFY(sexton_test::SamePath(r.location.path(), root_));

    r = address::Resolve(root_ + QStringLiteral("\\no-such-thing"), Location());
    QVERIFY(!r.error.isEmpty());
    QVERIFY(!r.location.valid());
}

void TestAddress::ancestors()
{
    const Location deeper = shell::FromParsingName(root_ + QStringLiteral("\\sub\\deeper"));
    const std::vector<Location> crumbs = shell::Ancestors(deeper);
    QVERIFY(crumbs.size() >= 4);
    QVERIFY(crumbs.back().equals(deeper));
    QVERIFY(sexton_test::SamePath(crumbs[crumbs.size() - 2].path(), root_ + QStringLiteral("\\sub")));
    // The desktop root is never a crumb, and each crumb on disk contains the
    // next. (Under the profile the shell routes through the user's own
    // folder rather than This PC, as Explorer's breadcrumbs do.)
    for (std::size_t i = 0; i < crumbs.size(); ++i) {
        QVERIFY(crumbs[i].kind() != u"desktop");
        if (i > 0 && crumbs[i - 1].isFileSystem()) {
            QVERIFY(NameKey(crumbs[i].path()).startsWith(NameKey(crumbs[i - 1].path())));
        }
    }
    // Outside the profile, paths hang off This PC and the drive.
    const std::vector<Location> system =
        shell::Ancestors(shell::FromParsingName(qEnvironmentVariable("SystemRoot") + QStringLiteral("\\System32")));
    QVERIFY(system.size() >= 4);
    QCOMPARE(system[0].kind(), QStringLiteral("thispc"));
    QCOMPARE(system[1].kind(), QStringLiteral("drive"));

    const std::vector<Location> children = shell::ChildFolders(shell::FromParsingName(root_), sexton::CancelToken(), false);
    QCOMPARE(children.size(), std::size_t{1});
    QCOMPARE(children[0].displayName(), QStringLiteral("sub"));
}

void TestAddress::navigator()
{
    Navigator nav;
    QSignalSpy failed(&nav, &Navigator::navigationFailed);

    nav.navigate(root_);
    QTRY_VERIFY_WITH_TIMEOUT(sexton_test::SamePath(nav.location().path(), root_), 10000);
    QVERIFY(!nav.canGoBack());
    QVERIFY(nav.canGoUp());

    nav.navigate(QStringLiteral("sub"));
    QTRY_VERIFY_WITH_TIMEOUT(sexton_test::SamePath(nav.location().path(), root_ + QStringLiteral("\\sub")), 10000);
    QVERIFY(nav.canGoBack());
    QCOMPARE(nav.backHistory().size(), 1);
    const QVariantList crumbs = nav.breadcrumbs();
    QCOMPARE(crumbs.last().toMap().value(QStringLiteral("title")).toString(), QStringLiteral("sub"));

    nav.goBack();
    QVERIFY(sexton_test::SamePath(nav.location().path(), root_));
    QVERIFY(nav.canGoForward());
    nav.goForward();
    QVERIFY(sexton_test::SamePath(nav.location().path(), root_ + QStringLiteral("\\sub")));
    nav.goUp();
    QVERIFY(sexton_test::SamePath(nav.location().path(), root_));
    // Up is a new entry: forward history is gone, back leads to sub.
    QVERIFY(!nav.canGoForward());
    QCOMPARE(nav.backHistory().first().toMap().value(QStringLiteral("title")).toString(), QStringLiteral("sub"));

    // The crumb for root drops down to its subfolders.
    QSignalSpy children(&nav, &Navigator::crumbChildrenReady);
    const int last = static_cast<int>(nav.breadcrumbs().size()) - 1;
    nav.requestCrumbChildren(last);
    QTRY_COMPARE_WITH_TIMEOUT(children.size(), 1, 10000);
    QCOMPARE(children.at(0).at(0).toInt(), last);
    const QVariantList list = children.at(0).at(1).toList();
    QCOMPARE(list.size(), 1);
    QCOMPARE(list.first().toMap().value(QStringLiteral("title")).toString(), QStringLiteral("sub"));

    // A typed file lands in its folder with the file to select.
    nav.navigate(root_ + QStringLiteral("\\file.txt"));
    QTRY_COMPARE_WITH_TIMEOUT(nav.pendingSelection(), QStringLiteral("file.txt"), 10000);

    nav.navigate(QStringLiteral("no-such-child-folder"));
    QTRY_COMPARE_WITH_TIMEOUT(failed.size(), 1, 10000);
    QVERIFY(!nav.error().isEmpty());
    QVERIFY(sexton_test::SamePath(nav.location().path(), root_));

    nav.goHome();
    QTRY_COMPARE_WITH_TIMEOUT(nav.location().kind(), QStringLiteral("home"), 10000);
}

void TestAddress::followsLinks()
{
    auto makeLink = [](const QString& link, const QString& target) {
        Microsoft::WRL::ComPtr<IShellLinkW> shell_link;
        if (FAILED(CoCreateInstance(CLSID_ShellLink, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&shell_link)))) {
            return false;
        }
        const std::wstring t = target.toStdWString();
        const std::wstring l = link.toStdWString();
        Microsoft::WRL::ComPtr<IPersistFile> file;
        return SUCCEEDED(shell_link->SetPath(t.c_str())) && SUCCEEDED(shell_link.As(&file))
            && SUCCEEDED(file->Save(l.c_str(), TRUE));
    };
    const QString folderLink = root_ + QStringLiteral("\\to sub.lnk");
    const QString fileLink = root_ + QStringLiteral("\\to file.lnk");
    QVERIFY(makeLink(folderLink, root_ + QStringLiteral("\\sub")));
    QVERIFY(makeLink(fileLink, root_ + QStringLiteral("\\file.txt")));

    QVERIFY(sexton_test::SamePath(shell::LinkTarget(folderLink).path(), root_ + QStringLiteral("\\sub")));
    QVERIFY(!shell::LinkTarget(root_ + QStringLiteral("\\file.txt")).valid());

    Navigator nav;
    QSignalSpy notFolder(&nav, &Navigator::linkNotFolder);
    nav.followLink(folderLink);
    QTRY_VERIFY_WITH_TIMEOUT(sexton_test::SamePath(nav.location().path(), root_ + QStringLiteral("\\sub")), 10000);
    QVERIFY(!nav.breadcrumbs().isEmpty());

    nav.followLink(fileLink);
    QTRY_COMPARE_WITH_TIMEOUT(notFolder.size(), 1, 10000);
    QCOMPARE(notFolder.at(0).at(0).toString(), fileLink);
    QVERIFY(sexton_test::SamePath(notFolder.at(0).at(1).toString(), root_ + QStringLiteral("\\file.txt")));
    QVERIFY(sexton_test::SamePath(nav.location().path(), root_ + QStringLiteral("\\sub")));

    QVERIFY(QFile::remove(folderLink));
    QVERIFY(QFile::remove(fileLink));
}

QTEST_GUILESS_MAIN(TestAddress)
#include "tst_address.moc"
