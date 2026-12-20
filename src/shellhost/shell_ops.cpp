// SPDX-License-Identifier: GPL-3.0-or-later
#include "shell_ops.h"

#include <objbase.h>
#include <ole2.h>
#include <shellapi.h>
#include <shlobj.h>
#include <shlwapi.h>
#include <shobjidl.h>
#include <wrl/client.h>

#include <algorithm>
#include <cstring>
#include <string>
#include <vector>

using Microsoft::WRL::ComPtr;

namespace sexton::files::shellhost {

namespace {

constexpr UINT kFirstId = 1;
constexpr UINT kLastId = 0x7FFF;
constexpr std::size_t kKeepMenus = 4;
constexpr int kMaxMenuIcon = 64;
constexpr int kOpenWithIconSize = 32;

// An absolute ID list owned for the scope.
class IdList {
public:
    IdList() = default;
    ~IdList() { CoTaskMemFree(p_); }
    IdList(const IdList&) = delete;
    IdList& operator=(const IdList&) = delete;
    IdList(IdList&& o) noexcept : p_(o.p_) { o.p_ = nullptr; }
    IdList& operator=(IdList&& o) noexcept
    {
        std::swap(p_, o.p_);
        return *this;
    }
    PIDLIST_ABSOLUTE* put() { return &p_; }
    [[nodiscard]] PCIDLIST_ABSOLUTE get() const { return p_; }

private:
    PIDLIST_ABSOLUTE p_ = nullptr;
};

HRESULT Parse(const std::wstring& path, IdList& out)
{
    SFGAOF attrs = 0;
    return SHParseDisplayName(path.c_str(), nullptr, out.put(), 0, &attrs);
}

// The context menu for items that share a parent: one IShellFolder answers
// for the whole selection.
HRESULT ItemsContextMenu(HWND owner, const std::vector<std::wstring>& paths, ComPtr<IContextMenu>& out)
{
    if (paths.empty()) {
        return E_INVALIDARG;
    }
    std::vector<IdList> lists(paths.size());
    for (std::size_t i = 0; i < lists.size(); ++i) {
        const HRESULT hr = Parse(paths[i], lists[i]);
        if (FAILED(hr)) {
            return hr;
        }
    }
    ComPtr<IShellFolder> parent;
    PCUITEMID_CHILD first = nullptr;
    HRESULT hr = SHBindToParent(lists[0].get(), IID_PPV_ARGS(&parent), &first);
    if (FAILED(hr)) {
        return hr;
    }
    PIDLIST_ABSOLUTE parent_list = ILCloneFull(lists[0].get());
    if (!parent_list) {
        return E_OUTOFMEMORY;
    }
    ILRemoveLastID(parent_list);
    std::vector<PCUITEMID_CHILD> children;
    for (const auto& l : lists) {
        if (!ILIsParent(parent_list, l.get(), TRUE)) {
            CoTaskMemFree(parent_list);
            return E_INVALIDARG;
        }
        children.push_back(ILFindLastID(l.get()));
    }
    CoTaskMemFree(parent_list);
    return parent->GetUIObjectOf(owner, static_cast<UINT>(children.size()), children.data(), __uuidof(IContextMenu),
                                 nullptr, reinterpret_cast<void**>(out.GetAddressOf()));
}

std::wstring TakeString(LPWSTR s)
{
    std::wstring out = s ? s : L"";
    CoTaskMemFree(s);
    return out;
}

// For a type icon: a file that does not exist, described entirely by the
// find data handed to the parser, so no disk is touched and the icon is the
// one registered for the extension.
class FileSysBindData final : public IFileSystemBindData {
public:
    explicit FileSysBindData(DWORD attributes) { fd_.dwFileAttributes = attributes; }

    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID riid, void** out) override
    {
        if (!out) {
            return E_POINTER;
        }
        if (riid == __uuidof(IUnknown) || riid == __uuidof(IFileSystemBindData)) {
            *out = static_cast<IFileSystemBindData*>(this);
            AddRef();
            return S_OK;
        }
        *out = nullptr;
        return E_NOINTERFACE;
    }
    ULONG STDMETHODCALLTYPE AddRef() override { return static_cast<ULONG>(InterlockedIncrement(&refs_)); }
    ULONG STDMETHODCALLTYPE Release() override
    {
        const LONG n = InterlockedDecrement(&refs_);
        if (n == 0) {
            delete this;
        }
        return static_cast<ULONG>(n);
    }
    HRESULT STDMETHODCALLTYPE SetFindData(const WIN32_FIND_DATAW* fd) override
    {
        if (!fd) {
            return E_POINTER;
        }
        fd_ = *fd;
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE GetFindData(WIN32_FIND_DATAW* fd) override
    {
        if (!fd) {
            return E_POINTER;
        }
        *fd = fd_;
        return S_OK;
    }

private:
    WIN32_FIND_DATAW fd_{};
    LONG refs_ = 1;
};

bool IsTypeName(const std::wstring& type)
{
    if (type == L"folder") {
        return true;
    }
    if (type.size() < 2 || type.size() > 64 || type[0] != L'.') {
        return false;
    }
    return type.find_first_of(L"\\/:*?\"<>|") == std::wstring::npos;
}

HRESULT TypeItem(const std::wstring& type, ComPtr<IShellItemImageFactory>& out)
{
    if (!IsTypeName(type)) {
        return E_INVALIDARG;
    }
    const bool folder = type == L"folder";
    const std::wstring fake = folder ? std::wstring(L"C:\\sexton-type-probe\\folder")
                                     : L"C:\\sexton-type-probe\\file" + type;
    ComPtr<IBindCtx> ctx;
    HRESULT hr = CreateBindCtx(0, &ctx);
    if (FAILED(hr)) {
        return hr;
    }
    BIND_OPTS opts{sizeof(opts), 0, STGM_CREATE, 0};
    ctx->SetBindOptions(&opts);
    auto* data = new FileSysBindData(folder ? FILE_ATTRIBUTE_DIRECTORY : FILE_ATTRIBUTE_NORMAL);
    hr = ctx->RegisterObjectParam(const_cast<LPOLESTR>(STR_FILE_SYS_BIND_DATA), data);
    data->Release();
    if (FAILED(hr)) {
        return hr;
    }
    return SHCreateItemFromParsingName(fake.c_str(), ctx.Get(), IID_PPV_ARGS(&out));
}

// 32bpp top-down pixels of any bitmap GDI can read.
bool ReadBits(HBITMAP bitmap, std::uint32_t& w, std::uint32_t& h, std::vector<std::uint8_t>& bits)
{
    BITMAP bm{};
    if (!GetObjectW(bitmap, sizeof(bm), &bm) || bm.bmWidth <= 0 || bm.bmHeight == 0) {
        return false;
    }
    w = static_cast<std::uint32_t>(bm.bmWidth);
    h = static_cast<std::uint32_t>(bm.bmHeight < 0 ? -bm.bmHeight : bm.bmHeight);
    if (w > wire::kMaxImageSide || h > wire::kMaxImageSide) {
        return false;
    }
    BITMAPINFO bi{};
    bi.bmiHeader.biSize = sizeof(bi.bmiHeader);
    bi.bmiHeader.biWidth = static_cast<LONG>(w);
    bi.bmiHeader.biHeight = -static_cast<LONG>(h);
    bi.bmiHeader.biPlanes = 1;
    bi.bmiHeader.biBitCount = 32;
    bi.bmiHeader.biCompression = BI_RGB;
    bits.assign(std::size_t{w} * h * 4, 0);
    HDC dc = GetDC(nullptr);
    const int lines = GetDIBits(dc, bitmap, 0, h, bits.data(), &bi, DIB_RGB_COLORS);
    ReleaseDC(nullptr, dc);
    return lines == static_cast<int>(h);
}

bool AnyAlpha(const std::vector<std::uint8_t>& bgra)
{
    for (std::size_t i = 3; i < bgra.size(); i += 4) {
        if (bgra[i] != 0) {
            return true;
        }
    }
    return false;
}

void Premultiply(std::vector<std::uint8_t>& bgra)
{
    for (std::size_t i = 0; i + 3 < bgra.size(); i += 4) {
        const unsigned a = bgra[i + 3];
        for (int c = 0; c < 3; ++c) {
            bgra[i + c] = static_cast<std::uint8_t>((bgra[i + c] * a + 127) / 255);
        }
    }
}

std::wstring CommandVerb(IContextMenu* cm, UINT offset)
{
    wchar_t buf[256] = {};
    if (SUCCEEDED(cm->GetCommandString(offset, GCS_VERBW, nullptr, reinterpret_cast<LPSTR>(buf),
                                       static_cast<UINT>(std::size(buf))))) {
        buf[std::size(buf) - 1] = 0;
        return buf;
    }
    return {};
}

HRESULT DataObjectFor(const std::vector<std::wstring>& paths, ComPtr<IDataObject>& out)
{
    std::vector<IdList> lists(paths.size());
    std::vector<PCIDLIST_ABSOLUTE> raw;
    raw.reserve(paths.size());
    for (std::size_t i = 0; i < paths.size(); ++i) {
        const HRESULT hr = Parse(paths[i], lists[i]);
        if (FAILED(hr)) {
            return hr;
        }
        raw.push_back(lists[i].get());
    }
    ComPtr<IShellItemArray> array;
    HRESULT hr = SHCreateShellItemArrayFromIDLists(static_cast<UINT>(raw.size()), raw.data(), &array);
    if (FAILED(hr)) {
        return hr;
    }
    return array->BindToHandler(nullptr, BHID_DataObject, IID_PPV_ARGS(&out));
}

std::wstring ParentDirectory(const std::wstring& path)
{
    const auto slash = path.find_last_of(L'\\');
    if (slash == std::wstring::npos || path.rfind(L"::", 0) == 0) {
        return {};
    }
    return path.substr(0, slash == 2 ? 3 : slash);
}

// Separators the handlers left at the ends or doubled up, once items with no
// text are gone.
void TidySeparators(std::vector<wire::MenuItem>& items)
{
    std::vector<wire::MenuItem> out;
    for (auto& item : items) {
        const bool sep = item.flags & wire::kItemSeparator;
        if (sep && (out.empty() || (out.back().flags & wire::kItemSeparator))) {
            continue;
        }
        out.push_back(std::move(item));
    }
    while (!out.empty() && (out.back().flags & wire::kItemSeparator)) {
        out.pop_back();
    }
    items = std::move(out);
}

}  // namespace

bool PixelsFromBitmap(HBITMAP bitmap, wire::Pixels& out)
{
    if (!ReadBits(bitmap, out.width, out.height, out.bgra)) {
        out = {};
        return false;
    }
    // A bitmap with no alpha at all comes back with every alpha byte zero
    // and would draw fully transparent; it is opaque.
    if (!AnyAlpha(out.bgra)) {
        for (std::size_t i = 3; i < out.bgra.size(); i += 4) {
            out.bgra[i] = 0xFF;
        }
    }
    return true;
}

bool PixelsFromIcon(HICON icon, wire::Pixels& out)
{
    ICONINFO ii{};
    if (!icon || !GetIconInfo(icon, &ii)) {
        return false;
    }
    bool ok = false;
    if (ii.hbmColor) {
        ok = ReadBits(ii.hbmColor, out.width, out.height, out.bgra);
        if (ok) {
            if (AnyAlpha(out.bgra)) {
                // Icon colour bitmaps carry straight alpha.
                Premultiply(out.bgra);
            } else if (ii.hbmMask) {
                std::uint32_t mw = 0;
                std::uint32_t mh = 0;
                std::vector<std::uint8_t> mask;
                if (ReadBits(ii.hbmMask, mw, mh, mask) && mw == out.width && mh >= out.height) {
                    for (std::size_t p = 0; p < std::size_t{out.width} * out.height; ++p) {
                        // Mask white is transparent.
                        const bool transparent = mask[p * 4] != 0;
                        if (transparent) {
                            out.bgra[p * 4] = out.bgra[p * 4 + 1] = out.bgra[p * 4 + 2] = 0;
                        }
                        out.bgra[p * 4 + 3] = transparent ? 0 : 0xFF;
                    }
                } else {
                    for (std::size_t i = 3; i < out.bgra.size(); i += 4) {
                        out.bgra[i] = 0xFF;
                    }
                }
            }
        }
    }
    if (ii.hbmColor) {
        DeleteObject(ii.hbmColor);
    }
    if (ii.hbmMask) {
        DeleteObject(ii.hbmMask);
    }
    if (!ok) {
        out = {};
    }
    return ok;
}

HRESULT GetImage(const wire::ImageRequest& request, wire::Pixels& out)
{
    ComPtr<IShellItemImageFactory> factory;
    HRESULT hr = (request.flags & wire::kImageTypeIcon)
        ? TypeItem(request.path, factory)
        : SHCreateItemFromParsingName(request.path.c_str(), nullptr, IID_PPV_ARGS(&factory));
    if (FAILED(hr)) {
        return hr;
    }
    SIIGBF flags = SIIGBF_RESIZETOFIT;
    if (request.flags & (wire::kImageIconOnly | wire::kImageTypeIcon)) {
        flags |= SIIGBF_ICONONLY;
    }
    if (request.flags & wire::kImageThumbnailOnly) {
        flags |= SIIGBF_THUMBNAILONLY;
    }
    if (request.flags & wire::kImageInCacheOnly) {
        flags |= SIIGBF_INCACHEONLY;
    }
    const int side = static_cast<int>(request.size);
    HBITMAP bitmap = nullptr;
    hr = factory->GetImage(SIZE{side, side}, flags, &bitmap);
    if (FAILED(hr)) {
        return hr;
    }
    if (!bitmap) {
        return E_FAIL;
    }
    const bool ok = PixelsFromBitmap(bitmap, out);
    DeleteObject(bitmap);
    return ok ? S_OK : E_FAIL;
}

// ---------------------------------------------------------------------------
// Context menus
// ---------------------------------------------------------------------------

struct MenuStore::Menu {
    ComPtr<IContextMenu> cm;
    ComPtr<IContextMenu2> cm2;
    ComPtr<IContextMenu3> cm3;
    HMENU menu = nullptr;
    std::wstring directory;

    Menu() = default;
    Menu(const Menu&) = delete;
    Menu& operator=(const Menu&) = delete;
    ~Menu()
    {
        if (menu) {
            DestroyMenu(menu);
        }
    }

    // Submenus such as Send to and New fill themselves only when told they
    // are about to open.
    void initPopup(HMENU sub, UINT position)
    {
        const LPARAM lp = MAKELPARAM(position, FALSE);
        const WPARAM wp = reinterpret_cast<WPARAM>(sub);
        LRESULT ignored = 0;
        if (cm3) {
            cm3->HandleMenuMsg2(WM_INITMENUPOPUP, wp, lp, &ignored);
        } else if (cm2) {
            cm2->HandleMenuMsg(WM_INITMENUPOPUP, wp, lp);
        }
    }

    std::vector<wire::MenuItem> walk(HMENU m, int depth)
    {
        std::vector<wire::MenuItem> items;
        const int count = GetMenuItemCount(m);
        for (int i = 0; i < count && items.size() < wire::kMaxMenuItems; ++i) {
            MENUITEMINFOW mii{};
            mii.cbSize = sizeof(mii);
            mii.fMask = MIIM_FTYPE | MIIM_STATE | MIIM_ID | MIIM_SUBMENU | MIIM_STRING | MIIM_BITMAP;
            if (!GetMenuItemInfoW(m, static_cast<UINT>(i), TRUE, &mii)) {
                continue;
            }
            wire::MenuItem item;
            if (mii.fType & MFT_SEPARATOR) {
                item.flags = wire::kItemSeparator;
                items.push_back(std::move(item));
                continue;
            }
            if (mii.cch > 0) {
                std::wstring text(mii.cch + 1, L'\0');
                mii.dwTypeData = text.data();
                mii.cch = static_cast<UINT>(text.size());
                if (GetMenuItemInfoW(m, static_cast<UINT>(i), TRUE, &mii)) {
                    text.resize(wcsnlen(text.c_str(), text.size()));
                    item.text = std::move(text);
                }
            }
            if (mii.fState & MFS_DISABLED) {
                item.flags |= wire::kItemDisabled;
            }
            if (mii.fState & MFS_CHECKED) {
                item.flags |= wire::kItemChecked;
            }
            if (mii.fState & MFS_DEFAULT) {
                item.flags |= wire::kItemDefault;
            }
            if (mii.fType & MFT_RADIOCHECK) {
                item.flags |= wire::kItemRadio;
            }
            const auto bmp = reinterpret_cast<UINT_PTR>(mii.hbmpItem);
            // Values up to HBMMENU_POPUP_MINIMIZE (11) and HBMMENU_CALLBACK
            // are system glyph ids, not bitmaps.
            if (mii.hbmpItem && mii.hbmpItem != HBMMENU_CALLBACK && bmp > 11) {
                wire::Pixels icon;
                if (PixelsFromBitmap(mii.hbmpItem, icon) && icon.width <= kMaxMenuIcon
                    && icon.height <= kMaxMenuIcon) {
                    item.icon = std::move(icon);
                }
            }
            if (mii.hSubMenu) {
                if (depth < wire::kMaxMenuDepth) {
                    initPopup(mii.hSubMenu, static_cast<UINT>(i));
                    item.children = walk(mii.hSubMenu, depth + 1);
                }
                if (item.children.empty()) {
                    continue;
                }
            } else {
                item.id = mii.wID;
                if (mii.wID >= kFirstId && mii.wID <= kLastId) {
                    item.verb = CommandVerb(cm.Get(), mii.wID - kFirstId);
                }
            }
            // Owner-drawn entries with no string are drawn by their handler
            // and cannot be shown faithfully; the verb is better than nothing.
            if (item.text.empty()) {
                item.text = item.verb;
            }
            if (item.text.empty()) {
                continue;
            }
            items.push_back(std::move(item));
        }
        TidySeparators(items);
        return items;
    }
};

struct MenuStore::OpenWith {
    std::vector<ComPtr<IAssocHandler>> handlers;
};

MenuStore::MenuStore(HWND owner) : owner_(owner) {}

MenuStore::~MenuStore() = default;

HRESULT MenuStore::build(const wire::MenuRequest& request, wire::MenuReply& out)
{
    auto menu = std::make_unique<Menu>();
    HRESULT hr = S_OK;
    UINT cmf = CMF_NORMAL;
    if (request.flags & wire::kMenuBackground) {
        IdList folder;
        hr = Parse(request.paths[0], folder);
        if (FAILED(hr)) {
            return hr;
        }
        ComPtr<IShellFolder> sf;
        hr = SHBindToObject(nullptr, folder.get(), nullptr, IID_PPV_ARGS(&sf));
        if (FAILED(hr)) {
            return hr;
        }
        hr = sf->CreateViewObject(owner_, IID_PPV_ARGS(&menu->cm));
        menu->directory = request.paths[0];
    } else {
        hr = ItemsContextMenu(owner_, request.paths, menu->cm);
        menu->directory = ParentDirectory(request.paths[0]);
        cmf |= CMF_CANRENAME;
    }
    if (FAILED(hr)) {
        return hr;
    }
    if (!menu->cm) {
        return E_NOINTERFACE;
    }
    menu->cm.As(&menu->cm2);
    menu->cm.As(&menu->cm3);
    if (request.flags & wire::kMenuExtended) {
        cmf |= CMF_EXTENDEDVERBS;
    }
    menu->menu = CreatePopupMenu();
    if (!menu->menu) {
        return HRESULT_FROM_WIN32(GetLastError());
    }
    hr = menu->cm->QueryContextMenu(menu->menu, 0, kFirstId, kLastId, cmf);
    if (FAILED(hr)) {
        return hr;
    }
    out.items = menu->walk(menu->menu, 1);
    out.token = ++next_;
    menus_[out.token] = std::move(menu);
    while (menus_.size() > kKeepMenus) {
        menus_.erase(menus_.begin());
    }
    return S_OK;
}

HRESULT MenuStore::invoke(const wire::InvokeMenuRequest& request)
{
    const auto it = menus_.find(request.token);
    if (it == menus_.end()) {
        return wire::kUnknownToken;
    }
    if (request.id < kFirstId || request.id > kLastId) {
        return E_INVALIDARG;
    }
    Menu& menu = *it->second;
    const UINT offset = request.id - kFirstId;
    CMINVOKECOMMANDINFOEX ici{};
    ici.cbSize = sizeof(ici);
    ici.fMask = CMIC_MASK_UNICODE | CMIC_MASK_PTINVOKE | CMIC_MASK_FLAG_LOG_USAGE;
    ici.hwnd = owner_;
    ici.lpVerb = MAKEINTRESOURCEA(offset);
    ici.lpVerbW = MAKEINTRESOURCEW(offset);
    ici.nShow = SW_SHOWNORMAL;
    ici.ptInvoke = POINT{request.x, request.y};
    if (!menu.directory.empty()) {
        ici.lpDirectoryW = menu.directory.c_str();
    }
    // Whatever the handler starts should be able to come to the front; the
    // client granted this process that right before asking.
    AllowSetForegroundWindow(ASFW_ANY);
    return menu.cm->InvokeCommand(reinterpret_cast<LPCMINVOKECOMMANDINFO>(&ici));
}

void MenuStore::release(std::uint64_t token)
{
    menus_.erase(token);
    open_with_.erase(token);
}

HRESULT MenuStore::openWithList(const std::wstring& path, wire::OpenWithReply& out)
{
    const wchar_t* ext = PathFindExtensionW(path.c_str());
    auto state = std::make_unique<OpenWith>();
    if (ext && *ext) {
        ComPtr<IEnumAssocHandlers> handlers;
        HRESULT hr = SHAssocEnumHandlers(ext, ASSOC_FILTER_NONE, &handlers);
        if (FAILED(hr)) {
            return hr;
        }
        for (;;) {
            ComPtr<IAssocHandler> h;
            ULONG fetched = 0;
            if (handlers->Next(1, h.GetAddressOf(), &fetched) != S_OK || fetched == 0) {
                break;
            }
            wire::OpenWithHandler entry;
            LPWSTR s = nullptr;
            if (SUCCEEDED(h->GetUIName(&s))) {
                entry.name = TakeString(s);
            }
            s = nullptr;
            if (SUCCEEDED(h->GetName(&s))) {
                entry.id = TakeString(s);
            }
            entry.recommended = h->IsRecommended() == S_OK;
            LPWSTR icon_path = nullptr;
            int icon_index = 0;
            if (SUCCEEDED(h->GetIconLocation(&icon_path, &icon_index)) && icon_path) {
                HICON icon = nullptr;
                if (SHDefExtractIconW(icon_path, icon_index, 0, &icon, nullptr, kOpenWithIconSize) == S_OK
                    && icon) {
                    PixelsFromIcon(icon, entry.icon);
                    DestroyIcon(icon);
                }
                CoTaskMemFree(icon_path);
            }
            if (entry.name.empty()) {
                continue;
            }
            entry.index = static_cast<std::uint32_t>(state->handlers.size());
            state->handlers.push_back(h);
            out.handlers.push_back(std::move(entry));
        }
    }
    std::stable_sort(out.handlers.begin(), out.handlers.end(),
                     [](const wire::OpenWithHandler& a, const wire::OpenWithHandler& b) {
                         return a.recommended && !b.recommended;
                     });
    out.token = ++next_;
    open_with_[out.token] = std::move(state);
    while (open_with_.size() > kKeepMenus) {
        open_with_.erase(open_with_.begin());
    }
    return S_OK;
}

HRESULT MenuStore::openWithInvoke(const wire::OpenWithInvokeRequest& request)
{
    const auto it = open_with_.find(request.token);
    if (it == open_with_.end()) {
        return wire::kUnknownToken;
    }
    if (request.index >= it->second->handlers.size()) {
        return E_INVALIDARG;
    }
    ComPtr<IDataObject> data;
    const HRESULT hr = DataObjectFor(request.paths, data);
    if (FAILED(hr)) {
        return hr;
    }
    AllowSetForegroundWindow(ASFW_ANY);
    return it->second->handlers[request.index]->Invoke(data.Get());
}

HRESULT OpenWithDialog(HWND owner, const std::wstring& path)
{
    OPENASINFO info{};
    info.pcszFile = path.c_str();
    info.oaifInFlags = OAIF_ALLOW_REGISTRATION | OAIF_REGISTER_EXT | OAIF_EXEC;
    AllowSetForegroundWindow(ASFW_ANY);
    return SHOpenWithDialog(owner, &info);
}

HRESULT ShowProperties(HWND /*owner*/, const std::vector<std::wstring>& paths)
{
    ComPtr<IDataObject> data;
    const HRESULT hr = DataObjectFor(paths, data);
    if (FAILED(hr)) {
        return hr;
    }
    // Modeless: the sheet runs on a thread shell32 starts in this process,
    // which is why the helper outlives its client while a sheet is open.
    return SHMultiFileProperties(data.Get(), 0);
}

HRESULT Execute(HWND owner, const wire::ExecuteRequest& request)
{
    IdList list;
    HRESULT hr = Parse(request.path, list);
    if (FAILED(hr)) {
        return hr;
    }
    const std::wstring directory = ParentDirectory(request.path);
    SHELLEXECUTEINFOW sei{};
    sei.cbSize = sizeof(sei);
    // NO_UI: a missing association comes back as an error for Files to
    // offer Open with, instead of a dialog.
    sei.fMask = SEE_MASK_INVOKEIDLIST | SEE_MASK_FLAG_NO_UI | SEE_MASK_NOASYNC;
    sei.hwnd = owner;
    sei.lpVerb = request.verb.empty() ? nullptr : request.verb.c_str();
    sei.lpIDList = const_cast<LPITEMIDLIST>(static_cast<LPCITEMIDLIST>(list.get()));
    sei.lpDirectory = directory.empty() ? nullptr : directory.c_str();
    sei.nShow = SW_SHOWNORMAL;
    AllowSetForegroundWindow(ASFW_ANY);
    if (!ShellExecuteExW(&sei)) {
        return HRESULT_FROM_WIN32(GetLastError());
    }
    return S_OK;
}

namespace {

HRESULT PutHglobal(IDataObject* data, CLIPFORMAT format, const void* bytes, std::size_t size)
{
    HGLOBAL mem = GlobalAlloc(GMEM_MOVEABLE, size);
    if (!mem) {
        return E_OUTOFMEMORY;
    }
    std::memcpy(GlobalLock(mem), bytes, size);
    GlobalUnlock(mem);
    FORMATETC fe{format, nullptr, DVASPECT_CONTENT, -1, TYMED_HGLOBAL};
    STGMEDIUM sm{};
    sm.tymed = TYMED_HGLOBAL;
    sm.hGlobal = mem;
    const HRESULT hr = data->SetData(&fe, &sm, TRUE);
    if (FAILED(hr)) {
        GlobalFree(mem);
    }
    return hr;
}

// A CIDA whose every offset lands on an ID list that ends inside it.
bool ValidCida(const std::vector<std::uint8_t>& b)
{
    if (b.size() < sizeof(UINT) * 2) {
        return false;
    }
    const auto* cida = reinterpret_cast<const CIDA*>(b.data());
    if (cida->cidl == 0 || cida->cidl > wire::kMaxPaths || b.size() < sizeof(UINT) * (cida->cidl + 2)) {
        return false;
    }
    for (UINT i = 0; i <= cida->cidl; ++i) {
        std::size_t at = cida->aoffset[i];
        for (;;) {
            if (at + sizeof(USHORT) > b.size()) {
                return false;
            }
            USHORT cb = 0;
            std::memcpy(&cb, b.data() + at, sizeof(cb));
            if (cb == 0) {
                break;
            }
            at += cb;
        }
    }
    return true;
}

// The data the target reads: for paths, the shell's own IDList array with
// CF_HDROP beside it, as Files' drags carry; otherwise the CIDA as given.
HRESULT DropData(const wire::DropRequest& request, ComPtr<IDataObject>& out)
{
    if (request.paths.empty()) {
        if (!ValidCida(request.idList)) {
            return E_INVALIDARG;
        }
        // The shell's own data object over the same items, rather than the
        // bytes alone, so it renders every other format a target may ask
        // for (CF_HDROP for items that have a path) as Explorer's does.
        const auto* base = request.idList.data();
        const auto* cida = reinterpret_cast<const CIDA*>(base);
        const auto parent = reinterpret_cast<PCIDLIST_ABSOLUTE>(base + cida->aoffset[0]);
        std::vector<PCUITEMID_CHILD> children;
        for (UINT i = 1; i <= cida->cidl; ++i) {
            children.push_back(reinterpret_cast<PCUITEMID_CHILD>(base + cida->aoffset[i]));
        }
        HRESULT hr = SHCreateDataObject(parent, static_cast<UINT>(children.size()), children.data(), nullptr,
                                        IID_PPV_ARGS(&out));
        return hr;
    }
    std::vector<IdList> lists(request.paths.size());
    for (std::size_t i = 0; i < lists.size(); ++i) {
        const HRESULT hr = Parse(request.paths[i], lists[i]);
        if (FAILED(hr)) {
            return hr;
        }
    }
    PIDLIST_ABSOLUTE parent = ILCloneFull(lists[0].get());
    if (!parent) {
        return E_OUTOFMEMORY;
    }
    ILRemoveLastID(parent);
    bool shared = true;
    for (const auto& l : lists) {
        shared = shared && ILIsParent(parent, l.get(), TRUE);
    }
    std::vector<PCUITEMID_CHILD> children;
    for (const auto& l : lists) {
        children.push_back(shared ? ILFindLastID(l.get()) : reinterpret_cast<PCUITEMID_CHILD>(l.get()));
    }
    HRESULT hr = SHCreateDataObject(shared ? parent : nullptr, static_cast<UINT>(children.size()), children.data(),
                                    nullptr, IID_PPV_ARGS(&out));
    CoTaskMemFree(parent);
    if (FAILED(hr)) {
        return hr;
    }
    std::wstring list;
    for (const auto& p : request.paths) {
        list += p;
        list.push_back(L'\0');
    }
    list.push_back(L'\0');
    std::vector<std::uint8_t> hdrop(sizeof(DROPFILES) + list.size() * sizeof(wchar_t));
    auto* df = reinterpret_cast<DROPFILES*>(hdrop.data());
    df->pFiles = sizeof(DROPFILES);
    df->fWide = TRUE;
    std::memcpy(hdrop.data() + sizeof(DROPFILES), list.data(), list.size() * sizeof(wchar_t));
    PutHglobal(out.Get(), CF_HDROP, hdrop.data(), hdrop.size());
    return S_OK;
}

// The drop target of an item (a zip file, a folder shown by a device), as
// Explorer asks for one when something is dropped on its icon; failing
// that, the folder's own, as for its view's empty space.
HRESULT TargetOf(HWND owner, const std::wstring& target, ComPtr<IDropTarget>& out)
{
    IdList list;
    HRESULT hr = Parse(target, list);
    if (FAILED(hr)) {
        return hr;
    }
    ComPtr<IShellFolder> parent;
    PCUITEMID_CHILD child = nullptr;
    if (SUCCEEDED(SHBindToParent(list.get(), IID_PPV_ARGS(&parent), &child))) {
        hr = parent->GetUIObjectOf(owner, 1, &child, __uuidof(IDropTarget), nullptr,
                                   reinterpret_cast<void**>(out.GetAddressOf()));
        if (SUCCEEDED(hr) && out) {
            return S_OK;
        }
    }
    ComPtr<IShellFolder> folder;
    hr = SHBindToObject(nullptr, list.get(), nullptr, IID_PPV_ARGS(&folder));
    if (SUCCEEDED(hr)) {
        hr = folder->CreateViewObject(owner, IID_PPV_ARGS(&out));
    }
    return SUCCEEDED(hr) && !out ? E_NOINTERFACE : hr;
}

}  // namespace

HRESULT DropInto(HWND owner, const wire::DropRequest& request)
{
    ComPtr<IDataObject> data;
    HRESULT hr = DropData(request, data);
    if (FAILED(hr)) {
        return hr;
    }
    ComPtr<IDropTarget> target;
    hr = TargetOf(owner, request.target, target);
    if (FAILED(hr)) {
        return hr;
    }
    // Only the effect Files decided is offered, with the key that asks for
    // it, so a target that looks at either picks the same.
    const DWORD modifier = request.effect == DROPEFFECT_COPY ? MK_CONTROL
                           : request.effect == DROPEFFECT_MOVE ? MK_SHIFT
                                                               : MK_ALT;
    POINT cursor{};
    GetCursorPos(&cursor);
    const POINTL pt{cursor.x, cursor.y};
    DWORD effect = request.effect;
    hr = target->DragEnter(data.Get(), MK_LBUTTON | modifier, pt, &effect);
    if (FAILED(hr) || !(effect & request.effect)) {
        target->DragLeave();
        return FAILED(hr) ? hr : HRESULT_FROM_WIN32(ERROR_NOT_SUPPORTED);
    }
    effect = request.effect;
    hr = target->DragOver(MK_LBUTTON | modifier, pt, &effect);
    if (FAILED(hr) || !(effect & request.effect)) {
        target->DragLeave();
        return FAILED(hr) ? hr : HRESULT_FROM_WIN32(ERROR_NOT_SUPPORTED);
    }
    effect = request.effect;
    AllowSetForegroundWindow(ASFW_ANY);
    return target->Drop(data.Get(), modifier, pt, &effect);
}

HRESULT InvokeVerb(HWND owner, const wire::VerbRequest& request)
{
    // Canonical verbs are plain ASCII names; anything else is not one.
    std::string ansi;
    for (const wchar_t c : request.verb) {
        if (!((c >= L'a' && c <= L'z') || (c >= L'A' && c <= L'Z') || (c >= L'0' && c <= L'9') || c == L'.'
              || c == L'_' || c == L'-')) {
            return E_INVALIDARG;
        }
        ansi.push_back(static_cast<char>(c));
    }
    ComPtr<IContextMenu> cm;
    HRESULT hr = ItemsContextMenu(owner, request.paths, cm);
    if (FAILED(hr)) {
        return hr;
    }
    if (!cm) {
        return E_NOINTERFACE;
    }
    // Verbs that handlers add (pintohome is an IExplorerCommand) only exist
    // once the menu has been built.
    HMENU menu = CreatePopupMenu();
    if (!menu) {
        return HRESULT_FROM_WIN32(GetLastError());
    }
    hr = cm->QueryContextMenu(menu, 0, kFirstId, kLastId, CMF_NORMAL | CMF_EXTENDEDVERBS);
    if (SUCCEEDED(hr)) {
        const std::wstring directory = ParentDirectory(request.paths[0]);
        CMINVOKECOMMANDINFOEX ici{};
        ici.cbSize = sizeof(ici);
        ici.fMask = CMIC_MASK_UNICODE | CMIC_MASK_FLAG_NO_UI;
        ici.hwnd = owner;
        ici.lpVerb = ansi.c_str();
        ici.lpVerbW = request.verb.c_str();
        ici.nShow = SW_SHOWNORMAL;
        if (!directory.empty()) {
            ici.lpDirectoryW = directory.c_str();
        }
        AllowSetForegroundWindow(ASFW_ANY);
        hr = cm->InvokeCommand(reinterpret_cast<LPCMINVOKECOMMANDINFO>(&ici));
    }
    DestroyMenu(menu);
    return hr;
}

}  // namespace sexton::files::shellhost
