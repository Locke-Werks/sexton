// SPDX-License-Identifier: GPL-3.0-or-later
// The preview pane's reader: which kind of preview a file gets, how its
// bytes decode, the 64 KB cut, and the element's asynchronous updates. All
// against files in a scratch directory.

#include "file_preview.h"
#include "test_util.h"

#include <QSignalSpy>
#include <QTemporaryDir>
#include <QtTest>

using namespace sexton::files;

class TestPreview : public QObject {
    Q_OBJECT

private Q_SLOTS:
    void initTestCase();
    void decodes();
    void binaryIsNotText();
    void kinds();
    void truncatesText();
    void cutInsideUtf8IsNotAnError();
    void element();

private:
    QString path(const QString& name) const { return root_ + u'\\' + name; }

    QTemporaryDir tmp_;
    QString root_;
};

void TestPreview::initTestCase()
{
    QVERIFY(tmp_.isValid());
    root_ = sexton_test::Native(tmp_.path());
}

void TestPreview::decodes()
{
    bool ok = false;
    QCOMPARE(FilePreview::Decode(QByteArray("\xEF\xBB\xBFh\xC3\xA9llo"), &ok), QStringLiteral("héllo"));
    QVERIFY(ok);
    QCOMPARE(FilePreview::Decode(QByteArray("\xFF\xFEh\0i\0", 6), &ok), QStringLiteral("hi"));
    QVERIFY(ok);
    QCOMPARE(FilePreview::Decode(QByteArray("\xFE\xFF\0h\0i", 6), &ok), QStringLiteral("hi"));
    QVERIFY(ok);
    QCOMPARE(FilePreview::Decode(QByteArray("plain\r\n\ttext"), &ok), QStringLiteral("plain\r\n\ttext"));
    QVERIFY(ok);
    // Not UTF-8: the system code page takes it rather than refusing it.
    const QString legacy = FilePreview::Decode(QByteArray("caf\xE9"), &ok);
    QVERIFY(ok);
    QCOMPARE(legacy.size(), 4);
}

void TestPreview::binaryIsNotText()
{
    bool ok = true;
    FilePreview::Decode(QByteArray("MZ\x90\0\x03", 5), &ok);
    QVERIFY(!ok);
    QByteArray controls(200, 'a');
    for (int i = 0; i < 20; ++i) {
        controls[i * 10] = '\x01';
    }
    FilePreview::Decode(controls, &ok);
    QVERIFY(!ok);
}

void TestPreview::kinds()
{
    QVERIFY(sexton_test::WriteFile(path(QStringLiteral("notes.txt")), "some notes\n"));
    QVERIFY(sexton_test::WriteFile(path(QStringLiteral("unknown.qqq9")), "plain words in a type nobody registered\n"));
    QVERIFY(sexton_test::WriteFile(path(QStringLiteral("blob.qqq8")), QByteArray("\x01\x02\0\0\xff", 5)));
    QVERIFY(sexton_test::WriteFile(path(QStringLiteral("picture.png")), "not really a png"));
    QVERIFY(QDir(root_).mkpath(QStringLiteral("sub")));

    FilePreview::Result r = FilePreview::Read(path(QStringLiteral("notes.txt")), false);
    QCOMPARE(r.kind, QStringLiteral("text"));
    QCOMPARE(r.text, QStringLiteral("some notes\n"));
    QVERIFY(!r.truncated);

    r = FilePreview::Read(path(QStringLiteral("unknown.qqq9")), false);
    QCOMPARE(r.kind, QStringLiteral("text"));

    r = FilePreview::Read(path(QStringLiteral("blob.qqq8")), false);
    QCOMPARE(r.kind, QStringLiteral("other"));

    // Pictures go by type; the pane asks for the thumbnail.
    r = FilePreview::Read(path(QStringLiteral("picture.png")), false);
    QCOMPARE(r.kind, QStringLiteral("image"));

    r = FilePreview::Read(path(QStringLiteral("sub")), true);
    QCOMPARE(r.kind, QStringLiteral("folder"));

    // Gone: nothing to read, no error for a type that is not text.
    r = FilePreview::Read(path(QStringLiteral("missing.qqq8")), false);
    QCOMPARE(r.kind, QStringLiteral("other"));
}

void TestPreview::truncatesText()
{
    QByteArray big;
    while (big.size() < FilePreview::kTextLimit * 2) {
        big += "0123456789abcdef\n";
    }
    QVERIFY(sexton_test::WriteFile(path(QStringLiteral("big.log")), big));
    const FilePreview::Result r = FilePreview::Read(path(QStringLiteral("big.log")), false);
    QCOMPARE(r.kind, QStringLiteral("text"));
    QVERIFY(r.truncated);
    QCOMPARE(r.text.size(), qsizetype(FilePreview::kTextLimit));
}

void TestPreview::cutInsideUtf8IsNotAnError()
{
    // Two-byte characters with one byte of padding in front, so the cut at
    // the limit falls between a lead byte and its continuation.
    QByteArray data("x");
    while (data.size() < FilePreview::kTextLimit + 10) {
        data += "\xC3\xA9";
    }
    QVERIFY(sexton_test::WriteFile(path(QStringLiteral("accents.txt")), data));
    const FilePreview::Result r = FilePreview::Read(path(QStringLiteral("accents.txt")), false);
    QCOMPARE(r.kind, QStringLiteral("text"));
    QVERIFY(r.truncated);
    QVERIFY(r.text.startsWith(QStringLiteral("xéé")));
    // Decoded as UTF-8, not fallen back to the code page, which would have
    // turned every pair into two characters.
    QCOMPARE(r.text.size(), qsizetype((FilePreview::kTextLimit - 1) / 2 + 1));
}

void TestPreview::element()
{
    QVERIFY(sexton_test::WriteFile(path(QStringLiteral("element.txt")), "hello"));
    FilePreview preview;
    QSignalSpy changed(&preview, &FilePreview::changed);
    QCOMPARE(preview.kind(), QStringLiteral("none"));
    QVERIFY(preview.imageSource().isEmpty());

    preview.setPath(path(QStringLiteral("element.txt")));
    QVERIFY(preview.loading());
    QVERIFY(preview.imageSource().startsWith(QStringLiteral("image://ossfiles/thumb/file/")));
    QTRY_VERIFY_WITH_TIMEOUT(!preview.loading(), 10000);
    QCOMPARE(preview.kind(), QStringLiteral("text"));
    QCOMPARE(preview.text(), QStringLiteral("hello"));

    // A newer path wins over a read still in flight.
    preview.setPath(path(QStringLiteral("picture.png")));
    preview.setPath(QString());
    QCOMPARE(preview.kind(), QStringLiteral("none"));
    QTest::qWait(300);
    QCOMPARE(preview.kind(), QStringLiteral("none"));
    QVERIFY(!preview.loading());
}

QTEST_GUILESS_MAIN(TestPreview)
#include "tst_preview.moc"
