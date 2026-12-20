// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include <QCoreApplication>
#include <QMetaObject>
#include <QObject>
#include <QPointer>

#include <memory>
#include <type_traits>
#include <utility>

namespace sexton::files {

// Queues fn to run on the GUI thread if `guard` is still alive by then.
//
// For the threads Files owns outright rather than borrows from the app pool
// (the directory watcher, the shell host pipe, a file operation waiting on
// the user), which report back many times over their life instead of once.
// Safe from any thread: `guard` is only examined on the GUI thread.
template <typename Fn>
void PostToGui(const QPointer<QObject>& guard, Fn&& fn)
{
    auto task = std::make_shared<std::decay_t<Fn>>(std::forward<Fn>(fn));
    QMetaObject::invokeMethod(
        QCoreApplication::instance(),
        [guard, task]() {
            if (guard) {
                (*task)();
            }
        },
        Qt::QueuedConnection);
}

}  // namespace sexton::files
