// SPDX-License-Identifier: GPL-3.0-or-later
// Drag and drop without a real OLE drag, which a test cannot drive: the
// effect rules (keys, one volume or two, links, drops back where the items
// came from), reading paths out of data objects built here (CF_HDROP alone,
// the Shell IDList Array alone, and Files' own), the drop target's
// decisions and what it tells the page, and the shortcuts an Alt drop
// makes. Every file is in a scratch directory.

#include "com_util.h"
#include "drag_drop.h"
#include "file_operations.h"
#include "test_util.h"

#include "app/worker.h"

#include <QSignalSpy>
#include <QTemporaryDir>
#include <QtTest>

#include <shlobj.h>
#include <shobjidl.h>

#include <vector>

using namespace sexton::files;
namespace files = sexton::files;
using Microsoft::WRL::ComPtr;

namespace {

constexpr int kAll = dnd::kCopy | dnd::kMove | dnd::kLink;

ComPtr<IDataObject> EmptyDataObject()
{
    ComPtr<IDataObject> data;
    SHCreateDataObject(nullptr, 0, nullptr, nullptr, IID_PPV_ARGS(&data));
    return data;
}

void Put(IDataObject* data, CLIPFORMAT format, const QByteArray& bytes)
{
    HGLOBAL mem = GlobalAlloc(GMEM_MOVEABLE, static_cast<SIZE_T>(bytes.size()));
    std::memcpy(GlobalLock(mem), bytes.constData(), static_cast<std::size_t>(bytes.size()));
    GlobalUnlock(mem);
    FORMATETC fe{format, nullptr, DVASPECT_CONTENT, -1, TYMED_HGLOBAL};
    STGMEDIUM sm{};
    sm.tymed = TYMED_HGLOBAL;
    sm.hGlobal = mem;
    QVERIFY(SUCCEEDED(data->SetData(&fe, &sm, TRUE)));
}

// DROPFILES, then the paths, each ended, then an empty one.
QByteArray Hdrop(const QStringList& paths)
{
    QByteArray b(sizeof(DROPFILES), '\0');
    auto* df = reinterpret_cast<DROPFILES*>(b.data());
    df->pFiles = sizeof(DROPFILES);
    df->fWide = TRUE;
    for (const QString& p : paths) {
        b.append(reinterpret_cast<const char*>(p.utf16()), p.size() * 2);
        b.append(2, '\0');
    }
    b.append(2, '\0');
    return b;
}

QByteArray IdList(const QString& parsing)
{
    PIDLIST_ABSOLUTE list = nullptr;
    SFGAOF attrs = 0;
    const std::wstring w = parsing.toStdWString();
    if (FAILED(SHParseDisplayName(w.c_str(), nullptr, &list, 0, &attrs)) || !list) {
        return {};
    }
    const QByteArray out(reinterpret_cast<const char*>(list), static_cast<qsizetype>(ILGetSize(list)));
    CoTaskMemFree(list);
    return out;
}

// A CIDA whose parent is the desktop (an empty ID list) and whose items are
// full ID lists, as a source with items from several folders writes one.
QByteArray Cida(const std::vector<QByteArray>& items)
{
    const UINT count = static_cast<UINT>(items.size());
    const UINT header = sizeof(UINT) * (count + 2);
    QByteArray b(header, '\0');
    auto offsets = std::vector<UINT>(count + 1);
    const QByteArray desktop(2, '\0');
    offsets[0] = static_cast<UINT>(b.size());
    b.append(desktop);
    for (UINT i = 0; i < count; ++i) {
        offsets[i + 1] = static_cast<UINT>(b.size());
        b.append(items[i]);
    }
    auto* cida = reinterpret_cast<CIDA*>(b.data());
    cida->cidl = count;
    for (UINT i = 0; i <= count; ++i) {
        cida->aoffset[i] = offsets[i];
    }
    return b;
}

POINTL At(int x, int y)
{
    return POINTL{x, y};
}

DWORD ReadDword(IDataObject* data, const wchar_t* format)
{
    FORMATETC fe{static_cast<CLIPFORMAT>(RegisterClipboardFormatW(format)), nullptr, DVASPECT_CONTENT, -1,
                 TYMED_HGLOBAL};
    STGMEDIUM sm{};
    if (FAILED(data->GetData(&fe, &sm))) {
        return 0xFFFFFFFF;
    }
    const DWORD v = *static_cast<const DWORD*>(GlobalLock(sm.hGlobal));
    GlobalUnlock(sm.hGlobal);
    ReleaseStgMedium(&sm);
    return v;
}

}  // namespace

class TestDragDrop : public QObject {
    Q_OBJECT

private Q_SLOTS:
    void initTestCase();
    void effects();
    void dropDecisions();
    void volumes();
    void hdropAlone();
    void idListAlone();
    void ownDataObject();
    void dropSite();
    void rightDragAsks();
    void refusals();
    void shellDrops();
    void shortcuts();

private:
    QString path(const QString& relative) const { return root_ + u'\\' + QString(relative).replace(u'/', u'\\'); }

    QTemporaryDir tmp_;
    QString root_;
    std::unique_ptr<sexton::ComScope> com_;
};

void TestDragDrop::initTestCase()
{
    com_ = std::make_unique<sexton::ComScope>();
    QVERIFY(tmp_.isValid());
    root_ = sexton_test::Native(tmp_.path());
    QVERIFY(QDir(root_).mkpath(QStringLiteral("src/inner")));
    QVERIFY(QDir(root_).mkpath(QStringLiteral("dst")));
    QVERIFY(sexton_test::WriteFile(path(QStringLiteral("src/a.txt")), "a"));
    QVERIFY(sexton_test::WriteFile(path(QStringLiteral("src/b naïve.txt")), "b"));
}

void TestDragDrop::effects()
{
    // No key: move on one volume, copy across.
    QCOMPARE(dnd::DecideEffect(0, kAll, true), dnd::kMove);
    QCOMPARE(dnd::DecideEffect(0, kAll, false), dnd::kCopy);
    QCOMPARE(dnd::DecideEffect(MK_LBUTTON, kAll, true), dnd::kMove);
    // Keys force it.
    QCOMPARE(dnd::DecideEffect(MK_CONTROL, kAll, true), dnd::kCopy);
    QCOMPARE(dnd::DecideEffect(MK_SHIFT, kAll, false), dnd::kMove);
    QCOMPARE(dnd::DecideEffect(MK_ALT, kAll, true), dnd::kLink);
    QCOMPARE(dnd::DecideEffect(MK_CONTROL | MK_SHIFT, kAll, true), dnd::kLink);
    // The source's say: a forced effect it does not allow is nothing; a
    // default it does not allow falls back.
    QCOMPARE(dnd::DecideEffect(MK_SHIFT, dnd::kCopy, true), dnd::kNone);
    QCOMPARE(dnd::DecideEffect(MK_ALT, dnd::kCopy | dnd::kMove, true), dnd::kNone);
    QCOMPARE(dnd::DecideEffect(0, dnd::kCopy, true), dnd::kCopy);
    QCOMPARE(dnd::DecideEffect(0, dnd::kMove, false), dnd::kMove);
    QCOMPARE(dnd::DecideEffect(0, dnd::kLink, false), dnd::kLink);
    QCOMPARE(dnd::DecideEffect(0, dnd::kNone, true), dnd::kNone);
}

void TestDragDrop::dropDecisions()
{
    const QStringList files{path(QStringLiteral("src/a.txt")), path(QStringLiteral("src/b naïve.txt"))};
    QCOMPARE(dnd::DropEffectFor(0, kAll, files, path(QStringLiteral("dst"))), dnd::kMove);
    QCOMPARE(dnd::DropEffectFor(MK_CONTROL, kAll, files, path(QStringLiteral("dst"))), dnd::kCopy);
    // Back where they came from: nothing, unless copies are asked for.
    QCOMPARE(dnd::DropEffectFor(0, kAll, files, path(QStringLiteral("src"))), dnd::kNone);
    QCOMPARE(dnd::DropEffectFor(MK_SHIFT, kAll, files, path(QStringLiteral("src\\"))), dnd::kNone);
    QCOMPARE(dnd::DropEffectFor(MK_CONTROL, kAll, files, path(QStringLiteral("src"))), dnd::kCopy);
    QCOMPARE(dnd::DropEffectFor(MK_ALT, kAll, files, path(QStringLiteral("src"))), dnd::kLink);
    // A folder into itself or anything inside it: never.
    const QStringList folder{path(QStringLiteral("src"))};
    QCOMPARE(dnd::DropEffectFor(MK_CONTROL, kAll, folder, path(QStringLiteral("src"))), dnd::kNone);
    QCOMPARE(dnd::DropEffectFor(0, kAll, folder, path(QStringLiteral("src/inner"))), dnd::kNone);
    QCOMPARE(dnd::DropEffectFor(0, kAll, folder, path(QStringLiteral("dst"))), dnd::kMove);
    // A sibling whose name merely starts the same is not inside.
    QCOMPARE(dnd::DropEffectFor(0, kAll, {path(QStringLiteral("dst"))}, path(QStringLiteral("dst2"))), dnd::kMove);
    QCOMPARE(dnd::DropEffectFor(0, kAll, {}, path(QStringLiteral("dst"))), dnd::kNone);
    QCOMPARE(dnd::DropEffectFor(0, kAll, files, QString()), dnd::kNone);
}

void TestDragDrop::volumes()
{
    QVERIFY(dnd::SameVolume(path(QStringLiteral("src")), path(QStringLiteral("dst"))));
    QVERIFY(dnd::SameVolume(QStringLiteral("C:\\Windows"), QStringLiteral("c:\\")));
    QVERIFY(!dnd::SameVolume(QStringLiteral("C:\\x"), QStringLiteral("\\\\server\\share\\y")));
    QVERIFY(!dnd::SameVolume(QStringLiteral("\\\\one\\share\\a"), QStringLiteral("\\\\two\\share\\a")));
}

void TestDragDrop::hdropAlone()
{
    const QStringList paths{path(QStringLiteral("src/a.txt")), path(QStringLiteral("src/b naïve.txt"))};
    ComPtr<IDataObject> data = EmptyDataObject();
    QVERIFY(data);
    Put(data.Get(), CF_HDROP, Hdrop(paths));
    int virtuals = -1;
    QCOMPARE(dnd::PathsFromDataObject(data.Get(), &virtuals), paths);
    QCOMPARE(virtuals, 0);
}

void TestDragDrop::idListAlone()
{
    const QString a = path(QStringLiteral("src/a.txt"));
    const QString inner = path(QStringLiteral("src/inner"));
    ComPtr<IDataObject> data = EmptyDataObject();
    QVERIFY(data);
    // Two items on disk, and This PC, which has no path.
    Put(data.Get(), static_cast<CLIPFORMAT>(RegisterClipboardFormatW(CFSTR_SHELLIDLIST)),
        Cida({IdList(a), IdList(inner), IdList(QStringLiteral("::{20D04FE0-3AEA-1069-A2D8-08002B30309D}"))}));
    int virtuals = -1;
    const QStringList got = dnd::PathsFromDataObject(data.Get(), &virtuals);
    QCOMPARE(got.size(), 2);
    QVERIFY(sexton_test::SamePath(got[0], a));
    QVERIFY(sexton_test::SamePath(got[1], inner));
    QCOMPARE(virtuals, 1);

    // A CIDA whose offsets point past its end is read as nothing.
    QByteArray broken = Cida({IdList(a)});
    reinterpret_cast<CIDA*>(broken.data())->aoffset[1] = 100000;
    ComPtr<IDataObject> bad = EmptyDataObject();
    Put(bad.Get(), static_cast<CLIPFORMAT>(RegisterClipboardFormatW(CFSTR_SHELLIDLIST)), broken);
    virtuals = -1;
    QVERIFY(dnd::PathsFromDataObject(bad.Get(), &virtuals).isEmpty());
    QCOMPARE(virtuals, 1);

    QVERIFY(dnd::PathsFromDataObject(EmptyDataObject().Get()).isEmpty());
}

void TestDragDrop::ownDataObject()
{
    // Items of one folder, then items of two (as a search's selection is).
    const QStringList one{path(QStringLiteral("src/a.txt")), path(QStringLiteral("src/inner"))};
    ComPtr<IDataObject> data = dnd::MakeDataObject(one);
    QVERIFY(data);
    QStringList got = dnd::PathsFromDataObject(data.Get());
    QCOMPARE(got.size(), 2);
    QVERIFY(sexton_test::SamePath(got[0], one[0]) && sexton_test::SamePath(got[1], one[1]));

    // Every format another program looks for is there.
    for (const wchar_t* name : {CFSTR_SHELLIDLIST, CFSTR_FILENAMEW}) {
        FORMATETC fe{static_cast<CLIPFORMAT>(RegisterClipboardFormatW(name)), nullptr, DVASPECT_CONTENT, -1,
                     TYMED_HGLOBAL};
        QVERIFY2(data->QueryGetData(&fe) == S_OK, qPrintable(QString::fromWCharArray(name)));
    }
    FORMATETC hdrop{CF_HDROP, nullptr, DVASPECT_CONTENT, -1, TYMED_HGLOBAL};
    QCOMPARE(data->QueryGetData(&hdrop), S_OK);

    const QStringList two{path(QStringLiteral("src/a.txt")), path(QStringLiteral("dst"))};
    data = dnd::MakeDataObject(two);
    QVERIFY(data);
    got = dnd::PathsFromDataObject(data.Get());
    QCOMPARE(got.size(), 2);

    QVERIFY(!dnd::MakeDataObject({path(QStringLiteral("gone.txt"))}));
}

void TestDragDrop::dropSite()
{
    const QStringList paths{path(QStringLiteral("src/a.txt"))};
    ComPtr<IDataObject> data = dnd::MakeDataObject(paths);
    QVERIFY(data);
    DropSite site;
    QString folder = path(QStringLiteral("dst"));
    QString kind = QStringLiteral("folder");
    QList<QPointF> hovers;
    connect(&site, &DropSite::hovered, &site, [&](QPointF pos) {
        hovers << pos;
        site.setTarget(folder, kind);
    });
    QSignalSpy dropped(&site, &DropSite::dropped);
    QSignalSpy active(&site, &DropSite::activeChanged);

    DWORD effect = kAll;
    QCOMPARE(site.dragEnter(data.Get(), MK_LBUTTON, At(10, 20), &effect), S_OK);
    QVERIFY(site.active());
    QCOMPARE(site.paths().size(), 1);
    QCOMPARE(effect, DWORD(dnd::kMove));
    // No window: the point is passed through as it is.
    QCOMPARE(hovers.last(), QPointF(10, 20));
    effect = kAll;
    site.dragOver(MK_LBUTTON | MK_CONTROL, At(11, 21), &effect);
    QCOMPARE(effect, DWORD(dnd::kCopy));
    effect = kAll;
    site.dragOver(MK_LBUTTON | MK_ALT, At(11, 21), &effect);
    QCOMPARE(effect, DWORD(dnd::kLink));

    // Over nothing, nothing.
    kind.clear();
    effect = kAll;
    site.dragOver(MK_LBUTTON, At(1, 1), &effect);
    QCOMPARE(effect, DWORD(dnd::kNone));
    kind = QStringLiteral("folder");

    // The drop: the page is told to move, and the source is told Files
    // moved them itself, so it deletes nothing.
    effect = kAll;
    site.dragOver(MK_LBUTTON, At(12, 22), &effect);
    effect = kAll;
    QCOMPARE(site.drop(data.Get(), 0, At(12, 22), &effect), S_OK);
    QCOMPARE(effect, DWORD(dnd::kNone));
    QVERIFY(!site.active());
    QCOMPARE(dropped.size(), 1);
    QCOMPARE(dropped[0][0].toStringList(), paths);
    QCOMPARE(dropped[0][1].toString(), folder);
    QCOMPARE(dropped[0][2].toString(), QStringLiteral("folder"));
    QCOMPARE(dropped[0][3].toInt(), dnd::kMove);
    QCOMPARE(ReadDword(data.Get(), CFSTR_PERFORMEDDROPEFFECT), DWORD(DROPEFFECT_NONE));
    QCOMPARE(ReadDword(data.Get(), CFSTR_LOGICALPERFORMEDDROPEFFECT), DWORD(DROPEFFECT_MOVE));

    // A copy is answered as a copy.
    ComPtr<IDataObject> again = dnd::MakeDataObject(paths);
    effect = kAll;
    site.dragEnter(again.Get(), MK_LBUTTON | MK_CONTROL, At(5, 5), &effect);
    effect = kAll;
    site.drop(again.Get(), MK_CONTROL, At(5, 5), &effect);
    QCOMPARE(effect, DWORD(dnd::kCopy));
    QCOMPARE(dropped.last()[3].toInt(), dnd::kCopy);

    // The Recycle Bin and Quick access take their own effect.
    kind = QStringLiteral("recycle");
    folder.clear();
    ComPtr<IDataObject> binned = dnd::MakeDataObject(paths);
    effect = kAll;
    site.dragEnter(binned.Get(), MK_LBUTTON | MK_CONTROL, At(5, 5), &effect);
    QCOMPARE(effect, DWORD(dnd::kMove));
    site.dragLeave();
    kind = QStringLiteral("pin");
    effect = kAll;
    site.dragEnter(binned.Get(), MK_LBUTTON, At(5, 5), &effect);
    QCOMPARE(effect, DWORD(dnd::kLink));
    site.dragLeave();
    QVERIFY(!site.active());
}

void TestDragDrop::rightDragAsks()
{
    const QStringList paths{path(QStringLiteral("src/a.txt"))};
    ComPtr<IDataObject> data = dnd::MakeDataObject(paths);
    DropSite site;
    connect(&site, &DropSite::hovered, &site, [&](QPointF) { site.setTarget(path(QStringLiteral("dst")), QStringLiteral("folder")); });
    QSignalSpy asked(&site, &DropSite::menuRequested);
    QSignalSpy dropped(&site, &DropSite::dropped);
    DWORD effect = dnd::kCopy | dnd::kMove;
    site.dragEnter(data.Get(), MK_RBUTTON, At(30, 40), &effect);
    effect = dnd::kCopy | dnd::kMove;
    site.dragOver(MK_RBUTTON, At(31, 41), &effect);
    effect = dnd::kCopy | dnd::kMove;
    site.drop(data.Get(), 0, At(31, 41), &effect);
    // Nothing happens until the page's menu is answered.
    QCOMPARE(effect, DWORD(dnd::kNone));
    QCOMPARE(dropped.size(), 0);
    QCOMPARE(asked.size(), 1);
    QCOMPARE(asked[0][0].toStringList(), paths);
    QCOMPARE(asked[0][1].toString(), path(QStringLiteral("dst")));
    QCOMPARE(asked[0][2].toString(), QStringLiteral("folder"));
    QCOMPARE(asked[0][3].toInt(), dnd::kCopy | dnd::kMove);
    QCOMPARE(asked[0][4].toPointF(), QPointF(31, 41));
}

void TestDragDrop::refusals()
{
    DropSite site;
    QString kind = QStringLiteral("virtual");
    connect(&site, &DropSite::hovered, &site, [&](QPointF) { site.setTarget(QString(), kind); });
    QSignalSpy refused(&site, &DropSite::refused);
    QSignalSpy dropped(&site, &DropSite::dropped);

    // Into a place with no path.
    ComPtr<IDataObject> data = dnd::MakeDataObject({path(QStringLiteral("src/a.txt"))});
    DWORD effect = kAll;
    site.dragEnter(data.Get(), MK_LBUTTON, At(1, 1), &effect);
    QCOMPARE(effect, DWORD(dnd::kNone));
    effect = kAll;
    site.drop(data.Get(), 0, At(1, 1), &effect);
    QCOMPARE(refused.size(), 1);
    QCOMPARE(dropped.size(), 0);

    // Items with no path, and no folder to take them.
    kind = QStringLiteral("folder");
    ComPtr<IDataObject> virtuals = EmptyDataObject();
    Put(virtuals.Get(), static_cast<CLIPFORMAT>(RegisterClipboardFormatW(CFSTR_SHELLIDLIST)),
        Cida({IdList(QStringLiteral("::{20D04FE0-3AEA-1069-A2D8-08002B30309D}"))}));
    effect = kAll;
    site.dragEnter(virtuals.Get(), MK_LBUTTON, At(1, 1), &effect);
    QCOMPARE(effect, DWORD(dnd::kNone));
    site.drop(virtuals.Get(), 0, At(1, 1), &effect);
    QCOMPARE(refused.size(), 2);
    QCOMPARE(dropped.size(), 0);
}

// What goes to the helper instead of FileOperations: a drop into a place
// with no path (a zip here), and a drop of items with no path into a
// folder. Neither is refused; both carry what the helper needs.
void TestDragDrop::shellDrops()
{
    DropSite site;
    QString folder = path(QStringLiteral("dst/archive.zip"));
    QString kind = QStringLiteral("virtual");
    connect(&site, &DropSite::hovered, &site, [&](QPointF) { site.setTarget(folder, kind); });
    QSignalSpy refused(&site, &DropSite::refused);
    QSignalSpy dropped(&site, &DropSite::dropped);
    QSignalSpy asked(&site, &DropSite::menuRequested);

    // Into a zip: no key copies, even from the same volume; Shift moves.
    const QStringList paths{path(QStringLiteral("src/a.txt"))};
    ComPtr<IDataObject> data = dnd::MakeDataObject(paths);
    DWORD effect = kAll;
    site.dragEnter(data.Get(), MK_LBUTTON, At(1, 1), &effect);
    QCOMPARE(effect, DWORD(dnd::kCopy));
    effect = kAll;
    site.dragOver(MK_LBUTTON | MK_SHIFT, At(1, 1), &effect);
    QCOMPARE(effect, DWORD(dnd::kMove));
    effect = kAll;
    site.drop(data.Get(), MK_SHIFT, At(1, 1), &effect);
    QCOMPARE(refused.size(), 0);
    QCOMPARE(dropped.size(), 1);
    QCOMPARE(dropped[0][0].toStringList(), paths);
    QCOMPARE(dropped[0][1].toString(), folder);
    QCOMPARE(dropped[0][2].toString(), QStringLiteral("shell"));
    QCOMPARE(dropped[0][3].toInt(), dnd::kMove);
    QVERIFY(!dropped[0][4].toByteArray().isEmpty());  // Files' own objects carry the array too
    // The target in the helper moves them; the source deletes nothing.
    QCOMPARE(effect, DWORD(dnd::kNone));
    QCOMPARE(ReadDword(data.Get(), CFSTR_LOGICALPERFORMEDDROPEFFECT), DWORD(DROPEFFECT_MOVE));

    // Items with no path into a folder on disk: the helper, with the array.
    folder = path(QStringLiteral("dst"));
    kind = QStringLiteral("folder");
    const QByteArray cida = Cida({IdList(QStringLiteral("::{20D04FE0-3AEA-1069-A2D8-08002B30309D}"))});
    ComPtr<IDataObject> virtuals = EmptyDataObject();
    Put(virtuals.Get(), static_cast<CLIPFORMAT>(RegisterClipboardFormatW(CFSTR_SHELLIDLIST)), cida);
    effect = kAll;
    site.dragEnter(virtuals.Get(), MK_LBUTTON, At(1, 1), &effect);
    QCOMPARE(effect, DWORD(dnd::kCopy));
    site.drop(virtuals.Get(), 0, At(1, 1), &effect);
    QCOMPARE(dropped.size(), 2);
    QVERIFY(dropped[1][0].toStringList().isEmpty());
    QCOMPARE(dropped[1][2].toString(), QStringLiteral("shell"));
    QCOMPARE(dropped[1][4].toByteArray(), cida);

    // A right-button drag into a zip asks first, for the helper.
    folder = path(QStringLiteral("dst/archive.zip"));
    kind = QStringLiteral("virtual");
    effect = kAll;
    site.dragEnter(data.Get(), MK_RBUTTON, At(3, 4), &effect);
    site.drop(data.Get(), 0, At(3, 4), &effect);
    QCOMPARE(asked.size(), 1);
    QCOMPARE(asked[0][2].toString(), QStringLiteral("shell"));
    QCOMPARE(dropped.size(), 2);
    QCOMPARE(refused.size(), 0);
}

void TestDragDrop::shortcuts()
{
    FileOperations ops(nullptr);
    const QStringList sources{path(QStringLiteral("src/a.txt")), path(QStringLiteral("src/inner"))};
    files::FileOperation* op = ops.createShortcuts(sources, path(QStringLiteral("dst")));
    QTRY_VERIFY_WITH_TIMEOUT(op->isDone(), 20000);
    QCOMPARE(op->state(), files::FileOperation::Finished);
    QVERIFY(op->errors().isEmpty());
    const QString first = path(QStringLiteral("dst/a.txt - Shortcut.lnk"));
    QVERIFY(QFileInfo::exists(first));
    QVERIFY(QFileInfo::exists(path(QStringLiteral("dst/inner - Shortcut.lnk"))));
    QVERIFY(sexton_test::SamePath(QFileInfo(first).symLinkTarget(), sources[0]));

    // A second one is numbered, not written over the first.
    op = ops.createShortcuts({sources[0]}, path(QStringLiteral("dst")));
    QTRY_VERIFY_WITH_TIMEOUT(op->isDone(), 20000);
    QVERIFY(QFileInfo::exists(path(QStringLiteral("dst/a.txt - Shortcut (2).lnk"))));

    // Undo takes the untouched shortcut away.
    QCOMPARE(ops.undoText(), QStringLiteral("Undo shortcut"));
    op = ops.undo();
    QTRY_VERIFY_WITH_TIMEOUT(op->isDone(), 20000);
    QVERIFY(!QFileInfo::exists(path(QStringLiteral("dst/a.txt - Shortcut (2).lnk"))));
    QVERIFY(QFileInfo::exists(first));
}

QTEST_GUILESS_MAIN(TestDragDrop)
#include "tst_drag_drop.moc"
