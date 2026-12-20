// SPDX-License-Identifier: GPL-3.0-or-later
//
// Live round trip of every write/compute op through the client against
// the agent server: hash (checked against sha256sum on the box), compress, extract,
// batch rename + trash + restore, and the backups guard. Fixtures are made
// and removed with root ssh under files/.sexton-test.

#include "sexton/agentclient.h"

#include <QCoreApplication>
#include <QElapsedTimer>
#include <QProcess>

#include <cstdio>

static QString sshAlias()
{
    const QString a = qEnvironmentVariable("SEXTON_AGENT_SSH");
    return a.isEmpty() ? QStringLiteral("sexton-agent") : a;
}

using namespace sexton::agent;

static int failures = 0;
#define CHECK(cond, what)                                                       \
    do {                                                                        \
        const bool ok_ = (cond);                                                \
        std::printf("%s  %s\n", ok_ ? "ok  " : "FAIL", what);                   \
        if (!ok_)                                                               \
            ++failures;                                                         \
    } while (0)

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

static QString root(const QString& cmd)
{
    QProcess p;
    p.start(QStringLiteral("ssh"), {QStringLiteral("-T"), sshAlias(), cmd});
    p.waitForFinished(60000);
    return QString::fromUtf8(p.readAllStandardOutput()).trimmed();
}

int main(int argc, char** argv)
{
    QCoreApplication app(argc, argv);
    const QString base = QStringLiteral("files/.sexton-test/ops-%1").arg(QCoreApplication::applicationPid());
    const QString abs = QStringLiteral("/srv/storage/") + base;
    root(QStringLiteral("mkdir -p %1/src && head -c 3000000 /dev/urandom > %1/src/a.bin && echo hello > %1/src/b.txt"
                        " && chown -R archon:storage /srv/storage/files/.sexton-test && chmod -R ug+rwX /srv/storage/files/.sexton-test")
             .arg(abs));
    const QString expect = root(QStringLiteral("sha256sum %1/src/a.bin | cut -d' ' -f1").arg(abs));

    Options o;
    o.cacheDir = qEnvironmentVariable("TEMP") + QStringLiteral("/sexton-agentclient-test");
    Client c(o);
    c.start();
    if (!waitFor([&] { return c.isOnline() && c.isIndexLive(); }, 20000)) {
        std::printf("FAIL agent not online\n");
        return 1;
    }
    const QString L = c.toLocal(base);

    CHECK(c.toRemote(QStringLiteral("S:\\files\\x.txt")) == QStringLiteral("files/x.txt"), "toRemote S:\\files\\x.txt");
    CHECK(!c.toRemote(QStringLiteral("C:\\x")).has_value(), "toRemote rejects C:");
    CHECK(!c.toRemote(QStringLiteral("S:\\files\\..\\x")).has_value(), "toRemote rejects ..");

    // hash
    HashResult hr;
    bool done = false;
    c.hash({L + QStringLiteral("\\src\\a.bin")}, [&](HashResult h) { hr = h; }, [&](int, int, QString) { done = true; });
    waitFor([&] { return done; }, 30000);
    CHECK(hr.error.isEmpty() && hr.sha256 == expect, "hash sha256 matches sha256sum on the box");
    CHECK(hr.blake3.size() == 64 && hr.size == 3000000, "hash blake3 present, size 3000000");

    // search sees the fixture through the live index
    QList<Entry> found;
    done = false;
    c.search(QStringLiteral("a.bin"), 50, [&](QList<Entry> r, bool) { found = r; done = true; });
    waitFor([&] { return done; }, 10000);
    bool hit = false;
    for (const auto& e : found)
        hit |= e.path == base + QStringLiteral("/src/a.bin");
    CHECK(hit, "server search finds the fixture");
    CHECK(c.index().contains(base + QStringLiteral("/src/b.txt")), "live index has fixture via change stream");

    // compress + extract
    QString err = QStringLiteral("pending");
    c.compress({L + QStringLiteral("\\src")}, L + QStringLiteral("\\out.7z"), 3, {}, [&](QString e) { err = e; });
    waitFor([&] { return err != QLatin1String("pending"); }, 60000);
    CHECK(err.isEmpty(), qPrintable(QStringLiteral("compress (%1)").arg(err)));
    err = QStringLiteral("pending");
    c.extract(L + QStringLiteral("\\out.7z"), L + QStringLiteral("\\unpacked"), {}, [&](QString e) { err = e; });
    waitFor([&] { return err != QLatin1String("pending"); }, 60000);
    CHECK(err.isEmpty(), qPrintable(QStringLiteral("extract (%1)").arg(err)));
    CHECK(root(QStringLiteral("cmp %1/src/a.bin %1/unpacked/src/a.bin && echo same").arg(abs)) == QStringLiteral("same"),
          "extracted bytes identical");

    // batch: rename + trash, then restore
    BatchResult br;
    done = false;
    c.batch({BatchOp::rename(L + QStringLiteral("\\src\\b.txt"), L + QStringLiteral("\\src\\c.txt")),
             BatchOp::trash(L + QStringLiteral("\\src\\a.bin"))},
            [&](BatchResult r) { br = r; done = true; });
    waitFor([&] { return done; }, 30000);
    CHECK(br.ok == 2 && br.failed == 0 && !br.trashStamp.isEmpty(), "batch rename+trash ok");
    CHECK(root(QStringLiteral("test -e %1/src/c.txt && test ! -e %1/src/a.bin && test -e /srv/storage/.sexton-trash/%2/%3/src/a.bin && echo y")
                   .arg(abs, br.trashStamp, base)) == QStringLiteral("y"),
          "file moved to .sexton-trash/<stamp>/<original path>");
    done = false;
    BatchResult rr;
    c.batch({BatchOp::restore(br.trashStamp + QLatin1Char('/') + base + QStringLiteral("/src/a.bin"))},
            [&](BatchResult r) { rr = r; done = true; });
    waitFor([&] { return done; }, 30000);
    CHECK(rr.ok == 1 && root(QStringLiteral("test -e %1/src/a.bin && echo y").arg(abs)) == QStringLiteral("y"), "restore from trash");

    // guard
    done = false;
    BatchResult gr;
    c.batch({BatchOp::mkdir(QStringLiteral("S:\\backups\\sexton-should-not-exist"))}, [&](BatchResult r) { gr = r; done = true; });
    waitFor([&] { return done; }, 30000);
    CHECK(gr.failed == 1 && root(QStringLiteral("test -e /srv/storage/backups/sexton-should-not-exist || echo absent")) == QStringLiteral("absent"),
          "backups refused");

    c.stop();
    root(QStringLiteral("rm -rf %1 /srv/storage/.sexton-trash/%2; rmdir /srv/storage/files/.sexton-test /srv/storage/.sexton-trash 2>/dev/null; true")
             .arg(abs, br.trashStamp));
    std::printf("%s (%d failures)\n", failures ? "FAIL" : "PASS", failures);
    return failures ? 1 : 0;
}
