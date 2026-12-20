// SPDX-License-Identifier: GPL-3.0-or-later
// Folders routed to Files: the per-user verb registration, against a scratch
// registry key standing in for HKCU\Software\Classes, and a Files window's
// entry in IShellWindows, found the way "Show in folder" finds it and asked
// to select an item. No Explorer window is opened; the entry is revoked
// before the test ends.

#include "com_util.h"
#include "folder_handler.h"
#include "shell_namespace.h"
#include "shell_window.h"
#include "test_util.h"

#include "app/worker.h"

#include <QSignalSpy>
#include <QTemporaryDir>
#include <QtTest>

#include <atomic>
#include <thread>

#include <ole2.h>

#include <exdisp.h>
#include <servprov.h>
#include <shlguid.h>
#include <shlobj.h>
#include <shobjidl.h>
#include <wrl/client.h>

using Microsoft::WRL::ComPtr;
using namespace sexton::files;

namespace {

QString ReadValue(HKEY root, const QString& path, const wchar_t* name)
{
    wchar_t buffer[1024] = {};
    DWORD size = sizeof(buffer) - sizeof(wchar_t);
    const std::wstring p = path.toStdWString();
    if (RegGetValueW(root, p.c_str(), name, RRF_RT_REG_SZ, nullptr, buffer, &size) != ERROR_SUCCESS) {
        return QStringLiteral("<absent>");
    }
    return QString::fromWCharArray(buffer);
}

bool KeyExists(HKEY root, const QString& path)
{
    HKEY key = nullptr;
    const std::wstring p = path.toStdWString();
    if (RegOpenKeyExW(root, p.c_str(), 0, KEY_READ, &key) != ERROR_SUCCESS) {
        return false;
    }
    RegCloseKey(key);
    return true;
}

// FindWindowSW by a folder's ID list, the lookup SHOpenFolderAndSelectItems
// makes.
VARIANT IdListVariant(const QByteArray& bytes)
{
    VARIANT loc;
    VariantInit(&loc);
    SAFEARRAY* sa = SafeArrayCreateVector(VT_UI1, 0, static_cast<ULONG>(bytes.size()));
    void* data = nullptr;
    SafeArrayAccessData(sa, &data);
    memcpy(data, bytes.constData(), static_cast<size_t>(bytes.size()));
    SafeArrayUnaccessData(sa);
    loc.vt = VT_ARRAY | VT_UI1;
    loc.parray = sa;
    return loc;
}

// A folder's ID list as ILCreateFromPath builds it: what a caller of
// SHOpenFolderAndSelectItems passes.
QByteArray PathIdList(const QString& path)
{
    const std::wstring w = path.toStdWString();
    PIDLIST_ABSOLUTE list = ILCreateFromPathW(w.c_str());
    const QByteArray bytes = IdListBytes(list);
    ILFree(list);
    return bytes;
}

// FindWindowSW by a folder's ID list, the lookup SHOpenFolderAndSelectItems
// makes.
ComPtr<IDispatch> Find(IShellWindows* windows, const QByteArray& folder, int windowClass, long* hwnd = nullptr)
{
    VARIANT loc = IdListVariant(folder);
    VARIANT root;
    VariantInit(&root);
    long found_hwnd = 0;
    ComPtr<IDispatch> disp;
    const HRESULT hr = windows->FindWindowSW(&loc, &root, windowClass, &found_hwnd, SWFO_NEEDDISPATCH, &disp);
    VariantClear(&loc);
    if (hwnd) {
        *hwnd = found_hwnd;
    }
    return hr == S_OK ? disp : nullptr;
}

// A pending match answers E_PENDING, with the entry's cookie where a window
// handle would be; S_FALSE is no match at all.
bool FindPending(IShellWindows* windows, const QByteArray& folder, int windowClass)
{
    VARIANT loc = IdListVariant(folder);
    VARIANT root;
    VariantInit(&root);
    long found = 0;
    ComPtr<IDispatch> none;
    const HRESULT hr = windows->FindWindowSW(&loc, &root, windowClass, &found, SWFO_INCLUDEPENDING, &none);
    VariantClear(&loc);
    return hr == E_PENDING && found != 0;
}

// SID_STopLevelBrowser, QueryActiveShellView, SelectItem: the calls "Show in
// folder" makes on the window it found.
HRESULT SelectThrough(IDispatch* disp, PCUITEMID_CHILD child, SVSIF flags)
{
    ComPtr<IServiceProvider> services;
    ComPtr<IShellBrowser> browser;
    ComPtr<IShellView> view;
    HRESULT hr = disp->QueryInterface(IID_PPV_ARGS(&services));
    if (SUCCEEDED(hr)) {
        hr = services->QueryService(SID_STopLevelBrowser, IID_PPV_ARGS(&browser));
    }
    if (SUCCEEDED(hr)) {
        hr = browser->QueryActiveShellView(&view);
    }
    if (SUCCEEDED(hr)) {
        hr = view->SelectItem(child, flags);
    }
    return hr;
}

}  // namespace

class TestFolderRouting : public QObject {
    Q_OBJECT

private Q_SLOTS:
    void initTestCase();
    void cleanupTestCase();
    void registersAndRestores();
    void registersAgainWithoutLosingTheOriginal();
    void leavesAnotherHandlersDefault();
    void shellWindowEntry();

private:
    HKEY scratch_ = nullptr;
    QString scratchPath_;
    std::unique_ptr<sexton::ComScope> com_;
    QTemporaryDir tmp_;
    HWND window_ = nullptr;
};

void TestFolderRouting::initTestCase()
{
    com_ = std::make_unique<sexton::ComScope>();
    QVERIFY(com_->ok());
    QVERIFY(tmp_.isValid());
    // A scratch key in this user's own software branch, deleted at the end.
    scratchPath_ = QStringLiteral("Software\\Locke Werks\\Sexton\\Tests\\folder-routing-%1").arg(GetCurrentProcessId());
    const std::wstring path = scratchPath_.toStdWString();
    QCOMPARE(RegCreateKeyExW(HKEY_CURRENT_USER, path.c_str(), 0, nullptr, 0, KEY_ALL_ACCESS, nullptr, &scratch_, nullptr),
             LONG{ERROR_SUCCESS});
}

void TestFolderRouting::cleanupTestCase()
{
    if (window_) {
        DestroyWindow(window_);
    }
    if (scratch_) {
        RegCloseKey(scratch_);
        const std::wstring path = scratchPath_.toStdWString();
        RegDeleteTreeW(HKEY_CURRENT_USER, path.c_str());
        RegDeleteKeyW(HKEY_CURRENT_USER, path.c_str());
        // The parent too, when nothing else is in it (RegDeleteKey refuses
        // a key that still has subkeys).
        RegDeleteKeyW(HKEY_CURRENT_USER, L"Software\\Locke Werks\\Sexton\\Tests");
    }
}

void TestFolderRouting::registersAndRestores()
{
    // The classes as a machine might have them in HKCU: Directory\shell with
    // a default of its own, Drive absent.
    HKEY dir = nullptr;
    QCOMPARE(RegCreateKeyExW(scratch_, L"Directory\\shell", 0, nullptr, 0, KEY_ALL_ACCESS, nullptr, &dir, nullptr),
             LONG{ERROR_SUCCESS});
    const wchar_t none[] = L"none";
    RegSetValueExW(dir, nullptr, 0, REG_SZ, reinterpret_cast<const BYTE*>(none), sizeof(none));
    RegCloseKey(dir);
    QVERIFY(!KeyExists(scratch_, QStringLiteral("Drive")));
    QVERIFY(!IsFolderHandlerRegistered(scratch_));

    const QString exe = QStringLiteral("C:\\Program Files\\Sexton\\sexton.exe");
    QVERIFY(RegisterFolderHandler(exe, scratch_));
    QVERIFY(IsFolderHandlerRegistered(scratch_));
    for (const char* cls : {"Directory", "Drive"}) {
        const QString shell = QString::fromLatin1(cls) + QStringLiteral("\\shell");
        QCOMPARE(ReadValue(scratch_, shell, nullptr), QStringLiteral("sextonfiles"));
        QCOMPARE(ReadValue(scratch_, shell + QStringLiteral("\\sextonfiles"), L"MUIVerb"), QStringLiteral("Open in Files"));
        QCOMPARE(ReadValue(scratch_, shell + QStringLiteral("\\sextonfiles"), L"Icon"),
                 QStringLiteral("\"C:\\Program Files\\Sexton\\sexton.exe\",-101"));
        QCOMPARE(ReadValue(scratch_, shell + QStringLiteral("\\sextonfiles\\command"), nullptr),
                 QStringLiteral("\"C:\\Program Files\\Sexton\\sexton.exe\" --open \"%1\""));
    }
    // Folder\shell\open is never touched.
    QVERIFY(!KeyExists(scratch_, QStringLiteral("Folder")));

    QVERIFY(UnregisterFolderHandler(scratch_));
    QVERIFY(!IsFolderHandlerRegistered(scratch_));
    QCOMPARE(ReadValue(scratch_, QStringLiteral("Directory\\shell"), nullptr), QStringLiteral("none"));
    QVERIFY(!KeyExists(scratch_, QStringLiteral("Directory\\shell\\sextonfiles")));
    // Created by registration, gone with it.
    QVERIFY(!KeyExists(scratch_, QStringLiteral("Drive")));
    // Unregistering twice is harmless.
    QVERIFY(UnregisterFolderHandler(scratch_));
    QCOMPARE(ReadValue(scratch_, QStringLiteral("Directory\\shell"), nullptr), QStringLiteral("none"));
    RegDeleteTreeW(scratch_, L"Directory");
    RegDeleteKeyW(scratch_, L"Directory");
}

void TestFolderRouting::registersAgainWithoutLosingTheOriginal()
{
    QVERIFY(RegisterFolderHandler(QStringLiteral("C:\\old\\sexton.exe"), scratch_));
    // An update moves the exe: registering again rewrites the command but
    // must not record its own verb as the default to restore.
    QVERIFY(RegisterFolderHandler(QStringLiteral("D:\\new\\sexton.exe"), scratch_));
    QVERIFY(ReadValue(scratch_, QStringLiteral("Directory\\shell\\sextonfiles\\command"), nullptr)
                .startsWith(QStringLiteral("\"D:\\new\\sexton.exe\"")));
    QVERIFY(UnregisterFolderHandler(scratch_));
    // Nothing was there before, so nothing is left.
    QVERIFY(!KeyExists(scratch_, QStringLiteral("Directory")));
    QVERIFY(!KeyExists(scratch_, QStringLiteral("Drive")));
}

void TestFolderRouting::leavesAnotherHandlersDefault()
{
    QVERIFY(RegisterFolderHandler(QStringLiteral("C:\\x\\sexton.exe"), scratch_));
    // Another file manager takes Directory after us.
    HKEY dir = nullptr;
    RegOpenKeyExW(scratch_, L"Directory\\shell", 0, KEY_ALL_ACCESS, &dir);
    const wchar_t other[] = L"XYplorer";
    RegSetValueExW(dir, nullptr, 0, REG_SZ, reinterpret_cast<const BYTE*>(other), sizeof(other));
    RegCloseKey(dir);
    QVERIFY(!IsFolderHandlerRegistered(scratch_));
    QVERIFY(UnregisterFolderHandler(scratch_));
    QCOMPARE(ReadValue(scratch_, QStringLiteral("Directory\\shell"), nullptr), QStringLiteral("XYplorer"));
    QVERIFY(!KeyExists(scratch_, QStringLiteral("Directory\\shell\\sextonfiles")));
    QVERIFY(!KeyExists(scratch_, QStringLiteral("Drive")));
    RegDeleteTreeW(scratch_, L"Directory");
    RegDeleteKeyW(scratch_, L"Directory");
}

void TestFolderRouting::shellWindowEntry()
{
    const QString root = sexton_test::Native(tmp_.path());
    QVERIFY(QDir(root).mkpath(QStringLiteral("other")));
    QVERIFY(sexton_test::WriteFile(root + QStringLiteral("\\pick me.txt"), "x"));
    const Location folder = shell::FromParsingName(root);
    const Location other = shell::FromParsingName(root + QStringLiteral("\\other"));
    QVERIFY(folder.valid() && other.valid());

    // Under the profile the shell's parse and ILCreateFromPath name the same
    // folder with different ID lists; the lookups below use the latter,
    // which is what a caller of "Show in folder" builds.
    const QByteArray made = PathIdList(root);
    QVERIFY(!made.isEmpty());
    QVERIFY(made != folder.idList());

    window_ = CreateWindowExW(0, L"STATIC", L"Files routing test", WS_POPUP, 0, 0, 10, 10, nullptr, nullptr,
                              GetModuleHandleW(nullptr), nullptr);
    QVERIFY(window_);

    ComPtr<IShellWindows> windows;
    const HRESULT made_windows =
        CoCreateInstance(CLSID_ShellWindows, nullptr, CLSCTX_LOCAL_SERVER, IID_PPV_ARGS(&windows));
    if (FAILED(made_windows) && !sexton_test::InteractiveWindowStation()) {
        QSKIP("no shell serves ShellWindows on a service window station");
    }
    QVERIFY(SUCCEEDED(made_windows));

    // The folder is known before the window has a handle: the entry is
    // pending already, under both forms, which a lookup that includes
    // pending windows sees.
    auto link = std::make_unique<FolderWindowLink>();
    link->setLocation(folder);
    QTRY_VERIFY_WITH_TIMEOUT(FindPending(windows.Get(), made, SWC_EXPLORER), 10000);
    QVERIFY(FindPending(windows.Get(), folder.idList(), SWC_BROWSER));
    QVERIFY(!link->registered());

    link->offerParent(20000);
    link->setHwnd(window_);
    QTRY_VERIFY_WITH_TIMEOUT(link->registered(), 10000);

    for (int cls : {SWC_EXPLORER, SWC_BROWSER}) {
        for (const QByteArray& form : {made, folder.idList()}) {
            long hwnd = 0;
            QVERIFY2(Find(windows.Get(), form, cls, &hwnd), qPrintable(QStringLiteral("class %1").arg(cls)));
            QCOMPARE(reinterpret_cast<HWND>(static_cast<LONG_PTR>(hwnd)), window_);
        }
    }

    // What scripts read from Shell.Application.Windows().
    ComPtr<IDispatch> disp = Find(windows.Get(), made, SWC_EXPLORER);
    ComPtr<IWebBrowserApp> app;
    QVERIFY(SUCCEEDED(disp.As(&app)));
    SHANDLE_PTR app_hwnd = 0;
    QVERIFY(SUCCEEDED(app->get_HWND(&app_hwnd)));
    QCOMPARE(reinterpret_cast<HWND>(app_hwnd), window_);
    BSTR url = nullptr;
    QVERIFY(SUCCEEDED(app->get_LocationURL(&url)));
    QVERIFY(sexton_test::SamePath(QUrl(QString::fromWCharArray(url)).toLocalFile(), root));
    SysFreeString(url);

    // The chain "Show in folder" walks to select an item, with the item's
    // ID list built the way the caller builds it.
    QSignalSpy select(link.get(), &FolderWindowLink::selectRequested);
    {
        PIDLIST_ABSOLUTE item = ILCreateFromPathW((root + QStringLiteral("\\pick me.txt")).toStdWString().c_str());
        QVERIFY(item);
        QVERIFY(SUCCEEDED(SelectThrough(disp.Get(), ILFindLastID(item), SVSI_SELECT | SVSI_DESELECTOTHERS | SVSI_ENSUREVISIBLE)));
        ILFree(item);
    }
    QTRY_COMPARE_WITH_TIMEOUT(select.size(), 1, 10000);
    QCOMPARE(select.at(0).at(0).toString(), QStringLiteral("pick me.txt"));
    QVERIFY(sexton_test::SamePath(select.at(0).at(1).toString(), root + QStringLiteral("\\pick me.txt")));
    QCOMPARE(select.at(0).at(2).toBool(), true);
    QCOMPARE(select.at(0).at(3).toBool(), false);
    app.Reset();
    disp.Reset();

    // The parent it offers: a lookup for the folder above finds this
    // window, and selecting this window's own folder there names it.
    const QString above = QFileInfo(root).absolutePath();
    const QByteArray parentMade = PathIdList(QDir::toNativeSeparators(above));
    ComPtr<IDispatch> parentDisp;
    QTRY_VERIFY_WITH_TIMEOUT((parentDisp = Find(windows.Get(), parentMade, SWC_EXPLORER)) != nullptr, 10000);
    {
        PIDLIST_ABSOLUTE self = ILCreateFromPathW(root.toStdWString().c_str());
        QVERIFY(SUCCEEDED(SelectThrough(parentDisp.Get(), ILFindLastID(self), SVSI_SELECT | SVSI_DESELECTOTHERS)));
        ILFree(self);
    }
    QTRY_COMPARE_WITH_TIMEOUT(select.size(), 2, 10000);
    QVERIFY(sexton_test::SamePath(select.at(1).at(1).toString(), root));
    parentDisp.Reset();

    // Navigation moves the entry with the window and ends the parent offer.
    link->setLocation(other);
    const QByteArray otherMade = PathIdList(root + QStringLiteral("\\other"));
    QTRY_VERIFY_WITH_TIMEOUT(Find(windows.Get(), otherMade, SWC_EXPLORER) != nullptr, 10000);
    QVERIFY(Find(windows.Get(), otherMade, SWC_BROWSER) != nullptr);
    QVERIFY(!Find(windows.Get(), made, SWC_EXPLORER));
    QTRY_VERIFY_WITH_TIMEOUT(!Find(windows.Get(), parentMade, SWC_EXPLORER), 10000);

    // The real "Show in folder", against this stand-in. Opt in: if the
    // lookup ever misses, Windows opens an Explorer window on the folder.
    if (qEnvironmentVariableIsSet("SEXTON_FILES_LIVE_SHOW_IN_FOLDER")) {
        QVERIFY(sexton_test::WriteFile(root + QStringLiteral("\\other\\live.txt"), "x"));
        // From a thread of its own, as another program would call it: the
        // window's thread has to stay free to answer.
        const std::wstring live = (root + QStringLiteral("\\other\\live.txt")).toStdWString();
        std::atomic<long> result{1};
        std::atomic_bool done{false};
        std::thread caller([&] {
            CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
            PIDLIST_ABSOLUTE item = ILCreateFromPathW(live.c_str());
            result = item ? SHOpenFolderAndSelectItems(item, 0, nullptr, 0) : E_FAIL;
            ILFree(item);
            CoUninitialize();
            done = true;
        });
        QTRY_VERIFY_WITH_TIMEOUT(done.load(), 60000);
        caller.join();
        const HRESULT hr = result.load();
        qInfo("SHOpenFolderAndSelectItems: 0x%08lx", static_cast<unsigned long>(hr));
        QVERIFY(SUCCEEDED(hr));
        QTRY_COMPARE_WITH_TIMEOUT(select.size(), 3, 10000);
        QCOMPARE(select.at(2).at(0).toString(), QStringLiteral("live.txt"));
    }

    // Closing the window revokes it.
    link.reset();
    QTRY_VERIFY_WITH_TIMEOUT(Find(windows.Get(), otherMade, SWC_EXPLORER) == nullptr, 10000);
    QVERIFY(Find(windows.Get(), otherMade, SWC_BROWSER) == nullptr);
}

QTEST_GUILESS_MAIN(TestFolderRouting)
#include "tst_folder_routing.moc"
