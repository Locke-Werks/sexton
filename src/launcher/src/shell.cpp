// SPDX-License-Identifier: GPL-3.0-or-later
#include "sexton/launcher.h"

#include <QMetaObject>
#include <QPointer>
#include <QSet>
#include <QUrl>

#include <windows.h>
#include <exdisp.h>
#include <objbase.h>
#include <shellapi.h>
#include <shldisp.h>
#include <shlobj.h>
#include <shobjidl.h>
#include <tlhelp32.h>
#include <wrl/client.h>

#include <mutex>

using Microsoft::WRL::ComPtr;
using namespace Qt::StringLiterals;

namespace sexton::launcher {

namespace {

// STA because shell extensions are written for it; a thread already MTA
// keeps its apartment and COM stays usable.
class ComApartment {
public:
    ComApartment() { hr_ = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED | COINIT_DISABLE_OLE1DDE); }
    ~ComApartment()
    {
        if (SUCCEEDED(hr_)) {
            CoUninitialize();
        }
    }

private:
    HRESULT hr_ = E_FAIL;
};

QString TakeDisplayName(IShellItem* item, SIGDN form)
{
    PWSTR raw = nullptr;
    if (FAILED(item->GetDisplayName(form, &raw)) || !raw) {
        return {};
    }
    QString out = QString::fromWCharArray(raw);
    CoTaskMemFree(raw);
    return out;
}

std::vector<Item> EnumerateAppsFolder()
{
    std::vector<Item> out;
    ComApartment com;
    ComPtr<IShellItem> folder;
    if (FAILED(SHCreateItemFromParsingName(L"shell:AppsFolder", nullptr, IID_PPV_ARGS(&folder)))) {
        return out;
    }
    ComPtr<IEnumShellItems> items;
    if (FAILED(folder->BindToHandler(nullptr, BHID_EnumItems, IID_PPV_ARGS(&items)))) {
        return out;
    }
    QSet<QString> seen;
    constexpr ULONG kBatch = 64;
    IShellItem* batch[kBatch] = {};
    for (;;) {
        ULONG fetched = 0;
        const HRESULT hr = items->Next(kBatch, batch, &fetched);
        for (ULONG i = 0; i < fetched; ++i) {
            Item e;
            e.kind = ItemKind::App;
            e.name = TakeDisplayName(batch[i], SIGDN_NORMALDISPLAY);
            e.target = TakeDisplayName(batch[i], SIGDN_PARENTRELATIVEPARSING);
            batch[i]->Release();
            if (e.name.isEmpty() || e.target.isEmpty() || seen.contains(e.target)) {
                continue;
            }
            seen.insert(e.target);
            e.key = SearchKey(e.name);
            e.detail = u"app"_s;
            e.hueKey = u"program"_s;
            out.push_back(std::move(e));
        }
        if (hr != S_OK || fetched == 0) {
            break;
        }
    }
    return out;
}

bool PlainShellExecute(const QString& file, const QString& args, const QString& verb, const QString& dir)
{
    const std::wstring f = file.toStdWString(), a = args.toStdWString(), v = verb.toStdWString(),
                       d = dir.toStdWString();
    SHELLEXECUTEINFOW sei{sizeof(sei)};
    sei.fMask = SEE_MASK_NOASYNC | SEE_MASK_FLAG_NO_UI;
    sei.lpVerb = v.empty() ? nullptr : v.c_str();
    sei.lpFile = f.c_str();
    sei.lpParameters = a.empty() ? nullptr : a.c_str();
    sei.lpDirectory = d.empty() ? nullptr : d.c_str();
    sei.nShow = SW_SHOWNORMAL;
    return ShellExecuteExW(&sei) != FALSE;
}

QString RegString(HKEY root, const wchar_t* path, const wchar_t* value)
{
    wchar_t buf[1024] = {};
    DWORD size = sizeof(buf);
    if (RegGetValueW(root, path, value, RRF_RT_REG_SZ | RRF_RT_REG_EXPAND_SZ, nullptr, buf, &size) != ERROR_SUCCESS) {
        return {};
    }
    return QString::fromWCharArray(buf);
}

std::mutex g_urlMutex;
QString g_searchUrl = u"https://duckduckgo.com/?q=%s"_s;

}  // namespace

// ------------------------------------------------------------ AppCatalog

AppCatalog::AppCatalog(QObject* parent) : QObject(parent)
{
    items_ = SettingsPages();
}

AppCatalog::~AppCatalog()
{
    if (worker_.joinable()) {
        worker_.join();
    }
}

void AppCatalog::load()
{
    if (worker_.joinable()) {
        worker_.join();
    }
    QPointer<AppCatalog> self(this);
    worker_ = std::thread([self] {
        std::vector<Item> apps = EnumerateAppsFolder();
        QMetaObject::invokeMethod(
            self.data(), [self, apps = std::move(apps)]() mutable {
                if (self) {
                    self->setApps(std::move(apps));
                }
            },
            Qt::QueuedConnection);
    });
}

void AppCatalog::setApps(std::vector<Item> apps)
{
    items_ = std::move(apps);
    for (Item& s : SettingsPages()) {
        items_.push_back(std::move(s));
    }
    Q_EMIT ready();
}

std::vector<Item> AppCatalog::SettingsPages()
{
    static const std::pair<const char*, const char*> kPages[] = {
        {"display", "display"},
        {"sound", "sound"},
        {"notifications", "notifications"},
        {"power & battery", "powersleep"},
        {"storage", "storage"},
        {"multitasking", "multitasking"},
        {"about", "about"},
        {"bluetooth & devices", "bluetooth"},
        {"printers & scanners", "printers"},
        {"mouse", "mousetouchpad"},
        {"touchpad", "devices-touchpad"},
        {"network & internet", "network"},
        {"wi-fi", "network-wifi"},
        {"vpn", "network-vpn"},
        {"proxy", "network-proxy"},
        {"personalization", "personalization"},
        {"background", "personalization-background"},
        {"colors", "colors"},
        {"themes", "themes"},
        {"lock screen", "lockscreen"},
        {"start", "personalization-start"},
        {"taskbar", "taskbar"},
        {"fonts", "fonts"},
        {"installed apps", "appsfeatures"},
        {"default apps", "defaultapps"},
        {"startup apps", "startupapps"},
        {"optional features", "optionalfeatures"},
        {"accounts", "accounts"},
        {"sign-in options", "signinoptions"},
        {"date & time", "dateandtime"},
        {"language & region", "regionlanguage"},
        {"typing", "typing"},
        {"gaming", "gaming"},
        {"accessibility", "easeofaccess"},
        {"privacy & security", "privacy"},
        {"windows security", "windowsdefender"},
        {"windows update", "windowsupdate"},
        {"recovery", "recovery"},
        {"activation", "activation"},
        {"for developers", "developers"},
        {"clipboard", "clipboard"},
        {"night light", "nightlight"},
        {"focus", "focusassist"},
        {"camera", "camera"},
        {"microphone privacy", "privacy-microphone"},
    };
    std::vector<Item> out;
    for (const auto& [name, page] : kPages) {
        Item i;
        i.kind = ItemKind::Setting;
        i.name = QString::fromLatin1(name);
        i.key = SearchKey(i.name);
        i.target = u"ms-settings:"_s + QString::fromLatin1(page);
        i.detail = u"settings"_s;
        i.hueKey = u"setting"_s;
        out.push_back(std::move(i));
    }
    return out;
}

// --------------------------------------------------------------- launch

bool ShellExecuteUnelevated(const QString& file, const QString& args, const QString& verb, const QString& dir)
{
    // Raymond Chen's route: ask the desktop's IShellView for Explorer's
    // IShellDispatch2 and have *Explorer* call ShellExecute. The child is
    // Explorer's child: medium integrity, no uiAccess, no inherited
    // elevation, and SmartScreen and file associations behave exactly as on
    // a double-click.
    ComApartment com;
    bool ok = false;
    [&] {
        ComPtr<IShellWindows> windows;
        if (FAILED(CoCreateInstance(CLSID_ShellWindows, nullptr, CLSCTX_LOCAL_SERVER, IID_PPV_ARGS(&windows)))) {
            return;
        }
        HWND hwnd = nullptr;
        ComPtr<IDispatch> disp;
        VARIANT empty{};
        if (windows->FindWindowSW(&empty, &empty, SWC_DESKTOP, reinterpret_cast<long*>(&hwnd), SWFO_NEEDDISPATCH,
                                  &disp) != S_OK) {
            return;
        }
        ComPtr<IServiceProvider> sp;
        ComPtr<IShellBrowser> browser;
        ComPtr<IShellView> view;
        ComPtr<IDispatch> bg;
        ComPtr<IShellFolderViewDual> folderView;
        ComPtr<IDispatch> app;
        ComPtr<IShellDispatch2> shell;
        if (FAILED(disp.As(&sp)) ||
            FAILED(sp->QueryService(SID_STopLevelBrowser, IID_PPV_ARGS(&browser))) ||
            FAILED(browser->QueryActiveShellView(&view)) ||
            FAILED(view->GetItemObject(SVGIO_BACKGROUND, IID_PPV_ARGS(&bg))) || FAILED(bg.As(&folderView)) ||
            FAILED(folderView->get_Application(&app)) || FAILED(app.As(&shell))) {
            return;
        }
        auto bstr = [](const QString& s) { return SysAllocString(reinterpret_cast<const wchar_t*>(s.utf16())); };
        BSTR f = bstr(file);
        VARIANT a{}, d{}, v{}, show{};
        a.vt = VT_BSTR;
        a.bstrVal = bstr(args);
        d.vt = VT_BSTR;
        d.bstrVal = bstr(dir);
        v.vt = VT_BSTR;
        v.bstrVal = bstr(verb);
        show.vt = VT_I4;
        show.lVal = SW_SHOWNORMAL;
        // Explorer is the one that starts the process, so it needs the right
        // to bring the new window to the front.
        DWORD explorerPid = 0;
        GetWindowThreadProcessId(GetShellWindow(), &explorerPid);
        if (explorerPid) {
            AllowSetForegroundWindow(explorerPid);
        }
        ok = SUCCEEDED(shell->ShellExecute(f, a, d, v, show));
        SysFreeString(f);
        VariantClear(&a);
        VariantClear(&d);
        VariantClear(&v);
    }();
    if (!ok) {
        // No Explorer desktop (another shell, or Explorer restarting). Our
        // own ShellExecute still works; it just inherits our token.
        ok = PlainShellExecute(file, args, verb, dir);
    }
    return ok;
}

bool ShellExecuteAsAdmin(const QString& file, const QString& args)
{
    ComApartment com;
    return PlainShellExecute(file, args, u"runas"_s, {});
}

bool ShellLaunchSink::launchApp(const QString& appId, bool admin)
{
    const QString target = u"shell:AppsFolder\\"_s + appId;
    return admin ? ShellExecuteAsAdmin(target) : ShellExecuteUnelevated(target);
}

bool ShellLaunchSink::openUri(const QString& uri)
{
    return ShellExecuteUnelevated(uri);
}

bool ShellLaunchSink::openFile(const QString& path, bool admin)
{
    return admin ? ShellExecuteAsAdmin(path) : ShellExecuteUnelevated(path);
}

bool ShellLaunchSink::searchWeb(const QString& query)
{
    return SearchWeb(query);
}

// ---------------------------------------------------------------- web

DefaultBrowser DetectDefaultBrowser()
{
    DefaultBrowser b;
    b.progId = RegString(HKEY_CURRENT_USER,
                         L"Software\\Microsoft\\Windows\\Shell\\Associations\\UrlAssociations\\https\\UserChoice",
                         L"ProgId");
    const QString p = b.progId.toLower();
    b.isEdge = p.startsWith(u"msedgehtm"_s);
    b.name = b.isEdge                          ? u"edge"_s
             : p.startsWith(u"firefox"_s)      ? u"firefox"_s
             : p.startsWith(u"chromehtml"_s)   ? u"chrome"_s
             : p.startsWith(u"bravehtml"_s)    ? u"brave"_s
             : p.startsWith(u"operastable"_s)  ? u"opera"_s
             : p.startsWith(u"vivaldihtm"_s)   ? u"vivaldi"_s
                                               : u"browser"_s;
    return b;
}

void SetSearchUrlTemplate(const QString& tmpl)
{
    std::lock_guard lock(g_urlMutex);
    g_searchUrl = tmpl;
}

QString SearchUrlTemplate()
{
    std::lock_guard lock(g_urlMutex);
    return g_searchUrl;
}

bool SearchWeb(const QString& query)
{
    const QString q = query.trimmed();
    if (q.isEmpty()) {
        return false;
    }
    if (DetectDefaultBrowser().isEdge) {
        QString edge = RegString(HKEY_LOCAL_MACHINE,
                                 L"SOFTWARE\\Microsoft\\Windows\\CurrentVersion\\App Paths\\msedge.exe", nullptr);
        if (edge.isEmpty()) {
            edge = u"msedge.exe"_s;
        }
        // "? query" in Edge's command line is an address-bar search with the
        // user's own engine. Embedded quotes would end the argument early.
        QString safe = q;
        safe.replace(u'"', u'\'');
        return ShellExecuteUnelevated(edge, u"\"? "_s + safe + u"\""_s);
    }
    QString url = SearchUrlTemplate();
    url.replace(u"%s"_s, QString::fromUtf8(QUrl::toPercentEncoding(q)));
    return ShellExecuteUnelevated(url);
}

// ----------------------------------------------------------- step aside

bool ShouldStepAside()
{
    // An explicit override for the shell, per user or per machine.
    for (HKEY root : {HKEY_CURRENT_USER, HKEY_LOCAL_MACHINE}) {
        const QString shell =
            RegString(root, L"Software\\Microsoft\\Windows NT\\CurrentVersion\\Winlogon", L"Shell").trimmed();
        if (!shell.isEmpty() && shell.contains(u"ossuary"_s, Qt::CaseInsensitive)) {
            return true;
        }
    }
    HWND shellWnd = GetShellWindow();
    DWORD pid = 0;
    if (shellWnd) {
        GetWindowThreadProcessId(shellWnd, &pid);
    }
    if (pid) {
        HANDLE h = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid);
        if (h) {
            wchar_t path[MAX_PATH] = {};
            DWORD len = MAX_PATH;
            const bool named = QueryFullProcessImageNameW(h, 0, path, &len) != 0;
            CloseHandle(h);
            if (named) {
                const wchar_t* base = wcsrchr(path, L'\\');
                if (_wcsicmp(base ? base + 1 : path, L"ossuary.exe") == 0) {
                    return true;
                }
            }
        }
    }
    // No shell window but Ossuary running: it is coming up as the shell.
    bool ossuary = false;
    HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
    if (snap != INVALID_HANDLE_VALUE) {
        PROCESSENTRY32W pe{sizeof(pe)};
        for (BOOL more = Process32FirstW(snap, &pe); more; more = Process32NextW(snap, &pe)) {
            if (_wcsicmp(pe.szExeFile, L"ossuary.exe") == 0) {
                ossuary = true;
                break;
            }
        }
        CloseHandle(snap);
    }
    return !shellWnd && ossuary;
}

}  // namespace sexton::launcher
