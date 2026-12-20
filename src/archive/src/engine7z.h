// SPDX-License-Identifier: GPL-3.0-or-later
// Internal bridge to sexton-7z.dll. This is the only translation unit family
// that sees 7-Zip's COM headers; everything above it works in plain C++.
#pragma once

#include "sexton/archive.h"

#include <optional>
#include <string>
#include <vector>

namespace sexton::archive::detail {

bool loadEngine(std::wstring *trouble);
void setDllPath(const fs::path &dll);

// Names of the formats the engine was built with, for diagnostics.
std::vector<std::wstring> engineFormats();

struct OpenOutcome {
    bool ok = false;
    std::wstring trouble;
    std::wstring format;
    std::vector<Entry> entries;
    std::vector<fs::path> volumes;      // every file the engine read
};

OpenOutcome openAndList(const fs::path &archive, const std::wstring &password);

struct ExtractRequest {
    fs::path archive;
    std::wstring password;
    bool testOnly = false;
    // Indexed by entry index. Empty path means "do not write this entry"
    // (it is still tested). Ignored when testOnly.
    std::vector<fs::path> destinations;
    std::string motw;                   // Zone.Identifier payload, empty = none
    ProgressFn progress;
    std::stop_token stop;
};

struct ExtractOutcome {
    bool ok = false;
    bool cancelled = false;
    std::wstring trouble;
    std::vector<fs::path> volumes;
    std::vector<fs::path> written;      // files created, in order
};

ExtractOutcome extractEntries(const ExtractRequest &req);

struct UpdateItem {
    fs::path source;                    // empty for a directory with no source
    std::wstring archivePath;           // backslash separated
    bool isDir = false;
    std::uint64_t size = 0;
    std::uint32_t attrib = 0;
    std::int64_t mtime = 0, ctime = 0, atime = 0;
};

struct UpdateRequest {
    std::wstring format;                // engine format name: "7z", "zip", "tar", "zstd"
    std::vector<UpdateItem> items;
    fs::path dest;                      // single file, or base name for volumes
    std::uint64_t volumeSize = 0;
    int level = 5;
    std::wstring password;
    ProgressFn progress;
    std::stop_token stop;
};

struct UpdateOutcome {
    bool ok = false;
    bool cancelled = false;
    std::wstring trouble;
    std::vector<bool> fullyRead;        // per item: source read to its end, size matched
    std::vector<fs::path> outputs;      // the file(s) written
};

UpdateOutcome writeArchive(const UpdateRequest &req);

} // namespace sexton::archive::detail
