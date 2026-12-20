// SPDX-License-Identifier: GPL-3.0-or-later
#include "single_instance.h"

#include <QCryptographicHash>
#include <QDataStream>
#include <QLocalSocket>

#include <windows.h>

namespace sexton {

namespace {

// One length-prefixed QStringList per connection.
QByteArray Encode(const QStringList& args)
{
    QByteArray body;
    QDataStream out(&body, QIODevice::WriteOnly);
    out << args;
    return body;
}

}  // namespace

SingleInstance::SingleInstance(QObject* parent) : QObject(parent)
{
    // Only this user may connect: a forwarded path opens a window, and
    // another account has no business steering ours.
    server_.setSocketOptions(QLocalServer::UserAccessOption);
    connect(&server_, &QLocalServer::newConnection, this, [this] {
        while (QLocalSocket* s = server_.nextPendingConnection()) {
            connect(s, &QLocalSocket::disconnected, s, &QObject::deleteLater);
            connect(s, &QLocalSocket::readyRead, this, [this, s] {
                QDataStream in(s);
                in.startTransaction();
                QStringList args;
                in >> args;
                if (!in.commitTransaction()) {
                    return;  // wait for the rest
                }
                s->write("ok");
                s->flush();
                Q_EMIT received(args);
            });
        }
    });
}

QString SingleInstance::ServerName()
{
    wchar_t user[256] = {};
    DWORD n = static_cast<DWORD>(std::size(user));
    GetUserNameW(user, &n);
    DWORD session = 0;
    ProcessIdToSessionId(GetCurrentProcessId(), &session);
    const QByteArray key = QString::fromWCharArray(user).toUtf8() + '/' + QByteArray::number(session);
    return QStringLiteral("sexton-") + QString::fromLatin1(QCryptographicHash::hash(key, QCryptographicHash::Sha256).toHex().left(16));
}

bool SingleInstance::Forward(const QStringList& args, int timeoutMs)
{
    QLocalSocket s;
    s.connectToServer(ServerName());
    if (!s.waitForConnected(timeoutMs)) {
        return false;
    }
    s.write(Encode(args));
    s.flush();
    if (!s.waitForReadyRead(timeoutMs)) {
        return false;
    }
    return s.readAll().startsWith("ok");
}

bool SingleInstance::listen()
{
    if (server_.listen(ServerName())) {
        return true;
    }
    // A stale name left by a crashed instance: nobody answers it.
    QLocalSocket probe;
    probe.connectToServer(ServerName());
    if (probe.waitForConnected(300)) {
        return false;
    }
    QLocalServer::removeServer(ServerName());
    return server_.listen(ServerName());
}

}  // namespace sexton
