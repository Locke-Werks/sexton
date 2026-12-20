// SPDX-License-Identifier: GPL-3.0-or-later
#include "shell_window.h"

#include "com_util.h"
#include "gui_post.h"
#include "shell_namespace.h"

#include "app/worker.h"

#include <QCoreApplication>
#include <QGuiApplication>
#include <QDir>
#include <QUrl>
#include <QSet>
#include <QUuid>

#include <ole2.h>  // WIN32_LEAN_AND_MEAN leaves it out, and exdisp.h needs it first

#include <exdisp.h>
#include <oleauto.h>
#include <servprov.h>
#include <shldisp.h>
#include <shlguid.h>
#include <shlobj.h>
#include <shobjidl.h>
#include <wrl/client.h>

#include <atomic>
#include <condition_variable>
#include <cstring>
#include <deque>
#include <functional>
#include <mutex>
#include <thread>
#include <vector>

using Microsoft::WRL::ComPtr;

namespace sexton::files {

// What the collection thread knows about one window. Only that thread reads
// or writes it after creation.
// One registration in the collection: a window class, the ID list form it
// was made with (an index into the folder's forms), and its cookie.
struct ShellWindowSlot {
    int cls = 0;
    int form = -1;
    long cookie = 0;
};

// One dispatch's part of the collection: the window itself, or the parent
// it offers for a moment after opening (see offerParent).
struct ShellWindowPart {
    DWORD git = 0;                        // the browser in the global interface table
    std::vector<QByteArray> forms;        // the folder as ID lists, one per form
    QString name;                         // its parsing name, for the log
    std::vector<ShellWindowSlot> pending; // RegisterPending entries not yet taken over
    std::vector<ShellWindowSlot> slots;   // entries with a dispatch
};

struct ShellWindowEntry {
    DWORD thread = 0;  // the thread that owns the window, for RegisterPending
    HWND hwnd = nullptr;
    ShellWindowPart window;
    ShellWindowPart parent;
    bool gone = false;
};

namespace {

// Only a window on the Windows platform plugin has a real handle. Under
// offscreen or minimal (the UI tests) winId() is a counter, and registering
// it would put a window that does not exist into the collection every
// program reads.
bool NativeWindows()
{
    // qGuiApp is a plain cast, so it is not null in a QCoreApplication.
    return !qobject_cast<QGuiApplication*>(QCoreApplication::instance())
           || QGuiApplication::platformName() == QLatin1String("windows");
}

template <typename T>
HRESULT NotImpl(T* out)
{
    if (out) {
        *out = {};
    }
    return E_NOTIMPL;
}

HRESULT ReturnString(const QString& s, BSTR* out)
{
    if (!out) {
        return E_POINTER;
    }
    const std::wstring w = s.toStdWString();
    *out = SysAllocString(w.c_str());
    return *out ? S_OK : E_OUTOFMEMORY;
}

// An ID list in the byte-array form browser windows pass to OnNavigate.
VARIANT IdListVariant(const QByteArray& bytes)
{
    VARIANT v;
    VariantInit(&v);
    if (bytes.isEmpty()) {
        return v;
    }
    if (SAFEARRAY* sa = SafeArrayCreateVector(VT_UI1, 0, static_cast<ULONG>(bytes.size()))) {
        void* data = nullptr;
        if (SUCCEEDED(SafeArrayAccessData(sa, &data))) {
            std::memcpy(data, bytes.constData(), static_cast<std::size_t>(bytes.size()));
            SafeArrayUnaccessData(sa);
            v.vt = VT_ARRAY | VT_UI1;
            v.parray = sa;
        } else {
            SafeArrayDestroy(sa);
        }
    }
    return v;
}

// Interfaces COM itself asks every object for while marshaling it (IMarshal,
// IStdMarshalInfo, IdentityUnmarshal and the rest of the
// 000000xx-0000-0000-C000-000000000046 range, INoMarshal, IAgileObject):
// not what a caller of the window wanted, so kept out of the log.
bool IsComPlumbing(REFIID riid)
{
    static const GUID kNoMarshal = {0xecc8691b, 0xc1db, 0x4dc0, {0x85, 0x5e, 0x65, 0xf6, 0xc5, 0x51, 0xaf, 0x49}};
    static const GUID kAgile = {0x94ea2b94, 0xe9cc, 0x49e0, {0xc0, 0xff, 0xee, 0x64, 0xca, 0x8f, 0x5b, 0x90}};
    const bool ole_range = riid.Data1 < 0x200 && riid.Data2 == 0 && riid.Data3 == 0 && riid.Data4[0] == 0xC0
        && riid.Data4[7] == 0x46;
    return ole_range || riid == kNoMarshal || riid == kAgile;
}

ComPtr<IGlobalInterfaceTable> Git()
{
    ComPtr<IGlobalInterfaceTable> git;
    CoCreateInstance(CLSID_StdGlobalInterfaceTable, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&git));
    return git;
}

// The one thread that talks to IShellWindows. The collection lives in
// Explorer or, without it, in a fallback rundll32 host, so every call is a
// cross-process call that must not run on the GUI thread. It holds the
// collection for the session: the fallback host exits, taking every
// registration with it, once its last client lets go.
class Collection {
public:
    static Collection& instance()
    {
        static Collection* c = new Collection();
        return *c;
    }

    void post(std::function<void(IShellWindows*)> task)
    {
        {
            std::lock_guard lock(mutex_);
            tasks_.push_back(std::move(task));
        }
        cv_.notify_one();
    }

private:
    Collection()
    {
        std::thread([this] { run(); }).detach();
    }

    void run()
    {
        CoInitializeEx(nullptr, COINIT_MULTITHREADED);
        IShellWindows* windows = nullptr;
        for (;;) {
            std::function<void(IShellWindows*)> task;
            {
                std::unique_lock lock(mutex_);
                cv_.wait(lock, [this] { return !tasks_.empty(); });
                task = std::move(tasks_.front());
                tasks_.pop_front();
            }
            if (!windows) {
                CoCreateInstance(CLSID_ShellWindows, nullptr, CLSCTX_LOCAL_SERVER, IID_PPV_ARGS(&windows));
            }
            task(windows);
        }
    }

    std::mutex mutex_;
    std::condition_variable cv_;
    std::deque<std::function<void(IShellWindows*)>> tasks_;
};

// The folder as every caller might name it. A caller of "Show in folder"
// builds its ID list with ILCreateFromPath, which roots a path at This PC
// and its drive; the shell's parse of the same path can come back rooted at
// the user's folder (anything under the profile) or a known folder, and the
// collection matches the two as different places. Both are registered when
// they differ.
std::vector<QByteArray> FormsOf(const QByteArray& parsed, const QString& path, const QString& name)
{
    std::vector<QByteArray> forms{parsed};
    if (path.isEmpty()) {
        return forms;
    }
    const std::wstring w = path.toStdWString();
    PIDLIST_ABSOLUTE made = ILCreateFromPathW(w.c_str());
    if (!made) {
        qInfo("files: IShellWindows forms pidl=%s parsed=%lld bytes, ILCreateFromPath failed", qUtf8Printable(name),
              static_cast<long long>(parsed.size()));
        return forms;
    }
    bool same = ILIsEqual(AsIdList(parsed), made) != FALSE;
    if (!same) {
        ComPtr<IShellFolder> desktop;
        if (SUCCEEDED(SHGetDesktopFolder(&desktop))) {
            same = HRESULT_CODE(desktop->CompareIDs(0, AsIdList(parsed), made)) == 0;
        }
    }
    qInfo("files: IShellWindows forms pidl=%s parsed=%lld bytes ILCreateFromPath=%u bytes equal=%d",
          qUtf8Printable(name), static_cast<long long>(parsed.size()), ILGetSize(made), same ? 1 : 0);
    if (!same) {
        forms.push_back(IdListBytes(made));
    }
    ILFree(made);
    return forms;
}

void MakePending(IShellWindows* windows, ShellWindowPart& part, DWORD thread)
{
    VARIANT root;
    VariantInit(&root);
    for (std::size_t f = 0; f < part.forms.size(); ++f) {
        VARIANT loc = IdListVariant(part.forms[f]);
        for (int cls : FolderWindowLink::kWindowClasses) {
            long cookie = 0;
            const HRESULT hr = windows->RegisterPending(static_cast<long>(thread), &loc, &root, cls, &cookie);
            qInfo("files: IShellWindows pending hr=0x%08lx cookie=%ld class=%d form=%d pidl=%s",
                  static_cast<unsigned long>(hr), cookie, cls, static_cast<int>(f), qUtf8Printable(part.name));
            if (SUCCEEDED(hr)) {
                part.pending.push_back({cls, static_cast<int>(f), cookie});
            }
        }
        VariantClear(&loc);
    }
}

void RevokeAll(IShellWindows* windows, std::vector<ShellWindowSlot>& slots, const char* what)
{
    for (const ShellWindowSlot& s : slots) {
        const HRESULT hr = windows ? windows->Revoke(s.cookie) : S_OK;
        qInfo("files: IShellWindows revoke %s hr=0x%08lx cookie=%ld class=%d form=%d", what,
              static_cast<unsigned long>(hr), s.cookie, s.cls, s.form);
    }
    slots.clear();
}

void Navigate(IShellWindows* windows, const ShellWindowSlot& slot, const QByteArray& form)
{
    VARIANT loc = IdListVariant(form);
    windows->OnNavigate(slot.cookie, &loc);
    VariantClear(&loc);
}

// Registers `dispatch` once for every class and form. Register completes a
// pending entry of the window's thread when there is one, keeping that
// entry's cookie and class whatever class it is passed, and makes a new
// entry of the class passed when there is none; so each result is matched
// to what it really is, then pointed at the form it stands for. Leftover
// pending entries go, duplicates go, and whatever is still missing is
// registered afresh.
void RegisterAll(IShellWindows* windows, IDispatch* dispatch, HWND hwnd, ShellWindowPart& part, const char* what)
{
    struct Got {
        ShellWindowSlot slot;
        bool used = false;
    };
    std::vector<Got> got;
    const std::size_t wanted = part.forms.size() * std::size(FolderWindowLink::kWindowClasses);
    for (std::size_t i = 0; i < wanted; ++i) {
        const int cls = FolderWindowLink::kWindowClasses[i % std::size(FolderWindowLink::kWindowClasses)];
        long cookie = 0;
        const HRESULT hr = windows->Register(dispatch, HandleToLong(hwnd), cls, &cookie);
        ShellWindowSlot slot{cls, -1, cookie};
        for (auto it = part.pending.begin(); it != part.pending.end(); ++it) {
            if (it->cookie == cookie) {
                slot = *it;
                part.pending.erase(it);
                break;
            }
        }
        qInfo("files: IShellWindows register %s hr=0x%08lx cookie=%ld class=%d (asked %d) hwnd=0x%llx pidl=%s", what,
              static_cast<unsigned long>(hr), cookie, slot.cls, cls,
              static_cast<unsigned long long>(reinterpret_cast<quintptr>(hwnd)), qUtf8Printable(part.name));
        if (SUCCEEDED(hr)) {
            got.push_back({slot, false});
        }
    }
    RevokeAll(windows, part.pending, "unused pending");

    part.slots.clear();
    for (std::size_t f = 0; f < part.forms.size(); ++f) {
        for (int cls : FolderWindowLink::kWindowClasses) {
            Got* pick = nullptr;
            for (Got& g : got) {
                if (!g.used && g.slot.cls == cls && g.slot.form == static_cast<int>(f)) {
                    pick = &g;
                    break;
                }
            }
            if (!pick) {
                for (Got& g : got) {
                    if (!g.used && g.slot.cls == cls) {
                        pick = &g;
                        break;
                    }
                }
            }
            ShellWindowSlot slot{cls, static_cast<int>(f), 0};
            if (pick) {
                pick->used = true;
                slot.cookie = pick->slot.cookie;
            } else {
                const HRESULT hr = windows->Register(dispatch, HandleToLong(hwnd), cls, &slot.cookie);
                qInfo("files: IShellWindows register %s hr=0x%08lx cookie=%ld class=%d form=%d (second pass)", what,
                      static_cast<unsigned long>(hr), slot.cookie, cls, static_cast<int>(f));
                if (FAILED(hr)) {
                    continue;
                }
            }
            Navigate(windows, slot, part.forms[f]);
            part.slots.push_back(slot);
        }
    }
    for (const Got& g : got) {
        if (!g.used) {
            windows->Revoke(g.slot.cookie);
        }
    }
}

// The lookup "Show in folder" makes, from this side, for the log.
void LogFindable(IShellWindows* windows, const ShellWindowPart& part, const char* what)
{
    for (std::size_t f = 0; f < part.forms.size(); ++f) {
        for (int cls : FolderWindowLink::kWindowClasses) {
            VARIANT find = IdListVariant(part.forms[f]);
            VARIANT root;
            VariantInit(&root);
            long found_hwnd = 0;
            ComPtr<IDispatch> found;
            const HRESULT hr = windows->FindWindowSW(&find, &root, cls, &found_hwnd, SWFO_NEEDDISPATCH, &found);
            qInfo("files: IShellWindows findable %s class=%d form=%d hr=0x%08lx hwnd=0x%lx dispatch=%d", what, cls,
                  static_cast<int>(f), static_cast<unsigned long>(hr), static_cast<unsigned long>(found_hwnd),
                  found ? 1 : 0);
            VariantClear(&find);
        }
    }
}

ComPtr<IDispatch> Dispatch(DWORD git_cookie)
{
    ComPtr<IDispatch> dispatch;
    ComPtr<IGlobalInterfaceTable> git = Git();
    const HRESULT hr = git ? git->GetInterfaceFromGlobal(git_cookie, IID_PPV_ARGS(&dispatch)) : E_NOINTERFACE;
    if (FAILED(hr)) {
        qInfo("files: IShellWindows could not reach the window object, hr=0x%08lx", static_cast<unsigned long>(hr));
    }
    return dispatch;
}

void ReleaseGit(DWORD& git_cookie)
{
    if (git_cookie) {
        if (ComPtr<IGlobalInterfaceTable> git = Git()) {
            git->RevokeInterfaceFromGlobal(git_cookie);
        }
        git_cookie = 0;
    }
}

}  // namespace

class FolderView;

// The object IShellWindows hands out for a Files window: its IWebBrowserApp,
// and behind the service provider its IShellBrowser, as one object the way
// Explorer's are.
class FolderBrowser final : public IWebBrowserApp, public IServiceProvider, public IShellBrowser {
public:
    FolderBrowser(FolderWindowLink* owner, HWND hwnd);

    void setFolder(const Location& location)
    {
        folder_ = location.idList();
        path_ = location.path();
        name_ = location.displayName();
        parsing_ = location.parsingName();
    }
    void disconnect();
    HRESULT selectItem(PCUITEMID_CHILD child, SVSIF flags);
    // SelectItem by name or path, from the document (IShellFolderViewDual).
    HRESULT selectPath(const QString& nameOrPath, int flags);
    [[nodiscard]] QString path() const { return path_; }
    [[nodiscard]] QString parsing() const { return parsing_; }
    [[nodiscard]] HWND hwnd() const { return hwnd_; }
    [[nodiscard]] IDispatch* dispatch() { return static_cast<IWebBrowserApp*>(this); }

    // IUnknown
    IFACEMETHODIMP QueryInterface(REFIID riid, void** ppv) override
    {
        if (!ppv) {
            return E_POINTER;
        }
        if (riid == IID_IUnknown || riid == IID_IDispatch || riid == IID_IWebBrowser || riid == IID_IWebBrowserApp) {
            *ppv = static_cast<IWebBrowserApp*>(this);
        } else if (riid == IID_IServiceProvider) {
            *ppv = static_cast<IServiceProvider*>(this);
        } else if (riid == IID_IShellBrowser || riid == IID_IOleWindow) {
            *ppv = static_cast<IShellBrowser*>(this);
        } else {
            *ppv = nullptr;
            // What callers look for and do not get, for the VM log: each
            // interface once per object, so the collection's own probing
            // when the window registers cannot crowd out a later caller's.
            // COM's marshaling queries are left out.
            const QUuid id(riid);
            if (!IsComPlumbing(riid) && !unknown_logged_.contains(id)) {
                unknown_logged_.insert(id);
                qInfo("files: IShellWindows object has no %s", qUtf8Printable(id.toString()));
            }
            return E_NOINTERFACE;
        }
        AddRef();
        return S_OK;
    }
    IFACEMETHODIMP_(ULONG) AddRef() override { return ++refs_; }
    IFACEMETHODIMP_(ULONG) Release() override
    {
        const ULONG n = --refs_;
        if (n == 0) {
            delete this;
        }
        return n;
    }

    // IDispatch, through shdocvw's type library so a script reads
    // LocationURL and HWND by name as well as by vtable.
    IFACEMETHODIMP GetTypeInfoCount(UINT* count) override
    {
        if (!count) {
            return E_POINTER;
        }
        *count = info_ ? 1 : 0;
        return S_OK;
    }
    IFACEMETHODIMP GetTypeInfo(UINT index, LCID, ITypeInfo** out) override
    {
        if (!out) {
            return E_POINTER;
        }
        *out = nullptr;
        if (index != 0 || !info_) {
            return DISP_E_BADINDEX;
        }
        info_->AddRef();
        *out = info_.Get();
        return S_OK;
    }
    IFACEMETHODIMP GetIDsOfNames(REFIID, LPOLESTR* names, UINT count, LCID, DISPID* ids) override
    {
        return info_ ? DispGetIDsOfNames(info_.Get(), names, count, ids) : E_NOTIMPL;
    }
    IFACEMETHODIMP Invoke(DISPID id, REFIID, LCID, WORD flags, DISPPARAMS* params, VARIANT* result,
                          EXCEPINFO* exception, UINT* argError) override
    {
        return info_ ? DispInvoke(static_cast<IWebBrowserApp*>(this), info_.Get(), id, flags, params, result,
                                  exception, argError)
                     : E_NOTIMPL;
    }

    // IWebBrowser
    IFACEMETHODIMP GoBack() override { return E_NOTIMPL; }
    IFACEMETHODIMP GoForward() override { return E_NOTIMPL; }
    IFACEMETHODIMP GoHome() override { return E_NOTIMPL; }
    IFACEMETHODIMP GoSearch() override { return E_NOTIMPL; }
    IFACEMETHODIMP Navigate(BSTR url, VARIANT*, VARIANT*, VARIANT*, VARIANT*) override
    {
        if (!url) {
            return E_INVALIDARG;
        }
        QString address = QString::fromWCharArray(url);
        const QUrl u(address);
        if (u.isLocalFile()) {
            address = QDir::toNativeSeparators(u.toLocalFile());
        }
        queue([address](FolderWindowLink* link) { Q_EMIT link->navigateRequested(address); });
        return S_OK;
    }
    IFACEMETHODIMP Refresh() override { return S_OK; }
    IFACEMETHODIMP Refresh2(VARIANT*) override { return S_OK; }
    IFACEMETHODIMP Stop() override { return S_OK; }
    IFACEMETHODIMP get_Application(IDispatch** out) override { return self(out); }
    IFACEMETHODIMP get_Parent(IDispatch** out) override { return self(out); }
    IFACEMETHODIMP get_Container(IDispatch** out) override { return NotImpl(out); }
    IFACEMETHODIMP get_Document(IDispatch** out) override;
    IFACEMETHODIMP get_TopLevelContainer(VARIANT_BOOL* out) override { return boolean(true, out); }
    IFACEMETHODIMP get_Type(BSTR* out) override { return ReturnString(QStringLiteral("File folder"), out); }
    IFACEMETHODIMP get_Left(long* out) override { return rect(out, [](const RECT& r) { return r.left; }); }
    IFACEMETHODIMP put_Left(long) override { return E_NOTIMPL; }
    IFACEMETHODIMP get_Top(long* out) override { return rect(out, [](const RECT& r) { return r.top; }); }
    IFACEMETHODIMP put_Top(long) override { return E_NOTIMPL; }
    IFACEMETHODIMP get_Width(long* out) override { return rect(out, [](const RECT& r) { return r.right - r.left; }); }
    IFACEMETHODIMP put_Width(long) override { return E_NOTIMPL; }
    IFACEMETHODIMP get_Height(long* out) override { return rect(out, [](const RECT& r) { return r.bottom - r.top; }); }
    IFACEMETHODIMP put_Height(long) override { return E_NOTIMPL; }
    IFACEMETHODIMP get_LocationName(BSTR* out) override { return ReturnString(name_, out); }
    IFACEMETHODIMP get_LocationURL(BSTR* out) override
    {
        // Explorer's form: a file URL for a folder on disk, which is how
        // scripts walking Shell.Application.Windows() read the path.
        return ReturnString(path_.isEmpty() ? parsing_ : QUrl::fromLocalFile(path_).toString(QUrl::FullyEncoded), out);
    }
    IFACEMETHODIMP get_Busy(VARIANT_BOOL* out) override { return boolean(false, out); }

    // IWebBrowserApp
    IFACEMETHODIMP Quit() override
    {
        queue([](FolderWindowLink* link) { Q_EMIT link->closeRequested(); });
        return S_OK;
    }
    IFACEMETHODIMP ClientToWindow(int*, int*) override { return E_NOTIMPL; }
    IFACEMETHODIMP PutProperty(BSTR, VARIANT) override { return E_NOTIMPL; }
    IFACEMETHODIMP GetProperty(BSTR, VARIANT* out) override
    {
        if (out) {
            VariantInit(out);
        }
        return E_NOTIMPL;
    }
    IFACEMETHODIMP get_Name(BSTR* out) override { return ReturnString(QStringLiteral("Files"), out); }
    IFACEMETHODIMP get_HWND(SHANDLE_PTR* out) override
    {
        if (!out) {
            return E_POINTER;
        }
        *out = reinterpret_cast<SHANDLE_PTR>(hwnd_);
        return S_OK;
    }
    IFACEMETHODIMP get_FullName(BSTR* out) override
    {
        return ReturnString(QDir::toNativeSeparators(QCoreApplication::applicationFilePath()), out);
    }
    IFACEMETHODIMP get_Path(BSTR* out) override
    {
        return ReturnString(QDir::toNativeSeparators(QCoreApplication::applicationDirPath()) + u'\\', out);
    }
    IFACEMETHODIMP get_Visible(VARIANT_BOOL* out) override { return boolean(IsWindowVisible(hwnd_) != FALSE, out); }
    IFACEMETHODIMP put_Visible(VARIANT_BOOL visible) override
    {
        if (visible) {
            queue([](FolderWindowLink* link) { Q_EMIT link->activateRequested(); });
        }
        return S_OK;
    }
    IFACEMETHODIMP get_StatusBar(VARIANT_BOOL* out) override { return boolean(true, out); }
    IFACEMETHODIMP put_StatusBar(VARIANT_BOOL) override { return E_NOTIMPL; }
    IFACEMETHODIMP get_StatusText(BSTR* out) override { return NotImpl(out); }
    IFACEMETHODIMP put_StatusText(BSTR) override { return E_NOTIMPL; }
    IFACEMETHODIMP get_ToolBar(int* out) override { return NotImpl(out); }
    IFACEMETHODIMP put_ToolBar(int) override { return E_NOTIMPL; }
    IFACEMETHODIMP get_MenuBar(VARIANT_BOOL* out) override { return boolean(false, out); }
    IFACEMETHODIMP put_MenuBar(VARIANT_BOOL) override { return E_NOTIMPL; }
    IFACEMETHODIMP get_FullScreen(VARIANT_BOOL* out) override { return boolean(false, out); }
    IFACEMETHODIMP put_FullScreen(VARIANT_BOOL) override { return E_NOTIMPL; }

    // IServiceProvider: Explorer's clients ask for SID_STopLevelBrowser or
    // SID_SShellBrowser; the Files launcher answers every service from the
    // object itself, and so does this.
    IFACEMETHODIMP QueryService(REFGUID service, REFIID riid, void** ppv) override
    {
        const HRESULT hr = QueryInterface(riid, ppv);
        qInfo("files: IShellWindows QueryService %s for %s: 0x%08lx", qUtf8Printable(QUuid(service).toString()),
              qUtf8Printable(QUuid(riid).toString()), static_cast<unsigned long>(hr));
        return hr;
    }

    // IOleWindow
    IFACEMETHODIMP GetWindow(HWND* out) override
    {
        if (!out) {
            return E_POINTER;
        }
        *out = hwnd_;
        return S_OK;
    }
    IFACEMETHODIMP ContextSensitiveHelp(BOOL) override { return E_NOTIMPL; }

    // IShellBrowser: the active view is the way to SelectItem.
    IFACEMETHODIMP InsertMenusSB(HMENU, LPOLEMENUGROUPWIDTHS) override { return E_NOTIMPL; }
    IFACEMETHODIMP SetMenuSB(HMENU, HOLEMENU, HWND) override { return E_NOTIMPL; }
    IFACEMETHODIMP RemoveMenusSB(HMENU) override { return E_NOTIMPL; }
    IFACEMETHODIMP SetStatusTextSB(LPCWSTR) override { return E_NOTIMPL; }
    IFACEMETHODIMP EnableModelessSB(BOOL) override { return E_NOTIMPL; }
    IFACEMETHODIMP TranslateAcceleratorSB(MSG*, WORD) override { return E_NOTIMPL; }
    IFACEMETHODIMP BrowseObject(PCUIDLIST_RELATIVE, UINT) override { return E_NOTIMPL; }
    IFACEMETHODIMP GetViewStateStream(DWORD, IStream** out) override { return NotImpl(out); }
    IFACEMETHODIMP GetControlWindow(UINT, HWND* out) override { return NotImpl(out); }
    IFACEMETHODIMP SendControlMsg(UINT, UINT, WPARAM, LPARAM, LRESULT* out) override { return NotImpl(out); }
    IFACEMETHODIMP QueryActiveShellView(IShellView** out) override;
    IFACEMETHODIMP OnViewWindowActive(IShellView*) override { return E_NOTIMPL; }
    IFACEMETHODIMP SetToolbarItems(LPTBBUTTONSB, UINT, UINT) override { return E_NOTIMPL; }

private:
    ~FolderBrowser();

    HRESULT self(IDispatch** out)
    {
        if (!out) {
            return E_POINTER;
        }
        AddRef();
        *out = static_cast<IWebBrowserApp*>(this);
        return S_OK;
    }
    static HRESULT boolean(bool value, VARIANT_BOOL* out)
    {
        if (!out) {
            return E_POINTER;
        }
        *out = value ? VARIANT_TRUE : VARIANT_FALSE;
        return S_OK;
    }
    template <typename F>
    HRESULT rect(long* out, F pick)
    {
        if (!out) {
            return E_POINTER;
        }
        RECT r{};
        if (!GetWindowRect(hwnd_, &r)) {
            return HRESULT_FROM_WIN32(GetLastError());
        }
        *out = pick(r);
        return S_OK;
    }
    // Answers the caller first: the window reacts once the COM call has
    // returned, never inside it.
    template <typename F>
    void queue(F fn)
    {
        const QPointer<QObject> guard(owner_.data());
        PostToGui(guard, [guard, fn]() { fn(static_cast<FolderWindowLink*>(guard.data())); });
    }

    std::atomic<ULONG> refs_ = 1;
    QPointer<FolderWindowLink> owner_;
    HWND hwnd_;
    QByteArray folder_;
    QString path_;
    QString name_;
    QString parsing_;
    ComPtr<ITypeInfo> info_;
    FolderView* view_ = nullptr;
    QSet<QUuid> unknown_logged_;
};

// The window's view: IShellView for callers that come through
// QueryActiveShellView, and the same object as the window's Document, an
// IShellFolderViewDual, for callers (and scripts) that come through
// IWebBrowserApp::get_Document. Explorer's view answers both, and "Show in
// folder" may take either road to SelectItem.
class FolderView final : public IShellView, public IShellFolderViewDual, public IServiceProvider {
public:
    explicit FolderView(FolderBrowser* browser) : browser_(browser)
    {
        ComPtr<ITypeLib> lib;
        if (SUCCEEDED(LoadRegTypeLib(LIBID_Shell32, 1, 0, LOCALE_NEUTRAL, &lib))
            || SUCCEEDED(LoadTypeLibEx(L"shell32.dll", REGKIND_NONE, &lib))) {
            lib->GetTypeInfoOfGuid(IID_IShellFolderViewDual, &info_);
        }
    }

    void detach() { browser_ = nullptr; }
    [[nodiscard]] IDispatch* document() { return static_cast<IShellFolderViewDual*>(this); }

    IFACEMETHODIMP QueryInterface(REFIID riid, void** ppv) override
    {
        if (!ppv) {
            return E_POINTER;
        }
        if (riid == IID_IUnknown || riid == IID_IOleWindow || riid == IID_IShellView) {
            *ppv = static_cast<IShellView*>(this);
        } else if (riid == IID_IDispatch || riid == IID_IShellFolderViewDual) {
            *ppv = static_cast<IShellFolderViewDual*>(this);
        } else if (riid == IID_IServiceProvider) {
            *ppv = static_cast<IServiceProvider*>(this);
        } else {
            *ppv = nullptr;
            const QUuid id(riid);
            if (!IsComPlumbing(riid) && !unknown_logged_.contains(id)) {
                unknown_logged_.insert(id);
                qInfo("files: IShellWindows view has no %s", qUtf8Printable(id.toString()));
            }
            return E_NOINTERFACE;
        }
        AddRef();
        return S_OK;
    }

    // IDispatch, through shell32's type library, so scripts reach the view
    // by name.
    IFACEMETHODIMP GetTypeInfoCount(UINT* count) override
    {
        if (!count) {
            return E_POINTER;
        }
        *count = info_ ? 1 : 0;
        return S_OK;
    }
    IFACEMETHODIMP GetTypeInfo(UINT index, LCID, ITypeInfo** out) override
    {
        if (!out) {
            return E_POINTER;
        }
        *out = nullptr;
        if (index != 0 || !info_) {
            return DISP_E_BADINDEX;
        }
        info_->AddRef();
        *out = info_.Get();
        return S_OK;
    }
    IFACEMETHODIMP GetIDsOfNames(REFIID, LPOLESTR* names, UINT count, LCID, DISPID* ids) override
    {
        return info_ ? DispGetIDsOfNames(info_.Get(), names, count, ids) : E_NOTIMPL;
    }
    IFACEMETHODIMP Invoke(DISPID id, REFIID, LCID, WORD flags, DISPPARAMS* params, VARIANT* result,
                          EXCEPINFO* exception, UINT* argError) override
    {
        return info_ ? DispInvoke(static_cast<IShellFolderViewDual*>(this), info_.Get(), id, flags, params, result,
                                  exception, argError)
                     : E_NOTIMPL;
    }

    // IServiceProvider: the view's own interfaces for any service, then the
    // window's, as Explorer's view hands a request it cannot serve up to its
    // browser.
    IFACEMETHODIMP QueryService(REFGUID service, REFIID riid, void** ppv) override;

    // IShellFolderViewDual
    IFACEMETHODIMP get_Application(IDispatch** out) override;
    IFACEMETHODIMP get_Parent(IDispatch** out) override;
    IFACEMETHODIMP get_Folder(Folder** out) override;
    IFACEMETHODIMP SelectedItems(FolderItems** out) override { return NotImpl(out); }
    IFACEMETHODIMP get_FocusedItem(FolderItem** out) override { return NotImpl(out); }
    IFACEMETHODIMP SelectItem(VARIANT* item, int flags) override;
    IFACEMETHODIMP PopupItemMenu(FolderItem*, VARIANT, VARIANT, BSTR* out) override { return NotImpl(out); }
    IFACEMETHODIMP get_Script(IDispatch** out) override { return NotImpl(out); }
    IFACEMETHODIMP get_ViewOptions(long* out) override { return NotImpl(out); }
    IFACEMETHODIMP_(ULONG) AddRef() override { return ++refs_; }
    IFACEMETHODIMP_(ULONG) Release() override
    {
        const ULONG n = --refs_;
        if (n == 0) {
            delete this;
        }
        return n;
    }

    IFACEMETHODIMP GetWindow(HWND* out) override
    {
        if (!out) {
            return E_POINTER;
        }
        *out = browser_ ? browser_->hwnd() : nullptr;
        return browser_ ? S_OK : E_FAIL;
    }
    IFACEMETHODIMP ContextSensitiveHelp(BOOL) override { return E_NOTIMPL; }
    IFACEMETHODIMP TranslateAccelerator(MSG*) override { return S_FALSE; }
    IFACEMETHODIMP EnableModeless(BOOL) override { return E_NOTIMPL; }
    IFACEMETHODIMP UIActivate(UINT) override { return S_OK; }
    IFACEMETHODIMP Refresh() override { return S_OK; }
    IFACEMETHODIMP CreateViewWindow(IShellView*, LPCFOLDERSETTINGS, IShellBrowser*, RECT*, HWND* out) override
    {
        return NotImpl(out);
    }
    IFACEMETHODIMP DestroyViewWindow() override { return E_NOTIMPL; }
    IFACEMETHODIMP GetCurrentInfo(LPFOLDERSETTINGS) override { return E_NOTIMPL; }
    IFACEMETHODIMP AddPropertySheetPages(DWORD, LPFNSVADDPROPSHEETPAGE, LPARAM) override { return E_NOTIMPL; }
    IFACEMETHODIMP SaveViewState() override { return S_OK; }
    IFACEMETHODIMP SelectItem(PCUITEMID_CHILD child, SVSIF flags) override
    {
        return browser_ ? browser_->selectItem(child, flags) : E_FAIL;
    }
    IFACEMETHODIMP GetItemObject(UINT, REFIID, void** ppv) override
    {
        if (ppv) {
            *ppv = nullptr;
        }
        return E_NOTIMPL;
    }

private:
    ~FolderView() = default;
    std::atomic<ULONG> refs_ = 1;
    FolderBrowser* browser_;
    ComPtr<ITypeInfo> info_;
    ComPtr<IShellDispatch> shell_;  // Shell.Application, made on first use
    QSet<QUuid> unknown_logged_;
};

FolderBrowser::FolderBrowser(FolderWindowLink* owner, HWND hwnd) : owner_(owner), hwnd_(hwnd)
{
    view_ = new FolderView(this);
    ComPtr<ITypeLib> lib;
    if (SUCCEEDED(LoadRegTypeLib(LIBID_SHDocVw, 1, 1, LOCALE_NEUTRAL, &lib))) {
        lib->GetTypeInfoOfGuid(IID_IWebBrowserApp, &info_);
    }
}

FolderBrowser::~FolderBrowser()
{
    view_->detach();
    view_->Release();
}

void FolderBrowser::disconnect()
{
    owner_ = nullptr;
    view_->detach();
    CoDisconnectObject(static_cast<IShellView*>(view_), 0);
    CoDisconnectObject(static_cast<IWebBrowserApp*>(this), 0);
}

HRESULT FolderBrowser::get_Document(IDispatch** out)
{
    qInfo("files: IShellWindows get_Document in %s", qUtf8Printable(parsing_));
    if (!out) {
        return E_POINTER;
    }
    *out = view_->document();
    (*out)->AddRef();
    return S_OK;
}

HRESULT FolderBrowser::selectPath(const QString& nameOrPath, int flags)
{
    if (!owner_ || nameOrPath.isEmpty()) {
        return E_INVALIDARG;
    }
    // SVSI_DESELECT is zero: a request that selects nothing needs no name.
    if (!(flags & (SVSI_SELECT | SVSI_EDIT | SVSI_FOCUSED | SVSI_ENSUREVISIBLE))) {
        return S_OK;
    }
    const bool full = nameOrPath.contains(u'\\') || nameOrPath.contains(u':');
    const QString where = path_.isEmpty() ? parsing_ : path_;
    const QString parsing_path = full ? nameOrPath : JoinPath(where, nameOrPath);
    const QString name = LeafName(parsing_path);
    const bool deselect = (flags & SVSI_DESELECTOTHERS) != 0;
    const bool edit = (flags & SVSI_EDIT) == SVSI_EDIT;
    qInfo("files: IShellWindows select %s", qUtf8Printable(parsing_path));
    queue([name, parsing_path, deselect, edit](FolderWindowLink* link) {
        Q_EMIT link->selectRequested(name, parsing_path, deselect, edit);
    });
    return S_OK;
}

HRESULT FolderView::QueryService(REFGUID service, REFIID riid, void** ppv)
{
    HRESULT hr = QueryInterface(riid, ppv);
    if (FAILED(hr) && browser_) {
        hr = browser_->QueryInterface(riid, ppv);
    }
    qInfo("files: IShellWindows view QueryService %s for %s: 0x%08lx", qUtf8Printable(QUuid(service).toString()),
          qUtf8Printable(QUuid(riid).toString()), static_cast<unsigned long>(hr));
    return hr;
}

HRESULT FolderView::get_Application(IDispatch** out)
{
    if (!out) {
        return E_POINTER;
    }
    *out = nullptr;
    if (!shell_ && FAILED(CoCreateInstance(CLSID_Shell, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&shell_)))) {
        return E_FAIL;
    }
    return shell_->QueryInterface(IID_PPV_ARGS(out));
}

HRESULT FolderView::get_Parent(IDispatch** out)
{
    if (!out) {
        return E_POINTER;
    }
    *out = browser_ ? browser_->dispatch() : nullptr;
    if (!*out) {
        return E_FAIL;
    }
    (*out)->AddRef();
    return S_OK;
}

// Scripts read a window's folder as Document.Folder.Self.Path.
HRESULT FolderView::get_Folder(Folder** out)
{
    if (!out) {
        return E_POINTER;
    }
    *out = nullptr;
    if (!browser_) {
        return E_FAIL;
    }
    if (!shell_ && FAILED(CoCreateInstance(CLSID_Shell, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&shell_)))) {
        return E_FAIL;
    }
    const QString where = browser_->path().isEmpty() ? browser_->parsing() : browser_->path();
    const std::wstring w = where.toStdWString();
    VARIANT v;
    VariantInit(&v);
    v.vt = VT_BSTR;
    v.bstrVal = SysAllocString(w.c_str());
    const HRESULT hr = shell_->NameSpace(v, out);
    VariantClear(&v);
    return hr;
}

HRESULT FolderView::SelectItem(VARIANT* item, int flags)
{
    if (!item || !browser_) {
        return E_INVALIDARG;
    }
    const VARIANT* v = item;
    if (v->vt == (VT_VARIANT | VT_BYREF) && v->pvarVal) {
        v = v->pvarVal;
    }
    QString text;
    if (v->vt == VT_BSTR && v->bstrVal) {
        text = QString::fromWCharArray(v->bstrVal);
    } else if (v->vt == VT_DISPATCH && v->pdispVal) {
        ComPtr<FolderItem> folder_item;
        BSTR path = nullptr;
        if (SUCCEEDED(v->pdispVal->QueryInterface(IID_PPV_ARGS(&folder_item))) && SUCCEEDED(folder_item->get_Path(&path))) {
            text = QString::fromWCharArray(path ? path : L"");
        }
        SysFreeString(path);
    }
    qInfo("files: IShellWindows document SelectItem vt=%d flags=0x%x item=%s", static_cast<int>(v->vt),
          static_cast<unsigned>(flags), qUtf8Printable(text));
    return text.isEmpty() ? E_INVALIDARG : browser_->selectPath(text, flags);
}

HRESULT FolderBrowser::QueryActiveShellView(IShellView** out)
{
    if (!out) {
        return E_POINTER;
    }
    view_->AddRef();
    *out = view_;
    return S_OK;
}

HRESULT FolderBrowser::selectItem(PCUITEMID_CHILD child, SVSIF flags)
{
    FolderWindowLink* link = owner_.data();
    const PCIDLIST_ABSOLUTE folder = AsIdList(folder_);
    qInfo("files: IShellWindows SelectItem flags=0x%x in %s", static_cast<unsigned>(flags), qUtf8Printable(parsing_));
    if (!link || !folder || !child) {
        return E_INVALIDARG;
    }
    // SVSI_DESELECT is zero: a request that selects nothing needs no name.
    if (!(flags & (SVSI_SELECT | SVSI_EDIT | SVSI_FOCUSED | SVSI_ENSUREVISIBLE))) {
        return S_OK;
    }
    PIDLIST_ABSOLUTE combined = ILCombine(folder, child);
    if (!combined) {
        return E_OUTOFMEMORY;
    }
    const QByteArray item = IdListBytes(combined);
    ILFree(combined);
    const bool deselect = (flags & SVSI_DESELECTOTHERS) != 0;
    const bool edit = (flags & SVSI_EDIT) == SVSI_EDIT;
    // Naming the item is shell work: the pool does it, and the caller has
    // its answer at once.
    sexton::RunAsync(
        link,
        [item]() {
            std::pair<QString, QString> names;
            ComPtr<IShellItem> shell_item;
            if (SUCCEEDED(SHCreateItemFromIDList(AsIdList(item), IID_PPV_ARGS(&shell_item)))) {
                names.first = DisplayName(shell_item.Get(), SIGDN_PARENTRELATIVEPARSING);
                names.second = DisplayName(shell_item.Get(), SIGDN_DESKTOPABSOLUTEPARSING);
            }
            return names;
        },
        [link, deselect, edit](std::pair<QString, QString> names) {
            if (!names.first.isEmpty()) {
                qInfo("files: IShellWindows select %s", qUtf8Printable(names.second));
                Q_EMIT link->selectRequested(names.first, names.second, deselect, edit);
            }
        });
    return S_OK;
}

// ---------------------------------------------------------------------------
// FolderWindowLink
// ---------------------------------------------------------------------------

FolderWindowLink::FolderWindowLink(QObject* parent) : QObject(parent) {}

FolderWindowLink::~FolderWindowLink()
{
    unregister();
}

void FolderWindowLink::setWindow(QWindow* window)
{
    if (window_ == window) {
        return;
    }
    if (window_) {
        disconnect(window_, nullptr, this, nullptr);
    }
    window_ = window;
    Q_EMIT windowChanged();
    if (!window_) {
        unregister();
        hwnd_ = nullptr;
        return;
    }
    // The handle is taken once the window is shown, so this never forces a
    // native window into being before the app host has set it up.
    auto take = [this]() {
        if (window_ && window_->isVisible() && !hwnd_ && NativeWindows()) {
            hwnd_ = reinterpret_cast<HWND>(window_->winId());
            sync(false);
        }
    };
    connect(window_, &QWindow::visibleChanged, this, take);
    take();
}

void FolderWindowLink::setHwnd(HWND hwnd)
{
    if (hwnd_ != hwnd) {
        // A pending entry made before there was a window stays; only a
        // registration for another window has to go.
        if (hwnd_) {
            unregister();
        }
        hwnd_ = hwnd;
        sync(false);
    }
}

void FolderWindowLink::setLocation(const Location& location)
{
    if (location_.valid() && location_.equals(location) && location_.idList() == location.idList()) {
        return;
    }
    location_ = location;
    Q_EMIT locationChanged();
    sync(true);
}

void FolderWindowLink::setRegistered(bool on)
{
    if (registered_ != on) {
        registered_ = on;
        Q_EMIT registeredChanged();
    }
}

// Two steps, the way Explorer's own windows appear in the collection:
//
//  1. As soon as the folder is known, RegisterPending with the window's
//     thread and the folder's ID lists. That needs no window handle, so it
//     happens while the window is still being built: "Show in folder" polls
//     for the folder it just asked to open, and a window that only appears
//     once it is shown can be too late.
//  2. Once the window has a handle, Register with the dispatch, which
//     completes the pending entries.
//
// Every step runs on the collection's thread and logs "files: IShellWindows".
void FolderWindowLink::sync(bool moved)
{
    if (!location_.valid() || !NativeWindows()) {
        return;
    }
    const QByteArray bytes = location_.idList();
    const QString path = location_.path();
    const QString name = location_.parsingName();
    if (browser_) {
        browser_->setFolder(location_);
    }

    if (!entry_) {
        entry_ = std::make_shared<ShellWindowEntry>();
        entry_->thread = GetCurrentThreadId();  // the GUI thread, which owns the window
        const std::shared_ptr<ShellWindowEntry> entry = entry_;
        Collection::instance().post([entry, bytes, path, name](IShellWindows* windows) {
            if (!windows) {
                qInfo("files: IShellWindows unavailable; window not registered");
                return;
            }
            if (entry->gone) {
                return;
            }
            entry->window.name = name;
            entry->window.forms = FormsOf(bytes, path, name);
            MakePending(windows, entry->window, entry->thread);
        });
    } else if (moved) {
        dropParent();
        const std::shared_ptr<ShellWindowEntry> entry = entry_;
        Collection::instance().post([entry, bytes, path, name](IShellWindows* windows) {
            if (!windows || entry->gone) {
                return;
            }
            entry->window.name = name;
            entry->window.forms = FormsOf(bytes, path, name);
            if (entry->window.slots.empty()) {
                // Still pending (no window handle yet): pending entries
                // cannot be navigated, so they are made again.
                RevokeAll(windows, entry->window.pending, "pending");
                MakePending(windows, entry->window, entry->thread);
                return;
            }
            // The number of forms can change with the folder, so the entries
            // are made again rather than navigated.
            RevokeAll(windows, entry->window.slots, "moved");
            if (ComPtr<IDispatch> dispatch = Dispatch(entry->window.git)) {
                RegisterAll(windows, dispatch.Get(), entry->hwnd, entry->window, "window");
                LogFindable(windows, entry->window, "window");
            }
        });
    }

    if (hwnd_ && !browser_) {
        browser_ = new FolderBrowser(this, hwnd_);
        browser_->setFolder(location_);
        entry_->hwnd = hwnd_;
        if (ComPtr<IGlobalInterfaceTable> git = Git()) {
            const HRESULT hr = git->RegisterInterfaceInGlobal(browser_->dispatch(), IID_IDispatch, &entry_->window.git);
            if (FAILED(hr)) {
                qInfo("files: IShellWindows could not share the window object, hr=0x%08lx",
                      static_cast<unsigned long>(hr));
            }
        }
        const std::shared_ptr<ShellWindowEntry> entry = entry_;
        const QPointer<QObject> guard(this);
        Collection::instance().post([entry, guard](IShellWindows* windows) {
            if (!windows || entry->gone || !entry->window.git) {
                return;
            }
            ComPtr<IDispatch> dispatch = Dispatch(entry->window.git);
            if (!dispatch) {
                return;
            }
            RegisterAll(windows, dispatch.Get(), entry->hwnd, entry->window, "window");
            LogFindable(windows, entry->window, "window");
            if (!entry->window.slots.empty()) {
                PostToGui(guard, [guard]() { static_cast<FolderWindowLink*>(guard.data())->setRegistered(true); });
            }
        });
    }
    registerParent();
}

void FolderWindowLink::offerParent(int ms)
{
    parent_until_ = ms > 0 ? GetTickCount64() + static_cast<ULONGLONG>(ms) : 0;
    if (ms <= 0) {
        dropParent();
        return;
    }
    parent_timer_.setSingleShot(true);
    parent_timer_.setInterval(ms);
    connect(&parent_timer_, &QTimer::timeout, this, &FolderWindowLink::dropParent, Qt::UniqueConnection);
    parent_timer_.start();
    registerParent();
}

// The parent entry: a second object standing for the folder above, so a
// "Show in folder" that selects this window's own folder in its parent (a
// folder named with no items) finds it. Its SelectItem names an item
// outside this folder, and the window goes up to select it.
void FolderWindowLink::registerParent()
{
    if (parent_browser_ || parent_resolving_ || !hwnd_ || !location_.valid() || !parent_until_
        || GetTickCount64() >= parent_until_) {
        return;
    }
    parent_resolving_ = true;
    const Location here = location_;
    sexton::RunAsync(
        this, [here]() { return shell::Parent(here); },
        [this, here](Location parent) {
            parent_resolving_ = false;
            if (!parent.valid() || !location_.equals(here) || !hwnd_ || !entry_ || parent_browser_
                || !parent_until_ || GetTickCount64() >= parent_until_) {
                return;
            }
            parent_browser_ = new FolderBrowser(this, hwnd_);
            parent_browser_->setFolder(parent);
            if (ComPtr<IGlobalInterfaceTable> git = Git()) {
                git->RegisterInterfaceInGlobal(parent_browser_->dispatch(), IID_IDispatch, &entry_->parent.git);
            }
            const std::shared_ptr<ShellWindowEntry> entry = entry_;
            const QByteArray bytes = parent.idList();
            const QString path = parent.path();
            const QString name = parent.parsingName();
            Collection::instance().post([entry, bytes, path, name](IShellWindows* windows) {
                if (!windows || entry->gone || !entry->parent.git) {
                    return;
                }
                entry->parent.name = name;
                entry->parent.forms = FormsOf(bytes, path, name);
                if (ComPtr<IDispatch> dispatch = Dispatch(entry->parent.git)) {
                    RegisterAll(windows, dispatch.Get(), entry->hwnd, entry->parent, "parent");
                    LogFindable(windows, entry->parent, "parent");
                }
            });
        });
}

void FolderWindowLink::dropParent()
{
    parent_until_ = 0;
    parent_timer_.stop();
    if (!parent_browser_) {
        return;
    }
    if (entry_) {
        const std::shared_ptr<ShellWindowEntry> entry = entry_;
        Collection::instance().post([entry](IShellWindows* windows) {
            RevokeAll(windows, entry->parent.slots, "parent");
            ReleaseGit(entry->parent.git);
        });
    }
    parent_browser_->disconnect();
    parent_browser_->Release();
    parent_browser_ = nullptr;
}

void FolderWindowLink::unregister()
{
    dropParent();
    if (!entry_) {
        return;
    }
    const std::shared_ptr<ShellWindowEntry> entry = entry_;
    Collection::instance().post([entry](IShellWindows* windows) {
        entry->gone = true;
        RevokeAll(windows, entry->window.slots, "window");
        RevokeAll(windows, entry->window.pending, "pending");
        RevokeAll(windows, entry->parent.slots, "parent");
        ReleaseGit(entry->window.git);
        ReleaseGit(entry->parent.git);
    });
    if (browser_) {
        browser_->disconnect();
        browser_->Release();
        browser_ = nullptr;
    }
    entry_.reset();
    setRegistered(false);
}

}  // namespace sexton::files
