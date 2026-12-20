// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

// Small COM and shell helpers shared by the Files backend. Everything taking
// or returning shell types must run on a thread inside an
// sexton::ComScope, never the GUI thread.

#include <QByteArray>
#include <QString>

#include <windows.h>

#include <shobjidl.h>

namespace sexton::files {

// Owns a CoTaskMemAlloc'd string.
[[nodiscard]] QString TakeCoString(PWSTR s);
[[nodiscard]] QString DisplayName(IShellItem* item, SIGDN form);

// Absolute ID lists travel between threads as bytes, so a Location can be
// held by the GUI thread and turned back into an IShellItem on any COM
// thread.
[[nodiscard]] QByteArray IdListBytes(PCIDLIST_ABSOLUTE list);
[[nodiscard]] PCIDLIST_ABSOLUTE AsIdList(const QByteArray& bytes);
[[nodiscard]] bool IsValidIdList(const QByteArray& bytes);

// An item named by its ID list, as text ("ossid:" and base64url), where a
// parsing path is not exact enough: FileOperations takes either form.
[[nodiscard]] QString ItemIdFromIdList(const QByteArray& bytes);
// The ID list inside an "ossid:" name; empty for anything else.
[[nodiscard]] QByteArray IdListFromItemId(const QString& id);

// Milliseconds since the Unix epoch, UTC; 0 for a zero FILETIME.
[[nodiscard]] qint64 FileTimeToMsecs(const FILETIME& ft);

// The text of an HRESULT, from the system message table.
[[nodiscard]] QString ErrorText(HRESULT hr);

// Case-insensitive, ordinal: how NTFS compares names.
[[nodiscard]] bool SameName(const QString& a, const QString& b);
// Lowercased with the invariant ordinal mapping, for hash keys.
[[nodiscard]] QString NameKey(const QString& name);

// Joins a folder path and a child name without doubling the separator on a
// drive root ("C:\" + "x").
[[nodiscard]] QString JoinPath(const QString& folder, const QString& name);
[[nodiscard]] QString ParentPath(const QString& path);
[[nodiscard]] QString LeafName(const QString& path);

// Image ids for the image://ossfiles provider carry paths as base64url so
// no QUrl normalisation can change a byte of them.
[[nodiscard]] QString EncodeId(const QString& path);
[[nodiscard]] QString DecodeId(const QString& encoded);

}  // namespace sexton::files
