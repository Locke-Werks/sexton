// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include "shellhost/protocol.h"

#include <windows.h>

#include <atomic>
#include <cstdint>
#include <deque>
#include <functional>
#include <map>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

namespace sexton::files {

// Files' side of the pipe to sexton-shellhost.exe.
//
// Never blocks its caller: request() queues and returns, and one I/O thread
// of the client's own starts the helper when first needed, writes, reads and
// times out. Each request's callback runs exactly once, on that I/O thread,
// with the helper's reply or with wire::kHostGone / wire::kTimedOut, so a
// caller falls back to a generic icon and carries on either way.
//
// If the helper dies (a crashing extension) every request in flight fails
// with kHostGone and the next request starts a new helper. A helper that
// keeps dying is left alone for a while rather than restarted in a loop;
// requests fail at once meanwhile. A helper whose image threads stop
// answering is terminated and replaced.
class ShellHostClient {
public:
    using Callback = std::function<void(const wire::Reply&)>;

    // The process-wide client, starting sexton-shellhost.exe from the
    // directory of the running executable. Never destroyed: the helper ends
    // itself when this process does.
    static ShellHostClient& instance();

    explicit ShellHostClient(std::wstring helper_path);
    ~ShellHostClient();
    ShellHostClient(const ShellHostClient&) = delete;
    ShellHostClient& operator=(const ShellHostClient&) = delete;

    // `timeout_ms` of 0 waits as long as the helper takes (actions that may
    // show UI); image and menu requests should give one.
    void request(wire::Op op, std::vector<std::uint8_t> payload, Callback done, DWORD timeout_ms = 0);

    [[nodiscard]] DWORD helperPid() const { return helper_pid_.load(); }
    [[nodiscard]] int launches() const { return launches_.load(); }
    [[nodiscard]] std::wstring pipeName() const;

    // For the tests: end the helper as a crash would.
    void terminateHelper();

private:
    struct Outgoing {
        std::uint32_t id = 0;
        wire::Op op = wire::Op::Hello;
        std::vector<std::uint8_t> frame;
        Callback done;
        DWORD timeout_ms = 0;
    };
    struct Pending {
        wire::Op op = wire::Op::Hello;
        Callback done;
        ULONGLONG deadline = 0;  // 0: none
        ULONGLONG sent = 0;
    };

    void run();
    bool connect();
    void disconnect();
    bool write(const std::vector<std::uint8_t>& frame);
    void startRead();
    void parse();
    void expire();
    void failAll(std::int32_t status);

    std::wstring helper_path_;
    std::thread thread_;
    HANDLE wake_ = nullptr;
    HANDLE read_event_ = nullptr;
    HANDLE write_event_ = nullptr;
    std::atomic_bool stopping_{false};

    mutable std::mutex mutex_;  // guards queue_, next_id_, pipe_name_
    std::deque<Outgoing> queue_;
    std::uint32_t next_id_ = 1;
    std::wstring pipe_name_;

    // I/O thread only.
    HANDLE pipe_ = INVALID_HANDLE_VALUE;
    HANDLE process_ = nullptr;
    OVERLAPPED read_ov_{};
    bool read_pending_ = false;
    std::vector<std::uint8_t> chunk_;
    std::vector<std::uint8_t> inbox_;
    std::map<std::uint32_t, Pending> pending_;
    std::deque<ULONGLONG> recent_starts_;
    ULONGLONG cooldown_until_ = 0;
    ULONGLONG last_reply_ = 0;

    std::atomic<DWORD> helper_pid_{0};
    std::atomic_int launches_{0};
};

}  // namespace sexton::files
