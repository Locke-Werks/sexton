// SPDX-License-Identifier: GPL-3.0-or-later
#include "image_provider.h"

#include "com_util.h"
#include "image_ids.h"
#include "shell_host_client.h"

#include <QHash>
#include <QQmlEngine>

#include <windows.h>

#include <shellapi.h>
#include <shlobj.h>

#include <algorithm>
#include <cstring>
#include <deque>
#include <memory>
#include <mutex>

namespace sexton::files {

namespace {

constexpr int kDefaultSize = 32;
constexpr int kMaxIcon = 256;
constexpr int kMaxThumb = 1024;
constexpr DWORD kImageTimeoutMs = 15000;
constexpr std::size_t kMaxCached = 512;

std::mutex g_cache_mutex;
QHash<QString, QImage> g_cache;
std::deque<QString> g_cache_order;

SHSTOCKICONID StockId(const QString& fallback)
{
    if (fallback == u"folder" || fallback == u"home" || fallback == u"library" || fallback == u"cloud") {
        return SIID_FOLDER;
    }
    if (fallback == u"drive") {
        return SIID_DRIVEFIXED;
    }
    if (fallback == u"network") {
        return SIID_MYNETWORK;
    }
    if (fallback == u"recyclebin") {
        return SIID_RECYCLER;
    }
    if (fallback == u"computer") {
        return SIID_DESKTOPPC;
    }
    return SIID_DOCNOASSOC;
}

// Delivered from the shell host's I/O thread. The engine may delete the
// response at any moment (the delegate scrolled away), so the thread that
// answers goes through `state`, which the destructor detaches under the
// same lock.
class Response : public QQuickImageResponse {
public:
    struct State {
        std::mutex mutex;
        Response* response = nullptr;
    };

    Response() : state_(std::make_shared<State>()) { state_->response = this; }
    ~Response() override
    {
        std::lock_guard lock(state_->mutex);
        state_->response = nullptr;
    }

    QQuickTextureFactory* textureFactory() const override
    {
        return QQuickTextureFactory::textureFactoryForImage(image_);
    }

    static void deliver(const std::shared_ptr<State>& state, const QImage& image)
    {
        std::lock_guard lock(state->mutex);
        if (Response* r = state->response) {
            r->image_ = image;
            // Queued to the response's own thread: the engine connects to
            // finished only after requestImageResponse returns, and an
            // answer can be ready before that (a cached or stock icon, a
            // helper that is known to be down). Dropped if the engine
            // deletes the response first.
            QMetaObject::invokeMethod(r, [r]() { Q_EMIT r->finished(); }, Qt::QueuedConnection);
        }
    }

    [[nodiscard]] std::shared_ptr<State> state() const { return state_; }

private:
    std::shared_ptr<State> state_;
    QImage image_;
};

}  // namespace

QImage ImageFromPixels(const wire::Pixels& pixels)
{
    if (!pixels.valid()) {
        return {};
    }
    QImage image(static_cast<int>(pixels.width), static_cast<int>(pixels.height), QImage::Format_ARGB32_Premultiplied);
    const std::size_t row = std::size_t{pixels.width} * 4;
    for (std::uint32_t y = 0; y < pixels.height; ++y) {
        std::memcpy(image.scanLine(static_cast<int>(y)), pixels.bgra.data() + row * y, row);
    }
    return image;
}

QImage StockIcon(const QString& fallback, int size)
{
    const QString key = QStringLiteral("stock/%1/%2").arg(fallback).arg(size);
    {
        std::lock_guard lock(g_cache_mutex);
        const auto it = g_cache.constFind(key);
        if (it != g_cache.constEnd()) {
            return *it;
        }
    }
    QImage image;
    SHSTOCKICONINFO info{};
    info.cbSize = sizeof(info);
    // shell32 and imageres only: no handler of anyone else's runs here.
    if (SUCCEEDED(SHGetStockIconInfo(StockId(fallback), SHGSI_ICONLOCATION, &info))) {
        HICON icon = nullptr;
        if (SHDefExtractIconW(info.szPath, info.iIcon, 0, &icon, nullptr, static_cast<UINT>(size)) == S_OK && icon) {
            image = QImage::fromHICON(icon);
            DestroyIcon(icon);
        }
    }
    if (image.isNull()) {
        image = QImage(size, size, QImage::Format_ARGB32_Premultiplied);
        image.fill(Qt::transparent);
    }
    CacheImage(key, image);
    return image;
}

void CacheImage(const QString& key, const QImage& image)
{
    std::lock_guard lock(g_cache_mutex);
    if (!g_cache.contains(key)) {
        g_cache_order.push_back(key);
    }
    g_cache.insert(key, image);
    while (g_cache_order.size() > kMaxCached) {
        g_cache.remove(g_cache_order.front());
        g_cache_order.pop_front();
    }
}

QImage CachedImage(const QString& key)
{
    std::lock_guard lock(g_cache_mutex);
    return g_cache.value(key);
}

FilesImageProvider::FilesImageProvider(ShellHostClient* client)
    : client_(client ? client : &ShellHostClient::instance())
{
}

QQuickImageResponse* FilesImageProvider::requestImageResponse(const QString& id, const QSize& requested)
{
    auto* response = new Response();
    const std::shared_ptr<Response::State> state = response->state();
    int size = std::max(requested.width(), requested.height());
    if (size <= 0) {
        size = kDefaultSize;
    }

    const QString kind = id.section(u'/', 0, 0);
    if (kind == u"cache") {
        const QImage image = CachedImage(id.section(u'/', 1));
        Response::deliver(state, image.isNull() ? StockIcon(QStringLiteral("file"), size) : image);
        return response;
    }
    if (kind == u"stock") {
        Response::deliver(state, StockIcon(id.section(u'/', 1, 1), std::clamp(size, 16, kMaxIcon)));
        return response;
    }

    wire::ImageRequest request;
    QString fallback = QStringLiteral("file");
    if (kind == u"type") {
        const QString type = id.section(u'/', 1);
        request.path = type.toStdWString();
        request.flags = wire::kImageTypeIcon | wire::kImageIconOnly;
        fallback = type == u"folder" ? QStringLiteral("folder") : QStringLiteral("file");
        size = std::clamp(size, 16, kMaxIcon);
    } else if (kind == u"item" || kind == u"thumb") {
        fallback = id.section(u'/', 1, 1);
        request.path = DecodeId(id.section(u'/', 2)).toStdWString();
        request.flags = kind == u"item" ? wire::kImageIconOnly : 0u;
        size = std::clamp(size, 16, kind == u"item" ? kMaxIcon : kMaxThumb);
    }
    if (request.path.empty()) {
        Response::deliver(state, StockIcon(fallback, std::clamp(size, 16, kMaxIcon)));
        return response;
    }
    request.size = static_cast<std::uint32_t>(size);
    wire::Writer w;
    request.write(w);
    const int stock_size = std::clamp(size, 16, kMaxIcon);
    client_->request(
        wire::Op::Image, w.take(),
        [state, fallback, stock_size](const wire::Reply& reply) {
            QImage image;
            if (reply.ok()) {
                wire::ImageReply body;
                wire::Reader reader(reply.payload);
                if (body.read(reader)) {
                    image = ImageFromPixels(body.pixels);
                }
            }
            Response::deliver(state, image.isNull() ? StockIcon(fallback, stock_size) : image);
        },
        kImageTimeoutMs);
    return response;
}

void InstallImageProvider(QQmlEngine* engine)
{
    if (engine && !engine->imageProvider(QString::fromLatin1(ids::kProvider))) {
        engine->addImageProvider(QString::fromLatin1(ids::kProvider), new FilesImageProvider());
    }
}

}  // namespace sexton::files
