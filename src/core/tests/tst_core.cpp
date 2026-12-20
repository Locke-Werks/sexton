// SPDX-License-Identifier: GPL-3.0-or-later
// Phase 5 check: plan, then commit, against a real fixture tree.
//
//   tst_core <sexton_lockholder.exe> <sexton-elevate.exe>
//
// Prints every finding and step, then PASS/FAIL per check. Exit 0 when all
// pass, 1 otherwise. Touches only a temp directory it creates and removes,
// plus one round trip through the real Recycle Bin (restored by undo).
#include "crt_quiet.h"

#include "sexton/core.h"

#include <QCoreApplication>
#include <QDir>
#include <QFile>
#include <QRandomGenerator>
#include <QTemporaryDir>

#include <windows.h>

#include <winternl.h>
#include <shellapi.h>
#include <cfapi.h>

#include <algorithm>
#include <cstdio>
#include <thread>

using namespace sexton::core;

namespace {

int g_failures = 0;

void Check(bool ok, const QString& what)
{
    std::printf("%s  %s\n", ok ? "PASS" : "FAIL", qPrintable(what));
    std::fflush(stdout);
    if (!ok) {
        ++g_failures;
    }
}

QString N(const QString& p)
{
    return cleanPath(p);
}

void Write(const QString& path, const QByteArray& data)
{
    QFile f(path);
    if (!f.open(QIODevice::WriteOnly)) {
        return;
    }
    f.write(data);
}

const wchar_t* W(const QString& s)
{
    return reinterpret_cast<const wchar_t*>(s.utf16());
}

// Stands in for the Recycle Bin (except for files named for the real one)
// and can declare one folder a volume with no bin.
struct TestFs : FileSystem {
    QString bin;
    QString realName = QStringLiteral("plain.txt");
    QString noBinRoot;
    QString fakeBinRoot;
    QString mockCloud;  // a plain file presented as a dehydrated placeholder
    int counter = 0;

    ItemInfo stat(const QString& p) override
    {
        ItemInfo i = FileSystem::stat(p);
        if (!mockCloud.isEmpty() && N(p).compare(mockCloud, Qt::CaseInsensitive) == 0) {
            i.attributes |= FILE_ATTRIBUTE_RECALL_ON_DATA_ACCESS;
        }
        return i;
    }
    QString cloudProvider(const QString& p) override
    {
        if (!mockCloud.isEmpty() && N(p).compare(mockCloud, Qt::CaseInsensitive) == 0) {
            return QStringLiteral("SextonTest");
        }
        return FileSystem::cloudProvider(p);
    }
    RecycleSupport recycleSupport(const QString& p, qint64 b) override
    {
        if (!noBinRoot.isEmpty() && isUnder(p, noBinRoot)) {
            return RecycleSupport::NoBin;
        }
        // The stand-in bin serves the fixture whatever the volume's setting.
        if (!fakeBinRoot.isEmpty() && isUnder(p, fakeBinRoot)) {
            return RecycleSupport::Yes;
        }
        return FileSystem::recycleSupport(p, b);
    }
    QString trashRoot(const QString& p) override
    {
        if (!noBinRoot.isEmpty() && isUnder(p, noBinRoot)) {
            return noBinRoot;
        }
        return FileSystem::trashRoot(p);
    }
    bool recycle(const QString& p, QString* stored, QString* error) override
    {
        if (QFileInfo(p).fileName() == realName) {
            return FileSystem::recycle(p, stored, error);
        }
        const QString to = bin + QStringLiteral("\\%1_").arg(++counter) + QFileInfo(p).fileName();
        if (!MoveFileExW(W(N(p)), W(to), 0)) {
            if (error) {
                *error = QStringLiteral("test bin move failed %1").arg(GetLastError());
            }
            return false;
        }
        *stored = to;
        return true;
    }
    bool unrecycle(const QString& stored, const QString& original, QString* error) override
    {
        if (isUnder(stored, bin)) {
            return MoveFileExW(W(stored), W(original), 0) || (error && (*error = QStringLiteral("unrecycle")).size() < 0);
        }
        return FileSystem::unrecycle(stored, original, error);
    }
};

QString KindName(FindingKind k)
{
    switch (k) {
    case FindingKind::NameCollision: return QStringLiteral("collision");
    case FindingKind::Locked: return QStringLiteral("locked");
    case FindingKind::LinkOutside: return QStringLiteral("link-outside");
    case FindingKind::CloudOnly: return QStringLiteral("cloud-only");
    case FindingKind::CannotRecycle: return QStringLiteral("cannot-recycle");
    case FindingKind::Permanent: return QStringLiteral("permanent");
    }
    return {};
}

QStringList FindingLines(const Plan& plan, const QString& base)
{
    QStringList out;
    for (const auto& f : plan.findings) {
        out << KindName(f.kind) + u'|' + QString(f.path).replace(base, QStringLiteral("T")) + u'|'
                + QString(f.detail).replace(base, QStringLiteral("T"));
    }
    out.sort();
    return out;
}

QStringList StepLines(const ExecResult& r, const QString& base, const QString& realDir = {})
{
    QStringList out;
    for (const auto& s : r.steps) {
        const char* st = s.status == StepStatus::Done ? "done" : s.status == StepStatus::Skipped ? "skipped" : "failed";
        out << QString::fromLatin1(st) + u'|' + s.how + u'|' + (realDir.isEmpty() ? QString(s.path) : QString(s.path).replace(realDir, QStringLiteral("R"))).replace(base, QStringLiteral("T"));
        if (s.status == StepStatus::Failed) {
            std::printf("      failure detail: %s\n", qPrintable(s.detail));
        }
    }
    out.sort();
    return out;
}

void PrintList(const char* title, const QStringList& l)
{
    std::printf("  %s:\n", title);
    for (const auto& s : l) {
        std::printf("    %s\n", qPrintable(s));
    }
}

bool CompareLists(const QStringList& got, const QStringList& want, const QString& what)
{
    const bool ok = got == want;
    if (!ok) {
        PrintList("expected", want);
        PrintList("got", got);
    }
    Check(ok, what);
    return ok;
}

// A real CfAPI placeholder: register `root` as a sync root and create one
// dehydrated file in it. No provider connects, so nothing can hydrate it.
bool MakeCloudPlaceholder(const QString& root, const QString& name, QString* why)
{
    CF_SYNC_REGISTRATION reg{};
    reg.StructSize = sizeof(reg);
    reg.ProviderName = L"SextonTest";
    reg.ProviderVersion = L"1.0";
    static const char kIdentity[] = "sexton-test";
    reg.SyncRootIdentity = kIdentity;
    reg.SyncRootIdentityLength = sizeof(kIdentity);
    reg.ProviderId = {0x6d1e2b3a, 0x5c4f, 0x4e1a, {0x9b, 0x77, 0x12, 0x34, 0x56, 0x78, 0x9a, 0xbc}};
    CF_SYNC_POLICIES pol{};
    pol.StructSize = sizeof(pol);
    pol.Hydration.Primary = CF_HYDRATION_POLICY_FULL;
    pol.Population.Primary = CF_POPULATION_POLICY_ALWAYS_FULL;
    pol.InSync = CF_INSYNC_POLICY_NONE;
    pol.HardLink = CF_HARDLINK_POLICY_NONE;
    HRESULT hr = CfRegisterSyncRoot(W(root), &reg, &pol, CF_REGISTER_FLAG_NONE);
    if (FAILED(hr)) {
        *why = QStringLiteral("CfRegisterSyncRoot 0x%1").arg(quint32(hr), 8, 16, QLatin1Char('0'));
        return false;
    }
    const std::wstring wname = name.toStdWString();
    static const char kFileId[] = "remote-1";
    CF_PLACEHOLDER_CREATE_INFO info{};
    info.RelativeFileName = wname.c_str();
    info.FsMetadata.FileSize.QuadPart = 4096;
    FILETIME now;
    GetSystemTimeAsFileTime(&now);
    LARGE_INTEGER t;
    t.LowPart = now.dwLowDateTime;
    t.HighPart = static_cast<LONG>(now.dwHighDateTime);
    info.FsMetadata.BasicInfo.CreationTime = t;
    info.FsMetadata.BasicInfo.LastWriteTime = t;
    info.FsMetadata.BasicInfo.LastAccessTime = t;
    info.FsMetadata.BasicInfo.ChangeTime = t;
    info.FsMetadata.BasicInfo.FileAttributes = FILE_ATTRIBUTE_NORMAL;
    info.FileIdentity = kFileId;
    info.FileIdentityLength = sizeof(kFileId);
    info.Flags = CF_PLACEHOLDER_CREATE_FLAG_MARK_IN_SYNC;
    DWORD done = 0;
    hr = CfCreatePlaceholders(W(root), &info, 1, CF_CREATE_FLAG_NONE, &done);
    if (FAILED(hr) || FAILED(info.Result)) {
        *why = QStringLiteral("CfCreatePlaceholders 0x%1").arg(quint32(FAILED(hr) ? hr : info.Result), 8, 16, QLatin1Char('0'));
        CfUnregisterSyncRoot(W(root));
        return false;
    }
    return true;
}

struct Holder {
    PROCESS_INFORMATION pi{};
    HANDLE stdinWrite = nullptr;

    bool start(const QString& exe, const QString& file)
    {
        SECURITY_ATTRIBUTES sa{sizeof(sa), nullptr, TRUE};
        HANDLE in_r = nullptr, out_r = nullptr, out_w = nullptr;
        CreatePipe(&in_r, &stdinWrite, &sa, 0);
        SetHandleInformation(stdinWrite, HANDLE_FLAG_INHERIT, 0);
        CreatePipe(&out_r, &out_w, &sa, 0);
        SetHandleInformation(out_r, HANDLE_FLAG_INHERIT, 0);
        STARTUPINFOW si{};
        si.cb = sizeof(si);
        si.dwFlags = STARTF_USESTDHANDLES;
        si.hStdInput = in_r;
        si.hStdOutput = out_w;
        si.hStdError = out_w;
        std::wstring cmd = L"\"" + QDir::toNativeSeparators(exe).toStdWString() + L"\" \"" + file.toStdWString() + L"\"";
        const BOOL ok = CreateProcessW(nullptr, cmd.data(), nullptr, nullptr, TRUE, CREATE_NO_WINDOW, nullptr, nullptr,
                                       &si, &pi);
        CloseHandle(in_r);
        CloseHandle(out_w);
        char buf[16] = {};
        DWORD got = 0;
        const bool ready = ok && ReadFile(out_r, buf, 5, &got, nullptr) && got == 5;
        CloseHandle(out_r);
        return ready;
    }
    void stop()
    {
        if (stdinWrite) {
            CloseHandle(stdinWrite);
            stdinWrite = nullptr;
        }
        if (pi.hProcess) {
            WaitForSingleObject(pi.hProcess, 5000);
            CloseHandle(pi.hProcess);
            CloseHandle(pi.hThread);
            pi = {};
        }
    }
};

// ------------------------------------------------------------------ delete

void TestDeletePlan(const QString& base, const QString& lockholder)
{
    std::printf("\n== delete plan over a fixture tree ==\n");
    const QString sel = base + QStringLiteral("\\sel");
    const QString out = base + QStringLiteral("\\outside");
    QDir().mkpath(sel + QStringLiteral("\\a\\b"));
    QDir().mkpath(sel + QStringLiteral("\\cloud"));
    QDir().mkpath(out + QStringLiteral("\\dir"));
    QDir().mkpath(base + QStringLiteral("\\bin"));
    Write(out + QStringLiteral("\\dir\\x.txt"), "outside dir content");
    Write(out + QStringLiteral("\\target.txt"), "outside file content");
    Write(sel + QStringLiteral("\\a\\b\\c.txt"), "nested");
    Write(sel + QStringLiteral("\\a\\ro.txt"), "read only");
    SetFileAttributesW(W(sel + QStringLiteral("\\a\\ro.txt")), FILE_ATTRIBUTE_READONLY);
    // The one real recycle needs a volume whose Recycle Bin is on; on this
    // machine C: may have it switched off, so look for one.
    QString realDir;
    for (wchar_t d = L'C'; d <= L'Z' && realDir.isEmpty(); ++d) {
        const QString root = QString(QChar(d)) + QStringLiteral(":\\");
        if (GetDriveTypeW(W(root)) == DRIVE_FIXED) {
            std::printf("  volume %s: recycle support %d\n", qPrintable(root),
                        int(FileSystem::real().recycleSupport(root + QStringLiteral("x"), 1)));
        }
        if (GetDriveTypeW(W(root)) == DRIVE_FIXED
            && FileSystem::real().recycleSupport(root + QStringLiteral("x"), 1) == RecycleSupport::Yes) {
            realDir = root + QStringLiteral("sexton-tst-core-%1").arg(GetCurrentProcessId());
        }
    }
    if (isUnder(realDir, base.left(3)) || realDir.isEmpty()) {
        realDir = base + QStringLiteral("\\realvol");
    }
    QDir().mkpath(realDir);
    const QString plain = N(realDir + QStringLiteral("\\plain.txt"));
    Write(plain, "goes to the real recycle bin");
    const bool realBin = FileSystem::real().recycleSupport(plain, 1) == RecycleSupport::Yes;
    std::printf("  real recycle on: %s (%s)\n", qPrintable(realDir), realBin ? "recycle bin on" : "NO volume with a recycle bin; real recycle skipped");

    // Junction via mklink (what users make), symlink via the API.
    const QString jn = sel + QStringLiteral("\\a\\b\\jn");
    std::wstring cmd = L"cmd.exe /c mklink /J \"" + jn.toStdWString() + L"\" \"" + (out + QStringLiteral("\\dir")).toStdWString() + L"\" >nul";
    _wsystem(cmd.c_str());
    Check(FileSystem::real().stat(jn).link == LinkKind::Junction, QStringLiteral("fixture: junction created"));
    const QString sl = sel + QStringLiteral("\\link.txt");
    const bool have_symlink = CreateSymbolicLinkW(W(sl), W(out + QStringLiteral("\\target.txt")),
                                                  SYMBOLIC_LINK_FLAG_ALLOW_UNPRIVILEGED_CREATE);
    Check(have_symlink, QStringLiteral("fixture: file symlink created"));

    const QString locked = sel + QStringLiteral("\\a\\locked.bin");
    Holder holder;
    Check(holder.start(lockholder, locked), QStringLiteral("fixture: locked file held by sexton_lockholder.exe"));

    TestFs fs;
    fs.bin = base + QStringLiteral("\\bin");
    fs.fakeBinRoot = base;
    if (!realBin) {
        fs.realName = QStringLiteral("<none>");
    }
    const QString cloud_dir = sel + QStringLiteral("\\cloud");
    const QString remote = cloud_dir + QStringLiteral("\\remote.docx");
    QString why;
    const bool cfapi = MakeCloudPlaceholder(cloud_dir, QStringLiteral("remote.docx"), &why);
    if (cfapi) {
        const DWORD a = GetFileAttributesW(W(remote));
        std::printf("  cloud: real CfAPI placeholder, attributes 0x%08lx\n", a);
        Check(FileSystem::real().stat(remote).cloudOnly(), QStringLiteral("fixture: placeholder reads as cloud-only"));
    } else {
        std::printf("  cloud: CfAPI unavailable (%s); using the injectable fs mock\n", qPrintable(why));
        Write(remote, "mock placeholder");
        fs.mockCloud = N(remote);
    }

    const QStringList selection = {sel + QStringLiteral("\\a"), sl, cloud_dir, plain};
    Plan plan = buildPlan(OpKind::Recycle, selection, {}, fs);
    const QStringList findings = FindingLines(plan, base);
    PrintList("findings", findings);
    QStringList want_findings = {
        QStringLiteral("cloud-only|T\\sel\\cloud\\remote.docx|SextonTest"),
        QStringLiteral("link-outside|T\\sel\\a\\b\\jn|T\\outside\\dir"),
        QStringLiteral("link-outside|T\\sel\\link.txt|T\\outside\\target.txt"),
        QStringLiteral("locked|T\\sel\\a\\locked.bin|sexton_lockholder.exe"),
    };
    want_findings.sort();
    CompareLists(findings, want_findings, QStringLiteral("plan findings match exactly"));
    Check(plan.needsReview(), QStringLiteral("plan with findings needs review"));
    Check(plan.reversible(), QStringLiteral("recycle plan is reversible"));
    std::printf("  heading: %s | accept: %s\n", qPrintable(plan.heading()), qPrintable(plan.acceptLabel()));
    Check(plan.acceptLabel() == u"move 4 items to the recycle bin", QStringLiteral("accept button says the result"));

    ExecResult r = execute(plan, fs);
    const QStringList steps = StepLines(r, base, N(realDir));
    PrintList("steps", steps);
    QStringList want_steps = {
        QStringLiteral("done|recycled|T\\sel\\a\\b"),
        QStringLiteral("done|recycled|T\\sel\\a\\ro.txt"),
        QStringLiteral("skipped|locked|T\\sel\\a\\locked.bin"),
        QStringLiteral("skipped|kept|T\\sel\\a"),
        QStringLiteral("done|recycled|T\\sel\\link.txt"),
        QStringLiteral("skipped|cloud|T\\sel\\cloud\\remote.docx"),
        QStringLiteral("skipped|kept|T\\sel\\cloud"),
        QStringLiteral("done|recycled|R\\plain.txt"),
    };
    want_steps.sort();
    CompareLists(steps, want_steps, QStringLiteral("execution matches the plan exactly"));

    Check(QFile::exists(out + QStringLiteral("\\dir\\x.txt")),
          QStringLiteral("junction target outside untouched"));
    {
        QFile f(out + QStringLiteral("\\target.txt"));
        Check(f.open(QIODevice::ReadOnly) && f.readAll() == "outside file content",
              QStringLiteral("symlink target outside untouched"));
        QFile g(out + QStringLiteral("\\dir\\x.txt"));
        Check(g.open(QIODevice::ReadOnly) && g.readAll() == "outside dir content",
              QStringLiteral("junction target contents untouched"));
    }
    Check(QFile::exists(locked), QStringLiteral("locked file left in place"));
    Check(QFileInfo::exists(remote), QStringLiteral("cloud item left in place"));
    if (cfapi) {
        Check(FileSystem::real().stat(remote).cloudOnly(), QStringLiteral("cloud item not hydrated (still RECALL_ON_DATA_ACCESS)"));
    }
    QString real_stored;
    for (const auto& u : r.undo.entries) {
        if (u.original.endsWith(QLatin1String("plain.txt"))) {
            real_stored = u.stored;
        }
    }
    std::printf("  real recycle bin path: %s\n", qPrintable(real_stored));
    if (realBin) {
        Check(real_stored.contains(QLatin1String("$Recycle.Bin"), Qt::CaseInsensitive) && QFile::exists(real_stored),
              QStringLiteral("plain.txt is in the real Recycle Bin"));
    }
    // The junction went to the bin as a link, still pointing outside.
    bool jn_ok = false;
    for (const auto& u : r.undo.entries) {
        if (u.original.endsWith(QLatin1String("\\b"))) {
            const ItemInfo i = FileSystem::real().stat(u.stored + QStringLiteral("\\jn"));
            jn_ok = i.link == LinkKind::Junction && i.linkTarget.compare(N(out + QStringLiteral("\\dir")), Qt::CaseInsensitive) == 0;
        }
    }
    Check(jn_ok, QStringLiteral("recycled junction is still a link to the outside target"));

    QStringList errors;
    Check(undo(r.undo, fs, &errors) && errors.isEmpty(), QStringLiteral("undo restores every recycled item ") + errors.join(u';'));
    Check(QFile::exists(plain) && QFile::exists(sel + QStringLiteral("\\a\\ro.txt"))
              && QFile::exists(sel + QStringLiteral("\\a\\b\\c.txt"))
              && FileSystem::real().stat(jn).link == LinkKind::Junction
              && FileSystem::real().stat(sl).link == LinkKind::Symlink,
          QStringLiteral("undo round trip: tree is back as it was"));
    Check(!QFile::exists(real_stored), QStringLiteral("undo took plain.txt back out of the real Recycle Bin"));
    QFile::remove(plain);
    if (!isUnder(realDir, base)) {
        QDir().rmdir(realDir);
    }

    // End the holder without the helper (same user, same elevation).
    const auto holders = findLockHolders({locked});
    Check(holders.size() == 1 && endProcess(holders.front()) == EndResult::Ended, QStringLiteral("endProcess ends the holder"));
    Check(waitForRelease(locked, nullptr, 100, 5000), QStringLiteral("waitForRelease sees the file released"));
    holder.stop();
    if (cfapi) {
        CfUnregisterSyncRoot(W(cloud_dir));
    }
}

// --------------------------------------------------------------- .sexton-trash

void TestSextonTrash(const QString& base)
{
    std::printf("\n== .sexton-trash on a volume without a recycle bin ==\n");
    const QString vol = base + QStringLiteral("\\nobin");
    QDir().mkpath(vol + QStringLiteral("\\f"));
    Write(vol + QStringLiteral("\\a.txt"), "a");
    Write(vol + QStringLiteral("\\f\\g.txt"), "g");
    TestFs fs;
    fs.bin = base + QStringLiteral("\\bin");
    fs.noBinRoot = N(vol);
    Plan plan = buildPlan(OpKind::Recycle, {vol + QStringLiteral("\\a.txt"), vol + QStringLiteral("\\f")}, {}, fs);
    const QStringList findings = FindingLines(plan, base);
    PrintList("findings", findings);
    QStringList want = {QStringLiteral("cannot-recycle|T\\nobin\\a.txt|T\\nobin has no recycle bin"),
                        QStringLiteral("cannot-recycle|T\\nobin\\f|T\\nobin has no recycle bin")};
    CompareLists(findings, want, QStringLiteral("no-bin findings match exactly"));
    Check(plan.reversible() && plan.findings.front().choice == Choice::SextonTrash && !plan.findings.front().loss(),
          QStringLiteral("default is .sexton-trash, reversible, not red"));
    ExecResult r = execute(plan, fs);
    const QStringList steps = StepLines(r, base);
    PrintList("steps", steps);
    CompareLists(steps, {QStringLiteral("done|trashed|T\\nobin\\a.txt"), QStringLiteral("done|trashed|T\\nobin\\f")},
                 QStringLiteral("both went to .sexton-trash"));
    const auto entries = trash::list(vol);
    bool sidecars = entries.size() == 2;
    for (const auto& e : entries) {
        std::printf("  trash entry: %s <- %s\n", qPrintable(QString(e.stored).replace(base, "T")),
                    qPrintable(QString(e.original).replace(base, "T")));
        sidecars = sidecars && QFile::exists(e.stored) && e.original.startsWith(N(vol));
    }
    Check(sidecars, QStringLiteral("sidecars record each original path"));
    Check(!QFile::exists(vol + QStringLiteral("\\a.txt")), QStringLiteral("a.txt gone from its folder"));
    QStringList errors;
    Check(undo(r.undo, fs, &errors), QStringLiteral("undo from .sexton-trash ") + errors.join(u';'));
    Check(QFile::exists(vol + QStringLiteral("\\a.txt")) && QFile::exists(vol + QStringLiteral("\\f\\g.txt"))
              && trash::list(vol).empty(),
          QStringLiteral("undo round trip: both back, trash empty"));
}

// ------------------------------------------------------------- copy + queue

void TestCopy(const QString& base)
{
    std::printf("\n== copy with verification, pause and resume ==\n");
    const QString src = base + QStringLiteral("\\copysrc");
    const QString dst = base + QStringLiteral("\\copydst");
    QDir().mkpath(src);
    QDir().mkpath(dst);
    QByteArray data(48 << 20, Qt::Uninitialized);
    QRandomGenerator(7).fillRange(reinterpret_cast<quint32*>(data.data()), data.size() / 4);
    Write(src + QStringLiteral("\\big.bin"), data);
    TestFs fs;
    fs.bin = base + QStringLiteral("\\bin");

    Plan plan = buildPlan(OpKind::Copy, {src + QStringLiteral("\\big.bin")}, dst, fs);
    plan.sha256 = true;
    Check(!plan.needsReview(), QStringLiteral("copy with no findings runs without asking"));
    Control ctl;
    ctl.paused = true;
    qint64 seen = 0;
    ctl.progress = [&](const Progress& p) { seen = p.doneBytes; };
    ExecResult r;
    std::thread t([&] { r = execute(plan, fs, &ctl); });
    std::this_thread::sleep_for(std::chrono::milliseconds(400));
    const qint64 while_paused = seen;
    ctl.paused = false;
    t.join();
    Check(while_paused == 0, QStringLiteral("paused copy wrote nothing"));
    Check(r.ok() && seen == data.size(), QStringLiteral("resumed copy finished all bytes"));
    Check(hashFile(dst + QStringLiteral("\\big.bin"), HashKind::Blake3) == hashBytes(data, HashKind::Blake3),
          QStringLiteral("blake3 of copy matches source"));

    Plan again = buildPlan(OpKind::Copy, {src + QStringLiteral("\\big.bin")}, dst, fs);
    CompareLists(FindingLines(again, base), {QStringLiteral("collision|T\\copysrc\\big.bin|T\\copydst\\big.bin")},
                 QStringLiteral("second copy reports the name collision"));
    ExecResult r2 = execute(again, fs);
    Check(r2.ok() && QFile::exists(dst + QStringLiteral("\\big (2).bin")), QStringLiteral("keep both made big (2).bin"));
    Check(undo(r2.undo, fs), QStringLiteral("undo copy"));
    Check(!QFile::exists(dst + QStringLiteral("\\big (2).bin")) && QFile::exists(dst + QStringLiteral("\\big.bin")),
          QStringLiteral("undo copy removed only the new copy"));
}

void TestElevateArgs(const QString& helper)
{
    std::printf("\n== sexton-elevate argument validation ==\n");
    if (!QFile::exists(helper)) {
        std::printf("  helper not built; skipped\n");
        return;
    }
    const auto run = [&](const QString& args) -> long {
        std::wstring cmd = L"\"" + QDir::toNativeSeparators(helper).toStdWString() + L"\" " + args.toStdWString();
        STARTUPINFOW si{sizeof(si)};
        PROCESS_INFORMATION pi{};
        if (!CreateProcessW(nullptr, cmd.data(), nullptr, nullptr, FALSE, 0, nullptr, nullptr, &si, &pi)) {
            return -static_cast<long>(GetLastError());
        }
        WaitForSingleObject(pi.hProcess, 10000);
        DWORD code = 0;
        GetExitCodeProcess(pi.hProcess, &code);
        CloseHandle(pi.hProcess);
        CloseHandle(pi.hThread);
        return static_cast<long>(code);
    };
    const long probe = run(QStringLiteral("x"));
    if (probe == -ERROR_ELEVATION_REQUIRED) {
        std::printf("  not elevated: requireAdministrator blocks a direct start, as intended; skipped\n");
        return;
    }
    Check(probe == 2, QStringLiteral("unknown action rejected (2)"));
    Check(run(QStringLiteral("end-process 12x 5")) == 2, QStringLiteral("non-numeric pid rejected (2)"));
    Check(run(QStringLiteral("end-process 99999999999 5")) == 2, QStringLiteral("pid overflow rejected (2)"));
    Check(run(QStringLiteral("end-process 4 5")) == 4, QStringLiteral("System process refused (4)"));
    Check(run(QStringLiteral("end-process 123 456 789")) == 2, QStringLiteral("extra argument rejected (2)"));
    Check(run(QStringLiteral("end-process %1 1").arg(GetCurrentProcessId())) == 3,
          QStringLiteral("pid with wrong start time treated as not running (3)"));
}

}  // namespace

void TestRecycleDecision()
{
    std::printf("\n== recycle bin decision from BitBucket values ==\n");
    using O = std::optional<quint32>;
    auto d = [](O gn, O gm, O vn, O vm, qint64 bytes = 1) { return recycleDecision({gn, gm, vn, vm}, bytes); };
    Check(d({}, {}, {}, {}) == RecycleSupport::Yes, QStringLiteral("nothing set: bin on"));
    Check(d(1, {}, {}, {}) == RecycleSupport::NoBin, QStringLiteral("global NukeOnDelete=1: no bin"));
    Check(d({}, {}, 1, {}) == RecycleSupport::NoBin, QStringLiteral("volume NukeOnDelete=1: no bin"));
    Check(d(1, {}, 0, {}) == RecycleSupport::Yes, QStringLiteral("volume NukeOnDelete=0 overrides global 1"));
    Check(d(0, {}, 1, {}) == RecycleSupport::NoBin, QStringLiteral("volume NukeOnDelete=1 overrides global 0"));
    Check(d({}, 0, {}, {}) == RecycleSupport::NoBin, QStringLiteral("global MaxCapacity=0: no bin"));
    Check(d({}, {}, {}, 0) == RecycleSupport::NoBin, QStringLiteral("volume MaxCapacity=0: no bin"));
    Check(d({}, 0, {}, 100) == RecycleSupport::Yes, QStringLiteral("volume MaxCapacity overrides global 0"));
    Check(d({}, 100, {}, 0) == RecycleSupport::NoBin, QStringLiteral("volume MaxCapacity=0 overrides global 100"));
    Check(d({}, {}, {}, 1, 2 * 1024 * 1024) == RecycleSupport::TooBig, QStringLiteral("over MaxCapacity: too big"));

    // The live query on the system drive must agree with the real registry.
    wchar_t sys[MAX_PATH] = {};
    GetWindowsDirectoryW(sys, MAX_PATH);
    const QString drive = QString::fromWCharArray(sys).left(3);
    const BitBucketSettings live = readBitBucket(drive);
    const auto nuke = live.volumeNuke ? live.volumeNuke : live.globalNuke;
    if (nuke && *nuke == 1) {
        Check(FileSystem::real().recycleSupport(drive + QStringLiteral("x"), 1) == RecycleSupport::NoBin,
              drive + QStringLiteral(" has NukeOnDelete=1 and reports no recycle bin"));
    } else {
        std::printf("  SKIP live check: NukeOnDelete is not 1 on %s\n", qPrintable(drive));
    }
}

int main(int argc, char** argv)
{
    QCoreApplication app(argc, argv);
    if (argc < 2) {
        std::fprintf(stderr, "usage: tst_core <sexton_lockholder.exe> [sexton-elevate.exe]\n");
        return 2;
    }
    QTemporaryDir tmp;
    const QString base = N(tmp.path());
    std::printf("fixture root: %s (shown as T)\n", qPrintable(base));
    TestRecycleDecision();
    TestDeletePlan(base, QString::fromLocal8Bit(argv[1]));
    TestSextonTrash(base);
    TestCopy(base);
    if (argc > 2) {
        TestElevateArgs(QString::fromLocal8Bit(argv[2]));
    }
    // Clear read-only so QTemporaryDir can remove the tree.
    SetFileAttributesW(W(base + QStringLiteral("\\sel\\a\\ro.txt")), FILE_ATTRIBUTE_NORMAL);
    std::printf("\n%s: %d failure(s)\n", g_failures ? "FAILED" : "ALL PASSED", g_failures);
    return g_failures ? 1 : 0;
}
