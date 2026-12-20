// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include <QString>

#include <windows.h>

namespace sexton::core {

inline const wchar_t* Wide(const QString& s)
{
    return reinterpret_cast<const wchar_t*>(s.utf16());
}

// Fills `error` with "path: system message" and returns false.
bool SetError(QString* error, const QString& path, DWORD code);

}  // namespace sexton::core
