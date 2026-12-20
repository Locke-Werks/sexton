// SPDX-License-Identifier: GPL-3.0-or-later
#include "integration.h"

#include "sexton/agentclient.h"
#include "sexton/collections.h"
#include "sexton/collections_models.h"
#include "sexton/history_model.h"
#include "sexton/index_client.h"
#include "sexton/inspector.h"
#include "sexton/ops.h"

#include <QDir>
#include <QFileInfo>
#include <QMetaObject>
#include <QThreadPool>
#include <QVariantMap>

#include <windows.h>

namespace sexton {

namespace {

namespace fs = std::filesystem;

fs::path ToPath(const QString& s)
{
    return fs::path(QDir::toNativeSeparators(s).toStdWString());
}

QString FromW(const std::wstring& s)
{
    return QString::fromStdWString(s);
}

bool OnShare(const QString& path)
{
    return path.size() >= 2 && path.at(1) == u':' && path.at(0).toUpper() == u'S';
}

}  // namespace

Integration::Integration(agent::Client* agent, inspector::Inspector* inspector, inspector::ThumbnailService* thumbs,
                         history::HistoryModel* history, QObject* parent)
    : QObject(parent), agent_(agent), inspector_(inspector), thumbs_(thumbs), history_(history)
{
    if (agent_) {
        connect(agent_, &agent::Client::onlineChanged, this, &Integration::agentStateChanged);
    }
    refreshIndexState();
}

Integration::~Integration()
{
    // Each Job's destructor stops and joins its thread.
    jobs_.clear();
}

QString Integration::agentState() const
{
    if (!QFileInfo::exists(QStringLiteral("S:/"))) {
        return {};
    }
    if (agent_ && agent_->isOnline()) {
        return agent_->isIndexLive() ? tr("agent online") : tr("agent online, index catching up");
    }
    return tr("agent offline: s: through smb");
}

QObject* Integration::inspector() const { return inspector_; }
QObject* Integration::history() const { return history_; }
QObject* Integration::thumbnails() const { return thumbs_; }

bool Integration::onAgentShare(const QStringList& paths) const
{
    if (!agent_ || !agent_->isOnline() || paths.isEmpty()) {
        return false;
    }
    for (const QString& p : paths) {
        if (!OnShare(p)) {
            return false;
        }
    }
    return true;
}

// ------------------------------------------------------------ operations ---

void Integration::recycle(const QStringList& paths)
{
    if (paths.isEmpty()) {
        return;
    }
    if (onAgentShare(paths)) {
        // The agent trashes on the server: a rename into its own trash, so
        // the share never sees a slow SMB delete and nothing is lost.
        QList<agent::BatchOp> ops;
        for (const QString& p : paths) {
            ops.append(agent::BatchOp::trash(p));
        }
        QPointer<Integration> self(this);
        agent_->batch(ops, [self, n = paths.size()](agent::BatchResult r) {
            if (!self) {
                return;
            }
            if (!r.error.isEmpty() || r.failed > 0) {
                Q_EMIT self->message(tr("the agent kept %1 of %2: %3")
                                         .arg(r.failed).arg(n)
                                         .arg(r.error.isEmpty() && !r.errors.isEmpty() ? r.errors.first().second : r.error),
                                     QStringLiteral("error"));
            } else {
                Q_EMIT self->message(tr("moved %1 to the agent's trash").arg(r.ok), QStringLiteral("info"));
            }
        });
        return;
    }
    core::Operations::instance()->recycle(paths);
}

void Integration::deletePermanently(const QStringList& paths)
{
    if (!paths.isEmpty()) {
        core::Operations::instance()->deletePermanently(paths);
    }
}

void Integration::copy(const QStringList& paths, const QString& destination)
{
    if (!paths.isEmpty() && !destination.isEmpty()) {
        core::Operations::instance()->copy(paths, destination);
    }
}

void Integration::move(const QStringList& paths, const QString& destination)
{
    if (paths.isEmpty() || destination.isEmpty()) {
        return;
    }
    QStringList all = paths;
    all.append(destination);
    if (onAgentShare(all)) {
        // Server side rename: instant, where SMB would copy and delete.
        QList<agent::BatchOp> ops;
        for (const QString& p : paths) {
            ops.append(agent::BatchOp::rename(p, QDir(destination).filePath(QFileInfo(p).fileName())));
        }
        QPointer<Integration> self(this);
        agent_->batch(ops, [self](agent::BatchResult r) {
            if (self && (!r.error.isEmpty() || r.failed > 0)) {
                Q_EMIT self->message(tr("the agent could not move %1 items").arg(r.failed + (r.error.isEmpty() ? 0 : 1)),
                                     QStringLiteral("error"));
            }
        });
        return;
    }
    core::Operations::instance()->move(paths, destination);
}

bool Integration::undo()
{
    return core::Operations::instance()->undo();
}

// -------------------------------------------------------------- archives ---

bool Integration::isArchive(const QString& path) const
{
    return archive::isArchiveName(ToPath(path));
}

QVariantList Integration::archiveMenu(const QStringList& paths) const
{
    QVariantList out;
    if (paths.isEmpty()) {
        return out;
    }
    std::vector<fs::path> sel;
    for (const QString& p : paths) {
        sel.push_back(ToPath(p));
    }
    for (const archive::MenuItem& m : archive::menuItemsFor(sel)) {
        out.append(QVariantMap{{QStringLiteral("label"), FromW(m.label)},
                               {QStringLiteral("action"), static_cast<int>(m.action)}});
    }
    return out;
}

void Integration::runArchive(const QString& title, archive::Job::Work work)
{
    QPointer<Integration> self(this);
    auto progress = [self, title](const archive::Progress& p) {
        const double f = p.total > 0 ? double(p.done) / double(p.total) : 0.0;
        QMetaObject::invokeMethod(self, [self, title, f] {
            if (self) {
                Q_EMIT self->archiveProgress(title, f);
            }
        }, Qt::QueuedConnection);
    };
    archive::Job::Work wrapped = [self, title, w = std::move(work)](const archive::ProgressFn& pf, std::stop_token st) {
        archive::Result r = w(pf, st);
        const QString trouble = FromW(r.trouble);
        const QString output = r.output.empty() ? QString() : FromW(r.output.wstring());
        const bool ok = r.ok;
        const bool cancelled = r.cancelled;
        QMetaObject::invokeMethod(self, [self, title, trouble, output, ok, cancelled] {
            if (!self) {
                return;
            }
            Q_EMIT self->archiveFinished(ok ? title : cancelled ? tr("cancelled: %1").arg(title)
                                                                : tr("%1: %2").arg(title, trouble),
                                         ok, output);
            // The job whose thread is ending: joined here, off its own thread.
            QMetaObject::invokeMethod(self, [self] {
                if (!self) {
                    return;
                }
                std::erase_if(self->jobs_, [](const auto& j) { return j->finished(); });
                Q_EMIT self->archiveBusyChanged();
            }, Qt::QueuedConnection);
        }, Qt::QueuedConnection);
        return r;
    };
    jobs_.push_back(std::make_unique<archive::Job>(std::move(wrapped), progress));
    Q_EMIT archiveBusyChanged();
}

void Integration::archiveAction(int action, const QStringList& paths)
{
    if (paths.isEmpty()) {
        return;
    }
    std::vector<fs::path> sel;
    for (const QString& p : paths) {
        sel.push_back(ToPath(p));
    }
    const auto a = static_cast<archive::Action>(action);
    using A = archive::Action;
    switch (a) {
    case A::ExtractToFolderAndDelete:
    case A::ExtractToFolder:
    case A::ExtractHere:
    case A::ExtractDialog:
        for (const fs::path& one : sel) {
            if (agent_ && agent_->isOnline() && OnShare(FromW(one.wstring())) && a != A::ExtractHere) {
                // On the share the server extracts next to the archive.
                const QString src = FromW(one.wstring());
                const QString dest = QFileInfo(src).absolutePath() + u'/' + FromW(archive::archiveStem(one));
                QPointer<Integration> self(this);
                agent_->extract(src, dest, [self, src](int pct) {
                    if (self) Q_EMIT self->archiveProgress(tr("extracting %1").arg(QFileInfo(src).fileName()), pct / 100.0);
                }, [self, src, dest](QString err) {
                    if (self) Q_EMIT self->archiveFinished(err.isEmpty() ? tr("extracted %1").arg(QFileInfo(src).fileName())
                                                                          : err, err.isEmpty(), dest);
                });
                continue;
            }
            archive::ExtractOptions o;
            o.mode = a == A::ExtractHere ? archive::ExtractMode::Here : archive::ExtractMode::ToNamedFolder;
            o.removeArchive = a == A::ExtractToFolderAndDelete;
            runArchive(tr("extracting %1").arg(FromW(one.filename().wstring())),
                       [one, o](const archive::ProgressFn& pf, std::stop_token st) {
                           return archive::extract(one, o, pf, st);
                       });
        }
        return;
    case A::Test:
        for (const fs::path& one : sel) {
            runArchive(tr("testing %1").arg(FromW(one.filename().wstring())),
                       [one](const archive::ProgressFn& pf, std::stop_token st) {
                           return archive::test(one, {}, pf, st);
                       });
        }
        return;
    default: {
        archive::CompressOptions o;
        switch (a) {
        case A::CompressZip: case A::CompressZipAndDelete: o.format = archive::Format::Zip; break;
        case A::CompressTarZst: case A::CompressTarZstAndDelete: o.format = archive::Format::TarZst; break;
        default: o.format = archive::Format::SevenZip; break;
        }
        o.removeOriginals = a == A::Compress7zAndDelete || a == A::CompressZipAndDelete || a == A::CompressTarZstAndDelete;
        const fs::path dest = archive::defaultArchivePath(sel, o.format);
        runArchive(tr("compressing to %1").arg(FromW(dest.filename().wstring())),
                   [sel, dest, o](const archive::ProgressFn& pf, std::stop_token st) {
                       return archive::compress(sel, dest, o, pf, st);
                   });
        return;
    }
    }
}

void Integration::openArchive(const QString& path)
{
    const fs::path one = ToPath(path);
    runArchive(tr("opening %1").arg(QFileInfo(path).fileName()),
               [one](const archive::ProgressFn& pf, std::stop_token st) {
                   return archive::openOnDoubleClick(one, pf, st);
               });
}

QVariantList Integration::listArchive(const QString& path)
{
    QVariantList out;
    const archive::Listing l = archive::listEntries(ToPath(path));
    if (!l.ok) {
        Q_EMIT message(tr("cannot list %1: %2").arg(QFileInfo(path).fileName(), FromW(l.trouble)),
                       QStringLiteral("error"));
        return out;
    }
    for (const archive::Entry& e : l.entries) {
        out.append(QVariantMap{{QStringLiteral("path"), FromW(e.path)},
                               {QStringLiteral("size"), e.sizeKnown ? double(e.size) : -1.0},
                               {QStringLiteral("isDir"), e.isDir}});
    }
    return out;
}

void Integration::cancelArchive()
{
    for (auto& j : jobs_) {
        j->cancel();
    }
}

bool Integration::altHeld() const
{
    return (GetKeyState(VK_MENU) & 0x8000) != 0;
}

// ----------------------------------------------------------- collections ---

void Integration::bindShelf(QObject* shelf)
{
    auto* model = qobject_cast<collections::ShelfModel*>(shelf);
    if (!model) {
        return;
    }
    connect(model, &collections::ShelfModel::transferRequested, this,
            [this](const QStringList& paths, const QString& op, const QString& dest) {
                if (op == u"move") {
                    move(paths, dest);
                } else {
                    copy(paths, dest);
                }
            });
}

void Integration::bindCompare(QObject* compare)
{
    auto* model = qobject_cast<collections::CompareModel*>(compare);
    if (!model) {
        return;
    }
    connect(model, &collections::CompareModel::syncRequested, this, [this](const collections::SyncPlan& plan) {
        // MakeDir comes shallow first, so folders exist before copies land.
        QStringList removals;
        int copies = 0;
        for (const collections::SyncOperation& op : plan.operations) {
            switch (op.kind) {
            case collections::SyncOperation::Kind::MakeDir:
                QDir().mkpath(op.target);
                break;
            case collections::SyncOperation::Kind::Copy:
                core::Operations::instance()->copy({op.source}, QFileInfo(op.target).absolutePath());
                ++copies;
                break;
            case collections::SyncOperation::Kind::Delete:
                removals.append(op.target);
                break;
            }
        }
        if (!removals.isEmpty()) {
            recycle(removals);
        }
        Q_EMIT message(tr("sync queued: %1 copies, %2 removals").arg(copies).arg(removals.size()),
                       QStringLiteral("info"));
    });
}

// ----------------------------------------------------------------- index ---

void Integration::refreshIndexState()
{
    index::IndexClient c;
    const bool on = c.connect(300);
    if (on != indexOnline_) {
        indexOnline_ = on;
        Q_EMIT indexOnlineChanged();
    }
}

QVariantList Integration::justLanded(int n)
{
    QVariantList out;
    index::IndexClient c;
    if (!c.connect(300)) {
        if (indexOnline_) {
            indexOnline_ = false;
            Q_EMIT indexOnlineChanged();
        }
        return out;
    }
    if (auto rows = c.justLanded(static_cast<uint32_t>(n))) {
        for (const index::ClientResult& r : *rows) {
            const QString p = FromW(r.path);
            out.append(QVariantMap{{QStringLiteral("path"), p},
                                   {QStringLiteral("name"), QFileInfo(p).fileName()},
                                   {QStringLiteral("size"), double(r.size)},
                                   {QStringLiteral("folder"), (r.attributes & 0x10) != 0}});
        }
    }
    return out;
}

void Integration::requestFolderSize(const QString& path)
{
    QPointer<Integration> self(this);
    QThreadPool::globalInstance()->start([self, path] {
        index::IndexClient c;
        std::optional<uint64_t> size;
        if (c.connect(500)) {
            size = c.folderSize(QDir::toNativeSeparators(path).toStdWString());
        }
        const double bytes = size ? double(*size) : -1.0;
        QMetaObject::invokeMethod(self, [self, path, bytes] {
            if (self) Q_EMIT self->folderSizeReady(path, bytes);
        }, Qt::QueuedConnection);
    });
}

QString Integration::indexStatus()
{
    index::IndexClient c;
    if (!c.connect(300)) {
        return tr("index service not running");
    }
    auto s = c.status();
    return s ? FromW(*s) : QString();
}

void Integration::openForwarded(const QString& path)
{
    Q_EMIT openRequested(path);
}

}  // namespace sexton
