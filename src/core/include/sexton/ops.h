// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

// QML face of sexton_core, module Sexton.Ops:
//   Operations (singleton)  recycle/deletePermanently/copy/move -> PlanSession
//   PlanSession             one plan under review; rows for PlanReview.qml
//   OpQueue                 the one queue; a list model for QueueView.qml
//   LockWatch               who holds a file; end it or wait for release

#include "sexton/core.h"

#include <QAbstractListModel>
#include <QObject>
#include <QPointer>
#include <QQmlEngine>
#include <QTimer>
#include <QVariantList>
#include <QtQml/qqmlregistration.h>

#include <memory>
#include <mutex>
#include <thread>
#include <condition_variable>
#include <deque>

namespace sexton::core {

class OpQueue;

class PlanSession : public QObject {
    Q_OBJECT
    QML_ELEMENT
    QML_UNCREATABLE("Made by Operations")
    Q_PROPERTY(bool ready READ ready NOTIFY changed FINAL)
    Q_PROPERTY(QString heading READ heading NOTIFY changed FINAL)
    // "88.2 GB · nothing has changed yet"
    Q_PROPERTY(QString summary READ summary NOTIFY changed FINAL)
    // [{count, title, detail, loss, choices: [{id, label}], choice}]
    Q_PROPERTY(QVariantList rows READ rows NOTIFY changed FINAL)
    Q_PROPERTY(QString acceptLabel READ acceptLabel NOTIFY changed FINAL)
    Q_PROPERTY(QString cancelLabel READ cancelLabel NOTIFY changed FINAL)
    // "you can undo this" / "this can't be undone"
    Q_PROPERTY(QString footnote READ footnote NOTIFY changed FINAL)
    Q_PROPERTY(bool reversible READ reversible NOTIFY changed FINAL)

public:
    PlanSession(OpQueue* queue, QObject* parent);

    bool ready() const { return ready_; }
    QString heading() const { return plan_.heading(); }
    QString summary() const;
    QVariantList rows() const;
    QString acceptLabel() const { return plan_.acceptLabel(); }
    QString cancelLabel() const { return plan_.cancelLabel(); }
    QString footnote() const;
    bool reversible() const { return plan_.reversible(); }

    const Plan& plan() const { return plan_; }
    void setPlan(Plan plan);

    // Applies to every finding in that row.
    Q_INVOKABLE void choose(int row, const QString& choice);
    Q_INVOKABLE void accept();
    Q_INVOKABLE void cancel();

Q_SIGNALS:
    void changed();
    void accepted();
    void cancelled();

private:
    std::vector<std::vector<int>> groups() const;

    QPointer<OpQueue> queue_;
    Plan plan_;
    bool ready_ = false;
};

class OpQueue : public QAbstractListModel {
    Q_OBJECT
    QML_ELEMENT
    QML_UNCREATABLE("Operations.queue")
    Q_PROPERTY(bool paused READ paused WRITE setPaused NOTIFY pausedChanged FINAL)
    Q_PROPERTY(int count READ rowCount NOTIFY countChanged FINAL)

public:
    enum Role {
        TitleRole = Qt::UserRole + 1,
        StateRole,      // queued running paused waiting done failed cancelled
        DetailRole,     // "746 of 1,204 · verified as it goes"
        RateRole,       // bytes per second
        EtaRole,        // seconds, -1 unknown
        DoneBytesRole,
        TotalBytesRole,
        DoneFilesRole,
        TotalFilesRole,
        ProgressRole,   // 0..1
        StuckRole,      // red: waiting on a holder or failed
    };

    explicit OpQueue(QObject* parent = nullptr);
    ~OpQueue() override;

    int rowCount(const QModelIndex& = {}) const override;
    QVariant data(const QModelIndex& index, int role) const override;
    QHash<int, QByteArray> roleNames() const override;

    bool paused() const { return paused_; }
    void setPaused(bool p);

    int enqueue(Plan plan);
    Q_INVOKABLE void pause(int row);
    Q_INVOKABLE void resume(int row);
    Q_INVOKABLE void cancel(int row);
    // Removes one row that is done, failed or cancelled; any other stays.
    Q_INVOKABLE void dismiss(int row);
    // Removes every row that is done, failed or cancelled.
    Q_INVOKABLE void clearFinished();

Q_SIGNALS:
    void pausedChanged();
    void countChanged();
    // "moved 1,204 files"; undoable when it went to the undo stack
    void finished(const QString& text, bool ok, bool undoable);
    // A row became done, failed or cancelled. Unlike finished(), this also
    // covers a job cancelled before it ever ran, which has no result to tell.
    void settled();

public:
    // Called on the GUI thread with each finished job's undo record.
    std::function<void(UndoRecord)> onUndo;

private:
    struct Job;
    void worker();
    void refresh(const std::shared_ptr<Job>& job);
    int rowOf(const Job* job) const;
    bool settledAt(int row) const;
    void removeRow(int row);

    std::vector<std::shared_ptr<Job>> jobs_;
    std::deque<std::shared_ptr<Job>> pending_;
    std::mutex mutex_;
    std::condition_variable cv_;
    bool quit_ = false;
    bool paused_ = false;
    std::thread thread_;
};

class LockWatch : public QObject {
    Q_OBJECT
    QML_ELEMENT
    Q_PROPERTY(QString path READ path WRITE setPath NOTIFY pathChanged FINAL)
    // [{pid, name, needsElevation}]
    Q_PROPERTY(QVariantList holders READ holders NOTIFY holdersChanged FINAL)
    Q_PROPERTY(bool waiting READ waiting NOTIFY waitingChanged FINAL)

public:
    explicit LockWatch(QObject* parent = nullptr);
    QString path() const { return path_; }
    void setPath(const QString& p);
    QVariantList holders() const;
    bool waiting() const { return timer_.isActive(); }

    Q_INVOKABLE void refresh();
    // Ends the holder at `index`; UAC only when the holder needs it.
    Q_INVOKABLE bool endHolder(int index);
    // Polls until free, then emits released().
    Q_INVOKABLE void waitForRelease();
    Q_INVOKABLE void stopWaiting();

Q_SIGNALS:
    void pathChanged();
    void holdersChanged();
    void waitingChanged();
    void released(const QString& path);

private:
    QString path_;
    std::vector<LockHolder> holders_;
    QTimer timer_;
};

class Operations : public QObject {
    Q_OBJECT
    QML_ELEMENT
    QML_SINGLETON
    Q_PROPERTY(sexton::core::OpQueue* queue READ queue CONSTANT FINAL)
    Q_PROPERTY(bool canUndo READ canUndo NOTIFY undoChanged FINAL)
    Q_PROPERTY(QString undoText READ undoText NOTIFY undoChanged FINAL)

public:
    explicit Operations(QObject* parent = nullptr);
    static Operations* create(QQmlEngine*, QJSEngine*);
    static Operations* instance();

    OpQueue* queue() const { return queue_; }
    bool canUndo() const { return !undo_.empty(); }
    QString undoText() const { return undo_.empty() ? QString() : undo_.back().text; }

    // Each plans off the GUI thread. With no findings the plan goes straight
    // to the queue; otherwise reviewRequired(session) asks the view.
    Q_INVOKABLE sexton::core::PlanSession* recycle(const QStringList& paths);
    Q_INVOKABLE sexton::core::PlanSession* deletePermanently(const QStringList& paths);
    Q_INVOKABLE sexton::core::PlanSession* copy(const QStringList& sources, const QString& destination);
    Q_INVOKABLE sexton::core::PlanSession* move(const QStringList& sources, const QString& destination);
    Q_INVOKABLE bool undo();

Q_SIGNALS:
    void reviewRequired(sexton::core::PlanSession* session);
    void undoChanged();

private:
    PlanSession* start(OpKind op, const QStringList& sources, const QString& destination);

    OpQueue* queue_;
    std::vector<UndoRecord> undo_;
};

}  // namespace sexton::core
