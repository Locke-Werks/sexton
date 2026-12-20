// SPDX-License-Identifier: GPL-3.0-or-later
#include "file_clipboard.h"

#include <QClipboard>
#include <QGuiApplication>
#include <QJSEngine>
#include <QMimeData>

#include <windows.h>

#include <oleidl.h>

namespace sexton::files {

namespace {

// Qt maps a MIME type of this form to the registered Windows clipboard
// format of the same name.
const QString kDropEffect = QStringLiteral("application/x-qt-windows-mime;value=\"Preferred DropEffect\"");

QClipboard* Clipboard()
{
    return qobject_cast<QGuiApplication*>(QCoreApplication::instance()) ? QGuiApplication::clipboard() : nullptr;
}

}  // namespace

FileClipboard::FileClipboard(QObject* parent) : QObject(parent)
{
    if (QClipboard* c = Clipboard()) {
        connect(c, &QClipboard::dataChanged, this, &FileClipboard::changed);
    }
}

FileClipboard* FileClipboard::instance()
{
    static FileClipboard* clipboard = new FileClipboard(nullptr);
    return clipboard;
}

FileClipboard* FileClipboard::create(QQmlEngine*, QJSEngine*)
{
    FileClipboard* c = instance();
    QJSEngine::setObjectOwnership(c, QJSEngine::CppOwnership);
    return c;
}

QMimeData* FileClipboard::MakeMimeData(const QStringList& paths, bool cut)
{
    auto* data = new QMimeData();
    QList<QUrl> urls;
    for (const QString& p : paths) {
        urls.push_back(QUrl::fromLocalFile(p));
    }
    data->setUrls(urls);
    const DWORD effect = cut ? DROPEFFECT_MOVE : (DROPEFFECT_COPY | DROPEFFECT_LINK);
    data->setData(kDropEffect, QByteArray(reinterpret_cast<const char*>(&effect), sizeof(effect)));
    return data;
}

bool FileClipboard::IsCut(const QMimeData* data)
{
    if (!data) {
        return false;
    }
    const QByteArray effect = data->data(kDropEffect);
    if (effect.size() < static_cast<qsizetype>(sizeof(DWORD))) {
        return false;
    }
    DWORD value = 0;
    memcpy(&value, effect.constData(), sizeof(value));
    return (value & DROPEFFECT_MOVE) != 0 && !(value & DROPEFFECT_COPY);
}

bool FileClipboard::hasFiles() const
{
    return !paths().isEmpty();
}

bool FileClipboard::isCut() const
{
    const QClipboard* c = Clipboard();
    return c && IsCut(c->mimeData());
}

void FileClipboard::copy(const QStringList& paths)
{
    if (QClipboard* c = Clipboard(); c && !paths.isEmpty()) {
        c->setMimeData(MakeMimeData(paths, false));
    }
}

void FileClipboard::cut(const QStringList& paths)
{
    if (QClipboard* c = Clipboard(); c && !paths.isEmpty()) {
        c->setMimeData(MakeMimeData(paths, true));
    }
}

QStringList FileClipboard::paths() const
{
    const QClipboard* c = Clipboard();
    const QMimeData* data = c ? c->mimeData() : nullptr;
    if (!data || !data->hasUrls()) {
        return {};
    }
    return localPaths(data->urls());
}

void FileClipboard::clear()
{
    if (QClipboard* c = Clipboard()) {
        c->clear();
    }
}

QString FileClipboard::uriList(const QStringList& paths)
{
    QStringList lines;
    for (const QString& p : paths) {
        lines.push_back(QString::fromLatin1(QUrl::fromLocalFile(p).toEncoded()));
    }
    return lines.join(QStringLiteral("\r\n"));
}

QStringList FileClipboard::localPaths(const QList<QUrl>& urls)
{
    QStringList out;
    for (const QUrl& u : urls) {
        if (u.isLocalFile()) {
            QString p = u.toLocalFile();
            p.replace(u'/', u'\\');
            out.push_back(p);
        }
    }
    return out;
}

}  // namespace sexton::files
