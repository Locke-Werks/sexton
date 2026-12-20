// SPDX-License-Identifier: GPL-3.0-or-later
// Phase check for the index. Run elevated: sexton_index_bench C F
// Prints full scan time per volume, private working set, snapshot save/load
// times, 200 incrementally typed queries (p50/p99), and the process read
// operation delta across the query phase (target 0).
#include "crt_quiet.h"

#include <windows.h>

#include <psapi.h>

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <string>
#include <vector>

#include "sexton/index.h"

using namespace sexton::index;
using clk = std::chrono::steady_clock;

static double msSince(clk::time_point t) { return std::chrono::duration<double, std::milli>(clk::now() - t).count(); }

static double privateWsMb() {
    PROCESS_MEMORY_COUNTERS_EX2 pmc{};
    pmc.cb = sizeof pmc;
    if (GetProcessMemoryInfo(GetCurrentProcess(), (PROCESS_MEMORY_COUNTERS*)&pmc, sizeof pmc))
        return pmc.PrivateWorkingSetSize / 1048576.0;
    return -1;
}

static double commitMb() {
    PROCESS_MEMORY_COUNTERS_EX pmc{};
    GetProcessMemoryInfo(GetCurrentProcess(), (PROCESS_MEMORY_COUNTERS*)&pmc, sizeof pmc);
    return pmc.PrivateUsage / 1048576.0;
}

static HANDLE selfToken() {
    HANDLE t = nullptr, dup = nullptr;
    OpenProcessToken(GetCurrentProcess(), TOKEN_DUPLICATE | TOKEN_QUERY, &t);
    DuplicateToken(t, SecurityIdentification, &dup);
    CloseHandle(t);
    return dup;
}

int wmain(int argc, wchar_t** argv) {
    std::vector<wchar_t> vols;
    for (int i = 1; i < argc; ++i) vols.push_back(towupper(argv[i][0]));
    if (vols.empty()) vols = {L'C', L'F'};
    wchar_t tmp[MAX_PATH];
    GetTempPathW(MAX_PATH, tmp);
    std::wstring dir = tmp;
    bool pass = true;

    std::printf("== full scan\n");
    double scanMax = 0;
    {
        Index ix;
        for (wchar_t v : vols) {
            std::wstring err;
            auto t = clk::now();
            bool ok = ix.scanVolume(v, &err);
            double ms = msSince(t);
            scanMax = std::max(scanMax, ms);
            std::printf("%lc: scan %s in %.0f ms\n", v, ok ? "ok" : "FAILED", ms);
            if (!ok) {
                std::printf("   %ls\n", err.c_str());
                return 1;
            }
        }
        std::printf("entries: %llu\n", ix.entryCount());
        std::printf("private working set after scan: %.0f MB (commit %.0f MB)\n", privateWsMb(), commitMb());
        std::printf("== snapshot save\n");
        for (wchar_t v : vols) {
            auto t = clk::now();
            std::wstring f = dir + L"sexton-bench-" + v + L".snap";
            bool ok = ix.saveSnapshot(v, f);
            WIN32_FILE_ATTRIBUTE_DATA fa{};
            GetFileAttributesExW(f.c_str(), GetFileExInfoStandard, &fa);
            std::printf("%lc: save %s in %.0f ms, %.0f MB\n", v, ok ? "ok" : "FAILED", msSince(t),
                        ((uint64_t(fa.nFileSizeHigh) << 32) | fa.nFileSizeLow) / 1048576.0);
        }
    }

    std::printf("== snapshot load (fresh index, as at service start)\n");
    Index ix;
    double loadMax = 0;
    auto tAll = clk::now();
    for (wchar_t v : vols) {
        auto t = clk::now();
        std::wstring err;
        bool ok = ix.loadSnapshot(v, dir + L"sexton-bench-" + v + L".snap", &err);
        double ms = msSince(t);
        loadMax = std::max(loadMax, ms);
        std::printf("%lc: load %s in %.0f ms %ls\n", v, ok ? "ok" : "FAILED", ms, err.c_str());
        auto t2 = clk::now();
        ok = ix.catchUp(v, &err);
        std::printf("%lc: journal catch-up %s in %.0f ms %ls\n", v, ok ? "ok" : "FAILED", msSince(t2), err.c_str());
    }
    double startMs = msSince(tAll);
    std::printf("start from snapshot, all volumes: %.0f ms\n", startMs);
    double ws = privateWsMb();
    std::printf("private working set after load: %.0f MB (commit %.0f MB)\n", ws, commitMb());
    uint64_t entries = ix.entryCount();
    std::printf("entries: %llu\n", entries);
    for (auto& s : ix.status()) std::printf("%lc: %llu entries, %llu descriptors, %llu entries with unknown SecurityId\n", s.letter, s.entries, s.descriptors, s.unknownSd);

    // 50 words typed one character at a time up to four characters: 200 queries.
    const char* words[] = {"report", "config", "main", "test", "readme", "image", "program", "window", "system",
                           "photo", "music", "video", "document", "invoice", "backup", "project", "source", "build",
                           "index", "setup", "driver", "update", "player", "server", "client", "script", "notes",
                           "budget", "resume", "letter", "screen", "export", "import", "model", "texture", "sample",
                           "folder", "manual", "license", "package", "cache", "debug", "release", "format", "camera",
                           "audio", "family", "travel", "garden", "kernel"};
    AccessContext access(selfToken());  // the service's path: every result access-checked
    SearchOptions so;
    so.limit = 100;
    so.access = &access;
    // Warm-up outside the measured window: first-touch of pool threads and the access cache.
    ix.search(L"warm", so);
    std::vector<double> lat;
    IO_COUNTERS io0{}, io1{};
    GetProcessIoCounters(GetCurrentProcess(), &io0);
    int incremental = 0;
    for (const char* w : words) {
        for (int n = 1; n <= 4; ++n) {
            std::wstring q(w, w + n);
            SearchStats st;
            auto t = clk::now();
            auto rs = ix.search(q, so, &st);
            lat.push_back(msSince(t));
            incremental += st.incremental;
        }
    }
    GetProcessIoCounters(GetCurrentProcess(), &io1);
    std::sort(lat.begin(), lat.end());
    auto pct = [&](double p) { return lat[std::min(lat.size() - 1, size_t(p * lat.size()))]; };
    uint64_t reads = io1.ReadOperationCount - io0.ReadOperationCount;
    std::printf("== queries: %zu typed incrementally, %d served incrementally\n", lat.size(), incremental);
    std::printf("latency p50 %.2f ms, p99 %.2f ms, max %.2f ms\n", pct(0.50), pct(0.99), lat.back());
    std::printf("disk read operations during queries: %llu\n", reads);

    // Cold single-character queries are the worst case: every name matches.
    std::vector<double> cold;
    for (const wchar_t* q : {L"a", L"e", L"s", L"x", L"1"}) {
        ix.search(L"zzzzzz", so);  // break the incremental chain
        auto t = clk::now();
        SearchStats cs;
        ix.search(q, so, &cs);
        std::printf("cold %ls: %.2f ms, %llu matched, %llu hidden by access, %u widenings\n", q, msSince(t), cs.matched, cs.hidden, cs.widenings);
        cold.push_back(msSince(t));
    }
    std::sort(cold.begin(), cold.end());
    std::printf("cold 1-char worst %.2f ms\n", cold.back());

    // ---- the three modes, on the same full index
    auto pctOf = [](std::vector<double> v, double p) {
        std::sort(v.begin(), v.end());
        return v[std::min(v.size() - 1, size_t(p * v.size()))];
    };
    std::printf("== name mode: 100 whole queries\n");
    std::vector<double> nameLat;
    for (size_t k = 0; k < 100; ++k) {
        std::string a = words[k % 50];
        std::wstring q(a.begin(), a.end());
        if (k >= 50) {
            std::string b = words[(k * 7) % 50];
            q += L" " + std::wstring(b.begin(), b.begin() + 3);
        }
        ix.search(L"zzzzzz", so);  // whole queries, not served from the previous one
        auto t = clk::now();
        ix.search(q, so);
        nameLat.push_back(msSince(t));
    }
    std::printf("name   p50 %.2f ms, p99 %.2f ms\n", pctOf(nameLat, 0.5), pctOf(nameLat, 0.99));

    std::printf("== regex mode: 50 patterns\n");
    const wchar_t* patterns[] = {
        L"^readme\\.md$", L"\\.(jpe?g|png)$", L"^img_\\d{4}", L"report.*2024", L"^main\\.(cpp|h)$", L"\\.pdf$",
        L"^[a-z]+\\.txt$", L"invoice|receipt", L"v\\d+\\.\\d+\\.\\d+", L"^\\d{8}_", L"(?i)^setup.*\\.exe$",
        L"\\.(mp4|mkv|mov)$", L"^cmakelists\\.txt$", L"config\\.(json|ya?ml|toml)$", L"^\\.git", L"test_.*\\.py$",
        L"\\.dll$", L"^~\\$", L"backup.*\\.zip$", L"^license", L"\\bnotes\\b", L"\\.log$", L"[0-9a-f]{32}",
        L"^.{60,}$", L"\\s{2,}", L"\\.(docx?|xlsx?)$", L"^thumbs\\.db$", L"^desktop\\.ini$", L"package\\.json$",
        L"\\.(rs|go|zig)$", L"(foo|bar|baz)", L"^a", L"e$", L"x.*y.*z", L"^[A-Z]{3,}$", L"\\.tar\\.gz$", L"kernel",
        L"src/.*\\.cpp$", L"windows/system32/.*\\.exe$", L"users/[^/]+/documents/", L"/node_modules/[^/]+/package\\.json$",
        L"program files/.*/uninst", L"\\.claude/", L"/\\.git/config$", L"appdata/local/temp/.*\\.tmp$",
        L"/build/.*\\.obj$", L"photos?/", L"/music/.*\\.mp3$", L"projects/sexton/src/index/", L"/downloads/.*\\.(exe|msi)$"};
    SearchOptions rso = so;
    rso.mode = SearchMode::regex;
    std::vector<double> rxLat;
    int partials = 0;
    for (auto* p : patterns) {
        SearchStats st;
        auto t = clk::now();
        auto rs = ix.search(p, rso, &st);
        double ms = msSince(t);
        rxLat.push_back(ms);
        partials += st.partial;
        std::printf("  %-48ls %7.2f ms %4zu results%s%s\n", p, ms, rs.size(), st.partial ? " partial" : "",
                    st.error.empty() ? "" : (" error: " + st.error).c_str());
    }
    std::printf("regex  p50 %.2f ms, p99 %.2f ms, %d of 50 partial (budget %u ms)\n", pctOf(rxLat, 0.5),
                pctOf(rxLat, 0.99), partials, rso.budgetMs);

    std::printf("== meaning mode\n");
    double wsBefore = privateWsMb();
    std::wstring merr;
    auto tm = clk::now();
    bool modelOk = ix.loadModel(SEXTON_BENCH_MODEL, &merr);
    double modelMs = msSince(tm);
    tm = clk::now();
    bool built = modelOk && ix.buildVocabulary();
    double buildMs = msSince(tm);
    double wsAfter = privateWsMb();
    auto ss = ix.semanticStatus();
    std::printf("model %s in %.0f ms %ls; vocabulary %s in %.0f ms\n", modelOk ? "loaded" : "FAILED", modelMs,
                merr.c_str(), built ? "built" : "FAILED", buildMs);
    std::printf("vocabulary: %llu words kept, %llu dropped, %llu postings, %.0f MB by count\n", ss.words,
                ss.droppedWords, ss.postings, ss.bytes / 1048576.0);
    std::printf("private working set before vocab %.0f MB, after %.0f MB (+%.0f MB)\n", wsBefore, wsAfter,
                wsAfter - wsBefore);
    const wchar_t* meanings[] = {
        L"invoice", L"photo", L"tax documents", L"music", L"video", L"receipt", L"vacation pictures", L"resume",
        L"contract", L"bank statement", L"wedding", L"recipe", L"spreadsheet", L"presentation", L"screenshot",
        L"backup", L"password", L"budget", L"manual", L"invoice 2024", L"song", L"movie", L"family", L"school",
        L"homework", L"car insurance", L"medical", L"passport", L"license key", L"installer", L"driver",
        L"font", L"logo", L"icon", L"wallpaper", L"game save", L"config", L"log file", L"database", L"email",
        L"letter", L"notes", L"meeting", L"birthday", L"christmas", L"garden", L"travel", L"map", L"ticket", L"pay slip"};
    SearchOptions mso = so;
    mso.mode = SearchMode::meaning;
    std::vector<double> mLat;
    for (auto* q : meanings) {
        SearchStats st;
        auto t = clk::now();
        auto rs = ix.search(q, mso, &st);
        double ms = msSince(t);
        mLat.push_back(ms);
        std::printf("  %-20ls %7.2f ms %3u near words, %8llu candidates%s", q, ms, st.nearWords, st.matched,
                    st.error.empty() ? "" : (" error: " + st.error).c_str());
        for (size_t k = 0; k < rs.size() && k < 3; ++k) {
            auto& path = rs[k].path;
            std::printf(" | %ls", path.c_str() + (path.rfind(L'\\') == std::wstring::npos ? 0 : path.rfind(L'\\') + 1));
        }
        std::printf("\n");
    }
    std::printf("meaning p50 %.2f ms, p99 %.2f ms\n", pctOf(mLat, 0.5), pctOf(mLat, 0.99));

    std::printf("== targets\n");
    auto verdict = [&](const char* name, bool ok) {
        std::printf("%-34s %s\n", name, ok ? "PASS" : "MISS");
        pass &= ok;
    };
    verdict("disk reads per search == 0", reads == 0);
    verdict("keystroke p99 < 50 ms", pct(0.99) < 50.0);
    verdict("private working set < 1 GB", ws < 1024.0);
    verdict("first full scan < 60 s per volume", scanMax < 60000.0);
    verdict("start from snapshot < 3 s", startMs < 3000.0);
    verdict("name p99 < 50 ms", pctOf(nameLat, 0.99) < 50.0);
    verdict("regex p99 < 50 ms", pctOf(rxLat, 0.99) < 50.0);
    verdict("meaning p99 < 50 ms", pctOf(mLat, 0.99) < 50.0);
    verdict("working set with vocab < 1 GB", wsAfter < 1024.0);
    for (wchar_t v : vols) DeleteFileW((dir + L"sexton-bench-" + v + L".snap").c_str());
    return pass ? 0 : 1;
}
