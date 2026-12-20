// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include <QFuture>
#include <QObject>
#include <QThreadPool>
#include <QtConcurrent/QtConcurrentRun>

#include <atomic>
#include <memory>
#include <type_traits>
#include <utility>

namespace sexton {

// The pool every native app's blocking work runs on. Its own, not Qt's global
// one: the launcher and the capture code share that, and an app enumerating
// a slow network share must not starve them.
QThreadPool* AppPool();

// Enters a COM apartment for the current thread for the lifetime of the
// object. STA by default, which is what shell items and most system COM
// servers are written for; a thread already in the other apartment keeps it
// and COM stays usable.
class ComScope {
public:
    enum class Apartment { Single, Multi };
    explicit ComScope(Apartment apartment = Apartment::Single);
    ~ComScope();
    ComScope(const ComScope&) = delete;
    ComScope& operator=(const ComScope&) = delete;

    [[nodiscard]] bool ok() const { return ok_; }

private:
    bool ok_ = false;
    bool uninit_ = false;
};

// Handed to work that can take long enough to be superseded (the user moved
// to another folder, typed another search). The work polls it; whoever
// started it calls cancel() when the result is no longer wanted.
class CancelToken {
public:
    CancelToken() : flag_(std::make_shared<std::atomic_bool>(false)) {}
    void cancel() const { flag_->store(true, std::memory_order_relaxed); }
    [[nodiscard]] bool cancelled() const { return flag_->load(std::memory_order_relaxed); }

private:
    std::shared_ptr<std::atomic_bool> flag_;
};

// Runs `work` on AppPool() inside a COM apartment, then `done` with its
// result on `receiver`'s thread. If `receiver` is destroyed first, `done`
// never runs, so it may capture `receiver` freely.
//
//   RunAsync(this, [path] { return ReadListing(path); },
//            [this](Listing l) { apply(std::move(l)); });
template <class Work, class Done>
void RunAsync(QObject* receiver, Work&& work, Done&& done, ComScope::Apartment apartment = ComScope::Apartment::Single)
{
    using Result = std::invoke_result_t<std::decay_t<Work>>;
    QFuture<Result> future = QtConcurrent::run(AppPool(), [w = std::forward<Work>(work), apartment]() mutable {
        ComScope com(apartment);
        return w();
    });
    if constexpr (std::is_void_v<Result>) {
        future.then(receiver, [d = std::forward<Done>(done)]() mutable { d(); });
    } else {
        future.then(receiver, [d = std::forward<Done>(done)](Result r) mutable { d(std::move(r)); });
    }
}

// Fire and forget, for work whose outcome nobody waits on.
template <class Work>
void RunAsync(Work&& work, ComScope::Apartment apartment = ComScope::Apartment::Single)
{
    // Nobody waits on it, so the future is dropped on purpose; unnamed it
    // would trip QFuture's [[nodiscard]] (C4858, an error under /WX).
    [[maybe_unused]] const QFuture<void> ignored =
        QtConcurrent::run(AppPool(), [w = std::forward<Work>(work), apartment]() mutable {
            ComScope com(apartment);
            w();
        });
}

}  // namespace sexton
