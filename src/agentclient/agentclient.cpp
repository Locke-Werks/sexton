// SPDX-License-Identifier: GPL-3.0-or-later
#include "sexton/agentclient.h"

#include <QDataStream>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QSaveFile>
#include <QStandardPaths>
#include <QtEndian>

namespace sexton::agent {

namespace {

constexpr quint32 kCacheMagic = 0x53584149; // "SXAI"
constexpr quint32 kCacheVersion = 1;

Entry entryFromArray(const QJsonArray& a)
{
    Entry e;
    e.path = a.at(0).toString();
    e.dir = a.at(1).toBool();
    e.size = a.at(2).toInteger();
    e.mtime = a.at(3).toInteger();
    return e;
}

QString envPath(const char* var)
{
    return QDir::fromNativeSeparators(qEnvironmentVariable(var));
}

} // namespace

Client::Client(Options opts, QObject* parent) : QObject(parent), m_opts(std::move(opts))
{
    qRegisterMetaType<sexton::agent::Change>();
    if (m_opts.sshExe.isEmpty()) {
        const QString sys = envPath("SystemRoot") + QStringLiteral("/System32/OpenSSH/ssh.exe");
        m_opts.sshExe = QFileInfo::exists(sys) ? sys : QStringLiteral("ssh");
    }
    if (m_opts.host.isEmpty())
        m_opts.host = qEnvironmentVariable("SEXTON_AGENT_HOST");
    if (m_opts.keyFile.isEmpty())
        m_opts.keyFile = envPath("USERPROFILE") + QStringLiteral("/.ssh/sexton_ed25519");
    if (m_opts.cacheDir.isEmpty())
        m_opts.cacheDir = envPath("LOCALAPPDATA") + QStringLiteral("/Sexton/agent-index");
    if (!m_opts.localRoot.endsWith(QLatin1Char('\\')))
        m_opts.localRoot += QLatin1Char('\\');

    // Saving on every change would rewrite a large file per keystroke-sized
    // event; a coarse timer bounds the loss to half a minute of changes, and
    // a resync repairs even that.
    m_saveTimer.setInterval(30'000);
    connect(&m_saveTimer, &QTimer::timeout, this, [this] { if (m_dirty) saveCache(); });
    m_reconnectTimer.setSingleShot(true);
    connect(&m_reconnectTimer, &QTimer::timeout, this, &Client::spawn);
}

Client::~Client()
{
    stop();
}

QString Client::cacheFile() const
{
    return m_opts.cacheDir + QLatin1Char('/') + m_opts.host + QStringLiteral(".bin");
}

void Client::start()
{
    if (m_opts.host.isEmpty())
        return;
    m_stopping = false;
    if (m_index.isEmpty() && loadCache())
        Q_EMIT indexReset();
    m_saveTimer.start();
    if (!m_proc)
        spawn();
}

void Client::stop()
{
    m_stopping = true;
    m_reconnectTimer.stop();
    m_saveTimer.stop();
    if (m_dirty)
        saveCache();
    if (m_proc) {
        QProcess* p = m_proc;
        m_proc = nullptr;
        p->disconnect(this);
        p->closeWriteChannel();
        if (!p->waitForFinished(2000))
            p->kill();
        p->waitForFinished(1000);
        delete p;
    }
    failAllPending(QStringLiteral("stopped"));
    if (m_online) {
        m_online = false;
        m_live = false;
        Q_EMIT onlineChanged(false);
    }
}

void Client::spawn()
{
    if (m_proc || m_stopping)
        return;
    m_proc = new QProcess(this);
    m_buf.clear();
    const QStringList args{
        QStringLiteral("-T"),
        QStringLiteral("-o"), QStringLiteral("BatchMode=yes"),
        QStringLiteral("-o"), QStringLiteral("IdentitiesOnly=yes"),
        QStringLiteral("-o"), QStringLiteral("ConnectTimeout=10"),
        QStringLiteral("-o"), QStringLiteral("ServerAliveInterval=15"),
        QStringLiteral("-o"), QStringLiteral("ServerAliveCountMax=3"),
        QStringLiteral("-i"), QDir::toNativeSeparators(m_opts.keyFile),
        m_opts.user + QLatin1Char('@') + m_opts.host,
    };
    connect(m_proc, &QProcess::readyReadStandardOutput, this, &Client::onReadyRead);
    connect(m_proc, &QProcess::finished, this, &Client::onFinished);
    connect(m_proc, &QProcess::errorOccurred, this, [this](QProcess::ProcessError e) {
        if (e == QProcess::FailedToStart)
            onFinished();
    });
    m_proc->setProcessChannelMode(QProcess::SeparateChannels);
    m_proc->start(m_opts.sshExe, args);

    // The broker answers hello only after ssh authenticated, so its reply is
    // what marks the link online, not the process starting.
    QJsonObject hello{{QStringLiteral("op"), QStringLiteral("hello")}};
    const qint64 id = m_nextId++;
    hello[QStringLiteral("id")] = id;
    m_pending.insert(id, [this](const QJsonObject& f) {
        if (f.contains(QStringLiteral("error")))
            return;
        m_backoffMs = 1000;
        if (!m_online) {
            m_online = true;
            Q_EMIT onlineChanged(true);
        }
        subscribe();
    });
    send(hello);
}

void Client::onFinished()
{
    if (!m_proc)
        return;
    const QString err = QString::fromLocal8Bit(m_proc->readAllStandardError()).trimmed();
    m_proc->deleteLater();
    m_proc = nullptr;
    m_subId = -1;
    m_snapshotting = false;
    m_snap.clear();
    m_queued.clear();
    failAllPending(QStringLiteral("disconnected"));
    if (!err.isEmpty())
        Q_EMIT errorOccurred(err);
    if (m_online || m_live) {
        m_online = false;
        m_live = false;
        Q_EMIT onlineChanged(false);
    }
    if (m_dirty)
        saveCache();
    if (m_opts.autoReconnect && !m_stopping) {
        m_reconnectTimer.start(m_backoffMs);
        m_backoffMs = qMin(m_backoffMs * 2, 60'000);
    }
}

void Client::failAllPending(const QString& why)
{
    const auto pending = std::exchange(m_pending, {});
    QJsonObject f{{QStringLiteral("done"), true}, {QStringLiteral("error"), why}};
    for (const auto& fn : pending)
        if (fn)
            fn(f);
}

void Client::send(const QJsonObject& o)
{
    if (!m_proc)
        return;
    const QByteArray body = QJsonDocument(o).toJson(QJsonDocument::Compact);
    char len[4];
    qToBigEndian<quint32>(quint32(body.size()), len);
    m_proc->write(len, 4);
    m_proc->write(body);
}

void Client::onReadyRead()
{
    if (!m_proc)
        return;
    m_buf += m_proc->readAllStandardOutput();
    qsizetype off = 0;
    while (m_buf.size() - off >= 4) {
        const quint32 n = qFromBigEndian<quint32>(m_buf.constData() + off);
        if (m_buf.size() - off - 4 < qsizetype(n))
            break;
        const QJsonDocument d = QJsonDocument::fromJson(QByteArray::fromRawData(m_buf.constData() + off + 4, n));
        off += 4 + n;
        if (d.isObject())
            handleFrame(d.object());
    }
    m_buf.remove(0, off);
}

void Client::handleFrame(const QJsonObject& f)
{
    const qint64 id = f.value(QStringLiteral("id")).toInteger(-1);
    auto it = m_pending.find(id);
    if (it == m_pending.end())
        return;
    FrameFn fn = it.value();
    if (f.value(QStringLiteral("done")).toBool())
        m_pending.erase(it);
    if (fn)
        fn(f);
}

qint64 Client::request(QJsonObject req, FrameFn onFrame)
{
    if (!m_proc || !m_online)
        return -1;
    const qint64 id = m_nextId++;
    req[QStringLiteral("id")] = id;
    m_pending.insert(id, std::move(onFrame));
    send(req);
    return id;
}

void Client::cancel(qint64 id)
{
    if (!m_pending.contains(id))
        return;
    request({{QStringLiteral("op"), QStringLiteral("cancel")}, {QStringLiteral("target"), id}}, {});
}

// ---- index -------------------------------------------------------------

void Client::subscribe()
{
    QJsonObject req{{QStringLiteral("op"), QStringLiteral("subscribe")}};
    if (m_generation) {
        req[QStringLiteral("since")] = qint64(m_seq);
        req[QStringLiteral("generation")] = qint64(m_generation);
    }
    m_subId = request(req, [this](const QJsonObject& f) {
        const QString ev = f.value(QStringLiteral("ev")).toString();
        if (ev == QLatin1String("hello")) {
            // With a saved index the replay that follows brings it current;
            // without one, a resync and snapshot come next.
            m_live = m_generation != 0;
            return;
        }
        if (ev == QLatin1String("resync")) {
            m_live = false;
            requestSnapshot();
            return;
        }
        if (ev == QLatin1String("change")) {
            if (m_snapshotting)
                m_queued.append(f);
            else
                applyChange(f);
            return;
        }
        if (f.value(QStringLiteral("done")).toBool()) {
            m_live = false;
            m_subId = -1;
        }
    });
}

void Client::requestSnapshot()
{
    if (m_snapshotting)
        return;
    m_snapshotting = true;
    m_snap.clear();
    m_queued.clear();
    request({{QStringLiteral("op"), QStringLiteral("snapshot")}}, [this](const QJsonObject& f) {
        if (f.value(QStringLiteral("ev")).toString() == QLatin1String("entries")) {
            const QJsonArray items = f.value(QStringLiteral("items")).toArray();
            for (const auto& v : items) {
                Entry e = entryFromArray(v.toArray());
                m_snap.insert(e.path, e);
            }
            return;
        }
        if (!f.value(QStringLiteral("done")).toBool())
            return;
        m_snapshotting = false;
        if (f.contains(QStringLiteral("error"))) {
            m_snap.clear();
            m_queued.clear();
            Q_EMIT errorOccurred(f.value(QStringLiteral("error")).toString());
            return;
        }
        m_index = std::move(m_snap);
        m_snap = {};
        m_seq = quint64(f.value(QStringLiteral("seq")).toInteger());
        m_generation = quint64(f.value(QStringLiteral("generation")).toInteger());
        // Changes that arrived during the snapshot and are newer than it.
        const auto queued = std::exchange(m_queued, {});
        m_live = true;
        Q_EMIT indexReset();
        for (const auto& q : queued)
            applyChange(q);
        saveCache();
    });
}

void Client::applyChange(const QJsonObject& f)
{
    const quint64 seq = quint64(f.value(QStringLiteral("seq")).toInteger());
    if (seq <= m_seq)
        return;
    m_seq = seq;
    Change c;
    c.seq = seq;
    c.entry.path = f.value(QStringLiteral("path")).toString();
    c.entry.dir = f.value(QStringLiteral("dir")).toBool();
    if (f.value(QStringLiteral("kind")).toString() == QLatin1String("remove")) {
        c.removed = true;
        m_index.remove(c.entry.path);
        if (c.entry.dir) {
            const QString prefix = c.entry.path + QLatin1Char('/');
            m_index.removeIf([&](auto it) { return it.key().startsWith(prefix); });
        }
    } else {
        c.entry.size = f.value(QStringLiteral("size")).toInteger();
        c.entry.mtime = f.value(QStringLiteral("mtime")).toInteger();
        m_index.insert(c.entry.path, c.entry);
    }
    m_dirty = true;
    Q_EMIT changed(c);
}

QList<Entry> Client::searchLocal(const QString& needle, int limit, const QString& underLocal) const
{
    QString prefix;
    if (!underLocal.isEmpty()) {
        auto r = toRemote(underLocal);
        if (!r)
            return {};
        prefix = r->isEmpty() ? QString() : *r + QLatin1Char('/');
    }
    QList<Entry> out;
    for (auto it = m_index.cbegin(); it != m_index.cend(); ++it) {
        const QString& k = it.key();
        if (!prefix.isEmpty() && !k.startsWith(prefix))
            continue;
        if (k.startsWith(QLatin1String(".sexton-trash")))
            continue;
        const QStringView name = QStringView(k).mid(k.lastIndexOf(QLatin1Char('/')) + 1);
        if (name.contains(needle, Qt::CaseInsensitive)) {
            out.append(it.value());
            if (out.size() >= limit)
                break;
        }
    }
    return out;
}

bool Client::loadCache()
{
    QFile f(cacheFile());
    if (!f.open(QIODevice::ReadOnly))
        return false;
    QDataStream in(&f);
    in.setVersion(QDataStream::Qt_6_5);
    quint32 magic = 0, ver = 0;
    quint64 gen = 0, seq = 0;
    qint64 count = 0;
    in >> magic >> ver >> gen >> seq >> count;
    if (magic != kCacheMagic || ver != kCacheVersion || count < 0)
        return false;
    QHash<QString, Entry> idx;
    idx.reserve(count);
    for (qint64 i = 0; i < count && in.status() == QDataStream::Ok; ++i) {
        Entry e;
        in >> e.path >> e.dir >> e.size >> e.mtime;
        idx.insert(e.path, e);
    }
    if (in.status() != QDataStream::Ok)
        return false;
    m_index = std::move(idx);
    m_generation = gen;
    m_seq = seq;
    return true;
}

void Client::saveCache()
{
    QDir().mkpath(m_opts.cacheDir);
    QSaveFile f(cacheFile());
    if (!f.open(QIODevice::WriteOnly))
        return;
    QDataStream out(&f);
    out.setVersion(QDataStream::Qt_6_5);
    out << kCacheMagic << kCacheVersion << quint64(m_generation) << quint64(m_seq) << qint64(m_index.size());
    for (const auto& e : m_index)
        out << e.path << e.dir << e.size << e.mtime;
    if (f.commit())
        m_dirty = false;
}

// ---- paths -------------------------------------------------------------

std::optional<QString> Client::toRemote(const QString& localPath) const
{
    QString p = QDir::toNativeSeparators(localPath);
    const QString unc = QStringLiteral("\\\\") + m_opts.host + QStringLiteral("\\storage\\");
    QString rest;
    if (p.startsWith(m_opts.localRoot, Qt::CaseInsensitive))
        rest = p.mid(m_opts.localRoot.size());
    else if (p.compare(m_opts.localRoot.chopped(1), Qt::CaseInsensitive) == 0)
        rest.clear();
    else if (p.startsWith(unc, Qt::CaseInsensitive))
        rest = p.mid(unc.size());
    else
        return std::nullopt;
    while (rest.endsWith(QLatin1Char('\\')))
        rest.chop(1);
    rest.replace(QLatin1Char('\\'), QLatin1Char('/'));
    for (const auto& c : QStringView(rest).split(QLatin1Char('/')))
        if (c == QLatin1String("..") || c == QLatin1String("."))
            return std::nullopt;
    return rest;
}

QString Client::toLocal(const QString& remotePath) const
{
    QString r = remotePath;
    r.replace(QLatin1Char('/'), QLatin1Char('\\'));
    return m_opts.localRoot + r;
}

// ---- typed wrappers ----------------------------------------------------

qint64 Client::search(const QString& needle, int limit, std::function<void(QList<Entry>, bool)> done)
{
    const qint64 id = request({{QStringLiteral("op"), QStringLiteral("search")},
                               {QStringLiteral("q"), needle},
                               {QStringLiteral("limit"), limit}},
                              [done, acc = std::make_shared<QList<Entry>>()](const QJsonObject& f) {
                                  for (const auto& v : f.value(QStringLiteral("items")).toArray())
                                      acc->append(entryFromArray(v.toArray()));
                                  if (f.value(QStringLiteral("done")).toBool() && done)
                                      done(*acc, f.value(QStringLiteral("truncated")).toBool());
                              });
    if (id < 0 && done) {
        const auto r = searchLocal(needle, limit);
        done(r, r.size() >= limit);
    }
    return id;
}

qint64 Client::batch(const QList<BatchOp>& ops, std::function<void(BatchResult)> done,
                     std::function<void(int, int)> progress, bool stopOnError)
{
    QJsonArray items;
    for (const auto& op : ops) {
        QJsonObject o;
        auto remote = [&](const QString& p) { return toRemote(p).value_or(QString()); };
        switch (op.kind) {
        case BatchOp::Kind::Rename:
            o = {{QStringLiteral("op"), QStringLiteral("rename")}, {QStringLiteral("from"), remote(op.a)},
                 {QStringLiteral("to"), remote(op.b)}, {QStringLiteral("parents"), op.parents}};
            break;
        case BatchOp::Kind::Trash:
            o = {{QStringLiteral("op"), QStringLiteral("trash")}, {QStringLiteral("path"), remote(op.a)}};
            break;
        case BatchOp::Kind::Restore:
            o = {{QStringLiteral("op"), QStringLiteral("restore")}, {QStringLiteral("trash"), op.a}};
            break;
        case BatchOp::Kind::Mkdir:
            o = {{QStringLiteral("op"), QStringLiteral("mkdir")}, {QStringLiteral("path"), remote(op.a)}};
            break;
        case BatchOp::Kind::Purge:
            o = {{QStringLiteral("op"), QStringLiteral("purge")}, {QStringLiteral("stamp"), op.a}};
            break;
        }
        items.append(o);
    }
    auto res = std::make_shared<BatchResult>();
    res->total = int(ops.size());
    const qint64 id = request({{QStringLiteral("op"), QStringLiteral("batch")},
                               {QStringLiteral("items"), items},
                               {QStringLiteral("stop_on_error"), stopOnError}},
                              [res, done, progress](const QJsonObject& f) {
                                  const QString ev = f.value(QStringLiteral("ev")).toString();
                                  if (ev == QLatin1String("progress")) {
                                      if (progress)
                                          progress(f.value(QStringLiteral("completed")).toInt(),
                                                   f.value(QStringLiteral("total")).toInt());
                                  } else if (ev == QLatin1String("item")) {
                                      res->errors.append({f.value(QStringLiteral("index")).toInt(),
                                                          f.value(QStringLiteral("error")).toString()});
                                  }
                                  if (!f.value(QStringLiteral("done")).toBool())
                                      return;
                                  res->ok = f.value(QStringLiteral("ok")).toInt();
                                  res->failed = f.value(QStringLiteral("failed")).toInt();
                                  res->trashStamp = f.value(QStringLiteral("trash")).toString();
                                  res->error = f.value(QStringLiteral("error")).toString();
                                  if (done)
                                      done(*res);
                              });
    if (id < 0 && done) {
        res->error = QStringLiteral("agent offline");
        done(*res);
    }
    return id;
}

qint64 Client::hash(const QStringList& localPaths, std::function<void(HashResult)> each,
                    std::function<void(int, int, QString)> done, bool blake3, bool sha256)
{
    QJsonArray paths, algos;
    for (const auto& p : localPaths)
        paths.append(toRemote(p).value_or(QString()));
    if (blake3)
        algos.append(QStringLiteral("blake3"));
    if (sha256)
        algos.append(QStringLiteral("sha256"));
    const qint64 id = request({{QStringLiteral("op"), QStringLiteral("hash")},
                               {QStringLiteral("paths"), paths},
                               {QStringLiteral("algos"), algos}},
                              [this, each, done](const QJsonObject& f) {
                                  if (f.value(QStringLiteral("ev")).toString() == QLatin1String("hash")) {
                                      HashResult h;
                                      h.localPath = toLocal(f.value(QStringLiteral("path")).toString());
                                      h.size = f.value(QStringLiteral("size")).toInteger();
                                      h.blake3 = f.value(QStringLiteral("blake3")).toString();
                                      h.sha256 = f.value(QStringLiteral("sha256")).toString();
                                      h.error = f.value(QStringLiteral("error")).toString();
                                      if (each)
                                          each(h);
                                  }
                                  if (f.value(QStringLiteral("done")).toBool() && done)
                                      done(f.value(QStringLiteral("ok")).toInt(), f.value(QStringLiteral("failed")).toInt(),
                                           f.value(QStringLiteral("error")).toString());
                              });
    if (id < 0 && done)
        done(0, int(localPaths.size()), QStringLiteral("agent offline"));
    return id;
}

namespace {
Client::FrameFn jobHandler(std::function<void(int)> progress, std::function<void(QString)> done)
{
    return [progress, done](const QJsonObject& f) {
        if (f.value(QStringLiteral("ev")).toString() == QLatin1String("progress") && progress)
            progress(f.value(QStringLiteral("percent")).toInt());
        if (f.value(QStringLiteral("done")).toBool() && done)
            done(f.value(QStringLiteral("error")).toString());
    };
}
} // namespace

qint64 Client::extract(const QString& archiveLocal, const QString& destDirLocal,
                       std::function<void(int)> progress, std::function<void(QString)> done)
{
    const qint64 id = request({{QStringLiteral("op"), QStringLiteral("extract")},
                               {QStringLiteral("archive"), toRemote(archiveLocal).value_or(QString())},
                               {QStringLiteral("dest"), toRemote(destDirLocal).value_or(QString())}},
                              jobHandler(progress, done));
    if (id < 0 && done)
        done(QStringLiteral("agent offline"));
    return id;
}

qint64 Client::compress(const QStringList& localPaths, const QString& destArchiveLocal, int level,
                        std::function<void(int)> progress, std::function<void(QString)> done)
{
    QJsonArray paths;
    for (const auto& p : localPaths)
        paths.append(toRemote(p).value_or(QString()));
    const qint64 id = request({{QStringLiteral("op"), QStringLiteral("compress")},
                               {QStringLiteral("paths"), paths},
                               {QStringLiteral("dest"), toRemote(destArchiveLocal).value_or(QString())},
                               {QStringLiteral("level"), level}},
                              jobHandler(progress, done));
    if (id < 0 && done)
        done(QStringLiteral("agent offline"));
    return id;
}

} // namespace sexton::agent
