// SPDX-License-Identifier: GPL-3.0-or-later
#include "shell_host_client.h"

#include <bcrypt.h>

#include <algorithm>

namespace sexton::files {

namespace {

constexpr DWORD kReadChunk = 64 * 1024;
constexpr ULONGLONG kConnectTimeoutMs = 10000;
constexpr DWORD kWriteTimeoutMs = 5000;
// Three helpers dead within this window and the next waits out the cooldown.
constexpr ULONGLONG kCrashWindowMs = 30000;
constexpr std::size_t kCrashLimit = 3;
constexpr ULONGLONG kCooldownMs = 30000;
// Image work pending this long with no reply at all means the helper's image
// threads are stuck in some handler.
constexpr ULONGLONG kHungMs = 30000;

bool ShowsUi(wire::Op op)
{
    switch (op) {
    case wire::Op::InvokeMenu:
    case wire::Op::OpenWithInvoke:
    case wire::Op::OpenWithDialog:
    case wire::Op::Properties:
    case wire::Op::Execute:
    case wire::Op::InvokeVerb:
    case wire::Op::DropInto:
        return true;
    default:
        return false;
    }
}

std::wstring RandomHex()
{
    unsigned char bytes[16] = {};
    if (!BCRYPT_SUCCESS(BCryptGenRandom(nullptr, bytes, sizeof(bytes), BCRYPT_USE_SYSTEM_PREFERRED_RNG))) {
        return {};
    }
    static const wchar_t kHex[] = L"0123456789abcdef";
    std::wstring out;
    for (unsigned char b : bytes) {
        out.push_back(kHex[b >> 4]);
        out.push_back(kHex[b & 0xF]);
    }
    return out;
}

std::wstring DefaultHelperPath()
{
    wchar_t buffer[MAX_PATH * 4] = {};
    const DWORD n = GetModuleFileNameW(nullptr, buffer, static_cast<DWORD>(std::size(buffer)));
    std::wstring path(buffer, n);
    const auto slash = path.find_last_of(L'\\');
    return (slash == std::wstring::npos ? std::wstring() : path.substr(0, slash + 1)) + L"sexton-shellhost.exe";
}

}  // namespace

ShellHostClient& ShellHostClient::instance()
{
    static ShellHostClient* client = new ShellHostClient(DefaultHelperPath());
    return *client;
}

ShellHostClient::ShellHostClient(std::wstring helper_path) : helper_path_(std::move(helper_path))
{
    wake_ = CreateEventW(nullptr, FALSE, FALSE, nullptr);
    read_event_ = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    write_event_ = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    chunk_.resize(kReadChunk);
    thread_ = std::thread([this] { run(); });
}

ShellHostClient::~ShellHostClient()
{
    stopping_.store(true);
    SetEvent(wake_);
    if (thread_.joinable()) {
        thread_.join();
    }
    for (HANDLE h : {wake_, read_event_, write_event_}) {
        if (h) {
            CloseHandle(h);
        }
    }
}

std::wstring ShellHostClient::pipeName() const
{
    std::lock_guard lock(mutex_);
    return pipe_name_;
}

void ShellHostClient::request(wire::Op op, std::vector<std::uint8_t> payload, Callback done, DWORD timeout_ms)
{
    {
        std::lock_guard lock(mutex_);
        Outgoing out;
        out.id = next_id_++;
        if (next_id_ == 0) {
            next_id_ = 1;
        }
        out.op = op;
        out.frame = wire::Frame(out.id, op, 0, payload);
        out.done = std::move(done);
        out.timeout_ms = timeout_ms;
        queue_.push_back(std::move(out));
    }
    SetEvent(wake_);
}

void ShellHostClient::terminateHelper()
{
    const DWORD pid = helper_pid_.load();
    if (!pid) {
        return;
    }
    HANDLE h = OpenProcess(PROCESS_TERMINATE, FALSE, pid);
    if (h) {
        TerminateProcess(h, 99);
        CloseHandle(h);
    }
}

bool ShellHostClient::connect()
{
    const ULONGLONG now = GetTickCount64();
    if (now < cooldown_until_) {
        return false;
    }
    while (!recent_starts_.empty() && now - recent_starts_.front() > kCrashWindowMs) {
        recent_starts_.pop_front();
    }
    if (recent_starts_.size() >= kCrashLimit) {
        cooldown_until_ = now + kCooldownMs;
        recent_starts_.clear();
        return false;
    }
    const std::wstring hex = RandomHex();
    if (hex.empty()) {
        return false;
    }
    const std::wstring name = std::wstring(wire::kPipePrefix) + hex;
    std::wstring cmd = L"\"" + helper_path_ + L"\" --pipe " + name + L" --client-pid "
        + std::to_wstring(GetCurrentProcessId());
    std::wstring dir = helper_path_.substr(0, helper_path_.find_last_of(L'\\'));

    STARTUPINFOW si{};
    si.cb = sizeof(si);
    PROCESS_INFORMATION pi{};
    if (!CreateProcessW(helper_path_.c_str(), cmd.data(), nullptr, nullptr, FALSE, 0, nullptr, dir.c_str(), &si,
                        &pi)) {
        return false;
    }
    CloseHandle(pi.hThread);
    recent_starts_.push_back(now);
    launches_.fetch_add(1);

    HANDLE pipe = INVALID_HANDLE_VALUE;
    const ULONGLONG deadline = now + kConnectTimeoutMs;
    while (GetTickCount64() < deadline && !stopping_.load()) {
        // Identification only: the helper may learn who we are, never act
        // as us.
        pipe = CreateFileW(name.c_str(), GENERIC_READ | GENERIC_WRITE, 0, nullptr, OPEN_EXISTING,
                           FILE_FLAG_OVERLAPPED | SECURITY_SQOS_PRESENT | SECURITY_IDENTIFICATION, nullptr);
        if (pipe != INVALID_HANDLE_VALUE) {
            break;
        }
        const DWORD err = GetLastError();
        if (err == ERROR_PIPE_BUSY) {
            WaitNamedPipeW(name.c_str(), 100);
            continue;
        }
        if (WaitForSingleObject(pi.hProcess, 20) == WAIT_OBJECT_0) {
            break;  // it refused to start
        }
    }
    ULONG server_pid = 0;
    if (pipe == INVALID_HANDLE_VALUE || !GetNamedPipeServerProcessId(pipe, &server_pid)
        || server_pid != pi.dwProcessId) {
        // Not the helper we started on the other end, or none at all.
        if (pipe != INVALID_HANDLE_VALUE) {
            CloseHandle(pipe);
        }
        TerminateProcess(pi.hProcess, 98);
        CloseHandle(pi.hProcess);
        return false;
    }
    pipe_ = pipe;
    process_ = pi.hProcess;
    helper_pid_.store(pi.dwProcessId);
    last_reply_ = GetTickCount64();
    {
        std::lock_guard lock(mutex_);
        pipe_name_ = name;
    }
    return true;
}

void ShellHostClient::disconnect()
{
    if (pipe_ != INVALID_HANDLE_VALUE) {
        if (read_pending_) {
            CancelIoEx(pipe_, &read_ov_);
            DWORD ignored = 0;
            GetOverlappedResult(pipe_, &read_ov_, &ignored, TRUE);
            read_pending_ = false;
        }
        CloseHandle(pipe_);
        pipe_ = INVALID_HANDLE_VALUE;
    }
    if (process_) {
        // A helper still running sees its pipe go and exits by itself once
        // any window it opened is closed.
        CloseHandle(process_);
        process_ = nullptr;
    }
    helper_pid_.store(0);
    inbox_.clear();
    failAll(wire::kHostGone);
}

void ShellHostClient::failAll(std::int32_t status)
{
    auto pending = std::move(pending_);
    pending_.clear();
    for (auto& [id, p] : pending) {
        wire::Reply r;
        r.id = id;
        r.op = p.op;
        r.status = status;
        if (p.done) {
            p.done(r);
        }
    }
}

bool ShellHostClient::write(const std::vector<std::uint8_t>& frame)
{
    OVERLAPPED ov{};
    ov.hEvent = write_event_;
    if (!WriteFile(pipe_, frame.data(), static_cast<DWORD>(frame.size()), nullptr, &ov)
        && GetLastError() != ERROR_IO_PENDING) {
        return false;
    }
    DWORD written = 0;
    if (WaitForSingleObject(write_event_, kWriteTimeoutMs) != WAIT_OBJECT_0) {
        // The helper stopped reading: it is wedged.
        CancelIoEx(pipe_, &ov);
        GetOverlappedResult(pipe_, &ov, &written, TRUE);
        return false;
    }
    return GetOverlappedResult(pipe_, &ov, &written, FALSE) && written == frame.size();
}

void ShellHostClient::startRead()
{
    if (read_pending_ || pipe_ == INVALID_HANDLE_VALUE) {
        return;
    }
    read_ov_ = {};
    read_ov_.hEvent = read_event_;
    if (!ReadFile(pipe_, chunk_.data(), static_cast<DWORD>(chunk_.size()), nullptr, &read_ov_)
        && GetLastError() != ERROR_IO_PENDING) {
        disconnect();
        return;
    }
    read_pending_ = true;
}

void ShellHostClient::parse()
{
    std::size_t at = 0;
    while (inbox_.size() - at >= wire::kHeaderSize) {
        wire::Header h;
        if (!wire::ParseHeader(inbox_.data() + at, inbox_.size() - at, h) || !(h.flags & wire::kReply)) {
            // Out of step with the helper; nothing after this can be trusted.
            TerminateProcess(process_, 97);
            disconnect();
            return;
        }
        const std::size_t total = 4 + std::size_t{h.length};
        if (inbox_.size() - at < total) {
            break;
        }
        wire::Reply reply;
        const bool ok = wire::ParseReply(h, inbox_.data() + at + wire::kHeaderSize, total - wire::kHeaderSize, reply);
        at += total;
        last_reply_ = GetTickCount64();
        if (!ok) {
            continue;
        }
        const auto it = pending_.find(reply.id);
        if (it == pending_.end()) {
            continue;  // timed out already
        }
        Callback done = std::move(it->second.done);
        pending_.erase(it);
        if (done) {
            done(reply);
        }
    }
    inbox_.erase(inbox_.begin(), inbox_.begin() + static_cast<std::ptrdiff_t>(at));
}

void ShellHostClient::expire()
{
    const ULONGLONG now = GetTickCount64();
    bool hung = false;
    for (auto it = pending_.begin(); it != pending_.end();) {
        Pending& p = it->second;
        if (p.op == wire::Op::Image && now - p.sent > kHungMs && now - last_reply_ > kHungMs) {
            hung = true;
        }
        if (p.deadline && now >= p.deadline) {
            wire::Reply r;
            r.id = it->first;
            r.op = p.op;
            r.status = wire::kTimedOut;
            Callback done = std::move(p.done);
            it = pending_.erase(it);
            if (done) {
                done(r);
            }
        } else {
            ++it;
        }
    }
    if (hung && process_) {
        TerminateProcess(process_, 96);
    }
}

void ShellHostClient::run()
{
    while (!stopping_.load()) {
        std::deque<Outgoing> out;
        {
            std::lock_guard lock(mutex_);
            out.swap(queue_);
        }
        if (!out.empty() && pipe_ == INVALID_HANDLE_VALUE && !connect()) {
            for (auto& o : out) {
                wire::Reply r;
                r.id = o.id;
                r.op = o.op;
                r.status = wire::kHostGone;
                if (o.done) {
                    o.done(r);
                }
            }
            out.clear();
        }
        for (auto& o : out) {
            if (pipe_ == INVALID_HANDLE_VALUE) {
                wire::Reply r;
                r.id = o.id;
                r.op = o.op;
                r.status = wire::kHostGone;
                if (o.done) {
                    o.done(r);
                }
                continue;
            }
            if (ShowsUi(o.op)) {
                // Let the helper bring its window, or what it launches, to
                // the front: this process holds the foreground right now.
                AllowSetForegroundWindow(helper_pid_.load());
            }
            const ULONGLONG now = GetTickCount64();
            pending_[o.id] = Pending{o.op, std::move(o.done), o.timeout_ms ? now + o.timeout_ms : 0, now};
            if (!write(o.frame)) {
                if (process_) {
                    TerminateProcess(process_, 95);
                }
                disconnect();
            }
        }
        startRead();

        HANDLE waits[3] = {wake_, nullptr, nullptr};
        DWORD count = 1;
        if (pipe_ != INVALID_HANDLE_VALUE) {
            waits[count++] = read_event_;
            waits[count++] = process_;
        }
        DWORD timeout = INFINITE;
        if (!pending_.empty()) {
            timeout = 1000;
        }
        const DWORD w = WaitForMultipleObjects(count, waits, FALSE, timeout);
        if (count > 1 && w == WAIT_OBJECT_0 + 1) {
            DWORD bytes = 0;
            const BOOL ok = GetOverlappedResult(pipe_, &read_ov_, &bytes, FALSE);
            read_pending_ = false;
            if (!ok || bytes == 0) {
                disconnect();
            } else {
                inbox_.insert(inbox_.end(), chunk_.begin(), chunk_.begin() + bytes);
                parse();
            }
        } else if (count > 2 && w == WAIT_OBJECT_0 + 2) {
            // The helper exited; drain whatever it wrote before it went.
            DWORD bytes = 0;
            if (read_pending_ && GetOverlappedResult(pipe_, &read_ov_, &bytes, FALSE) && bytes > 0) {
                read_pending_ = false;
                inbox_.insert(inbox_.end(), chunk_.begin(), chunk_.begin() + bytes);
                parse();
            }
            disconnect();
        }
        expire();
    }
    disconnect();
    std::deque<Outgoing> left;
    {
        std::lock_guard lock(mutex_);
        left.swap(queue_);
    }
    for (auto& o : left) {
        wire::Reply r;
        r.id = o.id;
        r.op = o.op;
        r.status = wire::kHostGone;
        if (o.done) {
            o.done(r);
        }
    }
}

}  // namespace sexton::files
