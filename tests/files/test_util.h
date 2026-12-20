// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

// Helpers shared by the Files suites: a scratch tree under %TEMP% and path
// comparison the way Windows compares paths.

#include <QByteArray>
#include <QDir>
#include <QFile>
#include <QString>

#include <windows.h>

#include <shlobj.h>

namespace sexton_test {

inline QString Native(const QString& path)
{
    QString p = QDir::toNativeSeparators(QDir::cleanPath(path));
    // The shell reports long names; %TEMP% may hold 8.3 ones.
    wchar_t buffer[MAX_PATH * 4] = {};
    const std::wstring w = p.toStdWString();
    const DWORD n = GetLongPathNameW(w.c_str(), buffer, static_cast<DWORD>(std::size(buffer)));
    if (n > 0 && n < std::size(buffer)) {
        p = QString::fromWCharArray(buffer, static_cast<qsizetype>(n));
    }
    return p;
}

inline bool SamePath(const QString& a, const QString& b)
{
    return Native(a).compare(Native(b), Qt::CaseInsensitive) == 0;
}

// A service (the CI runner) runs on a non-interactive window station, where
// no shell serves CLSID_ShellWindows.
inline bool InteractiveWindowStation()
{
    USEROBJECTFLAGS flags{};
    return GetUserObjectInformationW(GetProcessWindowStation(), UOI_FLAGS, &flags, sizeof(flags), nullptr) &&
           (flags.dwFlags & WSF_VISIBLE) != 0;
}

inline bool WriteFile(const QString& path, const QByteArray& data)
{
    QFile f(path);
    if (!f.open(QIODevice::WriteOnly | QIODevice::Truncate)) {
        return false;
    }
    return f.write(data) == data.size();
}

inline QByteArray ReadFile(const QString& path)
{
    QFile f(path);
    return f.open(QIODevice::ReadOnly) ? f.readAll() : QByteArray();
}

inline bool SetAttributes(const QString& path, DWORD attributes)
{
    const std::wstring w = Native(path).toStdWString();
    return SetFileAttributesW(w.c_str(), attributes) != FALSE;
}

inline QString KnownFolderPath(REFKNOWNFOLDERID id)
{
    PWSTR raw = nullptr;
    QString out;
    if (SUCCEEDED(SHGetKnownFolderPath(id, 0, nullptr, &raw))) {
        out = QString::fromWCharArray(raw);
    }
    CoTaskMemFree(raw);
    return out;
}

}  // namespace sexton_test
