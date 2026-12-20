// SPDX-License-Identifier: GPL-3.0-or-later
// Phase check for the archive lane. Every fixture is generated here at run
// time. The invariant under test: no test loses an archive. Each case asserts
// the archive still exists unless the run fully succeeded, and that a failed
// run leaves no target folder and no partial folder behind.

#include "sexton/archive.h"

#include <windows.h>

#include <cstdio>
#include <cstring>
#include <fstream>
#include <map>
#include <string>
#include <vector>

namespace fs = std::filesystem;
namespace ar = sexton::archive;

static int g_failed = 0, g_passed = 0;
static std::string g_case;

static std::string narrow(const std::wstring &w)
{
    std::string s;
    for (wchar_t c : w) s += c < 128 ? static_cast<char>(c) : '?';
    return s;
}

#define CHECK(cond)                                                                          \
    do {                                                                                     \
        if (!(cond)) {                                                                       \
            std::printf("  FAIL %s: %s (line %d)\n", g_case.c_str(), #cond, __LINE__);      \
            ++g_failed;                                                                      \
            return;                                                                          \
        }                                                                                    \
    } while (0)

// ---- fixture helpers -------------------------------------------------------

static fs::path g_root;

static std::string bytes(size_t n, unsigned seed)
{
    std::string s(n, '\0');
    unsigned x = seed * 2654435761u + 1;
    for (auto &c : s) { x = x * 1664525u + 1013904223u; c = static_cast<char>(x >> 24); }
    return s;
}

static void writeFile(const fs::path &p, const std::string &data)
{
    fs::create_directories(p.parent_path());
    std::ofstream(p, std::ios::binary).write(data.data(), static_cast<std::streamsize>(data.size()));
}

static std::string readFile(const fs::path &p)
{
    std::ifstream f(p, std::ios::binary);
    return std::string((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
}

static fs::path freshDir(const char *name)
{
    fs::path d = g_root / name;
    fs::remove_all(d);
    fs::create_directories(d);
    return d;
}

static uint32_t crc32(const std::string &d)
{
    uint32_t c = 0xFFFFFFFFu;
    for (unsigned char b : d) {
        c ^= b;
        for (int k = 0; k < 8; ++k) c = (c >> 1) ^ (0xEDB88320u & (0u - (c & 1u)));
    }
    return ~c;
}

// Minimal stored zip writer so hostile entry names can be produced exactly.
static void writeZip(const fs::path &p, const std::vector<std::pair<std::string, std::string>> &entries)
{
    std::string out, central;
    auto u16 = [](std::string &s, uint16_t v) { s += char(v & 0xFF); s += char(v >> 8); };
    auto u32 = [](std::string &s, uint32_t v) { for (int i = 0; i < 4; ++i) s += char((v >> (8 * i)) & 0xFF); };
    for (auto &[name, data] : entries) {
        uint32_t off = static_cast<uint32_t>(out.size());
        uint32_t crc = crc32(data);
        u32(out, 0x04034b50); u16(out, 10); u16(out, 0); u16(out, 0); u16(out, 0); u16(out, 0x21);
        u32(out, crc); u32(out, static_cast<uint32_t>(data.size())); u32(out, static_cast<uint32_t>(data.size()));
        u16(out, static_cast<uint16_t>(name.size())); u16(out, 0);
        out += name; out += data;
        u32(central, 0x02014b50); u16(central, 20); u16(central, 10); u16(central, 0); u16(central, 0);
        u16(central, 0); u16(central, 0x21); u32(central, crc);
        u32(central, static_cast<uint32_t>(data.size())); u32(central, static_cast<uint32_t>(data.size()));
        u16(central, static_cast<uint16_t>(name.size())); u16(central, 0); u16(central, 0); u16(central, 0);
        u16(central, 0); u32(central, name.back() == '/' ? 0x10 : 0); u32(central, off);
        central += name;
    }
    uint32_t cdOff = static_cast<uint32_t>(out.size());
    out += central;
    u32(out, 0x06054b50); u16(out, 0); u16(out, 0);
    u16(out, static_cast<uint16_t>(entries.size())); u16(out, static_cast<uint16_t>(entries.size()));
    u32(out, static_cast<uint32_t>(central.size())); u32(out, cdOff); u16(out, 0);
    writeFile(p, out);
}

static std::vector<std::vector<fs::path>> g_recycled;
static void recordRecycle()
{
    g_recycled.clear();
    ar::setRecycleHook([](const std::vector<fs::path> &p) { g_recycled.push_back(p); return true; });
}

static bool noLeftovers(const fs::path &dir)
{
    for (auto &e : fs::directory_iterator(dir))
        if (e.path().filename().wstring().starts_with(L".sexton-")) return false;
    return true;
}

static size_t countDirs(const fs::path &dir)
{
    size_t n = 0;
    for (auto &e : fs::directory_iterator(dir)) n += e.is_directory();
    return n;
}

// A small tree: src/<name>/a.txt, sub/b.bin
static fs::path makeTree(const fs::path &dir, const std::wstring &name)
{
    fs::path t = dir / name;
    writeFile(t / "a.txt", "hello archive\n");
    writeFile(t / "sub" / "b.bin", bytes(200000, 7));
    return t;
}

static fs::path compressTree(const fs::path &dir, const std::wstring &name, ar::CompressOptions o = {})
{
    fs::path src = makeTree(dir / "src", name);
    fs::path dest = dir / (name + (o.format == ar::Format::Zip ? L".zip" : o.format == ar::Format::TarZst ? L".tar.zst" : L".7z"));
    ar::Result r = ar::compress({src}, dest, o);
    if (!r.ok) std::printf("  compress failed: %s\n", narrow(r.trouble).c_str());
    fs::remove_all(dir / "src");
    return r.ok ? r.output : fs::path{};
}

static bool sameTree(const fs::path &out)
{
    return readFile(out / "a.txt") == "hello archive\n" && readFile(out / "sub" / "b.bin") == bytes(200000, 7);
}

// ---- cases -----------------------------------------------------------------

static void t_roundtrip_7z()
{
    fs::path d = freshDir("roundtrip");
    fs::path a = compressTree(d, L"report");
    CHECK(!a.empty() && fs::exists(a));
    recordRecycle();
    ar::Result r = ar::openOnDoubleClick(a);
    CHECK(r.ok);
    CHECK(r.output == d / "report");
    CHECK(sameTree(d / "report"));           // single root "report" collapsed: no report\report
    CHECK(!fs::exists(d / "report" / "report"));
    CHECK(g_recycled.size() == 1 && g_recycled[0].size() == 1 && g_recycled[0][0] == a);
    CHECK(noLeftovers(d));
}

static void t_corrupt()
{
    fs::path d = freshDir("corrupt");
    fs::path a = compressTree(d, L"data");
    CHECK(!a.empty());
    std::string raw = readFile(a);
    for (size_t i = raw.size() / 3; i < raw.size() / 3 + 64; ++i) raw[i] ^= 0x5A;
    writeFile(a, raw);
    recordRecycle();
    ar::Result r = ar::openOnDoubleClick(a);
    std::printf("  trouble: %s\n", narrow(r.trouble).c_str());
    CHECK(!r.ok);
    CHECK(fs::exists(a));
    CHECK(g_recycled.empty());
    CHECK(!fs::exists(d / "data"));
    CHECK(noLeftovers(d));
    CHECK(!r.trouble.empty());
}

static void t_encrypted()
{
    fs::path d = freshDir("encrypted");
    ar::CompressOptions o;
    o.password = L"hunter2";
    fs::path a = compressTree(d, L"secret", o);
    CHECK(!a.empty());
    recordRecycle();
    ar::Result r = ar::openOnDoubleClick(a);
    std::printf("  no password trouble: %s\n", narrow(r.trouble).c_str());
    CHECK(!r.ok);
    CHECK(r.trouble == L"password required");
    CHECK(fs::exists(a));
    CHECK(g_recycled.empty());
    CHECK(!fs::exists(d / "secret"));
    CHECK(noLeftovers(d));

    ar::ExtractOptions wrong;
    wrong.removeArchive = true;
    wrong.password = L"nope";
    r = ar::extract(a, wrong);
    std::printf("  wrong password trouble: %s\n", narrow(r.trouble).c_str());
    CHECK(!r.ok && r.trouble == L"wrong password");
    CHECK(fs::exists(a) && g_recycled.empty() && noLeftovers(d) && !fs::exists(d / "secret"));

    ar::ExtractOptions right = wrong;
    right.password = L"hunter2";
    r = ar::extract(a, right);
    CHECK(r.ok && sameTree(d / "secret"));
    CHECK(g_recycled.size() == 1);
}

static void t_multivolume()
{
    fs::path d = freshDir("multivolume");
    ar::CompressOptions o;
    o.volumeSize = 64 * 1024;
    o.level = 0;
    fs::path first = compressTree(d, L"big", o);
    CHECK(!first.empty());
    CHECK(first.filename() == L"big.7z.001");
    auto set = ar::volumeSet(first);
    std::printf("  volumes: %zu\n", set.size());
    CHECK(set.size() >= 3);
    CHECK(ar::isArchiveName(first));
    CHECK(!ar::isArchiveName(set[1]));       // .002 does not start an extraction

    // Missing middle volume: fails, keeps every remaining part.
    fs::path broken = freshDir("multivolume-broken");
    for (auto &p : set) fs::copy_file(p, broken / p.filename());
    fs::remove(broken / set[1].filename());
    recordRecycle();
    ar::Result r = ar::openOnDoubleClick(broken / first.filename());
    std::printf("  missing volume trouble: %s\n", narrow(r.trouble).c_str());
    CHECK(!r.ok);
    CHECK(fs::exists(broken / first.filename()) && fs::exists(broken / set[2].filename()));
    CHECK(g_recycled.empty() && noLeftovers(broken) && countDirs(broken) == 0);

    r = ar::openOnDoubleClick(first);
    CHECK(r.ok && sameTree(d / "big"));
    CHECK(g_recycled.size() == 1 && g_recycled[0].size() == set.size());
    for (auto &p : set) CHECK(std::find(g_recycled[0].begin(), g_recycled[0].end(), p) != g_recycled[0].end());
}

static void t_path_escaping()
{
    fs::path d = freshDir("escape");
    const std::vector<std::pair<std::string, std::string>> hostile{
        {"../evil.txt", "x"}, {"..\\evil2.txt", "x"}, {"/abs.txt", "x"}, {"C:/drive.txt", "x"},
        {"ok/../../up.txt", "x"}, {"good.txt:ads", "x"}, {"con.txt", "x"}};
    int i = 0;
    recordRecycle();
    for (auto &h : hostile) {
        fs::path z = d / ("slip" + std::to_string(i++) + ".zip");
        writeZip(z, {{"fine.txt", "fine"}, h});
        ar::Result r = ar::openOnDoubleClick(z);
        std::printf("  %-16s -> %s\n", h.first.c_str(), narrow(r.trouble).c_str());
        CHECK(!r.ok);
        CHECK(fs::exists(z));
        CHECK(!fs::exists(g_root / "evil.txt") && !fs::exists(g_root / "evil2.txt") && !fs::exists(g_root / "up.txt"));
        CHECK(!fs::exists(d / "evil.txt") && !fs::exists(d / "up.txt"));
    }
    CHECK(g_recycled.empty());
    CHECK(noLeftovers(d) && countDirs(d) == 0);
}

static void t_single_root_collapse()
{
    fs::path d = freshDir("collapse");
    writeZip(d / "proj.zip", {{"proj/", ""}, {"proj/a.txt", "A"}, {"proj/sub/b.txt", "B"}});
    writeZip(d / "mixed.zip", {{"other/", ""}, {"other/a.txt", "A"}});
    recordRecycle();
    ar::Result r = ar::openOnDoubleClick(d / "proj.zip");
    CHECK(r.ok);
    CHECK(readFile(d / "proj" / "a.txt") == "A" && readFile(d / "proj" / "sub" / "b.txt") == "B");
    CHECK(!fs::exists(d / "proj" / "proj"));
    r = ar::openOnDoubleClick(d / "mixed.zip");   // root differs from name: kept
    CHECK(r.ok && readFile(d / "mixed" / "other" / "a.txt") == "A");
}

static void t_name_exists()
{
    fs::path d = freshDir("exists");
    writeZip(d / "data.zip", {{"x.txt", "new"}});
    writeFile(d / "data" / "keep.txt", "old");
    fs::create_directories(d / "data (2)");
    recordRecycle();
    ar::Result r = ar::openOnDoubleClick(d / "data.zip");
    CHECK(r.ok);
    CHECK(r.output == d / "data (3)");
    CHECK(readFile(d / "data (3)" / "x.txt") == "new");
    CHECK(readFile(d / "data" / "keep.txt") == "old" && !fs::exists(d / "data" / "x.txt"));
    CHECK(ar::uniqueTarget(d, L"fresh") == d / "fresh");
}

static void t_docx_and_friends()
{
    fs::path d = freshDir("docx");
    for (const char *n : {"letter.docx", "app.jar", "app.apk", "sheet.xlsx"}) {
        writeZip(d / n, {{"[Content_Types].xml", "<x/>"}});
        CHECK(!ar::isArchiveName(d / n));
        recordRecycle();
        ar::Result r = ar::openOnDoubleClick(d / n);
        CHECK(!r.ok && fs::exists(d / n) && g_recycled.empty());
        CHECK(ar::menuItemsFor({d / n}).front().action == ar::Action::Compress7z);
    }
    CHECK(countDirs(d) == 0);
}

static void t_tar_zst_age()
{
    fs::path d = freshDir("age");
    ar::CompressOptions o;
    o.format = ar::Format::TarZst;
    fs::path a = compressTree(d, L"backup", o);
    CHECK(!a.empty() && a.filename() == L"backup.tar.zst");
    fs::path age = d / "backup.tar.zst.age";
    fs::copy_file(a, age);
    CHECK(!ar::isArchiveName(age));
    recordRecycle();
    ar::Result r = ar::openOnDoubleClick(age);
    CHECK(!r.ok && fs::exists(age) && g_recycled.empty() && !fs::exists(d / "backup"));
    // The plain .tar.zst unwraps through the tar in one step.
    CHECK(ar::isArchiveName(a));
    CHECK(ar::archiveStem(a) == L"backup");
    r = ar::openOnDoubleClick(a);
    std::printf("  tar.zst: %s\n", r.ok ? "ok" : narrow(r.trouble).c_str());
    CHECK(r.ok && sameTree(d / "backup"));
    CHECK(fs::exists(age) && noLeftovers(d));
}

static void t_motw()
{
    fs::path d = freshDir("motw");
    fs::path a = compressTree(d, L"download", {});
    CHECK(!a.empty());
    const std::string zone = "[ZoneTransfer]\r\nZoneId=3\r\nHostUrl=https://example.invalid/download.7z\r\n";
    {
        std::ofstream s(a.wstring() + L":Zone.Identifier", std::ios::binary);
        s << zone;
    }
    recordRecycle();
    ar::Result r = ar::openOnDoubleClick(a);
    CHECK(r.ok);
    int files = 0;
    for (auto &e : fs::recursive_directory_iterator(d / "download")) {
        if (!e.is_regular_file()) continue;
        ++files;
        CHECK(readFile(e.path().wstring() + L":Zone.Identifier") == zone);
    }
    CHECK(files == 2);
}

static void t_compress_and_delete()
{
    fs::path d = freshDir("compress-delete");
    fs::path src = makeTree(d, L"photos");
    writeFile(d / "loose.txt", "loose");
    recordRecycle();
    ar::CompressOptions o;
    o.format = ar::Format::Zip;
    o.removeOriginals = true;
    fs::path dest = ar::defaultArchivePath({src, d / "loose.txt"}, o.format);
    CHECK(dest == d / "compress-delete.zip");
    ar::Result r = ar::compress({src, d / "loose.txt"}, dest, o);
    CHECK(r.ok && r.trouble.empty());
    CHECK(g_recycled.size() == 1 && g_recycled[0].size() == 2);
    CHECK(ar::test(dest).ok);
    auto l = ar::listEntries(dest);
    CHECK(l.ok && l.entries.size() == 5);   // photos, photos\a.txt, photos\sub, photos\sub\b.bin, loose.txt
}

static void t_cancel()
{
    fs::path d = freshDir("cancel");
    fs::path a = compressTree(d, L"stop");
    CHECK(!a.empty());
    recordRecycle();
    ar::Job job([&](const ar::ProgressFn &p, std::stop_token st) { return ar::openOnDoubleClick(a, p, st); });
    job.cancel();
    ar::Result r = job.wait();
    // Cancel may land after a tiny archive finishes; either way nothing is lost.
    if (r.ok) CHECK(g_recycled.size() == 1);
    else CHECK(r.cancelled && fs::exists(a) && !fs::exists(d / "stop") && g_recycled.empty());
    CHECK(noLeftovers(d));
}

static void t_parallel()
{
    fs::path d = freshDir("parallel");
    std::vector<fs::path> as;
    for (int i = 0; i < 4; ++i) {
        fs::path z = d / ("set" + std::to_string(i) + ".zip");
        writeZip(z, {{"f.txt", std::to_string(i)}});
        as.push_back(z);
    }
    writeZip(d / "bad.zip", {{"../x.txt", "x"}});
    as.push_back(d / "bad.zip");
    recordRecycle();
    ar::ExtractOptions o;
    o.removeArchive = true;
    auto rs = ar::extractMany(as, o);
    for (int i = 0; i < 4; ++i) CHECK(rs[i].ok && readFile(d / ("set" + std::to_string(i)) / "f.txt") == std::to_string(i));
    CHECK(!rs[4].ok && fs::exists(d / "bad.zip"));
    CHECK(g_recycled.size() == 4);
}

static void t_menu()
{
    fs::path d = freshDir("menu");
    auto m = ar::menuItemsFor({d / "report.zip"});
    CHECK(m.size() == 5);
    CHECK(m[0].label == L"extract to report\\ and delete");
    CHECK(m[1].label == L"extract to report\\");
    CHECK(m[2].label == L"extract here" && m[3].label == L"extract..." && m[4].label == L"test");
    writeFile(d / "Notes.txt", "n");
    m = ar::menuItemsFor({d / "Notes.txt"});
    CHECK(m.size() == 7);
    CHECK(m[0].label == L"compress to notes.7z" && m[2].label == L"compress to notes.tar.zst");
    CHECK(m[3].label == L"compress to notes.7z and delete" && m[6].label == L"compress...");
}

static void t_list_and_test()
{
    fs::path d = freshDir("list");
    fs::path a = compressTree(d, L"peek");
    auto l = ar::listEntries(a);
    CHECK(l.ok && l.format == L"7z" && l.entries.size() == 4);
    CHECK(fs::exists(a) && countDirs(d) == 0);  // looking inside writes nothing
    CHECK(ar::test(a).ok);
}

static void t_extract_here()
{
    fs::path d = freshDir("here");
    writeZip(d / "h.zip", {{"one.txt", "1"}, {"dir/two.txt", "2"}});
    writeFile(d / "one.txt", "existing");
    recordRecycle();
    ar::ExtractOptions o;
    o.mode = ar::ExtractMode::Here;
    ar::Result r = ar::extract(d / "h.zip", o);
    CHECK(r.ok);
    CHECK(readFile(d / "one.txt") == "existing" && readFile(d / "one (2).txt") == "1");
    CHECK(readFile(d / "dir" / "two.txt") == "2" && fs::exists(d / "h.zip") && noLeftovers(d));
}

static void t_real_recycle()
{
    ar::setRecycleHook({});
    fs::path d = freshDir("real-recycle");
    writeZip(d / "gone.zip", {{"kept.txt", "kept"}});
    ar::Result r = ar::openOnDoubleClick(d / "gone.zip");
    std::printf("  real recycle: %s\n", r.ok ? "ok" : narrow(r.trouble).c_str());
    CHECK(r.ok && r.trouble.empty());
    CHECK(readFile(d / "gone" / "kept.txt") == "kept");
    CHECK(!fs::exists(d / "gone.zip"));
    CHECK(r.removed.size() == 1);
}

static void t_bitbucket_decision()
{
    using O = std::optional<unsigned long>;
    auto keeps = [](O gn, O gm, O vn, O vm) { return ar::bitBucketKeeps({gn, gm, vn, vm}); };
    CHECK(keeps({}, {}, {}, {}));
    CHECK(!keeps(1, {}, {}, {}));
    CHECK(!keeps({}, {}, 1, {}));
    CHECK(keeps(1, {}, 0, {}));
    CHECK(!keeps(0, {}, 1, {}));
    CHECK(!keeps({}, 0, {}, {}));
    CHECK(!keeps({}, {}, {}, 0));
    CHECK(keeps({}, 0, {}, 100));
    CHECK(!keeps({}, 100, {}, 0));
    wchar_t sys[MAX_PATH] = {};
    GetWindowsDirectoryW(sys, MAX_PATH);
    fs::path drive = fs::path(sys).root_path();
    ar::BitBucketSettings live = ar::readBitBucket(drive);
    O nuke = live.volumeNuke ? live.volumeNuke : live.globalNuke;
    if (nuke && *nuke == 1) {
        std::printf("  %s: NukeOnDelete=1, live hasRecycleBin=%d\n", narrow(drive.wstring()).c_str(),
                    int(ar::hasRecycleBin(drive)));
        CHECK(!ar::hasRecycleBin(drive));
    } else {
        std::printf("  SKIP live check: NukeOnDelete is not 1 on the system drive\n");
    }
}

int main()
{
    wchar_t tmp[MAX_PATH];
    GetTempPathW(MAX_PATH, tmp);
    g_root = fs::path(tmp) / (L"sexton-archive-test-" + std::to_wstring(GetCurrentProcessId()));
    fs::remove_all(g_root);
    fs::create_directories(g_root);
    std::wstring why;
    if (!ar::engineAvailable(&why)) {
        std::printf("FAIL engine: %s\n", narrow(why).c_str());
        return 1;
    }
    struct Case { const char *name; void (*fn)(); };
    const Case cases[] = {
        {"roundtrip 7z + single-root collapse", t_roundtrip_7z},
        {"corrupt", t_corrupt},
        {"encrypted, no password fails safely", t_encrypted},
        {"multi-volume", t_multivolume},
        {"path escaping", t_path_escaping},
        {"single-root collapse", t_single_root_collapse},
        {"name exists -> (2)", t_name_exists},
        {".docx .jar .apk open normally", t_docx_and_friends},
        {".tar.zst.age left alone", t_tar_zst_age},
        {"mark of the web", t_motw},
        {"compress and delete originals", t_compress_and_delete},
        {"cancel", t_cancel},
        {"parallel extract", t_parallel},
        {"menu items", t_menu},
        {"list and test", t_list_and_test},
        {"extract here", t_extract_here},
        {"bitbucket decision", t_bitbucket_decision},
        {"real recycle bin", t_real_recycle},
    };
    for (auto &c : cases) {
        g_case = c.name;
        int before = g_failed;
        std::printf("RUN  %s\n", c.name);
        c.fn();
        if (g_failed == before) { ++g_passed; std::printf("PASS %s\n", c.name); }
    }
    ar::setRecycleHook({});
    std::printf("\n%d passed, %d failed\n", g_passed, g_failed);
    std::error_code ec;
    if (g_failed == 0) fs::remove_all(g_root, ec);
    else std::printf("fixtures kept in %s\n", narrow(g_root.wstring()).c_str());
    return g_failed == 0 ? 0 : 1;
}
