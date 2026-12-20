// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

// One sexton.exe per user session. The Win-key hook is process-wide state
// (one low-level hook, one buffer of swallowed keys), so a second copy must
// not install another: it hands its request to the first over a local
// socket and exits.

#include <QLocalServer>
#include <QObject>
#include <QString>
#include <QStringList>

namespace sexton {

class SingleInstance : public QObject {
    Q_OBJECT
public:
    explicit SingleInstance(QObject* parent = nullptr);

    // The per-user, per-session name of the socket.
    static QString ServerName();

    // Sends `args` to a running instance. True when one took them.
    static bool Forward(const QStringList& args, int timeoutMs = 1500);

    // Starts listening. False if another instance owns the name.
    bool listen();

Q_SIGNALS:
    void received(const QStringList& args);

private:
    QLocalServer server_;
};

}  // namespace sexton
