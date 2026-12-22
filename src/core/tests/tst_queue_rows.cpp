// SPDX-License-Identifier: GPL-3.0-or-later
// How rows leave the queue: dismiss() takes one that is done, failed or
// cancelled and no other, a job cancelled before it ran is announced by
// settled(), and events still on their way when a row goes do no harm.
//
// Exit 0 when all pass, 1 otherwise.
#include "crt_quiet.h"

#include "sexton/ops.h"

#include <QCoreApplication>
#include <QDir>
#include <QElapsedTimer>
#include <QFile>
#include <QTemporaryDir>
#include <QThread>

#include <cstdio>
#include <functional>

using namespace sexton::core;

namespace {

int g_failures = 0;

void Check(bool ok, const char* what)
{
    std::printf("%s  %s\n", ok ? "PASS" : "FAIL", what);
    std::fflush(stdout);
    g_failures += !ok;
}

bool WaitFor(const std::function<bool()>& done)
{
    QElapsedTimer t;
    t.start();
    while (!done()) {
        if (t.elapsed() > 20000) {
            return false;
        }
        QCoreApplication::processEvents();
        QThread::msleep(2);
    }
    return true;
}

QString State(const OpQueue& q, int row)
{
    return q.data(q.index(row), OpQueue::StateRole).toString();
}

// A copy of one small file. A failing one loses its source after planning.
Plan CopyPlan(const QTemporaryDir& dir, const QString& name, bool fails)
{
    const QString source = dir.filePath(name);
    QFile f(source);
    if (f.open(QIODevice::WriteOnly)) {
        f.write("sexton");
        f.close();
    }
    Plan plan = buildPlan(OpKind::Copy, {source}, dir.filePath(QStringLiteral("to")));
    if (fails) {
        QFile::remove(source);
    }
    return plan;
}

}  // namespace

int main(int argc, char** argv)
{
    QCoreApplication app(argc, argv);
    QTemporaryDir dir;
    if (!dir.isValid() || !QDir(dir.path()).mkpath(QStringLiteral("to"))) {
        std::printf("FAIL  no temporary directory\n");
        return 1;
    }

    OpQueue queue;
    int settled = 0;
    int finished = 0;
    QObject::connect(&queue, &OpQueue::settled, &queue, [&] { ++settled; });
    QObject::connect(&queue, &OpQueue::finished, &queue, [&] { ++finished; });

    // Held back, so both stay queued.
    queue.setPaused(true);
    queue.enqueue(CopyPlan(dir, QStringLiteral("a.txt"), false));
    queue.enqueue(CopyPlan(dir, QStringLiteral("b.txt"), true));
    queue.dismiss(0);
    queue.dismiss(-1);
    queue.dismiss(2);
    Check(queue.rowCount() == 2, "a queued job cannot be dismissed, nor a row that is not there");

    queue.cancel(0);
    Check(State(queue, 0) == u"cancelled" && settled == 1 && finished == 0,
          "cancelling a queued job settles it, with no result to report");
    queue.cancel(0);
    Check(settled == 1, "cancelling it again says nothing more");
    queue.dismiss(0);
    Check(queue.rowCount() == 1 && State(queue, 0) == u"queued", "a cancelled job can be dismissed; its neighbour stays");

    // The worker still has the dismissed job in line and must pass over it.
    queue.setPaused(false);
    Check(WaitFor([&] { return finished == 1; }) && State(queue, 0) == u"failed" && settled == 2,
          "the next job runs, fails and settles");
    Check(!QFile::exists(dir.filePath(QStringLiteral("to/a.txt"))), "the cancelled job never ran");
    queue.dismiss(0);
    Check(queue.rowCount() == 0, "a failed job can be dismissed");

    queue.enqueue(CopyPlan(dir, QStringLiteral("c.txt"), false));
    Check(WaitFor([&] { return finished == 2; }) && State(queue, 0) == u"done", "a job runs to done");
    queue.dismiss(0);
    Check(queue.rowCount() == 0, "a done job can be dismissed");

    // Rows removed as soon as their state shows, before the events the worker
    // posted for them have been handled.
    constexpr int kJobs = 40;
    for (int i = 0; i < kJobs; ++i) {
        queue.enqueue(CopyPlan(dir, QStringLiteral("n%1.txt").arg(i), i % 2 == 0));
        QElapsedTimer t;
        t.start();
        while (queue.rowCount() && t.elapsed() < 20000) {
            queue.clearFinished();
        }
    }
    Check(queue.rowCount() == 0, "rows leave before their last events arrive");
    Check(WaitFor([&] { return finished == 2 + kJobs; }) && settled == 3 + kJobs,
          "each result still arrives after its row has gone");

    return g_failures ? 1 : 0;
}
