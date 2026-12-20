// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

// What a user types into the address bar, taken apart.
//
// Classify is pure string work (it expands environment variables, and
// touches neither the disk nor COM), so the tests can pin every form down.
// Resolve turns the result into a Location, which is shell work: pool thread.

#include "location.h"

#include <QString>

namespace sexton::files::address {

enum class Kind {
    Empty,
    DrivePath,  // C:\Windows, C:, C:foo (taken as C:\foo)
    Unc,        // \\server\share\dir, \\server
    ShellName,  // shell:downloads, shell:AppsFolder, shell:::{CLSID}
    Clsid,      // ::{20D04FE0-3AEA-1069-A2D8-08002B30309D}
    Relative,   // ..\x, sub\dir, \Windows (the current drive's root)
    Name,       // one bare name: a child folder, else a known folder's name
};

struct Parsed {
    Kind kind = Kind::Empty;
    // Normalised: quotes stripped, variables expanded, / as \, . and ..
    // folded, doubled separators collapsed, a drive root keeps its "\".
    QString text;
    // A %VAR% that is not set was left in place.
    bool unresolvedVariable = false;
};

// ExpandEnvironmentStrings, reporting whether any %NAME% was left unexpanded.
[[nodiscard]] QString ExpandEnvironment(const QString& text, bool* complete = nullptr);

// Folds a drive or UNC path: "c:/a//b/./c/../d" is "C:\a\b\d". ".." never
// climbs above the root. Other text is returned with only / turned into \.
[[nodiscard]] QString NormalizePath(const QString& path);

// `relative` against the folder `base` (a file system path). A leading "\"
// means the root of base's drive or share.
[[nodiscard]] QString JoinRelative(const QString& base, const QString& relative);

[[nodiscard]] Parsed Classify(const QString& input);

struct Resolution {
    Location location;
    // When the text named a file rather than a folder: the location is its
    // folder and this is the file's name, for the view to select.
    QString select;
    // Empty on success; otherwise a sentence for the user.
    QString error;
};

// Pool thread. `current` resolves relative text and bare child names.
[[nodiscard]] Resolution Resolve(const QString& input, const Location& current);

}  // namespace sexton::files::address
