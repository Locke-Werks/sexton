// SPDX-License-Identifier: GPL-3.0-or-later
#include <windows.h>
#include <objbase.h>
#include <shlobj.h>
#include <thumbcache.h>

#include <QBuffer>
#include <QCache>
#include <QDir>
#include <QImageReader>
#include <QStandardPaths>
#include <QUrl>

#include <condition_variable>
#include <format>
#include <mutex>
#include <thread>

#include "bounded.h"
#include "sexton/inspector.h"

namespace sexton::inspector {

// ---------------------------------------------------------------- shell source

namespace {

class InProcessShell final : public ShellThumbnailSource {
public:
    Result<QImage> thumbnail(const std::wstring& path, int px, bool cacheOnly, const CancelToken& cancel) override {
        if (cancel.cancelled()) return std::unexpected(Error{ERROR_CANCELLED, "cancelled", false, true});
        // Workers initialise COM themselves; this keeps the source usable from
        // any thread that has not.
        HRESULT init = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
        struct Uninit {
            HRESULT hr;
            ~Uninit() {
                if (SUCCEEDED(hr)) CoUninitialize();
            }
        } uninit{init};

        IShellItem* item = nullptr;
        HRESULT hr = SHCreateItemFromParsingName(path.c_str(), nullptr, IID_PPV_ARGS(&item));
        if (FAILED(hr)) return std::unexpected(Error{static_cast<uint32_t>(hr), "shell: no item for path"});
        IThumbnailCache* cache = nullptr;
        hr = CoCreateInstance(CLSID_LocalThumbnailCache, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&cache));
        if (FAILED(hr)) {
            item->Release();
            return std::unexpected(Error{static_cast<uint32_t>(hr), "shell: thumbnail cache unavailable"});
        }
        ISharedBitmap* bmp = nullptr;
        WTS_FLAGS flags = cacheOnly ? WTS_INCACHEONLY : WTS_EXTRACT;
        hr = cache->GetThumbnail(item, static_cast<UINT>(px), flags, &bmp, nullptr, nullptr);
        cache->Release();
        item->Release();
        if (FAILED(hr) || !bmp)
            return std::unexpected(Error{static_cast<uint32_t>(hr),
                                         cacheOnly ? "shell: not in the thumbnail cache" : "shell: no thumbnail handler answered"});
        HBITMAP hb = nullptr;
        QImage img;
        if (SUCCEEDED(bmp->GetSharedBitmap(&hb)) && hb) img = QImage::fromHBITMAP(hb);
        bmp->Release();
        if (img.isNull()) return std::unexpected(Error{0, "shell: empty bitmap"});
        return img;
    }
};

}  // namespace

std::shared_ptr<ShellThumbnailSource> makeInProcessShellThumbnailSource() { return std::make_shared<InProcessShell>(); }

// ---------------------------------------------------------------- service

namespace {

QImage fit(const QImage& img, int px) {
    if (img.width() <= px && img.height() <= px) return img;
    return img.scaled(px, px, Qt::KeepAspectRatio, Qt::SmoothTransformation);
}

// Icon resources are bare DIBs; Qt's ICO reader wants the directory header.
QByteArray wrapIcoDib(const QByteArray& dib) {
    if (dib.size() < 40) return {};
    auto le32 = [&](int at) {
        return static_cast<int32_t>(static_cast<uint8_t>(dib[at]) | (static_cast<uint8_t>(dib[at + 1]) << 8) |
                                    (static_cast<uint8_t>(dib[at + 2]) << 16) | (static_cast<uint8_t>(dib[at + 3]) << 24));
    };
    int w = le32(4), h = le32(8) / 2;
    uint16_t bpp = static_cast<uint16_t>(static_cast<uint8_t>(dib[14]) | (static_cast<uint8_t>(dib[15]) << 8));
    QByteArray ico(22, '\0');
    ico[2] = 1;
    ico[4] = 1;
    ico[6] = static_cast<char>(w >= 256 ? 0 : w);
    ico[7] = static_cast<char>(h >= 256 ? 0 : h);
    ico[10] = 1;
    ico[12] = static_cast<char>(bpp & 0xff);
    ico[13] = static_cast<char>(bpp >> 8);
    uint32_t size = static_cast<uint32_t>(dib.size());
    for (int i = 0; i < 4; ++i) ico[14 + i] = static_cast<char>((size >> (8 * i)) & 0xff);
    ico[18] = 22;
    return ico + dib;
}

QImage decode(const QByteArray& bytes, int px, const char* fmt = nullptr) {
    QBuffer buf;
    buf.setData(bytes);
    buf.open(QIODevice::ReadOnly);
    QImageReader rd(&buf, fmt);
    rd.setAutoTransform(true);
    QSize s = rd.size();
    if (s.isValid() && (s.width() > px || s.height() > px)) rd.setScaledSize(s.scaled(px, px, Qt::KeepAspectRatio));
    return fit(rd.read(), px);
}

Result<QByteArray> readRange(FileReader& r, uint64_t off, uint64_t len) {
    QByteArray b(static_cast<qsizetype>(len), Qt::Uninitialized);
    auto got = r.read(off, {reinterpret_cast<uint8_t*>(b.data()), static_cast<size_t>(len)});
    if (!got) return std::unexpected(got.error());
    b.resize(static_cast<qsizetype>(*got));
    return b;
}

struct Job {
    QString path;
    int px = 256;
    bool visible = true;
    uint64_t seq = 0;
    CancelToken token;
    ThumbnailService::Callback cb;
};

}  // namespace

struct ThumbnailService::Impl {
    std::shared_ptr<ShellThumbnailSource> shell;
    QString dir;
    InspectOptions opt;
    std::mutex m;
    std::condition_variable cv;
    std::vector<Job> queue;
    std::vector<std::pair<QString, CancelToken>> running;
    std::vector<std::thread> workers;
    bool stop = false;
    uint64_t seq = 0;
    std::mutex memLock;
    QCache<QString, QImage> mem{64 * 1024 * 1024};  // cost = bytes

    void work() {
        HRESULT co = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
        for (;;) {
            Job job;
            {
                std::unique_lock lk(m);
                cv.wait(lk, [&] { return stop || !queue.empty(); });
                if (stop) break;
                auto best = queue.begin();
                for (auto it = queue.begin(); it != queue.end(); ++it)
                    if (std::tie(it->visible, it->seq) > std::tie(best->visible, best->seq)) best = it;
                job = std::move(*best);
                queue.erase(best);
                running.emplace_back(job.path, job.token);
            }
            Result<Thumb> r = job.token.cancelled() ? Result<Thumb>(std::unexpected(Error{ERROR_CANCELLED, "cancelled", false, true}))
                                                    : make(job);
            {
                std::lock_guard lk(m);
                for (auto it = running.begin(); it != running.end(); ++it)
                    if (it->second.event() == job.token.event()) {
                        running.erase(it);
                        break;
                    }
            }
            if (job.cb) job.cb(std::move(r));
        }
        if (SUCCEEDED(co)) CoUninitialize();
    }

    Result<Thumb> make(const Job& job) {
        const std::wstring path = job.path.toStdWString();
        auto facts = diskFacts(path, opt.reader.timeoutMs, false);
        if (!facts) return std::unexpected(facts.error());
        QString key;
        if (facts->fileId.valid()) {
            std::string id;
            for (auto b : facts->fileId.id) id += std::format("{:02x}", b);
            key = QString::fromStdString(std::format("{:016x}-{}-{:x}-{:x}-{}", facts->fileId.volumeSerial, id,
                                                      facts->size, facts->modified, job.px));
        }
        const QString file = key.isEmpty() ? QString() : dir + QLatin1Char('/') + key + QStringLiteral(".png");
        if (!key.isEmpty()) {
            {
                std::lock_guard lk(memLock);
                if (auto* hit = mem.object(key)) return Thumb{*hit, ThumbSource::Cache};
            }
            QImage disk;
            if (disk.load(file, "PNG")) return remember(key, file, Thumb{disk, ThumbSource::Cache}, false);
        }
        if (facts->cloud) {
            // Never download to make a thumbnail: only what the shell already has.
            if (!shell) return std::unexpected(Error{0, "cloud file: no cached thumbnail"});
            auto s = shell->thumbnail(path, job.px, true, job.token);
            if (!s) return std::unexpected(s.error());
            return remember(key, file, Thumb{fit(*s, job.px), ThumbSource::Shell}, true);
        }

        InspectOptions io = opt;
        io.collectDiskFacts = false;
        auto rep = inspect(path, io, job.token);
        if (job.token.cancelled()) return std::unexpected(Error{ERROR_CANCELLED, "cancelled", false, true});
        if (rep && (*rep)->preview && (*rep)->preview->size <= (32u << 20) && !(*rep)->readError) {
            auto reader = FileReader::open(path, opt.reader, job.token, opt.faults);
            if (reader) {
                auto bytes = readRange(**reader, (*rep)->preview->offset, (*rep)->preview->size);
                if (bytes) {
                    QImage img = (*rep)->previewFormat == "ico-dib" ? decode(wrapIcoDib(*bytes), job.px, "ICO")
                                                                    : decode(*bytes, job.px);
                    if (!img.isNull()) return remember(key, file, Thumb{img, ThumbSource::Embedded}, true);
                } else if (bytes.error().timedOut || bytes.error().cancelled) {
                    return std::unexpected(bytes.error());
                }
            }
        }
        if (rep && (*rep)->readError) return std::unexpected(*(*rep)->readError);
        const bool raw = rep && (*rep)->analysis.tags.count("image.raw") && (*rep)->analysis.tags.at("image.raw") == "1";
        if (rep && (*rep)->kindKey == "image" && !raw && facts->size <= (64u << 20)) {
            auto reader = FileReader::open(path, opt.reader, job.token, opt.faults);
            if (!reader) return std::unexpected(reader.error());
            auto bytes = readRange(**reader, 0, facts->size);
            if (!bytes) return std::unexpected(bytes.error());
            QImage img = decode(*bytes, job.px);
            if (!img.isNull()) return remember(key, file, Thumb{img, ThumbSource::Decoded}, true);
        }
        if (!shell) return std::unexpected(Error{0, "no thumbnail"});
        auto s = shell->thumbnail(path, job.px, false, job.token);
        if (!s) return std::unexpected(s.error());
        return remember(key, file, Thumb{fit(*s, job.px), ThumbSource::Shell}, true);
    }

    Result<Thumb> remember(const QString& key, const QString& file, Thumb t, bool toDisk) {
        if (key.isEmpty()) return t;
        {
            std::lock_guard lk(memLock);
            mem.insert(key, new QImage(t.image), static_cast<qsizetype>(t.image.sizeInBytes()));
        }
        if (toDisk) {
            QDir().mkpath(dir);
            // Written under a temporary name then renamed, so a reader never
            // sees half a file.
            const QString tmp = file + QStringLiteral(".tmp");
            if (t.image.save(tmp, "PNG")) {
                QFile::remove(file);
                QFile::rename(tmp, file);
            }
        }
        return t;
    }
};

ThumbnailService::ThumbnailService(std::shared_ptr<ShellThumbnailSource> shell, QString cacheDir, int threads,
                                   QObject* parent)
    : QObject(parent), d(std::make_unique<Impl>()) {
    d->shell = std::move(shell);
    if (cacheDir.isEmpty()) {
        wchar_t* local = nullptr;
        if (SUCCEEDED(SHGetKnownFolderPath(FOLDERID_LocalAppData, 0, nullptr, &local)))
            cacheDir = QString::fromWCharArray(local) + QStringLiteral("/Sexton/thumbs");
        CoTaskMemFree(local);
    }
    d->dir = QDir::cleanPath(cacheDir);
    d->opt.reader.timeoutMs = 8000;
    for (int i = 0; i < std::max(1, threads); ++i) d->workers.emplace_back([this] { d->work(); });
}

ThumbnailService::~ThumbnailService() {
    std::vector<Job> left;
    {
        std::lock_guard lk(d->m);
        d->stop = true;
        left.swap(d->queue);
        for (auto& r : d->running) r.second.cancel();
    }
    d->cv.notify_all();
    for (auto& j : left)
        if (j.cb) j.cb(std::unexpected(Error{ERROR_CANCELLED, "cancelled", false, true}));
    for (auto& t : d->workers) t.join();
}

CancelToken ThumbnailService::request(const QString& path, int px, bool visible, Callback cb) {
    Job j;
    j.path = path;
    j.px = px > 0 ? px : 256;
    j.visible = visible;
    j.cb = std::move(cb);
    CancelToken t = j.token;
    {
        std::lock_guard lk(d->m);
        j.seq = ++d->seq;
        d->queue.push_back(std::move(j));
    }
    d->cv.notify_one();
    return t;
}

void ThumbnailService::setVisiblePaths(const QStringList& paths) {
    QSet<QString> keep(paths.begin(), paths.end());
    std::vector<Job> dropped;
    {
        std::lock_guard lk(d->m);
        for (auto it = d->queue.begin(); it != d->queue.end();) {
            if (keep.contains(it->path)) {
                it->visible = true;
                ++it;
            } else {
                dropped.push_back(std::move(*it));
                it = d->queue.erase(it);
            }
        }
        for (auto& r : d->running)
            if (!keep.contains(r.first)) r.second.cancel();
    }
    for (auto& j : dropped)
        if (j.cb) j.cb(std::unexpected(Error{ERROR_CANCELLED, "cancelled", false, true}));
}

void ThumbnailService::setInspectOptions(const InspectOptions& o) {
    std::lock_guard lk(d->m);
    d->opt = o;
}

QString ThumbnailService::cacheDir() const { return d->dir; }

// ---------------------------------------------------------------- provider

namespace {

class ThumbResponse final : public QQuickImageResponse {
public:
    struct Link {
        std::mutex m;
        ThumbResponse* r = nullptr;
    };
    ThumbResponse() : link(std::make_shared<Link>()) { link->r = this; }
    ~ThumbResponse() override {
        std::lock_guard lk(link->m);
        link->r = nullptr;
        token.cancel();
    }
    QQuickTextureFactory* textureFactory() const override { return QQuickTextureFactory::textureFactoryForImage(image); }
    QString errorString() const override { return error; }
    void cancel() override { token.cancel(); }

    std::shared_ptr<Link> link;
    CancelToken token;
    QImage image;
    QString error;
};

}  // namespace

ThumbImageProvider::ThumbImageProvider(ThumbnailService* service) : service_(service) {}

QQuickImageResponse* ThumbImageProvider::requestImageResponse(const QString& id, const QSize& requestedSize) {
    auto* resp = new ThumbResponse();
    const QString path = QUrl::fromPercentEncoding(id.toUtf8());
    const int px = std::max(requestedSize.width(), requestedSize.height()) > 0
                       ? std::max(requestedSize.width(), requestedSize.height())
                       : 256;
    if (!service_) {
        resp->error = QStringLiteral("thumbnails unavailable");
        QMetaObject::invokeMethod(resp, &QQuickImageResponse::finished, Qt::QueuedConnection);
        return resp;
    }
    std::weak_ptr<ThumbResponse::Link> link = resp->link;
    resp->token = service_->request(path, px, true, [link](Result<Thumb> r) {
        auto l = link.lock();
        if (!l) return;
        std::lock_guard lk(l->m);
        if (!l->r) return;
        if (r) l->r->image = std::move(r->image);
        else l->r->error = QString::fromStdString(r.error().message);
        Q_EMIT l->r->finished();
    });
    return resp;
}

}  // namespace sexton::inspector
