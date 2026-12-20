// SPDX-License-Identifier: GPL-3.0-or-later
// Matching, ranking, filters, folder sizes, access checks and protocol on a
// synthetic index. No disk or admin rights needed.
#include "crt_quiet.h"

#include <windows.h>

#include <cstdio>
#include <string>

#include "handler.h"
#include "protocol.h"
#include "query.h"
#include "sexton/index.h"

using namespace sexton::index;

static int gFail = 0, gPass = 0;
#define CHECK(c)                                                              \
    do {                                                                      \
        if (c) ++gPass;                                                       \
        else { ++gFail; std::printf("FAIL %s:%d  %s\n", __FILE__, __LINE__, #c); } \
    } while (0)

static int64_t ft(int y, int m, int d, int h = 12) {
    SYSTEMTIME local{WORD(y), WORD(m), 0, WORD(d), WORD(h)}, utc;
    TzSpecificLocalTimeToSystemTime(nullptr, &local, &utc);
    FILETIME f;
    SystemTimeToFileTime(&utc, &f);
    return int64_t((uint64_t(f.dwHighDateTime) << 32) | f.dwLowDateTime);
}
static int64_t nowFt() {
    FILETIME f;
    GetSystemTimeAsFileTime(&f);
    return int64_t((uint64_t(f.dwHighDateTime) << 32) | f.dwLowDateTime);
}

constexpr uint32_t D = FILE_ATTRIBUTE_DIRECTORY, F = FILE_ATTRIBUTE_ARCHIVE;
constexpr uint32_t kPublic = 1, kSystemOnly = 2;

static void build(Index& ix) {
    ix.addSyntheticVolume(L'T');
    ix.addSyntheticSd(L'T', kPublic, L"O:BAG:BAD:(A;;FA;;;WD)");
    ix.addSyntheticSd(L'T', kSystemOnly, L"O:SYG:SYD:P(A;;FA;;;SY)");
    ix.addSyntheticSd(L'T', 0, L"O:BAG:BAD:(A;;FA;;;WD)");  // the synthetic root's SecurityId
    auto e = [&](uint32_t r, uint32_t p, const wchar_t* n, uint64_t s, int64_t m, uint32_t a, uint32_t sec = kPublic) {
        ix.addSyntheticEntry(L'T', r, p, n, s, m, a, sec);
    };
    int64_t old = ft(2026, 1, 15);
    e(100, 5, L"proj", 0, old, D);
    e(101, 100, L"src", 0, old, D);
    e(102, 101, L"main.cpp", 2000, old, F);
    e(103, 100, L"build", 0, old, D);
    e(104, 103, L"main.cpp", 3000, old, F);
    e(105, 100, L"node_modules", 0, old, D);
    e(106, 105, L"mainline.js", 100, old, F);
    e(107, 5, L"docs", 0, old, D);
    e(108, 107, L"Quarterly Report.pdf", 5u << 20, ft(2026, 12, 1), F);
    e(109, 107, L"prepare.txt", 1500, old, F);
    e(110, 107, L"appConfig.json", 10, old, F);
    e(111, 107, L"photo.JPG", 2u << 20, old, F);
    e(112, 5, L"secret", 0, old, D, kSystemOnly);
    e(113, 112, L"secret plans.txt", 42, old, F);
    e(114, 107, L"Résumé Final.docx", 7000, old, F);
    e(115, 107, L"fresh.txt", 1, nowFt(), F);
    e(116, 107, L"domain.txt", 3, old, F);
    ix.finishSynthetic(L'T');
}

static std::vector<std::wstring> names(const std::vector<Result>& rs) {
    std::vector<std::wstring> out;
    for (auto& r : rs) out.push_back(r.path);
    return out;
}
static bool has(const std::vector<Result>& rs, const std::wstring& p) {
    for (auto& r : rs)
        if (r.path == p) return true;
    return false;
}

static HANDLE selfIdentificationToken() {
    HANDLE t = nullptr, dup = nullptr;
    OpenProcessToken(GetCurrentProcess(), TOKEN_DUPLICATE | TOKEN_QUERY, &t);
    DuplicateToken(t, SecurityIdentification, &dup);
    CloseHandle(t);
    return dup;
}

int main() {
    Index ix;
    build(ix);

    // words in any order, case-insensitive
    auto r = ix.search(L"REPORT quarterly");
    CHECK(r.size() == 1 && r[0].path == L"T:\\docs\\Quarterly Report.pdf");
    CHECK(ix.search(L"report pdf zzz").empty());
    CHECK(ix.search(L"résumé").size() == 1);
    CHECK(ix.search(L"RÉSUMÉ").size() == 1);

    // extensions are part of the name
    {
        Index ex;
        ex.addSyntheticVolume(L'U');
        ex.addSyntheticSd(L'U', 0, L"O:BAG:BAD:(A;;FA;;;WD)");
        int64_t t0 = ft(2026, 1, 15);
        ex.addSyntheticEntry(L'U', 100, 5, L"Report.pdf", 1, t0, F, 0);
        ex.addSyntheticEntry(L'U', 101, 5, L"spec.md", 1, t0, F, 0);
        ex.addSyntheticEntry(L'U', 102, 5, L"pdfkit notes.txt", 1, t0, F, 0);
        ex.addSyntheticEntry(L'U', 103, 5, L"old.pdf.bak", 1, t0, F, 0);
        ex.finishSynthetic(L'U');
        auto q = ex.search(L"report pdf");
        CHECK(q.size() == 1 && q[0].path == L"U:\\Report.pdf" && q[0].strong);
        CHECK(ex.search(L"spec.md").size() == 1);
        CHECK(ex.search(L"SPEC.MD").size() == 1);
        q = ex.search(L"pdf");
        CHECK(q.size() == 3);  // Report.pdf, pdfkit, old.pdf.bak
        q = ex.search(L".pdf");
        CHECK(q.size() == 1 && q[0].path == L"U:\\Report.pdf" && q[0].strong);
        q = ex.search(L".pd");
        CHECK(q.size() == 1 && q[0].strong);  // prefix of the extension
        CHECK(ex.search(L".md spec").size() == 1);
        CHECK(ex.search(L".txt report").empty());
        q = ex.search(L"md");
        CHECK(q.size() == 1 && q[0].strong);  // start of the extension is a word start
        CHECK(ex.search(L"ext:pdf report").size() == 1);
    }

    // strong before weak: "rep" starts a word in "Quarterly Report", is inside "prepare"
    r = ix.search(L"rep");
    CHECK(r.size() == 2 && r[0].path.ends_with(L"Quarterly Report.pdf") && r[0].strong && !r[1].strong);
    // camelCase boundary
    r = ix.search(L"config");
    CHECK(r.size() == 1 && r[0].strong);

    // build output and node_modules sink below everything else, even weak matches
    r = ix.search(L"main");
    CHECK(r.size() == 4);
    if (r.size() == 4) {
        CHECK(r[0].path == L"T:\\proj\\src\\main.cpp" && r[0].strong);
        CHECK(r[1].path == L"T:\\docs\\domain.txt" && !r[1].strong);  // weak, but not sunk
        CHECK(r[2].path == L"T:\\proj\\build\\main.cpp");
        CHECK(r[3].path == L"T:\\proj\\node_modules\\mainline.js");
    }

    // frecency lifts within a group
    ix.recordOpen(L"T:\\proj\\build\\main.cpp");
    r = ix.search(L"main.cpp");
    CHECK(r.size() == 2 && r[0].path == L"T:\\proj\\src\\main.cpp");  // sink still wins over frecency
    ix.recordOpen(L"T:\\docs\\prepare.txt");
    ix.recordOpen(L"T:\\docs\\prepare.txt");
    r = ix.search(L"txt");
    CHECK(!r.empty() && r[0].path == L"T:\\docs\\prepare.txt");

    // filters
    r = ix.search(L"ext:pdf");
    CHECK(r.size() == 1);
    r = ix.search(L"ext:jpg,pdf");
    CHECK(r.size() == 2);
    r = ix.search(L"ext:.jpg");
    CHECK(r.size() == 1 && r[0].path.ends_with(L"photo.JPG"));
    r = ix.search(L"size:>1mb ext:pdf,jpg");
    CHECK(r.size() == 2);
    r = ix.search(L"size:>3MB");
    CHECK(has(r, L"T:\\docs\\Quarterly Report.pdf") && !has(r, L"T:\\docs\\photo.JPG"));
    r = ix.search(L"size:1kb..2kb");
    CHECK(has(r, L"T:\\proj\\src\\main.cpp") && has(r, L"T:\\docs\\prepare.txt") && !has(r, L"T:\\proj\\build\\main.cpp"));
    r = ix.search(L"size:<100 ext:json");
    CHECK(r.size() == 1);
    r = ix.search(L"modified:2026-12-01");
    CHECK(r.size() == 1 && r[0].path.ends_with(L"Report.pdf"));
    r = ix.search(L"modified:2026-11-01..2026-12-31 ext:pdf");
    CHECK(r.size() == 1);
    r = ix.search(L"modified:today");
    CHECK(r.size() == 1 && r[0].path.ends_with(L"fresh.txt"));
    r = ix.search(L"modified:>2026-11-30");
    CHECK(has(r, L"T:\\docs\\Quarterly Report.pdf") && !has(r, L"T:\\docs\\prepare.txt"));
    r = ix.search(L"main in:T:\\proj\\src");
    CHECK(r.size() == 1 && r[0].path == L"T:\\proj\\src\\main.cpp");
    r = ix.search(L"main \"in:t:/PROJ/build/\"");
    CHECK(r.size() == 1 && r[0].path == L"T:\\proj\\build\\main.cpp");
    CHECK(ix.search(L"main in:T:\\nope").empty());
    CHECK(parseSizeValue("1.5kb") == 1536 && parseSizeValue("2GB") == std::nullopt);
    CHECK(parseSizeValue("2gb") == (2ull << 30));
    auto pq = parseQuery(L"size:10mb-1gb foo", 0);
    CHECK(pq.hasSize && pq.sizeMin == (10ull << 20) && pq.sizeMax == (1ull << 30) && pq.words.size() == 1);
    pq = parseQuery(L"size:banana", 0);
    CHECK(!pq.hasSize && pq.words.size() == 1);

    // live folder sizes
    CHECK(ix.folderSize(L"T:\\proj") == 5100u);
    CHECK(ix.folderSize(L"T:\\proj\\src") == 2000u);
    ix.removeSyntheticEntry(L'T', 104);
    CHECK(ix.folderSize(L"T:\\proj") == 2100u);
    ix.addSyntheticEntry(L'T', 120, 101, L"util.cpp", 900, nowFt(), F, kPublic);
    CHECK(ix.folderSize(L"T:\\proj") == 3000u && ix.folderSize(L"T:\\proj\\src") == 2900u);
    CHECK(!ix.folderSize(L"T:\\missing"));

    // incremental typing reuses the previous matches and gives the same answer as a cold query
    SearchStats st;
    ix.search(L"m", {}, &st);
    auto inc = ix.search(L"ma", {}, &st);
    CHECK(st.incremental);
    ix.addSyntheticEntry(L'T', 121, 107, L"manual.pdf", 10, nowFt(), F, kPublic);  // lands between keystrokes
    inc = ix.search(L"man", {}, &st);
    CHECK(st.incremental && has(inc, L"T:\\docs\\manual.pdf"));
    Index cold;
    build(cold);
    cold.addSyntheticEntry(L'T', 120, 101, L"util.cpp", 900, nowFt(), F, kPublic);
    cold.removeSyntheticEntry(L'T', 104);
    cold.addSyntheticEntry(L'T', 121, 107, L"manual.pdf", 10, nowFt(), F, kPublic);
    auto c1 = cold.search(L"man", {}, &st);
    CHECK(!st.incremental && c1.size() == inc.size());
    ix.search(L"x", {}, &st);
    ix.search(L"man", {}, &st);
    CHECK(!st.incremental);  // not an extension of "x"

    // access checks: the SYSTEM-only folder hides its children from this (non-SYSTEM) token
    {
        AccessContext ctx(selfIdentificationToken());
        SearchOptions so;
        so.access = &ctx;
        CHECK(ix.search(L"secret plans").size() == 1);            // no context: in-process caller
        CHECK(ix.search(L"secret plans", so).empty());            // listing T:\secret is denied
        CHECK(ix.search(L"secret", so).size() == 1);              // the folder itself sits in a public root
        CHECK(ix.search(L"report", so).size() == 1);
        CHECK(!ix.folderSize(L"T:\\secret", &ctx));
        CHECK(ix.folderSize(L"T:\\docs", &ctx).has_value());
        ix.noteCreated(L'T', 113);
        ix.noteCreated(L'T', 115);
        auto jl = ix.justLanded(10, &ctx);
        CHECK(jl.size() == 1 && jl[0].path.ends_with(L"fresh.txt"));
        CHECK(ix.justLanded(10).size() == 2);
        // unknown SecurityId fails closed
        ix.addSyntheticEntry(L'T', 130, 5, L"orphanSd", 0, nowFt(), D, 999);
        ix.addSyntheticEntry(L'T', 131, 130, L"underOrphan.txt", 1, nowFt(), F, kPublic);
        CHECK(ix.search(L"underorphan", so).empty());
    }

    // protocol handler
    {
        using namespace proto;
        Out p;
        p.put(uint32_t(10));
        p.str(L"report");
        Out msg;
        msg.put(uint32_t(opSearch));
        msg.put(uint32_t(p.b.size()));
        msg.b.insert(msg.b.end(), p.b.begin(), p.b.end());
        auto rep = handleRequest(ix, nullptr, msg.b.data(), msg.b.size());
        In in(rep.data(), rep.size());
        uint32_t status = 9, len = 0, count = 0;
        CHECK(in.get(status) && status == stOk && in.get(len) && in.get(count) && count == 1);
        msg.b[4] = 0xFF;  // length lies
        rep = handleRequest(ix, nullptr, msg.b.data(), msg.b.size());
        CHECK(rep.size() >= 4 && rep[0] == stBadRequest);
        uint8_t junk[8] = {99, 0, 0, 0, 0, 0, 0, 0};
        rep = handleRequest(ix, nullptr, junk, 8);
        CHECK(rep[0] == stBadRequest);
        rep = handleRequest(ix, nullptr, junk, 3);
        CHECK(rep[0] == stBadRequest);
    }

    // snapshot round trip and tamper detection
    {
        wchar_t tmp[MAX_PATH];
        GetTempPathW(MAX_PATH, tmp);
        std::wstring file = std::wstring(tmp) + L"sexton-unit.snap";
        CHECK(ix.saveSnapshot(L'T', file));
        Index back;
        back.addSyntheticVolume(L'T');
        std::wstring lerr;
        bool loaded = back.loadSnapshot(L'T', file, &lerr);
        if (!loaded) std::printf("load error: %ls\n", lerr.c_str());
        CHECK(loaded);
        CHECK(names(back.search(L"main")) == names(ix.search(L"main")));
        CHECK(back.folderSize(L"T:\\proj") == ix.folderSize(L"T:\\proj"));
        auto bt = back.search(L"txt");
        CHECK(!bt.empty() && bt[0].path == L"T:\\docs\\prepare.txt");  // frecency persisted
        HANDLE h = CreateFileW(file.c_str(), GENERIC_READ | GENERIC_WRITE, 0, nullptr, OPEN_EXISTING, 0, nullptr);
        SetFilePointer(h, 200, nullptr, FILE_BEGIN);
        uint8_t b = 0;
        DWORD io = 0;
        ReadFile(h, &b, 1, &io, nullptr);
        b ^= 0x5A;
        SetFilePointer(h, 200, nullptr, FILE_BEGIN);
        WriteFile(h, &b, 1, &io, nullptr);
        CloseHandle(h);
        Index bad;
        bad.addSyntheticVolume(L'T');
        std::wstring err;
        CHECK(!bad.loadSnapshot(L'T', file, &err));
        DeleteFileW(file.c_str());
    }

    // ---- regex mode
    {
        SearchOptions ro;
        ro.mode = SearchMode::regex;
        SearchStats st;
        auto rx = ix.search(L"^main\\.(cpp|h)$", ro, &st);
        CHECK(st.error.empty() && rx.size() == 1 && rx[0].path == L"T:\\proj\\src\\main.cpp");  // build copy was removed above
        rx = ix.search(L"REPORT\\.PDF$", ro, &st);
        CHECK(rx.size() == 1);  // case-insensitive
        rx = ix.search(L"^[a-z]+\\.txt$ size:>1kb", ro, &st);
        CHECK(rx.size() == 1 && rx[0].path == L"T:\\docs\\prepare.txt");
        rx = ix.search(L"main ext:js", ro, &st);
        CHECK(rx.size() == 1 && rx[0].path.ends_with(L"mainline.js"));
        rx = ix.search(L"Quarterly Report", ro, &st);  // spaces belong to the pattern
        CHECK(rx.size() == 1);
        // path mode: a / or \ in the pattern matches the full path
        rx = ix.search(L"proj/src/m.*\\.cpp$", ro, &st);
        CHECK(st.error.empty() && rx.size() == 1 && rx[0].path == L"T:\\proj\\src\\main.cpp");
        rx = ix.search(L"\\\\node_modules\\\\main", ro, &st);
        CHECK(rx.size() == 1 && rx[0].path == L"T:\\proj\\node_modules\\mainline.js");
        rx = ix.search(L"main in:T:\\proj\\src", ro, &st);
        CHECK(rx.size() == 1);
        // a bad pattern is an error, never a crash
        rx = ix.search(L"(unclosed", ro, &st);
        CHECK(rx.empty() && st.error.rfind("pattern doesn't parse: ", 0) == 0);
        std::printf("regex error text: %s\n", st.error.c_str());
        rx = ix.search(L"a{1000}{1000}", ro, &st);
        CHECK(rx.empty() && !st.error.empty());
        // the budget: zero-ish time still returns cleanly, flagged partial
        Index big;
        big.addSyntheticVolume(L'B');
        big.addSyntheticSd(L'B', 0, L"O:BAG:BAD:(A;;FA;;;WD)");
        for (uint32_t k = 0; k < 400000; ++k)
            big.addSyntheticEntry(L'B', 100 + k, 5, (L"file" + std::to_wstring(k) + L".bin").c_str(), 1, nowFt(), F, 0);
        big.finishSynthetic(L'B');
        SearchOptions tight = ro;
        tight.budgetMs = 1;
        SearchStats bs;
        auto br = big.search(L"(a|b|c|d|e|f|g|h|i|j)*[0-9]{3}x?y?z?\\.bin$", tight, &bs);
        std::printf("budget 1 ms: partial=%d results=%zu scanned=%llu\n", int(bs.partial), br.size(), bs.scanned);
        CHECK(bs.error.empty());
    }

    // ---- meaning mode (needs the shipped model)
    {
        Index mx;
        SearchOptions mo;
        mo.mode = SearchMode::meaning;
        SearchStats st;
        CHECK(mx.search(L"invoice", mo, &st).empty() && !st.error.empty());  // no model: an error, not a crash
        std::wstring err;
        bool model = mx.loadModel(SEXTON_TEST_MODEL, &err);
        if (!model) std::printf("model: %ls\n", err.c_str());
        CHECK(model);
        mx.addSyntheticVolume(L'M');
        mx.addSyntheticSd(L'M', 0, L"O:BAG:BAD:(A;;FA;;;WD)");
        int64_t t0 = ft(2026, 3, 1);
        uint32_t r = 100;
        auto e = [&](const wchar_t* n) { mx.addSyntheticEntry(L'M', r++, 5, n, 1000, t0, F, 0); };
        e(L"receipt_2026.pdf");
        e(L"bill-march.pdf");
        e(L"IMG_4512.jpg");
        e(L"IMG_4513.JPG");
        e(L"DSC00042.png");
        e(L"W2 2025.pdf");
        e(L"1099-INT.pdf");
        e(L"main.cpp");
        e(L"CMakeLists.txt");
        e(L"node_modules_readme.md");
        e(L"kernel32.dll");
        e(L"setup.exe");
        e(L"guitarSolo.mp3");
        mx.finishSynthetic(L'M');
        CHECK(mx.search(L"invoice", mo, &st).empty() && !st.error.empty());  // not built yet
        CHECK(mx.buildVocabulary());
        auto ss = mx.semanticStatus();
        std::printf("vocab: %llu words, %llu dropped, %llu postings, %llu bytes\n", ss.words, ss.droppedWords,
                    ss.postings, ss.bytes);
        auto top = [&](const wchar_t* q, size_t n) {
            auto rs = mx.search(q, mo, &st);
            std::printf("meaning \"%ls\" (%u near words):", q, st.nearWords);
            for (auto& x : rs) std::printf(" %ls", x.path.c_str() + 3);
            std::printf("\n");
            if (rs.size() > n) rs.resize(n);
            return rs;
        };
        auto in = [](const std::vector<Result>& rs, const wchar_t* name) {
            for (auto& x : rs)
                if (x.path.ends_with(name)) return true;
            return false;
        };
        auto inv = top(L"invoice", 3);
        CHECK(in(inv, L"receipt_2026.pdf") && in(inv, L"bill-march.pdf"));
        auto ph = top(L"photo", 3);
        CHECK(in(ph, L"IMG_4512.jpg") && in(ph, L"IMG_4513.JPG") && in(ph, L"DSC00042.png"));
        auto tax = top(L"tax documents", 3);
        CHECK(in(tax, L"W2 2025.pdf") && in(tax, L"1099-INT.pdf"));
        auto mus = top(L"music", 1);
        CHECK(in(mus, L"guitarSolo.mp3"));
        CHECK(top(L"photo ext:png", 5).size() == 1);  // filters still apply
    }

    std::printf("%d passed, %d failed\n", gPass, gFail);
    return gFail ? 1 : 0;
}
