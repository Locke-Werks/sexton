// SPDX-License-Identifier: GPL-3.0-or-later
#include "../../../tests/crt_quiet.h"

#include "sexton/collections.h"

#include <QCoreApplication>
#include <QDir>
#include <QFile>
#include <QTemporaryDir>

#include <windows.h>
#include <shellapi.h>

#include <cstdio>
#include <set>

using namespace sexton::collections;

static int g_failures = 0;
#define CHECK(cond)                                                                  \
    do {                                                                             \
        if (!(cond)) {                                                               \
            std::fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond);     \
            ++g_failures;                                                            \
        }                                                                            \
    } while (0)

namespace {

struct CountingHasher final : Hasher {
    Xxh3Hasher real;
    std::set<QString> touched;
    int partialCalls = 0, fullCalls = 0;
    std::optional<Digest> partial(const QString &p, std::uint64_t s) override
    {
        ++partialCalls;
        touched.insert(p);
        return real.partial(p, s);
    }
    std::optional<Digest> full(const QString &p) override
    {
        ++fullCalls;
        touched.insert(p);
        return real.full(p);
    }
};

void writeFile(const QString &path, const QByteArray &data)
{
    QFile f(path);
    if (!f.open(QIODevice::WriteOnly))
        return;
    f.write(data);
}

QByteArray pattern(int size, char seed)
{
    QByteArray b(size, 0);
    for (int i = 0; i < size; ++i)
        b[i] = char(seed + i * 7);
    return b;
}

void testDuplicates()
{
    QTemporaryDir tmp;
    const QString root = QDir::toNativeSeparators(tmp.path());
    QDir(root).mkpath(QStringLiteral("a/b"));
    QDir(root).mkpath(QStringLiteral("c"));

    // 290 files of unique sizes (1000..1289 bytes).
    std::set<QString> uniquePaths;
    for (int i = 0; i < 290; ++i) {
        const QString p = root + QStringLiteral("\\%1\\u%2.bin").arg(i % 2 ? "a" : "c").arg(i);
        writeFile(p, pattern(1000 + i, char(i)));
        uniquePaths.insert(p);
    }
    // Group A: 3 true duplicates, 5000 bytes, in different folders.
    const QByteArray a = pattern(5000, 'A');
    const QStringList dupA{root + "\\dupA1.bin", root + "\\a\\dupA2.bin", root + "\\a\\b\\dupA3.bin"};
    for (const auto &p : dupA)
        writeFile(p, a);
    // Group B: 3 files of 6000 bytes, all different content: no group.
    for (int i = 0; i < 3; ++i)
        writeFile(root + QStringLiteral("\\sameB%1.bin").arg(i), pattern(6000, char('a' + i)));
    // Group C: 300 KiB, two equal plus one differing only in the middle, which
    // the partial hash cannot see: the full hash must separate it.
    QByteArray c = pattern(300 * 1024, 'C');
    writeFile(root + "\\bigC1.bin", c);
    writeFile(root + "\\c\\bigC2.bin", c);
    c[150 * 1024] = char(c[150 * 1024] + 1);
    writeFile(root + "\\bigC3.bin", c);
    // Hard link pair of 7000 bytes: one file, two names, not a duplicate.
    writeFile(root + "\\link1.bin", pattern(7000, 'L'));
    const bool linked = CreateHardLinkW(reinterpret_cast<LPCWSTR>(QString(root + "\\c\\link2.bin").utf16()),
                                        reinterpret_cast<LPCWSTR>(QString(root + "\\link1.bin").utf16()), nullptr);
    CHECK(linked);

    const auto files = listFiles({root});
    CHECK(files.size() == 290 + 3 + 3 + 3 + 2);

    CountingHasher hasher;
    const auto res = findDuplicates(files, hasher);

    for (const auto &p : uniquePaths)
        CHECK(!hasher.touched.count(p));
    CHECK(!hasher.touched.count(root + "\\link1.bin"));
    CHECK(!hasher.touched.count(root + "\\c\\link2.bin"));
    CHECK(res.stats.hardLinksCollapsed == 1);
    CHECK(res.groups.size() == 2);

    bool sawA = false, sawC = false;
    for (const auto &g : res.groups) {
        if (g.size == 5000) {
            sawA = true;
            CHECK(g.paths.size() == 3);
            for (const auto &p : dupA)
                CHECK(g.paths.contains(p, Qt::CaseInsensitive));
        } else if (g.size == 300 * 1024) {
            sawC = true;
            CHECK(g.paths.size() == 2);
            CHECK(!g.paths.contains(root + "\\bigC3.bin", Qt::CaseInsensitive));
        }
    }
    CHECK(sawA && sawC);
    CHECK(res.reclaimableBytes == 2 * 5000 + 300 * 1024);
    // Partial hashes: A(3) + B(3) + C(3); full only for the 3 large survivors.
    CHECK(hasher.partialCalls == 9);
    CHECK(hasher.fullCalls == 3);

    if (g_failures == 0)
        std::printf("the duplicate finder hashes only files whose sizes match.\n");
    std::printf("  files %zu, hashed %zu, partial %d, full %d, groups %zu, reclaimable %llu\n", files.size(),
                hasher.touched.size(), hasher.partialCalls, hasher.fullCalls, res.groups.size(),
                (unsigned long long)res.reclaimableBytes);
}

ListingItem file(std::uint64_t size, qint64 secs) { return {false, size, QDateTime::fromSecsSinceEpoch(secs, QTimeZone::UTC)}; }
ListingItem dir() { return {true, 0, {}}; }

const SyncOperation *findOp(const SyncPlan &p, SyncOperation::Kind k, const QString &rel)
{
    for (const auto &op : p.operations)
        if (op.kind == k && op.relPath == rel)
            return &op;
    return nullptr;
}

void testCompareSync()
{
    const Listing left{
        {"same.txt", file(10, 1000)},
        {"leftonly.txt", file(5, 1000)},
        {"newer.txt", file(7, 5000)},
        {"older.txt", file(7, 1000)},
        {"differ.txt", file(8, 1000)},
        {"hashdiff.txt", file(9, 1000)},
        {"newdir", dir()},
        {"newdir/inner.txt", file(3, 1000)},
        {"Case.TXT", file(4, 1000)},
    };
    const Listing right{
        {"same.txt", file(10, 1001)},  // inside the 2 s tolerance
        {"newer.txt", file(7, 1000)},
        {"older.txt", file(7, 5000)},
        {"differ.txt", file(9, 1000)},
        {"hashdiff.txt", file(9, 1000)},
        {"gone", dir()},
        {"gone/a.txt", file(1, 1000)},
        {"gone/sub", dir()},
        {"gone/sub/b.txt", file(1, 1000)},
        {"rightonly.txt", file(2, 1000)},
        {"case.txt", file(4, 1000)},
    };
    CompareOptions opt;
    opt.hashContents = true;
    const auto entries = compareListings(left, right, opt, [](const QString &rel) { return rel != "hashdiff.txt"; });
    auto status = [&](const QString &rel) {
        for (const auto &e : entries)
            if (e.relPath.compare(rel, Qt::CaseInsensitive) == 0)
                return e.status;
        return CompareStatus(-1);
    };
    CHECK(status("same.txt") == CompareStatus::Same);
    CHECK(status("case.txt") == CompareStatus::Same);
    CHECK(status("leftonly.txt") == CompareStatus::LeftOnly);
    CHECK(status("rightonly.txt") == CompareStatus::RightOnly);
    CHECK(status("newer.txt") == CompareStatus::LeftNewer);
    CHECK(status("older.txt") == CompareStatus::RightNewer);
    CHECK(status("differ.txt") == CompareStatus::Differ);
    CHECK(status("hashdiff.txt") == CompareStatus::Differ);
    CHECK(status("newdir") == CompareStatus::LeftOnly);
    CHECK(status("gone/sub/b.txt") == CompareStatus::RightOnly);

    using K = SyncOperation::Kind;
    const auto mirror = planSync(entries, "L:\\l", "R:\\r", SyncMode::Mirror);
    CHECK(findOp(mirror, K::Copy, "leftonly.txt"));
    CHECK(findOp(mirror, K::Copy, "newer.txt") && findOp(mirror, K::Copy, "newer.txt")->overwrite);
    CHECK(findOp(mirror, K::Copy, "older.txt"));
    CHECK(findOp(mirror, K::Copy, "differ.txt"));
    CHECK(findOp(mirror, K::MakeDir, "newdir"));
    CHECK(findOp(mirror, K::Copy, "newdir/inner.txt"));
    CHECK(findOp(mirror, K::Delete, "rightonly.txt"));
    CHECK(findOp(mirror, K::Delete, "gone") && findOp(mirror, K::Delete, "gone")->isDir);
    CHECK(!findOp(mirror, K::Delete, "gone/a.txt"));
    CHECK(!findOp(mirror, K::Delete, "gone/sub/b.txt"));
    CHECK(!findOp(mirror, K::Copy, "same.txt"));
    CHECK(mirror.conflicts.empty());
    CHECK(findOp(mirror, K::Copy, "leftonly.txt")->source == "L:\\l\\leftonly.txt");
    CHECK(findOp(mirror, K::Copy, "newdir/inner.txt")->target == "R:\\r\\newdir\\inner.txt");
    // MakeDir precedes the copy into it.
    int mk = -1, cp = -1;
    for (int i = 0; i < int(mirror.operations.size()); ++i) {
        if (mirror.operations[i].relPath == "newdir") mk = i;
        if (mirror.operations[i].relPath == "newdir/inner.txt") cp = i;
    }
    CHECK(mk >= 0 && mk < cp);

    const auto update = planSync(entries, "L:\\l", "R:\\r", SyncMode::Update);
    CHECK(findOp(update, K::Copy, "leftonly.txt"));
    CHECK(findOp(update, K::Copy, "newer.txt"));
    CHECK(!findOp(update, K::Copy, "older.txt"));
    CHECK(!findOp(update, K::Copy, "differ.txt"));
    for (const auto &op : update.operations)
        CHECK(op.kind != K::Delete);

    const auto two = planSync(entries, "L:\\l", "R:\\r", SyncMode::TwoWay);
    CHECK(findOp(two, K::Copy, "rightonly.txt") && findOp(two, K::Copy, "rightonly.txt")->target == "L:\\l\\rightonly.txt");
    CHECK(findOp(two, K::Copy, "older.txt") && findOp(two, K::Copy, "older.txt")->source == "R:\\r\\older.txt");
    CHECK(findOp(two, K::MakeDir, "gone") && findOp(two, K::MakeDir, "gone")->target == "L:\\l\\gone");
    CHECK(two.conflicts.size() == 2);  // differ.txt, hashdiff.txt
    for (const auto &op : two.operations)
        CHECK(op.kind != K::Delete);
}

void testActions()
{
    CHECK(quoteArgument("plain") == "plain");
    CHECK(quoteArgument("") == "\"\"");
    CHECK(quoteArgument("a b") == "\"a b\"");
    CHECK(quoteArgument("C:\\dir with space\\") == "\"C:\\dir with space\\\\\"");
    CHECK(quoteArgument("say \"hi\"") == "\"say \\\"hi\\\"\"");
    CHECK(quoteArgument("a\\\\\"b") == "\"a\\\\\\\\\\\"b\"");
    CHECK(quoteArgument("C:\\no\\space") == "C:\\no\\space");

    const QStringList paths{"C:\\My Files\\a.txt", "C:\\b.txt"};
    CHECK(expandArguments("{path}", paths, 0) == "\"C:\\My Files\\a.txt\"");
    CHECK(expandArguments("\"{path}\"", paths, 0) == "\"C:\\My Files\\a.txt\"");
    CHECK(expandArguments("-o {dir} {name}", paths, 0) == "-o \"C:\\My Files\" a.txt");
    CHECK(expandArguments("{paths}", paths, 0) == "\"C:\\My Files\\a.txt\" C:\\b.txt");
    CHECK(expandArguments("{unknown} {path}", paths, 1) == "{unknown} C:\\b.txt");
    // A name trying to break out of its argument stays one argument.
    const QStringList evil{"C:\\x\\a\" & calc & \".txt"};
    const QString e = expandArguments("{name}", evil, 0);
    int argc = 0;
    LPWSTR *argv = CommandLineToArgvW(reinterpret_cast<LPCWSTR>(QString("prog.exe " + e).utf16()), &argc);
    CHECK(argc == 2);
    if (argc == 2)
        CHECK(QString::fromWCharArray(argv[1]) == "a\" & calc & \".txt");
    LocalFree(argv);

    CustomAction per{"open", "C:\\Program Files\\tool\\t.exe", "--file {path}", true, {}};
    const auto inv = buildInvocations(per, paths);
    CHECK(inv.size() == 2);
    CHECK(inv[0].commandLine == "\"C:\\Program Files\\tool\\t.exe\" --file \"C:\\My Files\\a.txt\"");
    CHECK(inv[0].workingDir == "C:\\My Files");
    CustomAction once{"all", "t.exe", "{paths}", false, {}};
    CHECK(buildInvocations(once, paths).size() == 1);

    QTemporaryDir tmp;
    ActionStore s(tmp.filePath("actions.json"));
    s.actions.push_back(per);
    CHECK(s.save());
    ActionStore r(tmp.filePath("actions.json"));
    CHECK(r.load() && r.actions.size() == 1 && r.actions[0].program == per.program && r.actions[0].perItem);
}

void testShelf()
{
    QTemporaryDir tmp;
    const QString a = tmp.filePath("one.txt"), b = tmp.filePath("two.txt");
    writeFile(a, "1");
    writeFile(b, "2");
    {
        Shelf s(tmp.filePath("shelf.json"));
        CHECK(s.load());
        CHECK(s.add({a, b, a}) == 2);
        CHECK(s.save());
    }
    QFile::remove(b);
    Shelf s(tmp.filePath("shelf.json"));
    CHECK(s.load());
    CHECK(s.entries().size() == 2);
    int missing = 0;
    for (const auto &e : s.entries())
        missing += e.missing;
    CHECK(missing == 1);
    CHECK(s.presentPaths().size() == 1);
    s.removeMissing();
    CHECK(s.entries().size() == 1);
}

} // namespace

int main(int argc, char **argv)
{
    QCoreApplication app(argc, argv);
    testDuplicates();
    testCompareSync();
    testActions();
    testShelf();
    std::printf(g_failures ? "%d failure(s)\n" : "all collections tests passed\n", g_failures);
    return g_failures ? 1 : 0;
}
