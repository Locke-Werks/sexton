// SPDX-License-Identifier: GPL-3.0-or-later
// File operations and their undo, in a scratch tree: new items, rename,
// copy and move with each conflict answer, delete outright, and delete to
// the Recycle Bin taken back out again, the bin's own records (restore,
// delete for good), and zip archives made and extracted.

#include "com_util.h"
#include "file_operations.h"
#include "folder_item.h"
#include "shell_namespace.h"
#include "test_util.h"

#include <QSignalSpy>
#include <QTemporaryDir>
#include <QtTest>

using namespace sexton::files;
// shobjidl declares a coclass named FileOperation in the global namespace.
namespace files = sexton::files;

namespace {

constexpr int kTimeoutMs = 30000;

bool Exists(const QString& path)
{
    return QFileInfo::exists(path);
}

}  // namespace

class TestFileOperations : public QObject {
    Q_OBJECT

private Q_SLOTS:
    void init();
    void cleanup();
    void validateName();
    void newFolderAndFile();
    void renameAndUndo();
    void renameRefusesBadNames();
    void renameConflict();
    void copyConflicts();
    void copyIntoSameFolder();
    void copyAndUndo();
    void moveAndUndo();
    void moveIntoItself();
    void cancelWhileWaiting();
    void deletePermanently();
    void recycleAndUndo();
    void progressAndResults();
    void recycleBinDetailsRestoreAndDelete();
    void compressAndExtract();
    void recycleInfoFiles();

private:
    files::FileOperation* wait(files::FileOperation* op);
    QString path(const QString& relative) const { return root_ + u'\\' + QString(relative).replace(u'/', u'\\'); }

    std::unique_ptr<QTemporaryDir> tmp_;
    QString root_;
    std::unique_ptr<FileOperations> ops_;
};

void TestFileOperations::init()
{
    tmp_ = std::make_unique<QTemporaryDir>();
    QVERIFY(tmp_->isValid());
    root_ = sexton_test::Native(tmp_->path());
    QVERIFY(QDir(root_).mkpath(QStringLiteral("src")));
    QVERIFY(QDir(root_).mkpath(QStringLiteral("dst")));
    ops_ = std::make_unique<FileOperations>(nullptr);
}

void TestFileOperations::cleanup()
{
    ops_.reset();
    tmp_.reset();
}

files::FileOperation* TestFileOperations::wait(files::FileOperation* op)
{
    // Until it ends or stops to ask; the caller checks which.
    QElapsedTimer timer;
    timer.start();
    while (op && !op->isDone() && op->state() != files::FileOperation::WaitingForDecision
           && timer.elapsed() < kTimeoutMs) {
        QTest::qWait(10);
    }
    if (op && !op->errors().isEmpty()) {
        qDebug() << op->title() << op->errors();
    }
    return op;
}

void TestFileOperations::validateName()
{
    QVERIFY(FileOperations::validateName(QStringLiteral("fine name.txt")).isEmpty());
    QVERIFY(!FileOperations::validateName(QString()).isEmpty());
    QVERIFY(!FileOperations::validateName(QStringLiteral("   ")).isEmpty());
    QVERIFY(!FileOperations::validateName(QStringLiteral("a|b")).isEmpty());
    QVERIFY(!FileOperations::validateName(QStringLiteral("a/b")).isEmpty());
    QVERIFY(!FileOperations::validateName(QStringLiteral("trailing.")).isEmpty());
    QVERIFY(!FileOperations::validateName(QStringLiteral("trailing ")).isEmpty());
    QVERIFY(!FileOperations::validateName(QStringLiteral("CON")).isEmpty());
    QVERIFY(!FileOperations::validateName(QStringLiteral("com1.txt")).isEmpty());
    QVERIFY(FileOperations::validateName(QStringLiteral("CONTENT.txt")).isEmpty());
}

void TestFileOperations::newFolderAndFile()
{
    files::FileOperation* op = wait(ops_->newFolder(root_, QStringLiteral("A")));
    QCOMPARE(op->state(), files::FileOperation::Finished);
    QCOMPARE(op->results().size(), 1);
    QVERIFY(sexton_test::SamePath(op->results().first(), path(QStringLiteral("A"))));
    QVERIFY(QFileInfo(path(QStringLiteral("A"))).isDir());

    // A taken name gets a number, as Explorer's does.
    op = wait(ops_->newFolder(root_, QStringLiteral("A")));
    QCOMPARE(op->state(), files::FileOperation::Finished);
    QVERIFY(QFileInfo(path(QStringLiteral("A (2)"))).isDir());

    op = wait(ops_->newFile(root_, QStringLiteral("note.txt")));
    QCOMPARE(op->state(), files::FileOperation::Finished);
    QVERIFY(Exists(path(QStringLiteral("note.txt"))));
    QCOMPARE(QFileInfo(path(QStringLiteral("note.txt"))).size(), 0);

    // New items are undone newest first; unchanged ones go outright.
    QCOMPARE(ops_->undoText(), QStringLiteral("Undo new file"));
    QVERIFY(wait(ops_->undo())->state() == files::FileOperation::Finished);
    QVERIFY(!Exists(path(QStringLiteral("note.txt"))));
    QCOMPARE(ops_->undoText(), QStringLiteral("Undo new folder"));
    QVERIFY(wait(ops_->undo())->state() == files::FileOperation::Finished);
    QVERIFY(!Exists(path(QStringLiteral("A (2)"))));
    QVERIFY(Exists(path(QStringLiteral("A"))));
}

void TestFileOperations::renameAndUndo()
{
    QVERIFY(sexton_test::WriteFile(path(QStringLiteral("x.txt")), "x"));
    QSignalSpy undo_changed(ops_.get(), &FileOperations::undoChanged);
    files::FileOperation* op = wait(ops_->rename(path(QStringLiteral("x.txt")), QStringLiteral("y.txt")));
    QCOMPARE(op->state(), files::FileOperation::Finished);
    QVERIFY(!Exists(path(QStringLiteral("x.txt"))));
    QCOMPARE(sexton_test::ReadFile(path(QStringLiteral("y.txt"))), QByteArray("x"));
    QVERIFY(ops_->canUndo());
    QCOMPARE(ops_->undoText(), QStringLiteral("Undo rename"));
    QVERIFY(undo_changed.size() >= 1);

    op = wait(ops_->undo());
    QCOMPARE(op->state(), files::FileOperation::Finished);
    QVERIFY(Exists(path(QStringLiteral("x.txt"))));
    QVERIFY(!Exists(path(QStringLiteral("y.txt"))));
    QVERIFY(!ops_->canUndo());
    QCOMPARE(ops_->undo(), nullptr);
}

void TestFileOperations::renameRefusesBadNames()
{
    QVERIFY(sexton_test::WriteFile(path(QStringLiteral("x.txt")), "x"));
    files::FileOperation* op = wait(ops_->rename(path(QStringLiteral("x.txt")), QStringLiteral("bad|name")));
    QCOMPARE(op->state(), files::FileOperation::Failed);
    QCOMPARE(op->errors().size(), 1);
    QVERIFY(Exists(path(QStringLiteral("x.txt"))));
    QVERIFY(!ops_->canUndo());
}

void TestFileOperations::renameConflict()
{
    QVERIFY(sexton_test::WriteFile(path(QStringLiteral("one.txt")), "1"));
    QVERIFY(sexton_test::WriteFile(path(QStringLiteral("two.txt")), "2"));
    files::FileOperation* op = wait(ops_->rename(path(QStringLiteral("one.txt")), QStringLiteral("two.txt")));
    QCOMPARE(op->state(), files::FileOperation::WaitingForDecision);
    QCOMPARE(op->conflicts().size(), 1);
    const QVariantMap c = op->conflicts().first().toMap();
    QCOMPARE(c.value(QStringLiteral("kind")).toString(), QStringLiteral("nameTaken"));
    QVERIFY(!c.value(QStringLiteral("choices")).toStringList().contains(QStringLiteral("Replace")));
    op->resolve(0, files::FileOperation::KeepBoth);
    QTRY_VERIFY_WITH_TIMEOUT(op->isDone(), kTimeoutMs);
    QCOMPARE(op->state(), files::FileOperation::Finished);
    QCOMPARE(sexton_test::ReadFile(path(QStringLiteral("two.txt"))), QByteArray("2"));
    QCOMPARE(sexton_test::ReadFile(path(QStringLiteral("two (2).txt"))), QByteArray("1"));

    // A change of case is not a conflict.
    op = wait(ops_->rename(path(QStringLiteral("two.txt")), QStringLiteral("TWO.txt")));
    QCOMPARE(op->state(), files::FileOperation::Finished);
    QVERIFY(QDir(root_).entryList(QDir::Files).contains(QStringLiteral("TWO.txt")));
}

void TestFileOperations::copyConflicts()
{
    QVERIFY(sexton_test::WriteFile(path(QStringLiteral("src/a.txt")), "new"));
    QVERIFY(sexton_test::WriteFile(path(QStringLiteral("src/b.txt")), "bee"));
    QVERIFY(sexton_test::WriteFile(path(QStringLiteral("dst/a.txt")), "old"));
    const QStringList sources{path(QStringLiteral("src/a.txt")), path(QStringLiteral("src/b.txt"))};

    // Keep both.
    files::FileOperation* op = wait(ops_->copy(sources, path(QStringLiteral("dst"))));
    QCOMPARE(op->state(), files::FileOperation::WaitingForDecision);
    QCOMPARE(op->conflicts().size(), 1);
    QVariantMap c = op->conflicts().first().toMap();
    QCOMPARE(c.value(QStringLiteral("kind")).toString(), QStringLiteral("exists"));
    QCOMPARE(c.value(QStringLiteral("name")).toString(), QStringLiteral("a.txt"));
    QCOMPARE(c.value(QStringLiteral("sourceSize")).toLongLong(), 3);
    QCOMPARE(c.value(QStringLiteral("destinationSize")).toLongLong(), 3);
    QVERIFY(c.value(QStringLiteral("choices")).toStringList().contains(QStringLiteral("Replace")));
    // Nothing moves while the question is open.
    QTest::qWait(200);
    QVERIFY(!Exists(path(QStringLiteral("dst/b.txt"))));
    op->resolveAll(files::FileOperation::KeepBoth);
    QTRY_VERIFY_WITH_TIMEOUT(op->isDone(), kTimeoutMs);
    QCOMPARE(op->state(), files::FileOperation::Finished);
    QCOMPARE(sexton_test::ReadFile(path(QStringLiteral("dst/a.txt"))), QByteArray("old"));
    QCOMPARE(sexton_test::ReadFile(path(QStringLiteral("dst/b.txt"))), QByteArray("bee"));
    const QStringList files = QDir(path(QStringLiteral("dst"))).entryList(QDir::Files);
    QCOMPARE(files.size(), 3);
    QString kept;
    for (const QString& f : files) {
        if (f != u"a.txt" && f != u"b.txt") {
            kept = f;
        }
    }
    QVERIFY2(kept.startsWith(QStringLiteral("a")) && kept.endsWith(QStringLiteral(".txt")), qPrintable(kept));
    QCOMPARE(sexton_test::ReadFile(path(QStringLiteral("dst/") + kept)), QByteArray("new"));
    QVERIFY(QFile::remove(path(QStringLiteral("dst/") + kept)));

    // Replace.
    op = wait(ops_->copy({path(QStringLiteral("src/a.txt"))}, path(QStringLiteral("dst"))));
    QCOMPARE(op->state(), files::FileOperation::WaitingForDecision);
    op->resolve(0, files::FileOperation::Replace);
    QTRY_VERIFY_WITH_TIMEOUT(op->isDone(), kTimeoutMs);
    QCOMPARE(op->state(), files::FileOperation::Finished);
    QCOMPARE(sexton_test::ReadFile(path(QStringLiteral("dst/a.txt"))), QByteArray("new"));

    // Skip.
    QVERIFY(sexton_test::WriteFile(path(QStringLiteral("dst/a.txt")), "old again"));
    op = wait(ops_->copy({path(QStringLiteral("src/a.txt"))}, path(QStringLiteral("dst"))));
    QCOMPARE(op->state(), files::FileOperation::WaitingForDecision);
    op->resolveAll(files::FileOperation::Skip);
    QTRY_VERIFY_WITH_TIMEOUT(op->isDone(), kTimeoutMs);
    QCOMPARE(op->state(), files::FileOperation::Finished);
    QVERIFY(op->results().isEmpty());
    QCOMPARE(sexton_test::ReadFile(path(QStringLiteral("dst/a.txt"))), QByteArray("old again"));
}

void TestFileOperations::copyIntoSameFolder()
{
    QVERIFY(sexton_test::WriteFile(path(QStringLiteral("src/same.txt")), "s"));
    files::FileOperation* op = wait(ops_->copy({path(QStringLiteral("src/same.txt"))}, path(QStringLiteral("src"))));
    // No question: a copy into its own folder is a duplicate, "- Copy".
    QCOMPARE(op->state(), files::FileOperation::Finished);
    QCOMPARE(QDir(path(QStringLiteral("src"))).entryList(QDir::Files).size(), 2);
    QCOMPARE(op->results().size(), 1);
    QVERIFY(!sexton_test::SamePath(op->results().first(), path(QStringLiteral("src/same.txt"))));
}

void TestFileOperations::copyAndUndo()
{
    QVERIFY(sexton_test::WriteFile(path(QStringLiteral("src/c.txt")), "c"));
    files::FileOperation* op = wait(ops_->copy({path(QStringLiteral("src/c.txt"))}, path(QStringLiteral("dst"))));
    QCOMPARE(op->state(), files::FileOperation::Finished);
    QCOMPARE(sexton_test::ReadFile(path(QStringLiteral("dst/c.txt"))), QByteArray("c"));
    QCOMPARE(ops_->undoText(), QStringLiteral("Undo copy"));
    op = wait(ops_->undo());
    QCOMPARE(op->state(), files::FileOperation::Finished);
    QVERIFY(!Exists(path(QStringLiteral("dst/c.txt"))));
    QVERIFY(Exists(path(QStringLiteral("src/c.txt"))));
}

void TestFileOperations::moveAndUndo()
{
    QVERIFY(sexton_test::WriteFile(path(QStringLiteral("src/m.txt")), "m"));
    QVERIFY(QDir(root_).mkpath(QStringLiteral("src/folder/inner")));
    QVERIFY(sexton_test::WriteFile(path(QStringLiteral("src/folder/inner/deep.txt")), "deep"));
    files::FileOperation* op = wait(ops_->move({path(QStringLiteral("src/m.txt")), path(QStringLiteral("src/folder"))},
                                        path(QStringLiteral("dst"))));
    QCOMPARE(op->state(), files::FileOperation::Finished);
    QVERIFY(!Exists(path(QStringLiteral("src/m.txt"))));
    QVERIFY(Exists(path(QStringLiteral("dst/m.txt"))));
    QCOMPARE(sexton_test::ReadFile(path(QStringLiteral("dst/folder/inner/deep.txt"))), QByteArray("deep"));
    QCOMPARE(ops_->undoText(), QStringLiteral("Undo move"));
    op = wait(ops_->undo());
    QCOMPARE(op->state(), files::FileOperation::Finished);
    QVERIFY(Exists(path(QStringLiteral("src/m.txt"))));
    QCOMPARE(sexton_test::ReadFile(path(QStringLiteral("src/folder/inner/deep.txt"))), QByteArray("deep"));
    QVERIFY(!Exists(path(QStringLiteral("dst/m.txt"))));
    QVERIFY(!Exists(path(QStringLiteral("dst/folder"))));
}

void TestFileOperations::moveIntoItself()
{
    QVERIFY(QDir(root_).mkpath(QStringLiteral("src/outer/inner")));
    files::FileOperation* op = wait(ops_->move({path(QStringLiteral("src/outer"))}, path(QStringLiteral("src/outer/inner"))));
    QCOMPARE(op->state(), files::FileOperation::Failed);
    QCOMPARE(op->errors().size(), 1);
    QVERIFY(Exists(path(QStringLiteral("src/outer/inner"))));
}

void TestFileOperations::cancelWhileWaiting()
{
    QVERIFY(sexton_test::WriteFile(path(QStringLiteral("src/k.txt")), "new"));
    QVERIFY(sexton_test::WriteFile(path(QStringLiteral("dst/k.txt")), "old"));
    files::FileOperation* op = wait(ops_->move({path(QStringLiteral("src/k.txt"))}, path(QStringLiteral("dst"))));
    QCOMPARE(op->state(), files::FileOperation::WaitingForDecision);
    QSignalSpy finished(op, &files::FileOperation::finished);
    op->cancel();
    QTRY_VERIFY_WITH_TIMEOUT(op->isDone(), kTimeoutMs);
    QCOMPARE(op->state(), files::FileOperation::Cancelled);
    QCOMPARE(finished.size(), 1);
    QCOMPARE(finished.first().first().toBool(), false);
    QCOMPARE(sexton_test::ReadFile(path(QStringLiteral("src/k.txt"))), QByteArray("new"));
    QCOMPARE(sexton_test::ReadFile(path(QStringLiteral("dst/k.txt"))), QByteArray("old"));
    QVERIFY(!ops_->canUndo());
}

void TestFileOperations::deletePermanently()
{
    QVERIFY(sexton_test::WriteFile(path(QStringLiteral("src/gone.txt")), "g"));
    QVERIFY(QDir(root_).mkpath(QStringLiteral("src/gonedir/sub")));
    files::FileOperation* op = wait(ops_->deletePermanently({path(QStringLiteral("src/gone.txt")), path(QStringLiteral("src/gonedir"))}));
    QCOMPARE(op->state(), files::FileOperation::Finished);
    QVERIFY(!Exists(path(QStringLiteral("src/gone.txt"))));
    QVERIFY(!Exists(path(QStringLiteral("src/gonedir"))));
    // Nothing to take back from a permanent delete.
    QVERIFY(!ops_->canUndo());
}

void TestFileOperations::recycleAndUndo()
{
    // Goes through this user's Recycle Bin and comes straight back out, so
    // the bin ends as it began.
    const QString file = path(QStringLiteral("src/recycled.txt"));
    QVERIFY(sexton_test::WriteFile(file, "restore me"));
    files::FileOperation* op = wait(ops_->recycle({file}));
    if (Exists(file)) {
        // This volume deletes outright (no bin, or "Don't move files to the
        // Recycle Bin"): removal is never permanent, so the file is kept and
        // the refusal reported.
        QVERIFY(!op->errors().isEmpty());
        QSKIP("The temp directory's volume does not recycle; restore is not testable here");
    }
    QCOMPARE(op->state(), files::FileOperation::Finished);
    QVERIFY(!Exists(file));
    QCOMPARE(ops_->undoText(), QStringLiteral("Undo delete"));
    op = wait(ops_->undo());
    QCOMPARE(op->state(), files::FileOperation::Finished);
    QVERIFY(op->errors().isEmpty());
    QCOMPARE(sexton_test::ReadFile(file), QByteArray("restore me"));
}

void TestFileOperations::progressAndResults()
{
    for (int i = 0; i < 20; ++i) {
        QVERIFY(sexton_test::WriteFile(path(QStringLiteral("src/p%1.bin").arg(i)), QByteArray(10000, 'p')));
    }
    QStringList sources;
    for (int i = 0; i < 20; ++i) {
        sources << path(QStringLiteral("src/p%1.bin").arg(i));
    }
    QSignalSpy states(ops_.get(), &FileOperations::operationFinished);
    files::FileOperation* op = ops_->copy(sources, path(QStringLiteral("dst")));
    QVERIFY(!op->title().isEmpty());
    QCOMPARE(ops_->active().size(), 1);
    wait(op);
    QCOMPARE(op->state(), files::FileOperation::Finished);
    QCOMPARE(op->totalBytes(), 200000);
    QCOMPARE(op->totalItems(), 20);
    QCOMPARE(op->doneBytes(), 200000);
    QCOMPARE(op->progress(), 1.0);
    QCOMPARE(op->results().size(), 20);
    QCOMPARE(states.size(), 1);
    QCOMPARE(ops_->active().size(), 0);
}

namespace {

// This test's own items in the Recycle Bin, found by where they came from.
std::vector<files::FolderItem> BinItemsFrom(const QString& folder)
{
    sexton::ComScope com;
    std::vector<files::FolderItem> out;
    const Location bin = shell::FromParsingName(QString::fromUtf16(shell::kRecycleBin));
    if (!bin.valid()) {
        return out;
    }
    EnumerateFolder(bin, sexton::CancelToken(), [&](std::vector<files::FolderItem>&& batch) {
        for (auto& item : batch) {
            if (!item.originalPath.isEmpty() && sexton_test::SamePath(ParentPath(item.originalPath), folder)) {
                out.push_back(std::move(item));
            }
        }
    });
    return out;
}

}  // namespace

// Through this user's Recycle Bin and out again: two files deleted from the
// scratch tree, one restored through the bin's record, the other deleted
// for good. The bin ends as it began.
void TestFileOperations::recycleBinDetailsRestoreAndDelete()
{
    const QString folder = path(QStringLiteral("src/binned"));
    QVERIFY(QDir().mkpath(folder));
    const QString keep = folder + QStringLiteral("\\keep me.txt");
    const QString drop = folder + QStringLiteral("\\drop me.txt");
    QVERIFY(sexton_test::WriteFile(keep, "twelve bytes"));
    QVERIFY(sexton_test::WriteFile(drop, "gone"));
    const qint64 before = QDateTime::currentMSecsSinceEpoch() - 5000;
    files::FileOperation* op = wait(ops_->recycle({keep, drop}));
    if (QFileInfo::exists(keep)) {
        // No recycle bin here: removal is never permanent, so both are kept.
        QVERIFY(QFileInfo::exists(drop));
        QSKIP("The temp directory's volume does not recycle");
    }
    QCOMPARE(op->state(), files::FileOperation::Finished);

    std::vector<files::FolderItem> binned = BinItemsFrom(folder);
    QCOMPARE(binned.size(), std::size_t{2});
    const files::FolderItem* kept = nullptr;
    const files::FolderItem* dropped = nullptr;
    for (const auto& item : binned) {
        QVERIFY(item.deleted >= before);
        QVERIFY(item.deleted <= QDateTime::currentMSecsSinceEpoch() + 5000);
        QVERIFY(!item.idList.isEmpty());
        (sexton_test::SamePath(item.originalPath, keep) ? kept : dropped) = &item;
    }
    QVERIFY(kept && dropped);
    QCOMPARE(kept->size, 12);
    QVERIFY(sexton_test::SamePath(dropped->originalPath, drop));

    // The folder it came from is gone by now; restoring makes it again.
    QVERIFY(QDir(folder).removeRecursively());
    op = wait(ops_->restore({ItemIdFromIdList(kept->idList)}));
    QCOMPARE(op->state(), files::FileOperation::Finished);
    QVERIFY(op->errors().isEmpty());
    QCOMPARE(sexton_test::ReadFile(keep), QByteArray("twelve bytes"));

    op = wait(ops_->deletePermanently({ItemIdFromIdList(dropped->idList)}));
    QCOMPARE(op->state(), files::FileOperation::Finished);
    QVERIFY(op->errors().isEmpty());
    QVERIFY(!Exists(drop));

    // Neither is left in the bin, record ($I) or contents ($R).
    QVERIFY(BinItemsFrom(folder).empty());
    for (const auto& item : binned) {
        QVERIFY2(!Exists(item.parsingPath), qPrintable(item.parsingPath));
        QVERIFY2(!Exists(RecycleInfoPath(item.parsingPath)), qPrintable(item.parsingPath));
    }
}

void TestFileOperations::compressAndExtract()
{
    QVERIFY(QDir(root_).mkpath(QStringLiteral("src/album/inner")));
    QVERIFY(sexton_test::WriteFile(path(QStringLiteral("src/album/one.txt")), "first"));
    QVERIFY(sexton_test::WriteFile(path(QStringLiteral("src/album/inner/two.txt")), "second"));
    QVERIFY(sexton_test::WriteFile(path(QStringLiteral("src/loose.txt")), "loose"));
    // Names outside ASCII survive the trip (the archive marks them UTF-8).
    QVERIFY(sexton_test::WriteFile(path(QStringLiteral("src/album/naïve ✓.txt")), "unicode"));
    // Big enough that deflate has several blocks to write.
    QByteArray bulk;
    for (int i = 0; i < 200000; ++i) {
        bulk += QByteArray::number(i * 7919 % 100003) + ' ';
    }
    QVERIFY(sexton_test::WriteFile(path(QStringLiteral("src/album/bulk.txt")), bulk));

    // Named after the first item, beside it.
    files::FileOperation* op =
        wait(ops_->compress({path(QStringLiteral("src/album")), path(QStringLiteral("src/loose.txt"))}));
    QCOMPARE(op->state(), files::FileOperation::Finished);
    QVERIFY(op->errors().isEmpty());
    const QString zip = path(QStringLiteral("src/album.zip"));
    QCOMPARE(op->results(), QStringList{zip});
    QVERIFY(QFileInfo(zip).size() > 22);
    QCOMPARE(ops_->undoText(), QStringLiteral("Undo compress"));

    // A second one does not overwrite the first.
    op = wait(ops_->compress({path(QStringLiteral("src/loose.txt"))}));
    QCOMPARE(op->state(), files::FileOperation::Finished);
    QVERIFY(sexton_test::SamePath(op->results().value(0), path(QStringLiteral("src/loose.zip"))));
    op = wait(ops_->compress({path(QStringLiteral("src/loose.txt"))}));
    QVERIFY(sexton_test::SamePath(op->results().value(0), path(QStringLiteral("src/loose (2).zip"))));
    // Undo takes an archive nobody has touched away outright.
    QCOMPARE(ops_->undoText(), QStringLiteral("Undo compress"));
    op = wait(ops_->undo());
    QCOMPARE(op->state(), files::FileOperation::Finished);
    QVERIFY(!Exists(path(QStringLiteral("src/loose (2).zip"))));
    QVERIFY(Exists(path(QStringLiteral("src/loose.zip"))));

    // Out again into a folder made for it.
    const QString out = path(QStringLiteral("dst/album"));
    op = wait(ops_->extract(zip, out));
    QCOMPARE(op->state(), files::FileOperation::Finished);
    QVERIFY(op->errors().isEmpty());
    QCOMPARE(op->results(), QStringList{out});
    QCOMPARE(sexton_test::ReadFile(out + QStringLiteral("\\album\\one.txt")), QByteArray("first"));
    QCOMPARE(sexton_test::ReadFile(out + QStringLiteral("\\album\\inner\\two.txt")), QByteArray("second"));
    QCOMPARE(sexton_test::ReadFile(out + QStringLiteral("\\loose.txt")), QByteArray("loose"));
    QCOMPARE(sexton_test::ReadFile(out + QStringLiteral("\\album\\naïve ✓.txt")), QByteArray("unicode"));
    QCOMPARE(sexton_test::ReadFile(out + QStringLiteral("\\album\\bulk.txt")), bulk);
    QVERIFY(QFileInfo(zip).size() < bulk.size());

    // Extracting again over the same items asks, as any copy does.
    op = wait(ops_->extract(zip, out));
    QCOMPARE(op->state(), files::FileOperation::WaitingForDecision);
    QCOMPARE(op->conflicts().size(), 2);
    op->resolveAll(files::FileOperation::Skip);
    QTRY_VERIFY_WITH_TIMEOUT(op->isDone(), kTimeoutMs);
    QCOMPARE(ops_->undoText(), QStringLiteral("Undo extract"));
}

// The Recycle Bin's record of an item, read from a $I file of each version
// the bin has written, made here rather than by deleting anything.
void TestFileOperations::recycleInfoFiles()
{
    const QString original = QStringLiteral("D:\\Projects\\caf\u00e9\\report.docx");
    const quint64 size = 123456;
    const quint64 time = 133000000000000000ull;  // a FILETIME in 2022
    auto le = [](QByteArray& b, quint64 v, int n) {
        for (int i = 0; i < n; ++i) {
            b.append(static_cast<char>((v >> (8 * i)) & 0xFF));
        }
    };
    QByteArray v2;
    le(v2, 2, 8);
    le(v2, size, 8);
    le(v2, time, 8);
    le(v2, static_cast<quint64>(original.size() + 1), 4);
    v2.append(reinterpret_cast<const char*>(original.utf16()), original.size() * 2);
    v2.append(2, '\0');
    QByteArray v1;
    le(v1, 1, 8);
    le(v1, size, 8);
    le(v1, time, 8);
    QByteArray fixed(MAX_PATH * 2, '\0');
    std::memcpy(fixed.data(), original.utf16(), static_cast<std::size_t>(original.size()) * 2);
    v1.append(fixed);

    QVERIFY(sexton_test::WriteFile(path(QStringLiteral("$IAB12CD.docx")), v2));
    QVERIFY(sexton_test::WriteFile(path(QStringLiteral("$IEF34GH.docx")), v1));
    for (const QString& r : {QStringLiteral("$RAB12CD.docx"), QStringLiteral("$REF34GH.docx")}) {
        RecycleInfo info;
        QVERIFY(ReadRecycleInfo(path(r), info));
        QCOMPARE(info.originalPath, original);
        QCOMPARE(info.size, qint64(size));
        FILETIME ft{static_cast<DWORD>(time & 0xFFFFFFFFu), static_cast<DWORD>(time >> 32)};
        QCOMPARE(info.deleted, FileTimeToMsecs(ft));
    }
    QCOMPARE(RecycleInfoPath(QStringLiteral("C:\\$Recycle.Bin\\S-1\\$RAB12CD.docx")),
             QStringLiteral("C:\\$Recycle.Bin\\S-1\\$IAB12CD.docx"));
    QVERIFY(RecycleInfoPath(QStringLiteral("C:\\x\\plain.txt")).isEmpty());
    RecycleInfo none;
    QVERIFY(!ReadRecycleInfo(path(QStringLiteral("$RMISSING.txt")), none));
}

QTEST_GUILESS_MAIN(TestFileOperations)
#include "tst_file_operations.moc"
