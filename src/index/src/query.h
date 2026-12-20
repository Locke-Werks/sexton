// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace sexton::index {

struct ParsedQuery {
    std::vector<std::string> words;  // folded UTF-8
    std::vector<std::string> exts;   // folded, no dot
    bool hasSize = false;
    uint64_t sizeMin = 0, sizeMax = UINT64_MAX;  // inclusive
    bool hasModified = false;
    uint32_t mtMin = 0, mtMax = UINT32_MAX;  // secs since 1980, inclusive
    std::vector<std::wstring> inPaths;
    std::string wordsText;  // words joined by one space; prefix test for incremental search
    std::string filterKey;  // canonical filters; equal keys share a match cache
    bool empty() const { return words.empty() && exts.empty() && !hasSize && !hasModified && inPaths.empty(); }
};

// nowFt: current time as FILETIME ticks, used for today/yesterday.
ParsedQuery parseQuery(std::wstring_view q, int64_t nowFt);
std::optional<uint64_t> parseSizeValue(std::string_view s);

}  // namespace sexton::index
