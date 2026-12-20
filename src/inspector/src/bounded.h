// SPDX-License-Identifier: GPL-3.0-or-later
// Runs a blocking Win32 call on a detached helper thread and waits for it no
// longer than a timeout. CreateFileW, FindFirstStreamW and friends have no
// timeout of their own, and on a share whose server vanished they can block
// for a minute or more. If the wait gives up, the helper is abandoned and
// `discard` releases whatever it eventually produces (a handle, say).
#pragma once

#include <windows.h>

#include <functional>
#include <memory>
#include <mutex>
#include <optional>
#include <thread>

#include "sexton/inspector.h"

namespace sexton::inspector::detail {

template <class R>
Result<R> runBounded(std::function<R()> fn, uint32_t timeoutMs, const CancelToken& cancel,
                     std::function<void(R&)> discard = {}) {
    struct State {
        std::mutex m;
        std::optional<R> value;
        bool abandoned = false;
        HANDLE done = CreateEventW(nullptr, TRUE, FALSE, nullptr);
        std::function<void(R&)> discard;
        ~State() { CloseHandle(done); }
    };
    auto st = std::make_shared<State>();
    st->discard = std::move(discard);
    try {
        std::thread([st, fn = std::move(fn)]() mutable {
            R r = fn();
            std::lock_guard lk(st->m);
            if (st->abandoned) {
                if (st->discard) st->discard(r);
                return;
            }
            st->value = std::move(r);
            SetEvent(st->done);
        }).detach();
    } catch (...) {
        return std::unexpected(Error{ERROR_NOT_ENOUGH_MEMORY, "could not start a worker thread"});
    }
    HANDLE waits[2] = {st->done, static_cast<HANDLE>(cancel.event())};
    DWORD w = WaitForMultipleObjects(2, waits, FALSE, timeoutMs);
    std::lock_guard lk(st->m);
    if (st->value) return std::move(*st->value);
    st->abandoned = true;
    if (w == WAIT_OBJECT_0 + 1) return std::unexpected(Error{ERROR_CANCELLED, "cancelled", false, true});
    return std::unexpected(Error{WAIT_TIMEOUT, "timed out", true, false});
}

std::wstring widen(const std::string& s);
std::string narrow(const std::wstring& s);

}  // namespace sexton::inspector::detail
