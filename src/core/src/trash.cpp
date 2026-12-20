// SPDX-License-Identifier: GPL-3.0-or-later
#include "sexton/core.h"
#include "win.h"

#include <QDir>
#include <QFile>
#include <QJsonDocument>
#include <QJsonObject>
#include <QRandomGenerator>

namespace sexton::core::trash {

namespace {

const QString kFolder = QStringLiteral(".sexton-trash");

QString SidecarOf(const QString& stored)
{
    // <root>\.sexton-trash\<id>\<name> -> <root>\.sexton-trash\<id>.json
    const QFileInfo fi(stored);
    return QDir::toNativeSeparators(fi.absolutePath()) + QStringLiteral(".json");
}

}  // namespace

bool put(const QString& path, const QString& root, QString* stored, QString* error)
{
    const QString src = cleanPath(path);
    const QString bin = cleanPath(QDir(root).filePath(kFolder));
    if (!QFileInfo::exists(bin)) {
        if (!CreateDirectoryW(Wide(bin), nullptr) && GetLastError() != ERROR_ALREADY_EXISTS) {
            return SetError(error, bin, GetLastError());
        }
        SetFileAttributesW(Wide(bin), FILE_ATTRIBUTE_HIDDEN);
    }
    // One folder per deleted item keeps its own name, so two deletes of
    // "notes.txt" never collide and a restore needs no renaming.
    const QString id = QDateTime::currentDateTimeUtc().toString(QStringLiteral("yyyyMMdd-HHmmss-zzz-"))
        + QString::number(QRandomGenerator::global()->generate(), 16);
    const QString slot = bin + u'\\' + id;
    if (!CreateDirectoryW(Wide(slot), nullptr)) {
        return SetError(error, slot, GetLastError());
    }
    const QString target = slot + u'\\' + QFileInfo(src).fileName();
    const bool folder = FileSystem::real().stat(src).isDir;

    QJsonObject meta;
    meta[QStringLiteral("original")] = src;
    meta[QStringLiteral("deleted")] = QDateTime::currentDateTimeUtc().toString(Qt::ISODate);
    meta[QStringLiteral("folder")] = folder;
    QFile side(slot + QStringLiteral(".json"));
    // The sidecar first: an item in the trash with no record of where it came
    // from could never be put back.
    if (!side.open(QIODevice::WriteOnly) || side.write(QJsonDocument(meta).toJson()) < 0) {
        RemoveDirectoryW(Wide(slot));
        if (error) {
            *error = side.fileName() + QStringLiteral(": ") + side.errorString();
        }
        return false;
    }
    side.close();

    // Same volume by construction, so a rename: a link moves as a link.
    if (!MoveFileExW(Wide(src), Wide(target), 0)) {
        const DWORD code = GetLastError();
        QFile::remove(side.fileName());
        RemoveDirectoryW(Wide(slot));
        return SetError(error, src, code);
    }
    if (stored) {
        *stored = target;
    }
    return true;
}

bool restore(const QString& stored, QString* error)
{
    const QString side = SidecarOf(stored);
    QFile f(side);
    if (!f.open(QIODevice::ReadOnly)) {
        if (error) {
            *error = side + QStringLiteral(": ") + f.errorString();
        }
        return false;
    }
    const QString original = QJsonDocument::fromJson(f.readAll()).object().value(QStringLiteral("original")).toString();
    f.close();
    if (original.isEmpty()) {
        if (error) {
            *error = side + QStringLiteral(": no original path recorded");
        }
        return false;
    }
    QDir().mkpath(QFileInfo(original).absolutePath());
    if (!MoveFileExW(Wide(cleanPath(stored)), Wide(original), 0)) {
        return SetError(error, original, GetLastError());
    }
    QFile::remove(side);
    RemoveDirectoryW(Wide(QDir::toNativeSeparators(QFileInfo(stored).absolutePath())));
    return true;
}

std::vector<Entry> list(const QString& root)
{
    std::vector<Entry> out;
    const QDir bin(QDir(root).filePath(kFolder));
    for (const QFileInfo& side : bin.entryInfoList({QStringLiteral("*.json")}, QDir::Files | QDir::Hidden)) {
        QFile f(side.absoluteFilePath());
        if (!f.open(QIODevice::ReadOnly)) {
            continue;
        }
        const QJsonObject o = QJsonDocument::fromJson(f.readAll()).object();
        const QDir slot(bin.filePath(side.completeBaseName()));
        const QStringList names = slot.entryList(QDir::AllEntries | QDir::Hidden | QDir::System | QDir::NoDotAndDotDot);
        if (names.isEmpty()) {
            continue;
        }
        Entry e;
        e.stored = cleanPath(slot.filePath(names.first()));
        e.original = o.value(QStringLiteral("original")).toString();
        e.deleted = QDateTime::fromString(o.value(QStringLiteral("deleted")).toString(), Qt::ISODate);
        e.folder = o.value(QStringLiteral("folder")).toBool();
        out.push_back(e);
    }
    return out;
}

}  // namespace sexton::core::trash
