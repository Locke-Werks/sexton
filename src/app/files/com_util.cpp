// SPDX-License-Identifier: GPL-3.0-or-later
#include "com_util.h"

#include <QDateTime>

#include <objbase.h>
#include <shlobj.h>

namespace sexton::files {

QString TakeCoString(PWSTR s)
{
    if (!s) {
        return {};
    }
    QString out = QString::fromWCharArray(s);
    CoTaskMemFree(s);
    return out;
}

QString DisplayName(IShellItem* item, SIGDN form)
{
    PWSTR raw = nullptr;
    if (!item || FAILED(item->GetDisplayName(form, &raw))) {
        return {};
    }
    return TakeCoString(raw);
}

QByteArray IdListBytes(PCIDLIST_ABSOLUTE list)
{
    if (!list) {
        return {};
    }
    return QByteArray(reinterpret_cast<const char*>(list), static_cast<qsizetype>(ILGetSize(list)));
}

bool IsValidIdList(const QByteArray& bytes)
{
    // Walk the SHITEMIDs to the terminating zero cb without reading past the
    // buffer: bytes may come from a stale Location or a test.
    if (bytes.size() < 2) {
        return false;
    }
    qsizetype at = 0;
    while (at + 2 <= bytes.size()) {
        const auto cb = static_cast<quint16>(static_cast<quint8>(bytes[at]) | (static_cast<quint8>(bytes[at + 1]) << 8));
        if (cb == 0) {
            return at + 2 == bytes.size();
        }
        if (cb < 2) {
            return false;
        }
        at += cb;
    }
    return false;
}

PCIDLIST_ABSOLUTE AsIdList(const QByteArray& bytes)
{
    return IsValidIdList(bytes) ? reinterpret_cast<PCIDLIST_ABSOLUTE>(bytes.constData()) : nullptr;
}

qint64 FileTimeToMsecs(const FILETIME& ft)
{
    const quint64 ticks = (static_cast<quint64>(ft.dwHighDateTime) << 32) | ft.dwLowDateTime;
    if (ticks == 0) {
        return 0;
    }
    // 100ns ticks since 1601-01-01 to ms since 1970-01-01.
    constexpr quint64 kEpochDelta = 116444736000000000ull;
    if (ticks < kEpochDelta) {
        return 0;
    }
    return static_cast<qint64>((ticks - kEpochDelta) / 10000ull);
}

QString ErrorText(HRESULT hr)
{
    wchar_t* buffer = nullptr;
    const DWORD n = FormatMessageW(FORMAT_MESSAGE_ALLOCATE_BUFFER | FORMAT_MESSAGE_FROM_SYSTEM
                                       | FORMAT_MESSAGE_IGNORE_INSERTS,
                                   nullptr, static_cast<DWORD>(hr), 0, reinterpret_cast<LPWSTR>(&buffer), 0,
                                   nullptr);
    QString out;
    if (n && buffer) {
        out = QString::fromWCharArray(buffer, static_cast<qsizetype>(n)).trimmed();
    }
    LocalFree(buffer);
    if (out.isEmpty()) {
        out = QStringLiteral("Error 0x%1").arg(static_cast<quint32>(hr), 8, 16, QLatin1Char('0'));
    }
    return out;
}

bool SameName(const QString& a, const QString& b)
{
    return CompareStringOrdinal(reinterpret_cast<LPCWCH>(a.utf16()), static_cast<int>(a.size()),
                                reinterpret_cast<LPCWCH>(b.utf16()), static_cast<int>(b.size()), TRUE)
        == CSTR_EQUAL;
}

QString NameKey(const QString& name)
{
    QString key = name;
    if (!key.isEmpty()) {
        // LCMAP_UPPERCASE with the invariant locale is the file system's own
        // folding, which QString::toLower is not for every script.
        LCMapStringEx(LOCALE_NAME_INVARIANT, LCMAP_UPPERCASE, reinterpret_cast<LPCWSTR>(name.utf16()),
                      static_cast<int>(name.size()), reinterpret_cast<LPWSTR>(key.data()),
                      static_cast<int>(key.size()), nullptr, nullptr, 0);
    }
    return key;
}

QString JoinPath(const QString& folder, const QString& name)
{
    if (folder.isEmpty()) {
        return name;
    }
    if (folder.endsWith(u'\\')) {
        return folder + name;
    }
    return folder + u'\\' + name;
}

QString ParentPath(const QString& path)
{
    QString p = path;
    while (p.size() > 3 && p.endsWith(u'\\')) {
        p.chop(1);
    }
    if (p.size() <= 3 && p.size() >= 2 && p[1] == u':') {
        return {};  // a drive root
    }
    if (p.startsWith(QLatin1String("\\\\"))) {
        // \\server\share is the root of a UNC path; it has no parent path.
        const qsizetype server_end = p.indexOf(u'\\', 2);
        const qsizetype share_end = server_end < 0 ? -1 : p.indexOf(u'\\', server_end + 1);
        if (share_end < 0) {
            return {};
        }
    }
    const qsizetype slash = p.lastIndexOf(u'\\');
    if (slash < 0) {
        return {};
    }
    if (slash == 2 && p[1] == u':') {
        return p.left(3);  // "C:\x" -> "C:\"
    }
    return p.left(slash);
}

QString LeafName(const QString& path)
{
    QString p = path;
    while (p.size() > 3 && p.endsWith(u'\\')) {
        p.chop(1);
    }
    const qsizetype slash = p.lastIndexOf(u'\\');
    return slash < 0 ? p : p.mid(slash + 1);
}

QString EncodeId(const QString& path)
{
    return QString::fromLatin1(
        path.toUtf8().toBase64(QByteArray::Base64UrlEncoding | QByteArray::OmitTrailingEquals));
}

QString ItemIdFromIdList(const QByteArray& bytes)
{
    return QStringLiteral("ossid:")
        + QString::fromLatin1(bytes.toBase64(QByteArray::Base64UrlEncoding | QByteArray::OmitTrailingEquals));
}

QByteArray IdListFromItemId(const QString& id)
{
    if (!id.startsWith(QLatin1String("ossid:"))) {
        return {};
    }
    const auto r = QByteArray::fromBase64Encoding(id.mid(6).toLatin1(), QByteArray::Base64UrlEncoding
                                                                           | QByteArray::AbortOnBase64DecodingErrors);
    return r && IsValidIdList(*r) ? *r : QByteArray();
}

QString DecodeId(const QString& encoded)
{
    const auto r = QByteArray::fromBase64Encoding(encoded.toLatin1(), QByteArray::Base64UrlEncoding
                                                                         | QByteArray::AbortOnBase64DecodingErrors);
    return r ? QString::fromUtf8(*r) : QString();
}

}  // namespace sexton::files
