// SPDX-License-Identifier: GPL-3.0-or-later
//
// Phase check (live, against a live agent server): a file created on the server shows
// up in the client's change stream within 1 s. 20 trials, reports p50/max.
//
// The probe files are created through one persistent ssh shell so
// each trial pays one network hop for the command, not a fresh ssh handshake.
// The clock starts when the touch command is written to that pipe and stops
// when Client::changed() delivers the matching upsert, so the figure includes
// both directions of the WAN (about 2 x 26 ms) plus the kernel event path.

#include "sexton/agentclient.h"

#include <QCoreApplication>
#include <QElapsedTimer>
#include <QEventLoop>
#include <QProcess>
#include <QTimer>

#include <algorithm>
#include <cstdio>

static QString sshAlias()
{
    const QString a = qEnvironmentVariable("SEXTON_AGENT_SSH");
    return a.isEmpty() ? QStringLiteral("sexton-agent") : a;
}

using namespace sexton::agent;

static bool waitFor(std::function<bool()> cond, int ms)
{
    QElapsedTimer t;
    t.start();
    while (!cond()) {
        if (t.elapsed() > ms)
            return false;
        QCoreApplication::processEvents(QEventLoop::WaitForMoreEvents, 10);
    }
    return true;
}

int main(int argc, char** argv)
{
    QCoreApplication app(argc, argv);
    const int trials = 20;
    const QString tag = QStringLiteral("sexton-probe-%1").arg(QCoreApplication::applicationPid());

    Options o;
    o.cacheDir = qEnvironmentVariable("TEMP") + QStringLiteral("/sexton-agentclient-test");
    Client c(o);
    QString lastErr;
    QObject::connect(&c, &Client::errorOccurred, [&](const QString& e) { lastErr = e; });

    QElapsedTimer connectT;
    connectT.start();
    c.start();
    if (!waitFor([&] { return c.isOnline() && c.isIndexLive(); }, 20000)) {
        std::printf("FAIL: agent not online after 20 s (%s)\n", qPrintable(lastErr));
        return 1;
    }
    std::printf("online in %lld ms, index %lld entries, seq %llu\n", connectT.elapsed(),
                qint64(c.index().size()), c.seq());

    QProcess sh;
    sh.start(QStringLiteral("ssh"), {QStringLiteral("-T"), sshAlias(), QStringLiteral("sh")});
    if (!sh.waitForStarted(10000)) {
        std::printf("FAIL: cannot start ssh to the agent server\n");
        return 1;
    }
    // Warm the shell so the first trial does not pay for the handshake.
    sh.write("echo ready\n");
    if (!waitFor([&] { return sh.canReadLine() || sh.waitForReadyRead(10); }, 15000)) {
        std::printf("FAIL: ssh shell on the agent server did not answer\n");
        return 1;
    }
    sh.readAll();

    QString want;
    qint64 got = -1;
    QElapsedTimer t;
    QObject::connect(&c, &Client::changed, [&](const Change& ch) {
        if (!ch.removed && ch.entry.path == want && got < 0)
            got = t.elapsed();
    });

    QList<qint64> lat;
    int missed = 0;
    for (int i = 0; i < trials; ++i) {
        want = QStringLiteral("files/%1-%2").arg(tag).arg(i);
        got = -1;
        t.start();
        sh.write(QStringLiteral("touch /srv/storage/%1\n").arg(want).toUtf8());
        if (!waitFor([&] { return got >= 0; }, 3000)) {
            ++missed;
            std::printf("trial %2d: MISSED (no event within 3 s)\n", i + 1);
        } else {
            lat.append(got);
            std::printf("trial %2d: %lld ms\n", i + 1, got);
        }
        waitFor([] { return false; }, 150);
    }

    sh.write(QStringLiteral("rm -f /srv/storage/files/%1-*\nexit\n").arg(tag).toUtf8());
    sh.waitForFinished(10000);
    waitFor([] { return false; }, 500);
    c.stop();

    std::sort(lat.begin(), lat.end());
    const qint64 p50 = lat.isEmpty() ? -1 : lat.at((lat.size() - 1) / 2);
    const qint64 mx = lat.isEmpty() ? -1 : lat.last();
    std::printf("RESULT trials=%d seen=%lld missed=%d p50=%lldms max=%lldms\n", trials, qint64(lat.size()), missed, p50, mx);
    const bool pass = missed == 0 && mx >= 0 && mx < 1000;
    std::printf("%s\n", pass ? "PASS" : "FAIL");
    return pass ? 0 : 1;
}
