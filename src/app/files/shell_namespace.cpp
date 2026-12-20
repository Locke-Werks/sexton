// SPDX-License-Identifier: GPL-3.0-or-later
#include "shell_namespace.h"

#include "com_util.h"

#include <objbase.h>
#include <shlobj.h>
#include <shlwapi.h>
#include <wrl/client.h>

#include <algorithm>
#include <mutex>

using Microsoft::WRL::ComPtr;

namespace sexton::files::shell {

namespace {

constexpr SFGAOF kAttributes = SFGAO_FOLDER | SFGAO_FILESYSTEM | SFGAO_STREAM | SFGAO_HIDDEN | SFGAO_LINK;

bool Is(const QString& parsing, const char16_t* clsid)
{
    return parsing.compare(QString::fromUtf16(clsid), Qt::CaseInsensitive) == 0;
}

bool IsDriveRoot(const QString& path)
{
    return path.size() == 3 && path[1] == u':' && path[2] == u'\\';
}

struct KnownName {
    KNOWNFOLDERID id;
    QString display;
    QString canonical;
};

// Preferred when a name is ambiguous: "Documents" is both the folder and the
// library, and the folder is what someone typing it means.
const KNOWNFOLDERID* const kPreferred[] = {
    &FOLDERID_Desktop,     &FOLDERID_Downloads,        &FOLDERID_Documents,     &FOLDERID_Pictures,
    &FOLDERID_Music,       &FOLDERID_Videos,           &FOLDERID_Profile,       &FOLDERID_ComputerFolder,
    &FOLDERID_RecycleBinFolder, &FOLDERID_NetworkFolder, &FOLDERID_ControlPanelFolder, &FOLDERID_SkyDrive,
};

std::vector<KnownName> BuildKnownNames()
{
    std::vector<KnownName> out;
    ComPtr<IKnownFolderManager> manager;
    if (FAILED(CoCreateInstance(CLSID_KnownFolderManager, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&manager)))) {
        return out;
    }
    KNOWNFOLDERID* ids = nullptr;
    UINT count = 0;
    if (FAILED(manager->GetFolderIds(&ids, &count)) || !ids) {
        return out;
    }
    for (UINT i = 0; i < count; ++i) {
        ComPtr<IKnownFolder> folder;
        if (FAILED(manager->GetFolder(ids[i], &folder))) {
            continue;
        }
        KnownName entry{ids[i], {}, {}};
        KNOWNFOLDER_DEFINITION def{};
        if (SUCCEEDED(folder->GetFolderDefinition(&def))) {
            entry.canonical = QString::fromWCharArray(def.pszName ? def.pszName : L"");
            FreeKnownFolderDefinitionFields(&def);
        }
        ComPtr<IShellItem> item;
        if (SUCCEEDED(folder->GetShellItem(0, IID_PPV_ARGS(&item)))) {
            entry.display = DisplayName(item.Get(), SIGDN_NORMALDISPLAY);
        }
        if (!entry.canonical.isEmpty() || !entry.display.isEmpty()) {
            out.push_back(std::move(entry));
        }
    }
    CoTaskMemFree(ids);
    // Preferred first, keeping the manager's order otherwise.
    std::stable_sort(out.begin(), out.end(), [](const KnownName& a, const KnownName& b) {
        auto rank = [](const KNOWNFOLDERID& id) {
            for (std::size_t i = 0; i < std::size(kPreferred); ++i) {
                if (IsEqualGUID(id, *kPreferred[i])) {
                    return static_cast<int>(i);
                }
            }
            return static_cast<int>(std::size(kPreferred));
        };
        return rank(a.id) < rank(b.id);
    });
    return out;
}

const std::vector<KnownName>& KnownNames()
{
    static std::once_flag once;
    static std::vector<KnownName> names;
    std::call_once(once, [] { names = BuildKnownNames(); });
    return names;
}

}  // namespace

QString KindOf(const QString& parsing, const QString& path, SFGAOF attributes, bool root)
{
    if (root) {
        return QStringLiteral("desktop");
    }
    if (Is(parsing, kThisPc)) {
        return QStringLiteral("thispc");
    }
    if (Is(parsing, kRecycleBin)) {
        return QStringLiteral("recyclebin");
    }
    if (Is(parsing, kNetwork)) {
        return QStringLiteral("network");
    }
    if (Is(parsing, kHome) || Is(parsing, kQuickAccess)) {
        return QStringLiteral("home");
    }
    if (Is(parsing, kLibraries)) {
        return QStringLiteral("libraries");
    }
    if (parsing.endsWith(QLatin1String(".library-ms"), Qt::CaseInsensitive)) {
        return QStringLiteral("library");
    }
    if (!path.isEmpty()) {
        if (IsDriveRoot(path)) {
            return QStringLiteral("drive");
        }
        if (attributes & SFGAO_FOLDER) {
            // A zip is both a file and a folder the shell can open.
            return (attributes & SFGAO_STREAM) ? QStringLiteral("archive") : QStringLiteral("folder");
        }
        return QStringLiteral("file");
    }
    return QStringLiteral("virtual");
}

Location FromItem(IShellItem* item)
{
    if (!item) {
        return {};
    }
    PIDLIST_ABSOLUTE list = nullptr;
    if (FAILED(SHGetIDListFromObject(item, &list)) || !list) {
        return {};
    }
    const QByteArray bytes = IdListBytes(list);
    const bool root = ILIsEmpty(list) != FALSE;
    CoTaskMemFree(list);

    SFGAOF attrs = 0;
    item->GetAttributes(kAttributes, &attrs);
    const QString parsing = DisplayName(item, SIGDN_DESKTOPABSOLUTEPARSING);
    QString display = DisplayName(item, SIGDN_NORMALDISPLAY);
    QString path;
    if (attrs & SFGAO_FILESYSTEM) {
        path = DisplayName(item, SIGDN_FILESYSPATH);
    }
    if (display.isEmpty()) {
        display = path.isEmpty() ? parsing : path;
    }
    return Location::make(bytes, parsing, display, path, KindOf(parsing, path, attrs, root),
                          static_cast<quint32>(attrs));
}

Location FromIdList(PCIDLIST_ABSOLUTE list)
{
    if (!list) {
        return {};
    }
    ComPtr<IShellItem> item;
    if (FAILED(SHCreateItemFromIDList(list, IID_PPV_ARGS(&item)))) {
        return {};
    }
    return FromItem(item.Get());
}

Location FromParsingName(const QString& name, HRESULT* hr_out)
{
    PIDLIST_ABSOLUTE list = nullptr;
    const std::wstring w = name.toStdWString();
    const HRESULT hr = SHParseDisplayName(w.c_str(), nullptr, &list, 0, nullptr);
    if (hr_out) {
        *hr_out = hr;
    }
    if (FAILED(hr) || !list) {
        return {};
    }
    Location out = FromIdList(list);
    CoTaskMemFree(list);
    return out;
}

Location FromKnownFolder(REFKNOWNFOLDERID id)
{
    PIDLIST_ABSOLUTE list = nullptr;
    if (FAILED(SHGetKnownFolderIDList(id, KF_FLAG_DEFAULT, nullptr, &list)) || !list) {
        return {};
    }
    Location out = FromIdList(list);
    CoTaskMemFree(list);
    return out;
}

Location Parent(const Location& location)
{
    const PCIDLIST_ABSOLUTE list = AsIdList(location.idList());
    if (!list || ILIsEmpty(list)) {
        return {};
    }
    PIDLIST_ABSOLUTE parent = ILCloneFull(list);
    if (!parent) {
        return {};
    }
    ILRemoveLastID(parent);
    Location out = FromIdList(parent);
    CoTaskMemFree(parent);
    return out;
}

Location LinkTarget(const QString& path)
{
    ComPtr<IShellLinkW> link;
    if (FAILED(CoCreateInstance(CLSID_ShellLink, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&link)))) {
        return {};
    }
    ComPtr<IPersistFile> file;
    const std::wstring w = path.toStdWString();
    if (FAILED(link.As(&file)) || FAILED(file->Load(w.c_str(), STGM_READ))) {
        return {};
    }
    PIDLIST_ABSOLUTE target = nullptr;
    if (FAILED(link->GetIDList(&target)) || !target) {
        return {};
    }
    Location out = FromIdList(target);
    CoTaskMemFree(target);
    return out;
}

Location Home()
{
    Location home = FromParsingName(QString::fromUtf16(kHome));
    if (!home.valid()) {
        home = FromParsingName(QString::fromUtf16(kQuickAccess));
    }
    return home;
}

std::vector<Location> Ancestors(const Location& location)
{
    std::vector<Location> out;
    const PCIDLIST_ABSOLUTE list = AsIdList(location.idList());
    if (!list) {
        return out;
    }
    out.push_back(location);
    PIDLIST_ABSOLUTE walk = ILCloneFull(list);
    if (!walk) {
        return out;
    }
    while (!ILIsEmpty(walk) && ILRemoveLastID(walk) && !ILIsEmpty(walk)) {
        Location parent = FromIdList(walk);
        if (!parent.valid()) {
            break;
        }
        out.push_back(std::move(parent));
    }
    CoTaskMemFree(walk);
    std::reverse(out.begin(), out.end());
    return out;
}

std::vector<Location> ChildFolders(const Location& location, const sexton::CancelToken& cancel,
                                   bool include_hidden)
{
    std::vector<Location> out;
    const PCIDLIST_ABSOLUTE list = AsIdList(location.idList());
    if (!list) {
        return out;
    }
    ComPtr<IShellFolder> folder;
    if (FAILED(SHBindToObject(nullptr, list, nullptr, IID_PPV_ARGS(&folder)))) {
        return out;
    }
    ComPtr<IEnumIDList> items;
    SHCONTF flags = SHCONTF_FOLDERS;
    if (include_hidden) {
        flags |= SHCONTF_INCLUDEHIDDEN;
    }
    // S_FALSE with no enumerator is an empty folder, not an error.
    if (folder->EnumObjects(nullptr, flags, &items) != S_OK || !items) {
        return out;
    }
    for (;;) {
        if (cancel.cancelled()) {
            return {};
        }
        PITEMID_CHILD child = nullptr;
        ULONG fetched = 0;
        if (items->Next(1, &child, &fetched) != S_OK || fetched == 0) {
            break;
        }
        ComPtr<IShellItem> item;
        if (SUCCEEDED(SHCreateItemWithParent(list, nullptr, child, IID_PPV_ARGS(&item)))) {
            SFGAOF attrs = 0;
            item->GetAttributes(SFGAO_FOLDER | SFGAO_STREAM, &attrs);
            if ((attrs & SFGAO_FOLDER) && !(attrs & SFGAO_STREAM)) {
                Location l = FromItem(item.Get());
                if (l.valid()) {
                    out.push_back(std::move(l));
                }
            }
        }
        CoTaskMemFree(child);
    }
    std::sort(out.begin(), out.end(), [](const Location& a, const Location& b) {
        const QString da = a.displayName();
        const QString db = b.displayName();
        return StrCmpLogicalW(reinterpret_cast<PCWSTR>(da.utf16()), reinterpret_cast<PCWSTR>(db.utf16())) < 0;
    });
    return out;
}

Location KnownFolderByName(const QString& name)
{
    const QString n = name.trimmed();
    if (n.isEmpty()) {
        return {};
    }
    if (n.compare(QLatin1String("Home"), Qt::CaseInsensitive) == 0
        || n.compare(QLatin1String("Quick access"), Qt::CaseInsensitive) == 0) {
        return Home();
    }
    const auto& names = KnownNames();
    for (const auto& k : names) {
        if (!k.display.isEmpty() && SameName(k.display, n)) {
            return FromKnownFolder(k.id);
        }
    }
    for (const auto& k : names) {
        if (!k.canonical.isEmpty() && SameName(k.canonical, n)) {
            return FromKnownFolder(k.id);
        }
    }
    return {};
}

}  // namespace sexton::files::shell
