// SPDX-License-Identifier: GPL-3.0-or-later
#include "sexton/collections.h"

#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QSaveFile>
#include <QStandardPaths>

namespace sexton::collections {

QString dataFilePath(const QString &fileName)
{
    // GenericDataLocation is %LOCALAPPDATA% on Windows; AppLocalData would
    // add the organisation/app name Qt happens to be configured with.
    QString base = qEnvironmentVariable("LOCALAPPDATA");
    if (base.isEmpty())
        base = QStandardPaths::writableLocation(QStandardPaths::GenericDataLocation);
    const QString dir = base + QStringLiteral("/Sexton");
    QDir().mkpath(dir);
    return QDir::toNativeSeparators(dir + QLatin1Char('/') + fileName);
}

Shelf::Shelf(QString storePath) : m_store(std::move(storePath)) {}

bool Shelf::load()
{
    m_entries.clear();
    QFile f(m_store);
    if (!f.exists())
        return true;
    if (!f.open(QIODevice::ReadOnly))
        return false;
    const auto doc = QJsonDocument::fromJson(f.readAll());
    if (!doc.isObject())
        return false;
    for (const auto &v : doc.object().value(QStringLiteral("items")).toArray()) {
        const auto o = v.toObject();
        ShelfEntry e;
        e.path = o.value(QStringLiteral("path")).toString();
        if (e.path.isEmpty())
            continue;
        e.added = QDateTime::fromString(o.value(QStringLiteral("added")).toString(), Qt::ISODate);
        e.isDir = o.value(QStringLiteral("dir")).toBool();
        m_entries.push_back(std::move(e));
    }
    refresh();
    return true;
}

bool Shelf::save() const
{
    QJsonArray items;
    for (const auto &e : m_entries) {
        items.append(QJsonObject{
            {QStringLiteral("path"), e.path},
            {QStringLiteral("added"), e.added.toUTC().toString(Qt::ISODate)},
            {QStringLiteral("dir"), e.isDir},
        });
    }
    QSaveFile f(m_store);
    if (!f.open(QIODevice::WriteOnly))
        return false;
    f.write(QJsonDocument(QJsonObject{{QStringLiteral("version"), 1}, {QStringLiteral("items"), items}})
                .toJson(QJsonDocument::Indented));
    return f.commit();
}

int Shelf::add(const QStringList &paths)
{
    int added = 0;
    for (const auto &raw : paths) {
        const QString p = QDir::toNativeSeparators(QFileInfo(raw).absoluteFilePath());
        const bool dup = std::any_of(m_entries.begin(), m_entries.end(), [&](const ShelfEntry &e) {
            return e.path.compare(p, Qt::CaseInsensitive) == 0;
        });
        if (dup || p.isEmpty())
            continue;
        const QFileInfo fi(p);
        m_entries.push_back({p, QDateTime::currentDateTimeUtc(), fi.isDir(), !fi.exists()});
        ++added;
    }
    return added;
}

bool Shelf::remove(const QString &path)
{
    const auto n = std::erase_if(m_entries, [&](const ShelfEntry &e) {
        return e.path.compare(path, Qt::CaseInsensitive) == 0;
    });
    return n > 0;
}

void Shelf::removeMissing() { std::erase_if(m_entries, [](const ShelfEntry &e) { return e.missing; }); }
void Shelf::clear() { m_entries.clear(); }

void Shelf::refresh()
{
    for (auto &e : m_entries) {
        const QFileInfo fi(e.path);
        e.missing = !fi.exists();
        if (!e.missing)
            e.isDir = fi.isDir();
    }
}

QStringList Shelf::presentPaths() const
{
    QStringList out;
    for (const auto &e : m_entries)
        if (!e.missing)
            out << e.path;
    return out;
}

} // namespace sexton::collections
