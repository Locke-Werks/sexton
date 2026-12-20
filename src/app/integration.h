// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

// The seam between the files window and the other lanes: archive actions,
// the index service, the agent-server agent, planned operations, the inspector
// and history. Exposed to QML as the context property `Host`, so the files
// QML needs no compile-time knowledge of any lane.

#include <QObject>
#include <QPointer>
#include <QString>
#include <QStringList>
#include <QVariantList>

#include "sexton/archive.h"

#include <memory>
#include <vector>

namespace sexton::agent { class Client; }
namespace sexton::inspector { class Inspector; class ThumbnailService; }
namespace sexton::history { class HistoryModel; }

namespace sexton {

class Integration : public QObject {
    Q_OBJECT
    Q_PROPERTY(bool indexOnline READ indexOnline NOTIFY indexOnlineChanged FINAL)
    // "agent online", "agent offline: s: through smb", or empty when S: is not mapped.
    Q_PROPERTY(QString agentState READ agentState NOTIFY agentStateChanged FINAL)
    Q_PROPERTY(QObject* inspector READ inspector CONSTANT FINAL)
    Q_PROPERTY(QObject* history READ history CONSTANT FINAL)
    Q_PROPERTY(QObject* thumbnails READ thumbnails CONSTANT FINAL)
    Q_PROPERTY(bool archiveBusy READ archiveBusy NOTIFY archiveBusyChanged FINAL)

public:
    Integration(sexton::agent::Client* agent, sexton::inspector::Inspector* inspector,
                sexton::inspector::ThumbnailService* thumbs, sexton::history::HistoryModel* history,
                QObject* parent = nullptr);
    ~Integration() override;

    bool indexOnline() const { return indexOnline_; }
    QString agentState() const;
    QObject* inspector() const;
    QObject* history() const;
    QObject* thumbnails() const;
    bool archiveBusy() const { return !jobs_.empty(); }

    // Planned operations (sexton::core), or the agent for paths on S: when
    // it is online. Removal is never permanent either way.
    Q_INVOKABLE void recycle(const QStringList& paths);
    Q_INVOKABLE void deletePermanently(const QStringList& paths);
    Q_INVOKABLE void copy(const QStringList& paths, const QString& destination);
    Q_INVOKABLE void move(const QStringList& paths, const QString& destination);
    Q_INVOKABLE bool undo();

    // Archives. menu entries: [{label, action}].
    Q_INVOKABLE bool isArchive(const QString& path) const;
    Q_INVOKABLE QVariantList archiveMenu(const QStringList& paths) const;
    Q_INVOKABLE void archiveAction(int action, const QStringList& paths);
    Q_INVOKABLE void openArchive(const QString& path);
    // [{path, size, isDir}] or [] with archiveTrouble set.
    Q_INVOKABLE QVariantList listArchive(const QString& path);
    Q_INVOKABLE void cancelArchive();
    // Alt held right now: double-click with alt lists an archive instead of opening it.
    Q_INVOKABLE bool altHeld() const;

    // Collections: hand their requests to the queue.
    Q_INVOKABLE void bindShelf(QObject* shelf);
    Q_INVOKABLE void bindCompare(QObject* compare);

    // Index service.
    Q_INVOKABLE QVariantList justLanded(int n = 12);
    Q_INVOKABLE void requestFolderSize(const QString& path);
    Q_INVOKABLE QString indexStatus();
    Q_INVOKABLE void refreshIndexState();

    // Single-instance forwarding: a second sexton.exe asked to open this.
    void openForwarded(const QString& path);

Q_SIGNALS:
    void indexOnlineChanged();
    void agentStateChanged();
    void archiveBusyChanged();
    void message(const QString& text, const QString& kind);
    void archiveProgress(const QString& text, double fraction);
    void archiveFinished(const QString& text, bool ok, const QString& output);
    void folderSizeReady(const QString& path, double bytes);
    void openRequested(const QString& path);

private:
    bool onAgentShare(const QStringList& paths) const;
    void runArchive(const QString& title, sexton::archive::Job::Work work);

    QPointer<sexton::agent::Client> agent_;
    sexton::inspector::Inspector* inspector_;
    sexton::inspector::ThumbnailService* thumbs_;
    sexton::history::HistoryModel* history_;
    bool indexOnline_ = false;
    std::vector<std::unique_ptr<sexton::archive::Job>> jobs_;
};

}  // namespace sexton
