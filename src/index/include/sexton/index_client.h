// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

// Client for sexton-indexd over \\.\pipe\sexton-index. One connection per
// object; calls are synchronous and serial. Not thread-safe: use one client
// per thread.

#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace sexton::index {

inline constexpr wchar_t kPipeName[] = L"\\\\.\\pipe\\sexton-index";

struct ClientResult {
    std::wstring path;
    uint64_t size = 0;
    int64_t modified = 0;  // FILETIME ticks
    uint32_t attributes = 0;
    bool strong = false;
};

struct SearchReply {
    std::vector<ClientResult> results;
    bool partial = false;   // regex: the time budget ran out; these are the hits so far
    std::wstring error;     // lowercase, shown under the search box; empty when fine
};

// Same values as sexton::index::SearchMode.
enum class ClientMode : uint8_t { name = 0, regex = 1, meaning = 2 };

class IndexClient {
public:
    IndexClient() = default;
    ~IndexClient();
    IndexClient(const IndexClient&) = delete;
    IndexClient& operator=(const IndexClient&) = delete;

    // requireService: refuse a server outside session 0 (pipe squatting
    // defence). Pass false only to talk to `sexton-indexd --console`.
    bool connect(unsigned timeoutMs = 2000, bool requireService = true);
    void disconnect();
    bool connected() const { return pipe_ != nullptr; }

    std::optional<std::vector<ClientResult>> search(std::wstring_view query, uint32_t limit = 100);
    // Any mode. nullopt only when the call itself failed (no service, old service).
    std::optional<SearchReply> search(std::wstring_view query, ClientMode mode, uint32_t limit = 100);
    bool recordOpen(std::wstring_view path);
    std::optional<uint64_t> folderSize(std::wstring_view path);
    std::optional<std::vector<ClientResult>> justLanded(uint32_t n = 50);
    // One line per volume: "C: ready 1234567 entries"
    std::optional<std::wstring> status();

private:
    bool call(uint32_t op, const std::vector<uint8_t>& payload, std::vector<uint8_t>& reply);
    void* pipe_ = nullptr;
};

}  // namespace sexton::index
