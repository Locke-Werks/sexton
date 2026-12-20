// SPDX-License-Identifier: GPL-3.0-or-later
#include "file_preview.h"

#include "com_util.h"
#include "image_ids.h"

#include "app/worker.h"

#include <QStringDecoder>

#include <windows.h>

#include <shlwapi.h>

#include <algorithm>

namespace sexton::files {

namespace {

// Share every way so a preview never stands in the way of the program that
// owns the file (an editor saving it, a build replacing it).
constexpr DWORD kShareAll = FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE;

PERCEIVED PerceivedTypeOf(const QString& path)
{
    const QString ext = QStringLiteral(".") + path.section(u'.', -1).toLower();
    if (!LeafName(path).contains(u'.')) {
        return PERCEIVED_TYPE_UNSPECIFIED;
    }
    PERCEIVED type = PERCEIVED_TYPE_UNSPECIFIED;
    PERCEIVEDFLAG flags = 0;
    if (FAILED(AssocGetPerceivedType(reinterpret_cast<PCWSTR>(ext.utf16()), &type, &flags, nullptr))) {
        return PERCEIVED_TYPE_UNSPECIFIED;
    }
    return type;
}

// A cut at the read limit can land inside a UTF-8 sequence; that tail is
// not an encoding error, so it is dropped before the strict decode.
QByteArray TrimPartialUtf8(const QByteArray& bytes)
{
    const qsizetype n = bytes.size();
    for (qsizetype back = 1; back <= 3 && back <= n; ++back) {
        const auto c = static_cast<unsigned char>(bytes[n - back]);
        if ((c & 0xC0) == 0x80) {
            continue;  // continuation byte: keep looking for the lead
        }
        if (c >= 0xC0) {
            const int need = c >= 0xF0 ? 4 : c >= 0xE0 ? 3 : 2;
            if (need > back) {
                return bytes.left(n - back);
            }
        }
        break;
    }
    return bytes;
}

}  // namespace

QString FilePreview::Decode(const QByteArray& bytes, bool* ok, bool cut)
{
    *ok = true;
    if (bytes.startsWith("\xEF\xBB\xBF")) {
        return QString::fromUtf8(bytes.mid(3));
    }
    if (bytes.startsWith("\xFF\xFE") || bytes.startsWith("\xFE\xFF")) {
        const bool le = bytes[0] == '\xFF';
        QByteArray body = bytes.mid(2);
        body.truncate(body.size() & ~qsizetype(1));
        QStringDecoder decoder(le ? QStringConverter::Utf16LE : QStringConverter::Utf16BE);
        return decoder.decode(body);
    }
    // Control characters other than layout ones mean binary. A few are
    // tolerated: old text files carry a stray form feed or escape.
    qsizetype controls = 0;
    for (const char ch : bytes) {
        const auto c = static_cast<unsigned char>(ch);
        if (c == 0) {
            *ok = false;
            return {};
        }
        if (c < 0x20 && c != '\t' && c != '\n' && c != '\r' && c != '\f' && c != 0x1B) {
            ++controls;
        }
    }
    if (controls * 100 > bytes.size()) {
        *ok = false;
        return {};
    }
    QStringDecoder utf8(QStringConverter::Utf8, QStringConverter::Flag::Stateless);
    QString text = utf8.decode(cut ? TrimPartialUtf8(bytes) : bytes);
    if (!utf8.hasError()) {
        return text;
    }
    QStringDecoder system(QStringConverter::System);
    return system.decode(bytes);
}

FilePreview::Result FilePreview::Read(const QString& path, bool isFolder)
{
    Result r;
    if (isFolder) {
        r.kind = QStringLiteral("folder");
        return r;
    }
    const PERCEIVED perceived = PerceivedTypeOf(path);
    if (perceived == PERCEIVED_TYPE_IMAGE) {
        r.kind = QStringLiteral("image");
        return r;
    }
    r.kind = QStringLiteral("other");
    switch (perceived) {
    case PERCEIVED_TYPE_AUDIO:
    case PERCEIVED_TYPE_VIDEO:
    case PERCEIVED_TYPE_COMPRESSED:
    case PERCEIVED_TYPE_APPLICATION:
    case PERCEIVED_TYPE_SYSTEM:
        return r;
    default:
        break;
    }
    const std::wstring wide = path.toStdWString();
    WIN32_FILE_ATTRIBUTE_DATA info{};
    if (!GetFileAttributesExW(wide.c_str(), GetFileExInfoStandard, &info)) {
        return r;  // not on disk (a virtual item): the thumbnail is all there is
    }
    // Reading a cloud placeholder downloads it; a preview must not do that.
    if (info.dwFileAttributes & (FILE_ATTRIBUTE_OFFLINE | FILE_ATTRIBUTE_RECALL_ON_DATA_ACCESS | FILE_ATTRIBUTE_RECALL_ON_OPEN)) {
        return r;
    }
    const qint64 size = (static_cast<qint64>(info.nFileSizeHigh) << 32) | info.nFileSizeLow;
    HANDLE file = CreateFileW(wide.c_str(), GENERIC_READ, kShareAll, nullptr, OPEN_EXISTING,
                              FILE_FLAG_SEQUENTIAL_SCAN, nullptr);
    if (file == INVALID_HANDLE_VALUE) {
        if (perceived == PERCEIVED_TYPE_TEXT) {
            r.error = ErrorText(HRESULT_FROM_WIN32(GetLastError()));
        }
        return r;
    }
    QByteArray bytes(static_cast<qsizetype>(std::min<qint64>(size, kTextLimit)), Qt::Uninitialized);
    DWORD read = 0;
    const BOOL ok = bytes.isEmpty() || ReadFile(file, bytes.data(), static_cast<DWORD>(bytes.size()), &read, nullptr);
    const DWORD err = GetLastError();
    CloseHandle(file);
    if (!ok) {
        if (perceived == PERCEIVED_TYPE_TEXT) {
            r.error = ErrorText(HRESULT_FROM_WIN32(err));
        }
        return r;
    }
    bytes.truncate(static_cast<qsizetype>(read));
    bool is_text = false;
    QString text = Decode(bytes, &is_text, size > kTextLimit);
    if (!is_text) {
        return r;
    }
    r.kind = QStringLiteral("text");
    r.text = std::move(text);
    r.truncated = size > kTextLimit;
    return r;
}

FilePreview::FilePreview(QObject* parent) : QObject(parent) {}

void FilePreview::setPath(const QString& path)
{
    if (path_ != path) {
        path_ = path;
        Q_EMIT pathChanged();
        reload();
    }
}

void FilePreview::setIsFolder(bool on)
{
    if (is_folder_ != on) {
        is_folder_ = on;
        Q_EMIT pathChanged();
        reload();
    }
}

QString FilePreview::imageSource() const
{
    if (path_.isEmpty()) {
        return {};
    }
    return ids::Thumb(is_folder_ ? QStringLiteral("folder") : QStringLiteral("file"), path_);
}

void FilePreview::reload()
{
    const quint64 generation = ++generation_;
    text_.clear();
    truncated_ = false;
    error_.clear();
    if (path_.isEmpty()) {
        kind_ = QStringLiteral("none");
        loading_ = false;
        Q_EMIT changed();
        return;
    }
    kind_ = QStringLiteral("none");
    loading_ = true;
    Q_EMIT changed();
    const QString path = path_;
    const bool folder = is_folder_;
    sexton::RunAsync(
        this, [path, folder]() { return Read(path, folder); },
        [this, generation](Result r) {
            if (generation != generation_) {
                return;
            }
            kind_ = r.kind;
            text_ = std::move(r.text);
            truncated_ = r.truncated;
            error_ = r.error;
            loading_ = false;
            Q_EMIT changed();
        });
}

}  // namespace sexton::files
