// SPDX-License-Identifier: GPL-3.0-or-later
#include "sexton/ops.h"

#include <QLocale>
#include <QMetaObject>
#include <QThread>

#include <chrono>

namespace sexton::core {

namespace {

QString Num(qint64 n)
{
    return QLocale().toString(static_cast<qlonglong>(n));
}

QString Size(qint64 b)
{
    return QLocale().formattedDataSize(b, 1, QLocale::DataSizeTraditionalFormat);
}

QString ChoiceId(Choice c)
{
    switch (c) {
    case Choice::Skip: return QStringLiteral("skip");
    case Choice::Wait: return QStringLiteral("wait");
    case Choice::EndProcess: return QStringLiteral("end");
    case Choice::KeepBoth: return QStringLiteral("keepBoth");
    case Choice::Replace: return QStringLiteral("replace");
    case Choice::Download: return QStringLiteral("download");
    case Choice::LinkOnly: return QStringLiteral("linkOnly");
    case Choice::SextonTrash: return QStringLiteral("sextonTrash");
    case Choice::DeletePermanently: return QStringLiteral("deletePermanently");
    case Choice::Proceed: return QStringLiteral("proceed");
    }
    return {};
}

QString ChoiceLabel(const Plan& plan, const Finding& f, Choice c)
{
    const bool deleting = plan.op == OpKind::Recycle || plan.op == OpKind::DeletePermanently;
    switch (c) {
    case Choice::Skip: return QStringLiteral("skip");
    case Choice::Wait: return QStringLiteral("wait");
    case Choice::EndProcess: return QStringLiteral("end ") + f.detail;
    case Choice::KeepBoth: return QStringLiteral("keep both");
    case Choice::Replace: return QStringLiteral("replace");
    case Choice::Download: return QStringLiteral("download");
    case Choice::LinkOnly: return deleting ? QStringLiteral("remove the link only") : QStringLiteral("copy the link");
    case Choice::SextonTrash: return QStringLiteral("move to .sexton-trash");
    case Choice::DeletePermanently: return QStringLiteral("delete permanently");
    case Choice::Proceed: return deleting ? QStringLiteral("delete anyway") : QStringLiteral("go ahead");
    }
    return {};
}

QString Verb(OpKind op)
{
    switch (op) {
    case OpKind::Recycle: return QStringLiteral("delete");
    case OpKind::DeletePermanently: return QStringLiteral("delete");
    case OpKind::Copy: return QStringLiteral("copy");
    case OpKind::Move: return QStringLiteral("move");
    }
    return {};
}

}  // namespace

// ---------------------------------------------------------------- PlanSession

PlanSession::PlanSession(OpQueue* queue, QObject* parent) : QObject(parent), queue_(queue) {}

void PlanSession::setPlan(Plan plan)
{
    plan_ = std::move(plan);
    ready_ = true;
    Q_EMIT changed();
}

QString PlanSession::summary() const
{
    return Size(plan_.bytes) + QStringLiteral(" · nothing has changed yet");
}

QString PlanSession::footnote() const
{
    if (!plan_.reversible()) {
        return QStringLiteral("this can't be undone");
    }
    return QStringLiteral("you can undo this ") + Verb(plan_.op);
}

std::vector<std::vector<int>> PlanSession::groups() const
{
    // One row per kind and detail, so "held by uv.exe" groups apart from
    // "held by code.exe".
    std::vector<std::vector<int>> out;
    for (int i = 0; i < static_cast<int>(plan_.findings.size()); ++i) {
        const auto& f = plan_.findings[i];
        bool placed = false;
        for (auto& g : out) {
            const auto& h = plan_.findings[g.front()];
            const bool same_detail = f.kind == FindingKind::LinkOutside || f.kind == FindingKind::NameCollision
                || h.detail == f.detail;
            if (h.kind == f.kind && same_detail) {
                g.push_back(i);
                placed = true;
                break;
            }
        }
        if (!placed) {
            out.push_back({i});
        }
    }
    return out;
}

QVariantList PlanSession::rows() const
{
    QVariantList rows;
    const bool deleting = plan_.op == OpKind::Recycle || plan_.op == OpKind::DeletePermanently;
    int flagged = 0;
    for (const auto& f : plan_.findings) {
        flagged += f.kind != FindingKind::Permanent && f.kind != FindingKind::CannotRecycle;
    }
    const int ready = std::max(0, plan_.files - flagged);
    if (plan_.op != OpKind::DeletePermanently && ready > 0) {
        rows << QVariantMap{{QStringLiteral("count"), Num(ready)},
                            {QStringLiteral("title"), QStringLiteral("ready")},
                            {QStringLiteral("detail"), QStringLiteral("no conflicts")},
                            {QStringLiteral("loss"), false},
                            {QStringLiteral("choices"), QVariantList{}},
                            {QStringLiteral("choice"), QString()}};
    }
    for (const auto& g : groups()) {
        const Finding& f = plan_.findings[g.front()];
        const int n = static_cast<int>(g.size());
        QString title;
        QString detail;
        switch (f.kind) {
        case FindingKind::NameCollision:
            title = n == 1 ? QStringLiteral("already exists there") : QStringLiteral("already exist there");
            detail = f.choice == Choice::KeepBoth ? QStringLiteral("the new ones get a number")
                : f.choice == Choice::Replace     ? QStringLiteral("the old ones go to the recycle bin")
                                                  : QStringLiteral("left where they are");
            break;
        case FindingKind::Locked:
            title = QStringLiteral("held by ") + f.detail;
            detail = QStringLiteral("can't ") + Verb(plan_.op) + QStringLiteral(" while it has them open");
            break;
        case FindingKind::LinkOutside:
            title = n == 1 ? QStringLiteral("is a link to ") + f.detail
                           : QStringLiteral("are links to places outside this selection");
            detail = deleting ? QStringLiteral("only the link goes; what it points to stays")
                              : QStringLiteral("copied as links, not followed");
            break;
        case FindingKind::CloudOnly:
            title = (n == 1 ? QStringLiteral("is only in ") : QStringLiteral("are only in ")) + f.detail;
            detail = deleting ? QStringLiteral("deleting removes them from ") + f.detail + QStringLiteral(" too")
                              : Verb(plan_.op) + QStringLiteral("ing them downloads them first");
            break;
        case FindingKind::CannotRecycle:
            title = QStringLiteral("can't go to the recycle bin");
            detail = f.detail + (f.choice == Choice::SextonTrash ? QStringLiteral("; they go to .sexton-trash there")
                                                                 : QString());
            break;
        case FindingKind::Permanent:
            title = QStringLiteral("will be gone");
            detail = f.detail;
            break;
        }
        QVariantList choices;
        if (f.choices.size() > 1) {
            for (Choice c : f.choices) {
                choices << QVariantMap{{QStringLiteral("id"), ChoiceId(c)},
                                       {QStringLiteral("label"), ChoiceLabel(plan_, f, c)}};
            }
        }
        const int count = f.kind == FindingKind::Permanent ? static_cast<int>(plan_.sources.size()) : n;
        rows << QVariantMap{{QStringLiteral("count"), Num(count)},
                            {QStringLiteral("title"), title},
                            {QStringLiteral("detail"), detail},
                            {QStringLiteral("loss"), f.loss()},
                            {QStringLiteral("choices"), choices},
                            {QStringLiteral("choice"), ChoiceId(f.choice)}};
    }
    return rows;
}

void PlanSession::choose(int row, const QString& choice)
{
    // Row 0 may be "ready", which has no findings behind it.
    const QVariantList r = rows();
    const int offset = (!r.isEmpty() && r.first().toMap().value(QStringLiteral("title")).toString() == u"ready") ? 1 : 0;
    const auto g = groups();
    const int gi = row - offset;
    if (gi < 0 || gi >= static_cast<int>(g.size())) {
        return;
    }
    for (int i : g[gi]) {
        auto& f = plan_.findings[i];
        for (Choice c : f.choices) {
            if (ChoiceId(c) == choice) {
                f.choice = c;
            }
        }
    }
    Q_EMIT changed();
}

void PlanSession::accept()
{
    if (!ready_) {
        return;
    }
    if (queue_) {
        queue_->enqueue(plan_);
    }
    Q_EMIT accepted();
    deleteLater();
}

void PlanSession::cancel()
{
    Q_EMIT cancelled();
    deleteLater();
}

// ------------------------------------------------------------------- OpQueue

struct OpQueue::Job {
    Plan plan;
    QString title;
    Control control;
    std::mutex m;
    QString state = QStringLiteral("queued");
    QString waitingOn;
    Progress progress;
    double rate = 0;
    qint64 lastBytes = 0;
    std::chrono::steady_clock::time_point lastTick = std::chrono::steady_clock::now();
    QString outcome;
};

OpQueue::OpQueue(QObject* parent) : QAbstractListModel(parent)
{
    thread_ = std::thread([this] { worker(); });
}

OpQueue::~OpQueue()
{
    {
        std::lock_guard lock(mutex_);
        quit_ = true;
        for (auto& j : jobs_) {
            j->control.cancel = true;
        }
    }
    cv_.notify_all();
    thread_.join();
}

int OpQueue::rowCount(const QModelIndex&) const
{
    return static_cast<int>(jobs_.size());
}

QHash<int, QByteArray> OpQueue::roleNames() const
{
    return {{TitleRole, "title"},         {StateRole, "jobState"},           {DetailRole, "detail"},
            {RateRole, "rate"},           {EtaRole, "eta"},               {DoneBytesRole, "doneBytes"},
            {TotalBytesRole, "totalBytes"}, {DoneFilesRole, "doneFiles"}, {TotalFilesRole, "totalFiles"},
            {ProgressRole, "progress"},   {StuckRole, "stuck"}};
}

QVariant OpQueue::data(const QModelIndex& index, int role) const
{
    if (!index.isValid() || index.row() >= rowCount()) {
        return {};
    }
    Job& j = *jobs_[index.row()];
    std::lock_guard lock(j.m);
    const Progress& p = j.progress;
    switch (role) {
    case TitleRole:
        return j.title;
    case StateRole:
        return j.state;
    case DetailRole:
        if (j.state == u"waiting") {
            return QStringLiteral("resumes when %1 lets go").arg(j.waitingOn);
        }
        if (j.state == u"done" || j.state == u"failed") {
            return j.outcome;
        }
        return QStringLiteral("%1 of %2%3")
            .arg(Num(p.doneFiles), Num(p.totalFiles),
                 j.plan.verify && (j.plan.op == OpKind::Copy || j.plan.op == OpKind::Move)
                     ? QStringLiteral(" · verified as it goes")
                     : QString());
    case RateRole:
        return j.rate;
    case EtaRole:
        return j.rate > 1 && p.totalBytes > p.doneBytes ? static_cast<qint64>((p.totalBytes - p.doneBytes) / j.rate)
                                                        : qint64(-1);
    case DoneBytesRole:
        return p.doneBytes;
    case TotalBytesRole:
        return p.totalBytes;
    case DoneFilesRole:
        return p.doneFiles;
    case TotalFilesRole:
        return p.totalFiles;
    case ProgressRole:
        if (p.totalBytes > 0) {
            return double(p.doneBytes) / double(p.totalBytes);
        }
        return p.totalFiles > 0 ? double(p.doneFiles) / double(p.totalFiles) : 0.0;
    case StuckRole:
        return j.state == u"waiting" || j.state == u"failed";
    }
    return {};
}

int OpQueue::rowOf(const Job* job) const
{
    for (int i = 0; i < rowCount(); ++i) {
        if (jobs_[i].get() == job) {
            return i;
        }
    }
    return -1;
}

void OpQueue::refresh(const std::shared_ptr<Job>& job)
{
    const int r = job ? rowOf(job.get()) : -1;
    if (r >= 0) {
        Q_EMIT dataChanged(index(r), index(r));
    }
}

int OpQueue::enqueue(Plan plan)
{
    auto job = std::make_shared<Job>();
    job->title = plan.heading();
    job->plan = std::move(plan);
    job->progress.totalBytes = job->plan.bytes;
    job->progress.totalFiles = job->plan.files;
    Job* raw = job.get();
    // Callbacks run on the worker; the model is touched only on this thread.
    // What they post here can arrive after the row was removed, so it carries
    // a weak pointer. The worker keeps the job alive while they run.
    const std::weak_ptr<Job> weak = job;
    job->control.progress = [this, raw, weak](const Progress& p) {
        {
            std::lock_guard lock(raw->m);
            const auto now = std::chrono::steady_clock::now();
            const double dt = std::chrono::duration<double>(now - raw->lastTick).count();
            if (dt >= 0.5) {
                const double inst = (p.doneBytes - raw->lastBytes) / dt;
                raw->rate = raw->rate <= 0 ? inst : raw->rate * 0.7 + inst * 0.3;
                raw->lastBytes = p.doneBytes;
                raw->lastTick = now;
            }
            raw->progress = p;
        }
        QMetaObject::invokeMethod(this, [this, weak] { refresh(weak.lock()); }, Qt::QueuedConnection);
    };
    job->control.waiting = [this, raw, weak](const QString& who) {
        {
            std::lock_guard lock(raw->m);
            raw->waitingOn = who;
            raw->state = who.isEmpty() ? QStringLiteral("running") : QStringLiteral("waiting");
        }
        QMetaObject::invokeMethod(this, [this, weak] { refresh(weak.lock()); }, Qt::QueuedConnection);
    };
    beginInsertRows({}, rowCount(), rowCount());
    jobs_.push_back(job);
    endInsertRows();
    Q_EMIT countChanged();
    {
        std::lock_guard lock(mutex_);
        pending_.push_back(job);
    }
    cv_.notify_all();
    return rowCount() - 1;
}

void OpQueue::worker()
{
    for (;;) {
        std::shared_ptr<Job> job;
        {
            std::unique_lock lock(mutex_);
            cv_.wait(lock, [this] { return quit_ || (!pending_.empty() && !paused_); });
            if (quit_) {
                return;
            }
            job = pending_.front();
            pending_.pop_front();
        }
        {
            // Under the lock cancel() takes, so a job is either skipped here or
            // seen as running there, never marked cancelled and then run.
            std::lock_guard lock(job->m);
            if (job->control.cancel) {
                continue;
            }
            job->state = job->control.paused ? QStringLiteral("paused") : QStringLiteral("running");
        }
        QMetaObject::invokeMethod(this, [this, job] { refresh(job); }, Qt::QueuedConnection);

        ExecResult r = execute(job->plan, FileSystem::real(), &job->control);

        int done = 0;
        int failed = 0;
        for (const auto& s : r.steps) {
            done += s.status == StepStatus::Done;
            failed += s.status == StepStatus::Failed;
        }
        const QString past = job->plan.op == OpKind::Copy ? QStringLiteral("copied")
            : job->plan.op == OpKind::Move                 ? QStringLiteral("moved")
                                                           : QStringLiteral("deleted");
        QString text = past + u' ' + Num(done) + (done == 1 ? QStringLiteral(" item") : QStringLiteral(" items"));
        if (failed) {
            text += QStringLiteral(", %1 failed").arg(Num(failed));
        }
        {
            std::lock_guard lock(job->m);
            job->state = r.cancelled ? QStringLiteral("cancelled") : r.ok() ? QStringLiteral("done")
                                                                             : QStringLiteral("failed");
            job->outcome = text;
        }
        QMetaObject::invokeMethod(
            this,
            [this, job, text, ok = r.ok(), undo = r.undo] {
                refresh(job);
                const bool undoable = !undo.empty();
                if (undoable && onUndo) {
                    onUndo(undo);
                }
                Q_EMIT finished(text, ok, undoable);
                Q_EMIT settled();
            },
            Qt::QueuedConnection);
    }
}

void OpQueue::setPaused(bool p)
{
    if (p == paused_) {
        return;
    }
    {
        std::lock_guard lock(mutex_);
        paused_ = p;
        for (auto& j : jobs_) {
            j->control.paused = p;
        }
    }
    cv_.notify_all();
    Q_EMIT pausedChanged();
    for (auto& j : jobs_) {
        std::lock_guard lock(j->m);
        if (j->state == u"running" && p) {
            j->state = QStringLiteral("paused");
        } else if (j->state == u"paused" && !p) {
            j->state = QStringLiteral("running");
        }
    }
    if (rowCount()) {
        Q_EMIT dataChanged(index(0), index(rowCount() - 1));
    }
}

void OpQueue::pause(int row)
{
    if (row < 0 || row >= rowCount()) {
        return;
    }
    Job& j = *jobs_[row];
    j.control.paused = true;
    {
        std::lock_guard lock(j.m);
        if (j.state == u"running") {
            j.state = QStringLiteral("paused");
        }
    }
    refresh(jobs_[row]);
}

void OpQueue::resume(int row)
{
    if (row < 0 || row >= rowCount()) {
        return;
    }
    Job& j = *jobs_[row];
    j.control.paused = false;
    {
        std::lock_guard lock(j.m);
        if (j.state == u"paused") {
            j.state = QStringLiteral("running");
        }
    }
    refresh(jobs_[row]);
}

void OpQueue::cancel(int row)
{
    if (row < 0 || row >= rowCount()) {
        return;
    }
    Job& j = *jobs_[row];
    bool neverRan = false;
    j.control.cancel = true;
    {
        std::lock_guard lock(j.m);
        neverRan = j.state == u"queued";
        if (neverRan) {
            j.state = QStringLiteral("cancelled");
        }
    }
    refresh(jobs_[row]);
    // The worker skips a job that never ran, so nothing else reports it.
    if (neverRan) {
        Q_EMIT settled();
    }
}

bool OpQueue::settledAt(int row) const
{
    const QString s = data(index(row), StateRole).toString();
    return s == u"done" || s == u"failed" || s == u"cancelled";
}

void OpQueue::removeRow(int row)
{
    beginRemoveRows({}, row, row);
    jobs_.erase(jobs_.begin() + row);
    endRemoveRows();
}

void OpQueue::dismiss(int row)
{
    if (row < 0 || row >= rowCount() || !settledAt(row)) {
        return;
    }
    removeRow(row);
    Q_EMIT countChanged();
}

void OpQueue::clearFinished()
{
    for (int i = rowCount() - 1; i >= 0; --i) {
        if (settledAt(i)) {
            removeRow(i);
        }
    }
    Q_EMIT countChanged();
}

// ----------------------------------------------------------------- LockWatch

LockWatch::LockWatch(QObject* parent) : QObject(parent)
{
    timer_.setInterval(500);
    connect(&timer_, &QTimer::timeout, this, [this] {
        refresh();
        if (holders_.empty()) {
            timer_.stop();
            Q_EMIT waitingChanged();
            Q_EMIT released(path_);
        }
    });
}

void LockWatch::setPath(const QString& p)
{
    if (p == path_) {
        return;
    }
    path_ = p;
    Q_EMIT pathChanged();
    refresh();
}

QVariantList LockWatch::holders() const
{
    QVariantList out;
    for (const auto& h : holders_) {
        out << QVariantMap{{QStringLiteral("pid"), h.pid},
                           {QStringLiteral("name"), h.name},
                           {QStringLiteral("needsElevation"), h.needsElevation}};
    }
    return out;
}

void LockWatch::refresh()
{
    holders_ = path_.isEmpty() ? std::vector<LockHolder>{} : findLockHolders({path_});
    Q_EMIT holdersChanged();
}

bool LockWatch::endHolder(int index)
{
    if (index < 0 || index >= static_cast<int>(holders_.size())) {
        return false;
    }
    const EndResult r = endProcess(holders_[index]);
    refresh();
    return r == EndResult::Ended || r == EndResult::NotRunning;
}

void LockWatch::waitForRelease()
{
    timer_.start();
    Q_EMIT waitingChanged();
}

void LockWatch::stopWaiting()
{
    timer_.stop();
    Q_EMIT waitingChanged();
}

// ---------------------------------------------------------------- Operations

namespace {
Operations* g_ops = nullptr;
}

Operations::Operations(QObject* parent) : QObject(parent), queue_(new OpQueue(this))
{
    g_ops = this;
    queue_->onUndo = [this](UndoRecord r) {
        undo_.push_back(std::move(r));
        if (undo_.size() > 50) {
            undo_.erase(undo_.begin());
        }
        Q_EMIT undoChanged();
    };
}

Operations* Operations::instance()
{
    if (!g_ops) {
        g_ops = new Operations(nullptr);
    }
    return g_ops;
}

Operations* Operations::create(QQmlEngine*, QJSEngine*)
{
    Operations* o = instance();
    QJSEngine::setObjectOwnership(o, QJSEngine::CppOwnership);
    return o;
}

PlanSession* Operations::start(OpKind op, const QStringList& sources, const QString& destination)
{
    auto* session = new PlanSession(queue_, this);
    QPointer<PlanSession> guard(session);
    // Planning walks whole trees and asks Restart Manager; off the GUI thread.
    QThread* t = QThread::create([this, guard, op, sources, destination] {
        Plan plan = buildPlan(op, sources, destination);
        QMetaObject::invokeMethod(
            this,
            [this, guard, plan = std::move(plan)]() mutable {
                if (!guard) {
                    return;
                }
                const bool review = plan.needsReview();
                guard->setPlan(std::move(plan));
                if (review) {
                    Q_EMIT reviewRequired(guard.data());
                } else {
                    guard->accept();
                }
            },
            Qt::QueuedConnection);
    });
    connect(t, &QThread::finished, t, &QObject::deleteLater);
    t->start();
    return session;
}

PlanSession* Operations::recycle(const QStringList& paths) { return start(OpKind::Recycle, paths, {}); }
PlanSession* Operations::deletePermanently(const QStringList& paths) { return start(OpKind::DeletePermanently, paths, {}); }
PlanSession* Operations::copy(const QStringList& s, const QString& d) { return start(OpKind::Copy, s, d); }
PlanSession* Operations::move(const QStringList& s, const QString& d) { return start(OpKind::Move, s, d); }

bool Operations::undo()
{
    if (undo_.empty()) {
        return false;
    }
    UndoRecord r = std::move(undo_.back());
    undo_.pop_back();
    Q_EMIT undoChanged();
    return sexton::core::undo(r);
}

}  // namespace sexton::core
