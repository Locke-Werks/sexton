// SPDX-License-Identifier: GPL-3.0-or-later
#include <windows.h>

#include "../../../tests/crt_quiet.h"

#include <QDir>
#include <QElapsedTimer>
#include <QFile>
#include <QGuiApplication>
#include <QQmlComponent>
#include <QQmlEngine>
#include <QRandomGenerator>
#include <QSignalSpy>
#include <QSqlDatabase>
#include <QSqlQuery>
#include <QTemporaryDir>
#include <QTest>

#include <future>
#include <thread>

#include "fixtures.h"
#include "sexton/inspector.h"
#include "strata/bytesource.hpp"

using namespace sexton::inspector;
using fixtures::Bytes;

namespace {

const strata::Node* child(const strata::Node& n, std::string_view name) {
    for (const auto& c : n.children)
        if (c->name == name) return c.get();
    return nullptr;
}

const strata::Field* field(const strata::Node& n, std::string_view name) { return n.findField(name); }

Bytes randomBytes(size_t n) {
    Bytes b(n);
    auto* g = QRandomGenerator::global();
    for (auto& c : b) c = static_cast<uint8_t>(g->generate());
    return b;
}

class HangAfter final : public IoFaultInjector {
public:
    HangAfter(uint64_t from, Fault f) : from_(from), f_(f) {}
    Fault before(uint64_t off, uint32_t) override { return off >= from_ ? f_ : Fault::None; }
private:
    uint64_t from_;
    Fault f_;
};

Result<Thumb> waitThumb(ThumbnailService& s, const QString& path, int px) {
    std::promise<Result<Thumb>> p;
    auto f = p.get_future();
    s.request(path, px, true, [&p](Result<Thumb> r) { p.set_value(std::move(r)); });
    if (f.wait_for(std::chrono::seconds(20)) != std::future_status::ready)
        return std::unexpected(Error{0, "test: no callback"});
    return f.get();
}

}  // namespace

class TestInspector : public QObject {
    Q_OBJECT

    QTemporaryDir tmp;

    QString write(const QString& name, const Bytes& b) {
        QString p = tmp.filePath(name);
        QFile f(p);
        if (!f.open(QIODevice::WriteOnly)) return {};
        f.write(reinterpret_cast<const char*>(b.data()), static_cast<qint64>(b.size()));
        return QDir::toNativeSeparators(p);
    }

private Q_SLOTS:
    // ------------------------------------------------ parsers
    void pe() {
        auto png = fixtures::encode(fixtures::solid(16, 16, Qt::blue), "PNG");
        auto r = inspectBytes(fixtures::pe(png));
        QCOMPARE(r->analysis.format, std::string("pe"));
        QVERIFY(r->parsed);
        QCOMPARE(r->kindKey, std::string("program"));
        auto& root = *r->analysis.root;
        QVERIFY(child(root, ".text"));
        QVERIFY(child(root, ".rsrc"));
        QVERIFY(child(root, "overlay"));
        QVERIFY(r->analysis.formatDetail.find("x64") != std::string::npos);
        QVERIFY(r->preview);
        QCOMPARE(r->previewFormat, std::string("png"));
        QCOMPARE(r->preview->size, png.size());
    }

    void zip() {
        auto r = inspectBytes(fixtures::zipDocx());
        QCOMPARE(r->analysis.format, std::string("zip"));
        QCOMPARE(r->analysis.tags.at("zip.family"), std::string("docx"));
        QCOMPARE(r->kindKey, std::string("docs"));
        QVERIFY(child(*r->analysis.root, "word/document.xml"));
        QVERIFY(child(*r->analysis.root, "central directory"));
        QVERIFY(child(*r->analysis.root, "end of central directory"));
    }

    void pdf() {
        auto r = inspectBytes(fixtures::pdf());
        QCOMPARE(r->analysis.format, std::string("pdf"));
        auto& root = *r->analysis.root;
        const auto* objs = field(root, "objects");
        QVERIFY(objs);
        QCOMPARE(objs->display, std::string("3"));
        QCOMPARE(field(root, "pages")->display, std::string("1"));
        QVERIFY(child(root, "xref"));
        QVERIFY(child(root, "trailer"));
        QCOMPARE(child(root, "1 0")->label, std::string("Catalog"));
    }

    void jpegExifThumbnail() {
        auto main = fixtures::encode(fixtures::solid(64, 48, Qt::green), "JPEG");
        auto thumb = fixtures::encode(fixtures::solid(16, 12, Qt::red), "JPEG");
        auto r = inspectBytes(fixtures::jpegWithExif(main, thumb));
        QCOMPARE(r->analysis.format, std::string("jpeg"));
        auto& root = *r->analysis.root;
        QVERIFY(child(root, "app1"));
        QVERIFY(child(root, "scan data"));
        QVERIFY(child(root, "eoi"));
        QVERIFY(r->preview);
        QCOMPARE(r->previewFormat, std::string("jpeg"));
        QCOMPARE(r->preview->size, thumb.size());
        const auto* sof = child(root, "sof0 baseline");
        QVERIFY(sof);
        QCOMPARE(field(*sof, "width")->display, std::string("64"));
    }

    void png() {
        auto r = inspectBytes(fixtures::encode(fixtures::solid(33, 7, Qt::white), "PNG"));
        QCOMPARE(r->analysis.format, std::string("png"));
        const auto* ihdr = child(*r->analysis.root, "IHDR");
        QVERIFY(ihdr);
        QCOMPARE(field(*ihdr, "width")->display, std::string("33"));
        QVERIFY(child(*r->analysis.root, "IEND"));
    }

    void dngPreview() {
        auto prev = fixtures::encode(fixtures::solid(32, 32, Qt::yellow), "JPEG");
        auto r = inspectBytes(fixtures::dngWithPreview(prev, true, "Canon"));
        QCOMPARE(r->analysis.format, std::string("tiff"));
        QVERIFY(r->analysis.formatDetail.starts_with("dng"));
        QVERIFY(r->preview);
        QCOMPARE(r->preview->size, prev.size());
        QCOMPARE(r->analysis.tags.at("image.raw"), std::string("1"));
    }

    void nefByMake() {
        auto prev = fixtures::encode(fixtures::solid(8, 8, Qt::gray), "JPEG");
        auto r = inspectBytes(fixtures::dngWithPreview(prev, false, "NIKON CORPORATION"));
        QVERIFY(r->analysis.formatDetail.starts_with("nef"));
    }

    void sqlite() {
        const QString path = tmp.filePath("t.db");
        {
            auto db = QSqlDatabase::addDatabase("QSQLITE", "fixture");
            db.setDatabaseName(path);
            QVERIFY(db.open());
            QSqlQuery q(db);
            QVERIFY(q.exec("create table songs(id integer primary key, title text)"));
            QVERIFY(q.exec("create index songs_title on songs(title)"));
            QVERIFY(q.exec("insert into songs(title) values ('a'), ('b')"));
            db.close();
        }
        QSqlDatabase::removeDatabase("fixture");
        auto r = inspect(QDir::toNativeSeparators(path).toStdWString());
        QVERIFY(r);
        auto& rep = **r;
        QCOMPARE(rep.analysis.format, std::string("sqlite"));
        auto& root = *rep.analysis.root;
        const auto* p1 = child(root, "page 1 (schema)");
        QVERIFY(p1);
        QCOMPARE(field(*p1, "table")->display, std::string("songs"));
        const auto* pages = child(root, "pages");
        QVERIFY(pages);
        QVERIFY(child(*pages, "table songs"));
        QVERIFY(child(*pages, "index songs_title"));
    }

    void gguf() {
        auto r = inspectBytes(fixtures::gguf());
        QCOMPARE(r->analysis.format, std::string("gguf"));
        QVERIFY(r->analysis.formatDetail.find("llama") != std::string::npos);
        const auto* data = child(*r->analysis.root, "tensor data");
        QVERIFY(data);
        const auto* t = child(*data, "tok.weight");
        QVERIFY(t);
        QCOMPARE(field(*t, "shape")->display, std::string("4 x 4"));
    }

    void unknownFallback() {
        auto r = inspectBytes(randomBytes(300 * 1024));
        QVERIFY(!r->parsed);
        QCOMPARE(r->analysis.format, std::string("unknown"));
        QVERIFY(r->entropy > 7.5);
        QVERIFY(r->analysis.root->children.size() >= 8);
        QCOMPARE(r->head.size(), size_t{256});

        Bytes gz(64 * 1024, 0);
        gz[0] = 0x1f;
        gz[1] = 0x8b;
        auto g = inspectBytes(gz);
        QCOMPARE(g->signature, std::string("gzip"));
        QCOMPARE(g->kindKey, std::string("archive"));
        QVERIFY(g->entropy < 1.0);
        QVERIFY(child(*g->analysis.root, "signature"));
    }

    void hostileInputsDoNotCrash() {
        // Truncations and garbage after real headers: every parser must return.
        std::vector<Bytes> seeds = {fixtures::pe(fixtures::encode(fixtures::solid(4, 4, Qt::red), "PNG")),
                                    fixtures::zipDocx(), fixtures::pdf(), fixtures::gguf(),
                                    fixtures::dngWithPreview(fixtures::encode(fixtures::solid(4, 4, Qt::red), "JPEG"), true, "x")};
        for (const auto& s : seeds) {
            for (size_t cut = 1; cut < s.size(); cut += std::max<size_t>(1, s.size() / 40)) {
                Bytes b(s.begin(), s.begin() + static_cast<std::ptrdiff_t>(cut));
                inspectBytes(b);
                Bytes c = s;
                for (size_t i = cut; i < c.size() && i < cut + 8; ++i) c[i] ^= 0xa5;
                inspectBytes(c);
            }
        }
    }

    // ------------------------------------------------ reader
    void readerMatchesFileAndAllowsDelete() {
        auto data = randomBytes(1 << 20);
        QString p = write("r.bin", data);
        ReaderOptions o;
        o.pageSize = 4096;
        o.maxPages = 4;
        auto r = FileReader::open(p.toStdWString(), o);
        QVERIFY(r);
        Bytes out(70000);
        for (uint64_t off : {0ull, 4095ull, 500000ull, 1048000ull}) {
            auto n = (*r)->read(off, out);
            QVERIFY(n);
            size_t expect = std::min<size_t>(out.size(), data.size() - off);
            QCOMPARE(*n, expect);
            QVERIFY(std::memcmp(out.data(), data.data() + off, expect) == 0);
        }
        // FILE_SHARE_DELETE: the open reader must not block a delete.
        QVERIFY(DeleteFileW(p.toStdWString().c_str()));
    }

    void readerTimeoutPoisons() {
        QString p = write("t.bin", randomBytes(512 * 1024));
        ReaderOptions o;
        o.timeoutMs = 300;
        auto r = FileReader::open(p.toStdWString(), o, {},
                                  std::make_shared<HangAfter>(128 * 1024, IoFaultInjector::Fault::Hang));
        QVERIFY(r);
        Bytes out(4096);
        QVERIFY((*r)->read(0, out));
        QElapsedTimer t;
        t.start();
        auto bad = (*r)->read(256 * 1024, out);
        QVERIFY(!bad);
        QVERIFY(bad.error().timedOut);
        QVERIFY(t.elapsed() < 3000);
        t.restart();
        auto again = (*r)->read(0, out);  // cached page or not, the reader is poisoned
        QVERIFY(!again);
        QVERIFY(t.elapsed() < 100);
    }

    void readerCancelWakesWait() {
        QString p = write("c.bin", randomBytes(64 * 1024));
        ReaderOptions o;
        o.timeoutMs = 30000;
        CancelToken tok;
        auto r = FileReader::open(p.toStdWString(), o, tok, std::make_shared<HangAfter>(0, IoFaultInjector::Fault::Hang));
        QVERIFY(r);
        std::thread([tok] {
            Sleep(150);
            tok.cancel();
        }).detach();
        QElapsedTimer t;
        t.start();
        Bytes out(16);
        auto res = (*r)->read(0, out);
        QVERIFY(!res);
        QVERIFY(res.error().cancelled);
        QVERIFY(t.elapsed() < 3000);
    }

    void readerFailureIsValue() {
        QString p = write("f.bin", randomBytes(64 * 1024));
        auto r = FileReader::open(p.toStdWString(), {}, {}, std::make_shared<HangAfter>(0, IoFaultInjector::Fault::Fail));
        QVERIFY(r);
        Bytes out(16);
        auto res = (*r)->read(0, out);
        QVERIFY(!res);
        QCOMPARE(res.error().code, uint32_t{ERROR_NETNAME_DELETED});
    }

    void openMissingIsValue() {
        auto r = FileReader::open(L"Z:\\definitely\\not\\here.bin");
        QVERIFY(!r);
        QVERIFY(r.error().code != 0 || r.error().timedOut);
    }

    void inspectSurvivesHang() {
        QString p = write("h.bin", randomBytes(4 << 20));
        InspectOptions o;
        o.reader.timeoutMs = 300;
        o.faults = std::make_shared<HangAfter>(1 << 20, IoFaultInjector::Fault::Hang);
        auto r = inspect(p.toStdWString(), o);
        QVERIFY(r);
        QVERIFY((*r)->readError);
        QVERIFY((*r)->readError->timedOut);
        QVERIFY((*r)->analysis.root);
    }

    void diskFactsLocal() {
        QString p = write("z.bin", randomBytes(100));
        std::wstring w = p.toStdWString();
        HANDLE h = CreateFileW((w + L":Zone.Identifier").c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, 0, nullptr);
        QVERIFY(h != INVALID_HANDLE_VALUE);
        const char zone[] = "[ZoneTransfer]\r\nZoneId=3\r\nHostUrl=https://example.com/f.bin\r\n";
        DWORD wrote = 0;
        WriteFile(h, zone, sizeof zone - 1, &wrote, nullptr);
        CloseHandle(h);
        QString link = tmp.filePath("z-link.bin");
        QVERIFY(CreateHardLinkW(QDir::toNativeSeparators(link).toStdWString().c_str(), w.c_str(), nullptr));
        auto f = diskFacts(w);
        QVERIFY(f);
        QCOMPARE(f->zoneId.value_or(-1), 3);
        QCOMPARE(f->hostUrl, std::string("https://example.com/f.bin"));
        QCOMPARE(f->linkCount, uint32_t{2});
        QCOMPARE(f->linkPaths.size(), size_t{2});
        QVERIFY(!f->streams.empty());
        QVERIFY(f->fileId.valid());
        QVERIFY(std::find(f->access.begin(), f->access.end(), "read") != f->access.end());
        QVERIFY(!f->cloud);
    }

    // ------------------------------------------------ thumbnails
    void thumbEmbeddedThenCacheAfterRename() {
        QTemporaryDir cache;
        ThumbnailService s(nullptr, cache.path(), 2);
        auto main = fixtures::encode(fixtures::solid(640, 480, Qt::green), "JPEG");
        auto thumb = fixtures::encode(fixtures::solid(160, 120, Qt::red), "JPEG");
        QString p = write("photo.jpg", fixtures::jpegWithExif(main, thumb));
        auto r = waitThumb(s, p, 96);
        QVERIFY2(r, r ? "" : r.error().message.c_str());
        QCOMPARE(int(r->source), int(ThumbSource::Embedded));
        QCOMPARE(r->image.width(), 96);
        QColor c = r->image.pixelColor(48, 36);
        QVERIFY(c.red() > 200 && c.green() < 80);  // the red EXIF thumbnail, not the green main image

        QString moved = tmp.filePath("photo-renamed.jpg");
        QVERIFY(MoveFileW(p.toStdWString().c_str(), QDir::toNativeSeparators(moved).toStdWString().c_str()));
        ThumbnailService fresh(nullptr, cache.path(), 1);  // empty memory cache: disk only
        auto again = waitThumb(fresh, QDir::toNativeSeparators(moved), 96);
        QVERIFY(again);
        QCOMPARE(int(again->source), int(ThumbSource::Cache));
    }

    void thumbDecodedAndPeIcon() {
        QTemporaryDir cache;
        ThumbnailService s(nullptr, cache.path(), 2);
        QString png = write("plain.png", fixtures::encode(fixtures::solid(300, 100, Qt::blue), "PNG"));
        auto r = waitThumb(s, png, 64);
        QVERIFY(r);
        QCOMPARE(int(r->source), int(ThumbSource::Decoded));
        QCOMPARE(r->image.size(), QSize(64, 21));

        QString exe = write("tool.exe", fixtures::pe(fixtures::encode(fixtures::solid(32, 32, Qt::magenta), "PNG")));
        auto e = waitThumb(s, exe, 32);
        QVERIFY(e);
        QCOMPARE(int(e->source), int(ThumbSource::Embedded));
    }

    void thumbInvisibleAreCancelled() {
        QTemporaryDir cache;
        ThumbnailService s(nullptr, cache.path(), 1);
        InspectOptions o;
        o.reader.timeoutMs = 2000;
        o.faults = std::make_shared<HangAfter>(0, IoFaultInjector::Fault::Hang);
        s.setInspectOptions(o);
        std::atomic<int> cancelled = 0, done = 0;
        for (int i = 0; i < 4; ++i) {
            QString p = write(QString("q%1.png").arg(i), fixtures::encode(fixtures::solid(8, 8, Qt::red), "PNG"));
            s.request(p, 32, false, [&](Result<Thumb> r) {
                if (!r && r.error().cancelled) ++cancelled;
                ++done;
            });
        }
        Sleep(200);  // first job is now hanging in the reader
        QElapsedTimer t;
        t.start();
        s.setVisiblePaths({});
        while (done < 4 && t.elapsed() < 5000) Sleep(10);
        QCOMPARE(done.load(), 4);
        QCOMPARE(cancelled.load(), 4);
        QVERIFY(t.elapsed() < 1500);  // cancel woke the hang; no timeout was waited out
    }

    // ------------------------------------------------ qml
    void qmlComponentLoadsAndShowsLayers() {
        QQmlEngine engine;
        engine.addImportPath(UI_IMPORT_PATH);
        Inspector insp;
        QSignalSpy spy(&insp, &Inspector::finished);
        QString p = write("ui.png", fixtures::encode(fixtures::solid(20, 20, Qt::red), "PNG"));
        insp.inspect(p);
        QVERIFY(spy.wait(10000));
        QVERIFY(insp.error().isEmpty());
        QVERIFY(insp.layers().size() >= 3);
        QCOMPARE(insp.kindKey(), QString("image"));
        QVERIFY(!insp.fields().isEmpty());
        QVERIFY(!insp.disk().isEmpty());
        QQmlComponent comp(&engine, QUrl::fromLocalFile(INSPECTOR_QML));
        std::unique_ptr<QObject> obj(comp.createWithInitialProperties({{"inspector", QVariant::fromValue<QObject*>(&insp)}}));
        QVERIFY2(obj, qPrintable(comp.errorString()));
        insp.selectLayer(1);
        QCOMPARE(insp.selectedLayer(), 1);
    }
};

QTEST_MAIN(TestInspector)
#include "test_inspector.moc"
