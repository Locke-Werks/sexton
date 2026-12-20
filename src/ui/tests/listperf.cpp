// SPDX-License-Identifier: GPL-3.0-or-later
// 200,000 rows in a FileListItem, scrolled one step per frame through the
// whole list on a real window, measuring each frame. Prints the sync time
// (building the visible rows' nodes) and the frame interval percentiles.
// Fails if the 95th percentile sync exceeds 4 ms or the 95th percentile
// frame interval exceeds 33 ms (vsync is ~16.7 ms at 60 Hz).
#include "sexton/ui/filelistitem.h"

#include <QAbstractListModel>
#include <QDateTime>
#include <QElapsedTimer>
#include <QGuiApplication>
#include <QQuickWindow>
#include <QTimer>

#include <algorithm>
#include <cstdio>
#include <vector>

namespace {

class Rows : public QAbstractListModel {
public:
    explicit Rows(int n) : n_(n), base_(QDateTime::currentDateTime()) {}
    int rowCount(const QModelIndex &p = {}) const override { return p.isValid() ? 0 : n_; }
    QVariant data(const QModelIndex &i, int role) const override
    {
        static const char *const ext[] = {".cpp", ".pdf", ".png", ".mp4", ".flac", ".zip", ".exe", ".sqlite"};
        const int r = i.row();
        switch (role) {
        case 1: return QStringLiteral("capture_%1_take%2%3").arg(r, 6, 10, QLatin1Char('0')).arg(r % 13).arg(QLatin1String(ext[r % 8]));
        case 2: return r % 17 == 0;
        case 3: return qint64(r % 997) * 104729 + 512;
        case 4: return base_.addSecs(-qint64(r) * 977);
        default: return {};
        }
    }
    QHash<int, QByteArray> roleNames() const override
    {
        return {{1, "displayName"}, {2, "isFolder"}, {3, "size"}, {4, "dateModified"}};
    }

private:
    int n_;
    QDateTime base_;
};

double Pct(std::vector<double> v, double p)
{
    if (v.empty())
        return 0;
    std::sort(v.begin(), v.end());
    return v[std::min(v.size() - 1, size_t(p * double(v.size() - 1)))];
}

} // namespace

int main(int argc, char **argv)
{
    QGuiApplication app(argc, argv);
    constexpr int kRows = 200000;
    Rows model(kRows);

    QQuickWindow win;
    win.setColor(Qt::black);
    win.resize(1280, 760);
    auto *list = new sexton::ui::FileListItem(win.contentItem());
    list->setSize(QSizeF(1280, 760));
    list->setModel(&model);
    win.show();

    std::vector<double> syncs, frames;
    QElapsedTimer clock;
    clock.start();
    qint64 lastFrame = -1;
    int frame = 0;
    // A step of 37 rows a frame crosses 200,000 rows in ~5,400 frames; cap
    // the run at 1,500 frames with a stride that still spans the list.
    constexpr int kFrames = 1500;
    const double stride = (list->contentHeight() - list->height()) / kFrames;

    QObject::connect(list, &sexton::ui::FileListItem::synced, [&] { syncs.push_back(list->lastSyncMs()); });
    QObject::connect(&win, &QQuickWindow::frameSwapped, &app, [&] {
        const qint64 now = clock.nsecsElapsed();
        if (lastFrame >= 0 && frame > 10)
            frames.push_back((now - lastFrame) / 1e6);
        lastFrame = now;
        if (++frame > kFrames) {
            app.quit();
            return;
        }
        list->setContentY(stride * frame);
    });
    QTimer::singleShot(60000, &app, [&] { std::puts("timeout"); app.exit(2); });
    app.exec();

    const double s50 = Pct(syncs, 0.5), s95 = Pct(syncs, 0.95), s99 = Pct(syncs, 0.99);
    const double f50 = Pct(frames, 0.5), f95 = Pct(frames, 0.95), f99 = Pct(frames, 0.99);
    std::printf("rows %d, frames %zu, syncs %zu\n", kRows, frames.size(), syncs.size());
    std::printf("sync ms   p50 %.3f  p95 %.3f  p99 %.3f\n", s50, s95, s99);
    std::printf("frame ms  p50 %.2f  p95 %.2f  p99 %.2f\n", f50, f95, f99);
    const bool ok = !syncs.empty() && s95 <= 4.0 && f95 <= 33.0;
    std::printf("%s\n", ok ? "PASS" : "FAIL");
    return ok ? 0 : 1;
}
