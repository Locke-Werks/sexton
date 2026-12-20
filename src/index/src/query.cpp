// SPDX-License-Identifier: GPL-3.0-or-later
#include "query.h"

#include "internal.h"

#include <charconv>

namespace sexton::index {

namespace {

std::vector<std::wstring> tokenize(std::wstring_view q) {
    std::vector<std::wstring> out;
    std::wstring cur;
    bool quoted = false, any = false;
    for (wchar_t c : q) {
        if (c == L'"') {
            quoted = !quoted;
            any = true;
            continue;
        }
        if (!quoted && (c == L' ' || c == L'\t')) {
            if (any) out.push_back(cur);
            cur.clear();
            any = false;
            continue;
        }
        cur.push_back(c);
        any = true;
    }
    if (any) out.push_back(cur);
    return out;
}

// Local midnight of the given local Y-M-D as secs since 1980 UTC.
std::optional<uint32_t> localDayStart(int y, int m, int d) {
    SYSTEMTIME local{};
    local.wYear = WORD(y);
    local.wMonth = WORD(m);
    local.wDay = WORD(d);
    SYSTEMTIME utc;
    FILETIME ft;
    if (!TzSpecificLocalTimeToSystemTime(nullptr, &local, &utc) || !SystemTimeToFileTime(&utc, &ft)) return std::nullopt;
    return ftToSecs(int64_t((uint64_t(ft.dwHighDateTime) << 32) | ft.dwLowDateTime));
}

struct Day {
    uint32_t start, end;  // [start, end)
};

std::optional<Day> todayRange(int64_t nowFt, int offsetDays) {
    FILETIME ft{DWORD(nowFt), DWORD(uint64_t(nowFt) >> 32)};
    SYSTEMTIME utc, local;
    FileTimeToSystemTime(&ft, &utc);
    SystemTimeToTzSpecificLocalTime(nullptr, &utc, &local);
    auto s = localDayStart(local.wYear, local.wMonth, local.wDay);
    if (!s) return std::nullopt;
    // DST days are 23 or 25 hours; 86400 is close enough for a day filter.
    uint32_t start = *s - uint32_t(offsetDays * 86400);
    return Day{start, start + 86400};
}

std::optional<Day> parseDate(std::string_view s, int64_t nowFt) {
    if (s == "today") return todayRange(nowFt, 0);
    if (s == "yesterday") return todayRange(nowFt, 1);
    int y = 0, m = 0, d = 0;
    if (s.size() != 10 || s[4] != '-' || s[7] != '-') return std::nullopt;
    if (std::from_chars(s.data(), s.data() + 4, y).ec != std::errc{} ||
        std::from_chars(s.data() + 5, s.data() + 7, m).ec != std::errc{} ||
        std::from_chars(s.data() + 8, s.data() + 10, d).ec != std::errc{})
        return std::nullopt;
    if (y < 1980 || m < 1 || m > 12 || d < 1 || d > 31) return std::nullopt;
    auto st = localDayStart(y, m, d);
    if (!st) return std::nullopt;
    return Day{*st, *st + 86400};
}

}  // namespace

std::optional<uint64_t> parseSizeValue(std::string_view s) {
    size_t i = 0;
    double v = 0;
    while (i < s.size() && ((s[i] >= '0' && s[i] <= '9') || s[i] == '.')) ++i;
    if (i == 0) return std::nullopt;
    if (std::from_chars(s.data(), s.data() + i, v).ec != std::errc{}) return std::nullopt;
    std::string_view unit = s.substr(i);
    double mul = 1;
    if (unit.empty() || unit == "b") mul = 1;
    else if (unit == "kb" || unit == "k") mul = 1024.0;
    else if (unit == "mb" || unit == "m") mul = 1024.0 * 1024;
    else if (unit == "gb" || unit == "g") mul = 1024.0 * 1024 * 1024;
    else if (unit == "tb" || unit == "t") mul = 1024.0 * 1024 * 1024 * 1024;
    else return std::nullopt;
    return uint64_t(v * mul);
}

ParsedQuery parseQuery(std::wstring_view q, int64_t nowFt) {
    ParsedQuery pq;
    for (auto& tok : tokenize(q)) {
        size_t colon = tok.find(L':');
        std::string key = colon == std::wstring::npos ? std::string{} : foldQuery(std::wstring_view(tok).substr(0, colon));
        std::wstring rawVal = colon == std::wstring::npos ? std::wstring{} : tok.substr(colon + 1);
        std::string val = foldQuery(rawVal);
        bool used = false;
        if (key == "ext" && !val.empty()) {
            size_t s = 0;
            while (s <= val.size()) {
                size_t e = val.find_first_of(",;", s);
                if (e == std::string::npos) e = val.size();
                std::string x = val.substr(s, e - s);
                while (!x.empty() && x.front() == '.') x.erase(0, 1);
                if (!x.empty()) pq.exts.push_back(x);
                s = e + 1;
            }
            used = !pq.exts.empty();
        } else if (key == "size" && !val.empty()) {
            std::optional<uint64_t> a, b;
            size_t dots = val.find("..");
            size_t dash = val.find('-', 1);
            if (val.rfind(">=", 0) == 0) { if ((a = parseSizeValue(val.substr(2)))) pq.sizeMin = *a; }
            else if (val.rfind("<=", 0) == 0) { if ((a = parseSizeValue(val.substr(2)))) pq.sizeMax = *a; }
            else if (val[0] == '>') { if ((a = parseSizeValue(val.substr(1)))) pq.sizeMin = *a + 1; }
            else if (val[0] == '<') { if ((a = parseSizeValue(val.substr(1))) && *a > 0) pq.sizeMax = *a - 1; }
            else if (dots != std::string::npos || dash != std::string::npos) {
                size_t sep = dots != std::string::npos ? dots : dash;
                a = parseSizeValue(val.substr(0, sep));
                b = parseSizeValue(val.substr(sep + (dots != std::string::npos ? 2 : 1)));
                if (a && b) { pq.sizeMin = *a; pq.sizeMax = *b; } else a.reset();
            } else if ((a = parseSizeValue(val))) {
                pq.sizeMin = *a;  // bare value means "at least"
            }
            used = a.has_value();
            pq.hasSize |= used;
        } else if ((key == "modified" || key == "dm") && !val.empty()) {
            size_t dots = val.find("..");
            if (dots != std::string::npos) {
                auto a = parseDate(val.substr(0, dots), nowFt), b = parseDate(val.substr(dots + 2), nowFt);
                if (a && b) { pq.mtMin = a->start; pq.mtMax = b->end - 1; used = true; }
            } else if (val[0] == '>' || val[0] == '<') {
                auto a = parseDate(val.substr(1), nowFt);
                if (a) {
                    if (val[0] == '>') pq.mtMin = a->end; else pq.mtMax = a->start - 1;
                    used = true;
                }
            } else if (auto a = parseDate(val, nowFt)) {
                pq.mtMin = a->start;
                // today means "since midnight", so files stamped a little in the future still count.
                pq.mtMax = (val == "today") ? UINT32_MAX : a->end - 1;
                used = true;
            }
            pq.hasModified |= used;
        } else if (key == "in" && !rawVal.empty()) {
            pq.inPaths.push_back(rawVal);
            used = true;
        }
        if (!used) {
            std::string w = foldQuery(tok);
            if (!w.empty()) pq.words.push_back(w);
        }
    }
    for (auto& w : pq.words) {
        if (!pq.wordsText.empty()) pq.wordsText.push_back(' ');
        pq.wordsText += w;
    }
    pq.filterKey = "e";
    for (auto& e : pq.exts) pq.filterKey += "," + e;
    pq.filterKey += "|s" + std::to_string(pq.sizeMin) + "-" + std::to_string(pq.sizeMax);
    pq.filterKey += "|m" + std::to_string(pq.mtMin) + "-" + std::to_string(pq.mtMax);
    for (auto& p : pq.inPaths) pq.filterKey += "|i" + foldQuery(p);
    return pq;
}

}  // namespace sexton::index
