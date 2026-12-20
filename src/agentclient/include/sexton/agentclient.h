// SPDX-License-Identifier: GPL-3.0-or-later
//
// sexton_agentclient: the Windows side of sexton-agent on the storage host.
//
// One Client owns one `ssh -T sexton@host` child. The server side of that
// key is a forced command, so the pipe speaks only the agent protocol:
// 4-byte big-endian length + one JSON object, both directions.
//
// What it gives the app:
//   - a live index of the whole share (path -> dir/size/mtime), seeded from a
//     saved copy on disk and kept current by the kernel's change stream, so
//     the share is never crawled over SMB;
//   - batch rename/move/trash/restore as one request;
//   - server-side hashing (only the digest crosses the network);
//   - server-side extract and compress.
//
// When the agent is unreachable the saved index stays usable (isOnline()
// false, index() still filled) and the app falls back to plain SMB for
// everything else.
//
// Paths: the public API takes and returns Windows paths under localRoot
// (default "S:\\"). Entry::path and Change paths are agent-relative
// ("files/a/b.txt"); toLocal()/toRemote() convert.
//
// Threading: all of this lives on the thread that owns the Client (normally
// the GUI thread). Callbacks and signals fire on that thread.

#pragma once

#include <QHash>
#include <QJsonObject>
#include <QList>
#include <QObject>
#include <QProcess>
#include <QString>
#include <QStringList>
#include <QTimer>

#include <functional>
#include <optional>

namespace sexton::agent {

struct Options {
    QString sshExe;      // empty: %SystemRoot%\System32\OpenSSH\ssh.exe, else "ssh" on PATH
    QString host;        // empty: %SEXTON_AGENT_HOST%; still empty means no agent
    QString user = QStringLiteral("sexton");
    QString keyFile;     // empty: %USERPROFILE%\.ssh\sexton_ed25519
    QString localRoot = QStringLiteral("S:\\");
    QString cacheDir;    // empty: %LOCALAPPDATA%\Sexton\agent-index
    bool autoReconnect = true;
};

struct Entry {
    QString path;        // agent-relative, '/' separated
    bool dir = false;
    qint64 size = 0;
    qint64 mtime = 0;    // unix seconds
};

struct Change {
    quint64 seq = 0;
    bool removed = false;
    Entry entry;         // for removals only path and dir are meaningful
};

struct BatchOp {
    enum class Kind { Rename, Trash, Restore, Mkdir, Purge };
    Kind kind = Kind::Rename;
    QString a;           // local path (Restore: trash ref "<stamp>/<rel>", Purge: stamp)
    QString b;           // Rename destination, local path
    bool parents = false;

    static BatchOp rename(const QString& from, const QString& to, bool makeParents = false)
    { return {Kind::Rename, from, to, makeParents}; }
    static BatchOp trash(const QString& path) { return {Kind::Trash, path, {}, false}; }
    static BatchOp restore(const QString& trashRef) { return {Kind::Restore, trashRef, {}, false}; }
    static BatchOp mkdir(const QString& path) { return {Kind::Mkdir, path, {}, false}; }
    static BatchOp purge(const QString& stamp) { return {Kind::Purge, stamp, {}, false}; }
};

struct BatchResult {
    int ok = 0;
    int failed = 0;
    int total = 0;
    QString trashStamp;                  // set when any item went to trash
    QList<QPair<int, QString>> errors;   // item index, message
    QString error;                       // whole-request failure (disconnect etc.)
};

struct HashResult {
    QString localPath;
    qint64 size = 0;
    QString blake3;      // lowercase hex, empty if not requested
    QString sha256;
    QString error;
};

class Client : public QObject {
    Q_OBJECT
public:
    explicit Client(Options opts = {}, QObject* parent = nullptr);
    ~Client() override;

    // Loads the saved index (if any) and starts the ssh child. Safe to call again.
    void start();
    // Saves the index and ends the ssh child. No reconnect afterwards.
    void stop();

    bool isOnline() const { return m_online; }
    bool isIndexLive() const { return m_live; }
    const QHash<QString, Entry>& index() const { return m_index; }
    quint64 seq() const { return m_seq; }
    QString cacheFile() const;

    std::optional<QString> toRemote(const QString& localPath) const;
    QString toLocal(const QString& remotePath) const;

    // Case-insensitive substring match on the file name over the local index.
    // Works offline.
    QList<Entry> searchLocal(const QString& needle, int limit = 500, const QString& underLocal = {}) const;

    using FrameFn = std::function<void(const QJsonObject&)>;
    // Raw access: sends {op,...}, calls onFrame for every reply frame; the last
    // one has "done": true. Returns the request id, or -1 if offline.
    qint64 request(QJsonObject req, FrameFn onFrame);
    void cancel(qint64 id);

    // Server search; offline it answers from searchLocal() before returning.
    qint64 search(const QString& needle, int limit,
                  std::function<void(QList<Entry>, bool truncated)> done);
    qint64 batch(const QList<BatchOp>& ops, std::function<void(BatchResult)> done,
                 std::function<void(int completed, int total)> progress = {}, bool stopOnError = false);
    qint64 hash(const QStringList& localPaths, std::function<void(HashResult)> each,
                std::function<void(int ok, int failed, QString error)> done,
                bool blake3 = true, bool sha256 = true);
    qint64 extract(const QString& archiveLocal, const QString& destDirLocal,
                   std::function<void(int percent)> progress, std::function<void(QString error)> done);
    qint64 compress(const QStringList& localPaths, const QString& destArchiveLocal, int level,
                    std::function<void(int percent)> progress, std::function<void(QString error)> done);

Q_SIGNALS:
    void onlineChanged(bool online);
    // The index was replaced wholesale (snapshot after a resync, or cache load).
    void indexReset();
    // One live change, already applied to index().
    void changed(const sexton::agent::Change& c);
    void errorOccurred(const QString& message);

private:
    void spawn();
    void onReadyRead();
    void onFinished();
    void handleFrame(const QJsonObject& f);
    void send(const QJsonObject& o);
    void subscribe();
    void requestSnapshot();
    void applyChange(const QJsonObject& f);
    bool loadCache();
    void saveCache();
    void failAllPending(const QString& why);

    Options m_opts;
    QProcess* m_proc = nullptr;
    QByteArray m_buf;
    qint64 m_nextId = 1;
    QHash<qint64, FrameFn> m_pending;
    QHash<QString, Entry> m_index;
    quint64 m_seq = 0;
    quint64 m_generation = 0;
    bool m_online = false;
    bool m_live = false;
    bool m_stopping = false;
    bool m_dirty = false;
    // Snapshot in flight: entries collect here and changes queue until done.
    bool m_snapshotting = false;
    QHash<QString, Entry> m_snap;
    QList<QJsonObject> m_queued;
    qint64 m_subId = -1;
    int m_backoffMs = 1000;
    QTimer m_saveTimer;
    QTimer m_reconnectTimer;
};

} // namespace sexton::agent

Q_DECLARE_METATYPE(sexton::agent::Change)
