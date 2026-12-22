// SPDX-License-Identifier: GPL-3.0-or-later
// A failed job must leave the queue on clearFinished(), as done and cancelled
// ones do. The queue panel stays up for as long as the queue has a row.
//
// Exit 0 when the queue empties, 1 when the failed job is still in it, 2 when
// the job never reached the failed state and the check could not be made.
#include "crt_quiet.h"

#include "sexton/ops.h"

#include <QCoreApplication>
#include <QEventLoop>
#include <QFile>
#include <QTemporaryDir>
#include <QTimer>

#include <cstdio>

using namespace sexton::core;

namespace {

int Unusable(const char* why)
{
    std::printf("SETUP  %s\n", why);
    return 2;
}

}  // namespace

int main(int argc, char** argv)
{
    QCoreApplication app(argc, argv);

    QTemporaryDir from;
    QTemporaryDir to;
    if (!from.isValid() || !to.isValid()) {
        return Unusable("no temporary directory");
    }
    const QString source = from.filePath(QStringLiteral("gone.txt"));
    {
        QFile f(source);
        if (!f.open(QIODevice::WriteOnly) || f.write("sexton") != 6) {
            return Unusable("could not write the source file");
        }
    }

    // Planned while the source exists, run after it has gone.
    Plan plan = buildPlan(OpKind::Copy, {source}, to.path());
    if (plan.needsReview()) {
        return Unusable("the plan has findings");
    }
    if (!QFile::remove(source)) {
        return Unusable("could not remove the source file");
    }

    OpQueue queue;
    QEventLoop loop;
    bool finished = false;
    bool succeeded = false;
    QObject::connect(&queue, &OpQueue::finished, &loop, [&](const QString& text, bool ok, bool) {
        std::printf("finished: %s\n", qPrintable(text));
        finished = true;
        succeeded = ok;
        loop.quit();
    });
    QTimer::singleShot(30000, &loop, &QEventLoop::quit);
    queue.enqueue(std::move(plan));
    loop.exec();

    if (!finished) {
        return Unusable("the job did not finish in 30 s");
    }
    const QString state = queue.data(queue.index(0), OpQueue::StateRole).toString();
    if (succeeded || state != u"failed") {
        return Unusable("the job did not fail");
    }

    queue.clearFinished();

    const int left = queue.rowCount();
    std::printf("%s  a failed job leaves the queue on clearFinished() (%d left)\n", left == 0 ? "PASS" : "FAIL", left);
    return left == 0 ? 0 : 1;
}
