// SPDX-License-Identifier: GPL-3.0-or-later
#include "folder_views.h"

#include "com_util.h"

#include "app/worker.h"

#include <QCoreApplication>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QSettings>
#include <QTimer>

#include <algorithm>
#include <mutex>

namespace sexton::files {

namespace {

constexpr char kSettingsKey[] = "apps/files/folderViews";
constexpr int kSaveDelayMs = 1500;

// Saves can finish out of order on the pool; an older snapshot never
// overwrites a newer one.
std::mutex g_save_mutex;
quint64 g_saved_generation = 0;
quint64 g_next_generation = 0;

quint64 NextGeneration()
{
    std::lock_guard lock(g_save_mutex);
    return ++g_next_generation;
}

}  // namespace

FolderViews::FolderViews(QObject* parent) : QObject(parent)
{
    // A change made in the last moments before quitting is still written:
    // one small value, once, as the process ends.
    if (QCoreApplication* app = QCoreApplication::instance()) {
        connect(app, &QCoreApplication::aboutToQuit, this, [this] {
            if (save_pending_) {
                save_pending_ = false;
                saveNow();
            }
        });
    }
    sexton::RunAsync(this, []() { return Load(); }, [this](QHash<QString, View> loaded) {
        // Anything recorded before the read came in is newer than what was
        // stored.
        for (auto it = loaded.begin(); it != loaded.end(); ++it) {
            if (!views_.contains(it.key())) {
                views_.insert(it.key(), it.value());
            }
            clock_ = std::max(clock_, it.value().used);
        }
        ready_ = true;
        Q_EMIT readyChanged();
    });
}

FolderViews::~FolderViews() = default;

FolderViews* FolderViews::instance()
{
    static FolderViews* views = new FolderViews(nullptr);
    return views;
}

FolderViews* FolderViews::create(QQmlEngine*, QJSEngine*)
{
    FolderViews* views = instance();
    QJSEngine::setObjectOwnership(views, QJSEngine::CppOwnership);
    return views;
}

QString FolderViews::Key(const QString& folder)
{
    QString k = folder.trimmed();
    k.replace(u'/', u'\\');
    while (k.size() > 3 && k.endsWith(u'\\')) {
        k.chop(1);
    }
    return NameKey(k);
}

QVariantMap FolderViews::get(const QString& folder) const
{
    const auto it = views_.constFind(Key(folder));
    return it == views_.constEnd() ? QVariantMap() : it->values;
}

void FolderViews::put(const QString& folder, const QVariantMap& values)
{
    const QString key = Key(folder);
    if (key.isEmpty() || values.isEmpty()) {
        return;
    }
    View& v = views_[key];
    for (auto it = values.begin(); it != values.end(); ++it) {
        v.values.insert(it.key(), it.value());
    }
    v.used = ++clock_;
    while (views_.size() > kCap) {
        auto oldest = views_.begin();
        for (auto it = views_.begin(); it != views_.end(); ++it) {
            if (it->used < oldest->used) {
                oldest = it;
            }
        }
        views_.erase(oldest);
    }
    scheduleSave();
}

void FolderViews::scheduleSave()
{
    if (save_pending_) {
        return;
    }
    save_pending_ = true;
    QTimer::singleShot(kSaveDelayMs, this, [this] {
        save_pending_ = false;
        const QHash<QString, View> snapshot = views_;
        const quint64 generation = NextGeneration();
        sexton::RunAsync([snapshot, generation] { Save(snapshot, generation); });
    });
}

QHash<QString, FolderViews::View> FolderViews::Load()
{
    QHash<QString, View> out;
    const QSettings settings;
    const QByteArray json = settings.value(QLatin1String(kSettingsKey)).toString().toUtf8();
    const QJsonArray entries = QJsonDocument::fromJson(json).object().value(QLatin1String("views")).toArray();
    for (const QJsonValue& e : entries) {
        const QJsonObject o = e.toObject();
        const QString key = o.value(QLatin1String("k")).toString();
        if (key.isEmpty()) {
            continue;
        }
        View v;
        v.used = static_cast<qint64>(o.value(QLatin1String("u")).toDouble());
        v.values = o.value(QLatin1String("v")).toObject().toVariantMap();
        out.insert(key, std::move(v));
    }
    return out;
}

void FolderViews::Save(const QHash<QString, View>& views, quint64 generation)
{
    QJsonArray entries;
    for (auto it = views.begin(); it != views.end(); ++it) {
        entries.append(QJsonObject{
            {QStringLiteral("k"), it.key()},
            {QStringLiteral("u"), static_cast<double>(it->used)},
            {QStringLiteral("v"), QJsonObject::fromVariantMap(it->values)},
        });
    }
    const QString json = QString::fromUtf8(
        QJsonDocument(QJsonObject{{QStringLiteral("version"), 1}, {QStringLiteral("views"), entries}})
            .toJson(QJsonDocument::Compact));
    std::lock_guard lock(g_save_mutex);
    if (generation < g_saved_generation) {
        return;
    }
    g_saved_generation = generation;
    QSettings settings;
    settings.setValue(QLatin1String(kSettingsKey), json);
}

void FolderViews::reloadNow()
{
    views_ = Load();
    clock_ = 0;
    for (const View& v : views_) {
        clock_ = std::max(clock_, v.used);
    }
    ready_ = true;
}

void FolderViews::saveNow()
{
    Save(views_, NextGeneration());
}

}  // namespace sexton::files
