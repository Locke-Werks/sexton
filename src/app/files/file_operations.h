// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include <QObject>
#include <QPointer>
#include <QQmlEngine>
#include <QString>
#include <QStringList>
#include <QVariantList>
#include <QtQml/qqmlregistration.h>

#include <memory>
#include <thread>
#include <vector>

namespace sexton::files {

struct OperationShared;
struct UndoRecord;

// One copy, move, delete, rename or new item, running on its own thread
// through IFileOperation with every Windows dialog suppressed.
//
// Nothing is asked of the user by Windows. Before anything moves, the
// operation checks for name conflicts (and for deletes that could not go to
// the Recycle Bin) and, if there are any, stops in WaitingForDecision with
// `conflicts` filled in. The caller answers each with resolve() or all at
// once with resolveAll(), and the operation carries on. Failures on
// individual items do not stop the others; they are listed in `errors` when
// the operation ends.
//
// Its own thread rather than the app pool: an operation can wait on a person
// for minutes, and copy for hours.
class FileOperation : public QObject {
    Q_OBJECT
    QML_ELEMENT
    QML_UNCREATABLE("Started by FileOperations")
    Q_PROPERTY(int id READ id CONSTANT FINAL)
    Q_PROPERTY(Kind kind READ kind CONSTANT FINAL)
    // "Copying 3 items to Downloads"
    Q_PROPERTY(QString title READ title CONSTANT FINAL)
    Q_PROPERTY(State state READ state NOTIFY stateChanged FINAL)
    Q_PROPERTY(qint64 totalBytes READ totalBytes NOTIFY progressChanged FINAL)
    Q_PROPERTY(qint64 doneBytes READ doneBytes NOTIFY progressChanged FINAL)
    Q_PROPERTY(int totalItems READ totalItems NOTIFY progressChanged FINAL)
    Q_PROPERTY(int doneItems READ doneItems NOTIFY progressChanged FINAL)
    Q_PROPERTY(QString currentItem READ currentItem NOTIFY progressChanged FINAL)
    // 0..1, or -1 while the size is not known yet.
    Q_PROPERTY(double progress READ progress NOTIFY progressChanged FINAL)
    // [{index, kind, source, destination, name, isFolder, sourceSize,
    //   sourceModified, destinationSize, destinationModified, choices,
    //   resolution}]; kind is "exists" (copy, move), "nameTaken" (rename)
    // or "noRecycleBin" (a delete that would be permanent). choices lists
    // the Resolution names that apply.
    Q_PROPERTY(QVariantList conflicts READ conflicts NOTIFY conflictsChanged FINAL)
    // [{path, message, code, accessDenied}]
    Q_PROPERTY(QVariantList errors READ errors NOTIFY errorsChanged FINAL)
    // Paths of what the operation made or moved, in request order, when done.
    Q_PROPERTY(QStringList results READ results NOTIFY stateChanged FINAL)

public:
    enum Kind { Copy, Move, Recycle, Delete, Rename, NewFolder, NewFile, Undo, Restore, Extract, Compress, Link };
    Q_ENUM(Kind)
    enum State { Preparing, WaitingForDecision, Running, Finished, Failed, Cancelled };
    Q_ENUM(State)
    enum Resolution { Unresolved, Skip, Replace, KeepBoth, DeletePermanently };
    Q_ENUM(Resolution)

    ~FileOperation() override;

    [[nodiscard]] int id() const { return id_; }
    [[nodiscard]] Kind kind() const { return kind_; }
    [[nodiscard]] QString title() const { return title_; }
    [[nodiscard]] State state() const { return state_; }
    [[nodiscard]] qint64 totalBytes() const { return total_bytes_; }
    [[nodiscard]] qint64 doneBytes() const { return done_bytes_; }
    [[nodiscard]] int totalItems() const { return total_items_; }
    [[nodiscard]] int doneItems() const { return done_items_; }
    [[nodiscard]] QString currentItem() const { return current_; }
    [[nodiscard]] double progress() const;
    [[nodiscard]] QVariantList conflicts() const { return conflicts_; }
    [[nodiscard]] QVariantList errors() const { return errors_; }
    [[nodiscard]] QStringList results() const { return results_; }
    [[nodiscard]] bool isDone() const { return state_ == Finished || state_ == Failed || state_ == Cancelled; }

    // Stops at the next item boundary, or at once while waiting for a decision.
    Q_INVOKABLE void cancel();
    Q_INVOKABLE void resolve(int conflict, sexton::files::FileOperation::Resolution resolution);
    Q_INVOKABLE void resolveAll(sexton::files::FileOperation::Resolution resolution);

Q_SIGNALS:
    void stateChanged();
    void progressChanged();
    void conflictsChanged();
    void errorsChanged();
    void finished(bool ok);

private:
    friend class FileOperations;
    friend struct OperationRunner;

    FileOperation(int id, Kind kind, QString title, QObject* parent);
    void start(std::shared_ptr<OperationShared> shared);

    // From the operation's thread, by way of the GUI thread.
    void onPrepared(qint64 bytes, int items);
    void onProgress(qint64 bytes, int items, const QString& current);
    void onConflicts(const QVariantList& conflicts);
    void onFinished(State state, const QVariantList& errors, const QStringList& results,
                    std::shared_ptr<UndoRecord> undo);
    void setState(State s);

    int id_;
    Kind kind_;
    QString title_;
    State state_ = Preparing;
    qint64 total_bytes_ = -1;
    qint64 done_bytes_ = 0;
    int total_items_ = 0;
    int done_items_ = 0;
    QString current_;
    QVariantList conflicts_;
    QVariantList errors_;
    QStringList results_;
    std::shared_ptr<OperationShared> shared_;
    std::thread thread_;
};

// Starts file operations and keeps the undo stack for the ones Sexton
// performed (rename, move, copy, new, delete to the Recycle Bin). One per
// process, so an undo in one Files window can take back what another did.
class FileOperations : public QObject {
    Q_OBJECT
    QML_ELEMENT
    QML_SINGLETON
    // Operations not yet finished, oldest first.
    Q_PROPERTY(QList<sexton::files::FileOperation*> active READ active NOTIFY activeChanged FINAL)
    Q_PROPERTY(bool canUndo READ canUndo NOTIFY undoChanged FINAL)
    // "Undo rename", "Undo copy", ...; empty when there is nothing to undo.
    Q_PROPERTY(QString undoText READ undoText NOTIFY undoChanged FINAL)

public:
    explicit FileOperations(QObject* parent);
    ~FileOperations() override;

    static FileOperations* instance();
    static FileOperations* create(QQmlEngine*, QJSEngine*);

    [[nodiscard]] QList<FileOperation*> active() const;
    [[nodiscard]] bool canUndo() const { return !undo_.empty(); }
    [[nodiscard]] QString undoText() const;

    // Sources are parsing paths (the FolderModel's parsingPath role) or
    // "ossid:" item ids (FolderModel.itemIds); destinations are folders on
    // disk.
    Q_INVOKABLE sexton::files::FileOperation* copy(const QStringList& sources, const QString& destination);
    Q_INVOKABLE sexton::files::FileOperation* move(const QStringList& sources, const QString& destination);
    Q_INVOKABLE sexton::files::FileOperation* recycle(const QStringList& paths);
    Q_INVOKABLE sexton::files::FileOperation* deletePermanently(const QStringList& paths);
    Q_INVOKABLE sexton::files::FileOperation* rename(const QString& path, const QString& newName);
    // An empty name means "New folder" / "New Text Document.txt"; a name
    // that is taken becomes "name (2)".
    Q_INVOKABLE sexton::files::FileOperation* newFolder(const QString& folder, const QString& name = {});
    Q_INVOKABLE sexton::files::FileOperation* newFile(const QString& folder, const QString& name = {});
    // Items in the Recycle Bin (FolderModel.itemIds of its rows) go back to
    // where they were deleted from, recreating that folder if it is gone. A
    // name taken there since is asked about like any copy's.
    Q_INVOKABLE sexton::files::FileOperation* restore(const QStringList& items);
    // Everything in a .zip copied out into `destination`, which is created
    // if missing. `results` holds the destination.
    Q_INVOKABLE sexton::files::FileOperation* extract(const QString& zip, const QString& destination);
    // A new .zip beside the first item holding all of them, named after the
    // first ("name.zip", "name (2).zip" if that is taken). `results` holds
    // the archive's path.
    Q_INVOKABLE sexton::files::FileOperation* compress(const QStringList& sources);
    // A shortcut to each source in `folder`, named as Explorer names them
    // ("name - Shortcut.lnk"); what a drop with Alt makes.
    Q_INVOKABLE sexton::files::FileOperation* createShortcuts(const QStringList& sources, const QString& folder);

    // Takes back the most recent recorded operation; null when there is none.
    Q_INVOKABLE sexton::files::FileOperation* undo();

    // Why `name` cannot be a file name, or empty if it can.
    Q_INVOKABLE static QString validateName(const QString& name);

Q_SIGNALS:
    void activeChanged();
    void undoChanged();
    void operationFinished(sexton::files::FileOperation* operation);

private:
    friend class FileOperation;

    FileOperation* launch(int kind, const QString& title, std::shared_ptr<OperationShared> shared);
    void finished(FileOperation* op, std::shared_ptr<UndoRecord> undo);

    int next_id_ = 1;
    QList<QPointer<FileOperation>> active_;
    QList<QPointer<FileOperation>> recent_;
    std::vector<std::shared_ptr<UndoRecord>> undo_;
};

}  // namespace sexton::files
