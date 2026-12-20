// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

// The shell namespace from a pool thread: turning ID lists, paths and known
// folders into Locations, walking up to the root for breadcrumbs, and listing
// a folder's subfolders for a breadcrumb's drop-down.
//
// Every function here blocks for as long as the shell takes (a network path
// can take the SMB timeout) and needs COM: pool threads only.

#include "location.h"

#include "app/worker.h"

#include <QString>

#include <windows.h>

#include <shobjidl.h>

#include <vector>

namespace sexton::files::shell {

// Well-known virtual folders, as parsing names.
inline constexpr char16_t kThisPc[] = u"::{20D04FE0-3AEA-1069-A2D8-08002B30309D}";
inline constexpr char16_t kRecycleBin[] = u"::{645FF040-5081-101B-9F08-00AA002F954E}";
inline constexpr char16_t kNetwork[] = u"::{F02C1A0D-BE21-4350-88B0-7367FC96EF3C}";
inline constexpr char16_t kHome[] = u"::{F874310E-B6B7-47DC-BC84-B9E6B38F5903}";
inline constexpr char16_t kQuickAccess[] = u"::{679F85CB-0220-4080-B29B-5540CC05AAB6}";
inline constexpr char16_t kLibraries[] = u"::{031E4825-7B94-4DC3-B131-E946B44C8DD5}";

[[nodiscard]] Location FromIdList(PCIDLIST_ABSOLUTE list);
[[nodiscard]] Location FromItem(IShellItem* item);
// Anything SHParseDisplayName takes: paths, UNC, "::{CLSID}", "shell:" names.
[[nodiscard]] Location FromParsingName(const QString& name, HRESULT* hr = nullptr);
[[nodiscard]] Location FromKnownFolder(REFKNOWNFOLDERID id);
// The folder holding `location`, or invalid at the desktop root.
[[nodiscard]] Location Parent(const Location& location);
// Where a shortcut (.lnk) points, from the ID list stored in it. Never calls
// IShellLink::Resolve, which can search the disk or raise a dialog for a
// target that moved: a broken link is simply invalid here.
[[nodiscard]] Location LinkTarget(const QString& path);
// Win11's Home, or Quick access on a build without it.
[[nodiscard]] Location Home();

[[nodiscard]] QString KindOf(const QString& parsing, const QString& path, SFGAOF attributes, bool root);

// The location and every ancestor below the desktop root, outermost first:
// C:\Users\me is [This PC, Local Disk (C:), Users, me]. The desktop root is
// left out (Explorer shows it as the leading icon), unless it is the
// location itself.
[[nodiscard]] std::vector<Location> Ancestors(const Location& location);

// Subfolders of `location`, by display name in Explorer's order, for a
// breadcrumb's drop-down. Zip files and other stream folders are left out.
[[nodiscard]] std::vector<Location> ChildFolders(const Location& location, const sexton::CancelToken& cancel,
                                                 bool include_hidden);

// The known folder whose display name (localized, "Downloads") or canonical
// name ("Downloads", "Personal", "MyComputerFolder") is `name`, ignoring
// case; also "Home" and "Quick access". Invalid if none.
[[nodiscard]] Location KnownFolderByName(const QString& name);

}  // namespace sexton::files::shell
