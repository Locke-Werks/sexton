// SPDX-License-Identifier: GPL-3.0-or-later
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>

#include "protocol.h"
#include "sexton/index_client.h"

namespace sexton::index {

using namespace proto;

IndexClient::~IndexClient() { disconnect(); }

void IndexClient::disconnect() {
    if (pipe_) CloseHandle(pipe_);
    pipe_ = nullptr;
}

bool IndexClient::connect(unsigned timeoutMs, bool requireService) {
    disconnect();
    ULONGLONG deadline = GetTickCount64() + timeoutMs;
    for (;;) {
        // Identification level: enough for the service's AccessCheck, never
        // enough for it to act as us (threat model M19).
        // Exactly the rights the pipe DACL grants (0x120183). GENERIC_WRITE
        // would also ask for FILE_APPEND_DATA, which on a pipe is
        // FILE_CREATE_PIPE_INSTANCE and is withheld on purpose (M1), so a
        // generic open is always refused.
        constexpr DWORD kAccess = FILE_READ_DATA | FILE_WRITE_DATA | FILE_READ_ATTRIBUTES | FILE_WRITE_ATTRIBUTES |
                                  READ_CONTROL | SYNCHRONIZE;
        HANDLE h = CreateFileW(kPipeName, kAccess, 0, nullptr, OPEN_EXISTING,
                               SECURITY_SQOS_PRESENT | SECURITY_IDENTIFICATION, nullptr);
        if (h != INVALID_HANDLE_VALUE) {
            if (requireService) {
                // Pipe squatting defence (M5): only a session 0 process can be the real service.
                // Ask the pipe, not the process: ProcessIdToSessionId opens the
                // server process, which an unelevated caller may not do to a
                // LocalSystem service, so every normal user was refused.
                ULONG session = 0xFFFFFFFF;
                if (!GetNamedPipeServerSessionId(h, &session) || session != 0) {
                    CloseHandle(h);
                    return false;
                }
            }
            DWORD mode = PIPE_READMODE_MESSAGE;
            SetNamedPipeHandleState(h, &mode, nullptr, nullptr);
            pipe_ = h;
            return true;
        }
        if (GetLastError() != ERROR_PIPE_BUSY && GetLastError() != ERROR_FILE_NOT_FOUND) return false;
        ULONGLONG now = GetTickCount64();
        if (now >= deadline) return false;
        if (GetLastError() == ERROR_PIPE_BUSY) WaitNamedPipeW(kPipeName, DWORD(deadline - now));
        else Sleep(50);
    }
}

bool IndexClient::call(uint32_t op, const std::vector<uint8_t>& payload, std::vector<uint8_t>& reply) {
    if (!pipe_ || payload.size() > kMaxPayload) return false;
    Out req;
    req.put(op);
    req.put(uint32_t(payload.size()));
    req.b.insert(req.b.end(), payload.begin(), payload.end());
    DWORD w = 0;
    if (!WriteFile(pipe_, req.b.data(), DWORD(req.b.size()), &w, nullptr)) {
        disconnect();
        return false;
    }
    std::vector<uint8_t> buf(64 * 1024);
    size_t have = 0;
    for (;;) {
        DWORD got = 0;
        BOOL ok = ReadFile(pipe_, buf.data() + have, DWORD(buf.size() - have), &got, nullptr);
        have += got;
        if (ok) break;
        if (GetLastError() != ERROR_MORE_DATA || buf.size() >= kMaxReply + 8) {
            disconnect();
            return false;
        }
        buf.resize(buf.size() * 2);
    }
    In in(buf.data(), have);
    uint32_t status = 0, len = 0;
    if (!in.get(status) || !in.get(len) || len != have - 8) {
        disconnect();
        return false;
    }
    reply.assign(buf.begin() + 8, buf.begin() + have);
    return status == stOk;
}

static std::optional<std::vector<ClientResult>> decodeResults(const std::vector<uint8_t>& r) {
    In in(r.data(), r.size());
    uint32_t n = 0;
    if (!in.get(n)) return std::nullopt;
    std::vector<ClientResult> out;
    out.reserve(std::min<uint32_t>(n, 1000));
    for (uint32_t i = 0; i < n; ++i) {
        ClientResult c;
        uint8_t strong = 0;
        if (!in.get(c.size) || !in.get(c.modified) || !in.get(c.attributes) || !in.get(strong) || !in.str(c.path))
            return std::nullopt;
        c.strong = strong != 0;
        out.push_back(std::move(c));
    }
    return out;
}

std::optional<std::vector<ClientResult>> IndexClient::search(std::wstring_view query, uint32_t limit) {
    Out p;
    p.put(limit);
    p.str(query);
    std::vector<uint8_t> r;
    if (!call(opSearch, p.b, r)) return std::nullopt;
    return decodeResults(r);
}

std::optional<SearchReply> IndexClient::search(std::wstring_view query, ClientMode mode, uint32_t limit) {
    Out p;
    p.put(limit);
    p.put(uint8_t(mode));
    p.str(query);
    std::vector<uint8_t> r;
    if (!call(opSearchEx, p.b, r)) return std::nullopt;
    In in(r.data(), r.size());
    uint8_t partial = 0;
    SearchReply out;
    if (!in.get(partial) || !in.str(out.error)) return std::nullopt;
    out.partial = partial != 0;
    auto rows = decodeResults(std::vector<uint8_t>(r.begin() + 3 + out.error.size() * 2, r.end()));
    if (!rows) return std::nullopt;
    out.results = std::move(*rows);
    return out;
}

bool IndexClient::recordOpen(std::wstring_view path) {
    Out p;
    p.str(path);
    std::vector<uint8_t> r;
    return call(opRecordOpen, p.b, r);
}

std::optional<uint64_t> IndexClient::folderSize(std::wstring_view path) {
    Out p;
    p.str(path);
    std::vector<uint8_t> r;
    if (!call(opFolderSize, p.b, r)) return std::nullopt;
    In in(r.data(), r.size());
    uint64_t v = 0;
    if (!in.get(v)) return std::nullopt;
    return v;
}

std::optional<std::vector<ClientResult>> IndexClient::justLanded(uint32_t n) {
    Out p;
    p.put(n);
    std::vector<uint8_t> r;
    if (!call(opJustLanded, p.b, r)) return std::nullopt;
    return decodeResults(r);
}

std::optional<std::wstring> IndexClient::status() {
    std::vector<uint8_t> r;
    if (!call(opStatus, {}, r)) return std::nullopt;
    In in(r.data(), r.size());
    std::wstring s;
    if (!in.str(s)) return std::nullopt;
    return s;
}

}  // namespace sexton::index
