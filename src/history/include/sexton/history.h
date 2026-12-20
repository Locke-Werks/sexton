// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

// File provenance for Sexton: which process wrote a file, and what changed in a
// folder over time.
//
//   Store   append-only, per-volume, capped log under %ProgramData%\Sexton\history\.
//           Safe to share between one Tracer (writer) and any number of readers.
//   Tracer  real-time ETW session "Sexton-History" on Microsoft-Windows-Kernel-File
//           plus Microsoft-Windows-Kernel-Process. Needs elevation. Host it in the
//           index service: construct with a Store, call start(), call stop() on exit.
//
// Times are FILETIME ticks (100 ns since 1601, UTC). Paths are DOS paths
// ("C:\dir\file"); comparisons are case-insensitive.

#include <cstdint>
#include <memory>
#include <string>
#include <vector>

namespace sexton::history {

enum class Op : std::uint8_t { Create = 1, Modify = 2, Rename = 3, Delete = 4 };

const wchar_t* opName(Op op) noexcept; // "create", "modify", "rename", "delete"

struct Change {
    Op op = Op::Modify;
    std::uint32_t pid = 0;
    std::uint64_t processStart = 0; // FILETIME of the process start, 0 if unknown
    std::uint64_t time = 0;         // FILETIME of the event
    std::wstring image;             // full image path of the process, may be empty
    std::wstring path;              // the file (for rename: the old name)
    std::wstring newPath;           // rename target, empty otherwise
};

class Store {
public:
    // capBytes is the total budget per volume; each volume keeps a live log and one
    // rotated log of up to capBytes/2 each.
    explicit Store(std::wstring root = defaultRoot(),
                   std::uint64_t capBytes = 256ull * 1024 * 1024);
    ~Store();
    Store(const Store&) = delete;
    Store& operator=(const Store&) = delete;

    static std::wstring defaultRoot(); // %ProgramData%\Sexton\history
    const std::wstring& root() const noexcept;

    void append(const Change& c);

    // Writers of one file, newest first (modify, create, rename-to, delete).
    std::vector<Change> lastWriters(const std::wstring& path, std::size_t max = 32) const;

    // Changes directly inside folder (or anywhere below it when recursive), at or
    // after since, oldest first.
    std::vector<Change> folderTimeline(const std::wstring& folder, std::uint64_t since = 0,
                                       bool recursive = false) const;

private:
    struct Impl;
    std::unique_ptr<Impl> d_;
};

class Tracer {
public:
    explicit Tracer(Store& store);
    ~Tracer(); // stops
    Tracer(const Tracer&) = delete;
    Tracer& operator=(const Tracer&) = delete;

    // Starts the session and its consumer thread. On failure returns false and puts a
    // reason (Win32 code included) in *error. ERROR_ACCESS_DENIED means not elevated.
    bool start(std::wstring* error = nullptr);
    void stop();
    bool running() const noexcept;

    // Optional sink for every recorded change, called on the consumer thread.
    using Sink = void (*)(const Change&, void* ctx);
    void setSink(Sink sink, void* ctx);

    std::uint64_t eventsSeen() const noexcept;

private:
    struct Impl;
    std::unique_ptr<Impl> d_;
};

std::uint64_t nowFileTime() noexcept;

} // namespace sexton::history
