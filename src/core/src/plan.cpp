// SPDX-License-Identifier: GPL-3.0-or-later
#include "hash.h"
#include "sexton/core.h"
#include "win.h"

#include <QDir>
#include <QFileInfo>
#include <QLocale>

#include <chrono>
#include <set>
#include <thread>

#include <winioctl.h>

namespace sexton::core {

namespace {

QString Count(qsizetype n, const char* one, const char* many)
{
    return QLocale().toString(static_cast<qlonglong>(n)) + u' ' + QString::fromLatin1(n == 1 ? one : many);
}

QString Key(const QString& p)
{
    return cleanPath(p).toLower();
}

bool UnderAny(const QString& path, const QStringList& roots)
{
    for (const QString& r : roots) {
        if (isUnder(path, r)) {
            return true;
        }
    }
    return false;
}

struct Walker {
    FileSystem& fs;
    Plan& plan;
    QStringList roots;
    QStringList files;  // regular files, for the lock query

    void walk(const QString& path)
    {
        const ItemInfo info = fs.stat(path);
        if (!info.exists) {
            return;
        }
        if (info.link != LinkKind::None) {
            ++plan.files;
            // A link is acted on as itself; its target is never entered, so it
            // is only worth a word when the target is somewhere else.
            if (!info.linkTarget.isEmpty() && !UnderAny(info.linkTarget, roots)) {
                Finding f;
                f.kind = FindingKind::LinkOutside;
                f.path = path;
                f.detail = info.linkTarget;
                f.choices = {Choice::LinkOnly, Choice::Skip};
                f.choice = Choice::LinkOnly;
                plan.findings.push_back(f);
            }
            return;
        }
        if (info.isDir) {
            for (const QString& c : fs.list(path)) {
                walk(c);
            }
            return;
        }
        ++plan.files;
        plan.bytes += info.size;
        if (info.cloudOnly()) {
            Finding f;
            f.kind = FindingKind::CloudOnly;
            f.path = path;
            f.detail = fs.cloudProvider(path);
            if (f.detail.isEmpty()) {
                f.detail = QStringLiteral("the cloud");
            }
            const bool deleting = plan.op == OpKind::Recycle || plan.op == OpKind::DeletePermanently;
            f.choices = deleting ? std::vector<Choice>{Choice::Skip, Choice::Proceed}
                                 : std::vector<Choice>{Choice::Download, Choice::Skip};
            // Deleting a cloud file deletes it everywhere it syncs; copying one
            // means downloading it, which is what the user asked for.
            f.choice = deleting ? Choice::Skip : Choice::Download;
            plan.findings.push_back(f);
            return;  // never asked about locks: that would not hydrate, but nothing holds a placeholder
        }
        files << path;
    }

    void locks()
    {
        if (files.isEmpty() || fs.lockHolders(files).empty()) {
            return;
        }
        // Something holds one of them; find which, one file at a time.
        const bool deleting = plan.op == OpKind::Recycle || plan.op == OpKind::DeletePermanently;
        for (const QString& f : files) {
            auto holders = fs.lockHolders({f});
            if (holders.empty()) {
                continue;
            }
            Finding fd;
            fd.kind = FindingKind::Locked;
            fd.path = f;
            QStringList names;
            for (const auto& h : holders) {
                if (!names.contains(h.name)) {
                    names << h.name;
                }
            }
            fd.detail = names.join(QStringLiteral(", "));
            fd.holders = std::move(holders);
            fd.choices = {Choice::Wait, Choice::EndProcess, Choice::Skip};
            // A delete that silently waits on another program surprises; a
            // move or copy that waits is what the queue shows.
            fd.choice = deleting ? Choice::Skip : Choice::Wait;
            plan.findings.push_back(fd);
        }
    }
};

const Finding* FindingFor(const Plan& plan, const QString& path, FindingKind kind)
{
    const QString k = Key(path);
    for (const auto& f : plan.findings) {
        if (f.kind == kind && Key(f.path) == k) {
            return &f;
        }
    }
    return nullptr;
}

// Executes one plan. Paths a finding resolves to "skip" are left alone, and a
// folder holding one is opened up and its other contents handled one by one.
struct Executor {
    const Plan& plan;
    FileSystem& fs;
    Control* ctl;
    ExecResult result;
    Progress progress;
    std::set<QString> skip;       // keys of items left in place
    std::set<QString> blocked;    // keys of folders holding a skipped item
    std::chrono::steady_clock::time_point last_report{};

    bool cancelled() const { return ctl && ctl->cancel.load(); }

    void pausePoint()
    {
        while (ctl && ctl->paused.load() && !ctl->cancel.load()) {
            std::this_thread::sleep_for(std::chrono::milliseconds(50));
        }
    }

    void report(bool force = false)
    {
        if (!ctl || !ctl->progress) {
            return;
        }
        const auto now = std::chrono::steady_clock::now();
        if (force || now - last_report > std::chrono::milliseconds(100)) {
            last_report = now;
            ctl->progress(progress);
        }
    }

    void add(const QString& path, StepStatus status, const QString& how, const QString& detail = {})
    {
        result.steps.push_back({cleanPath(path), status, how, detail});
    }

    void markSkip(const QString& path)
    {
        skip.insert(Key(path));
        for (QString p = QFileInfo(cleanPath(path)).absolutePath(); !p.isEmpty();) {
            const QString k = Key(p);
            if (blocked.contains(k)) {
                break;
            }
            blocked.insert(k);
            const QString up = QFileInfo(p).absolutePath();
            if (Key(up) == k) {
                break;
            }
            p = up;
        }
    }

    // Before acting: settle every lock and decide what stays.
    bool prepare()
    {
        for (const auto& f : plan.findings) {
            switch (f.kind) {
            case FindingKind::Locked:
                if (f.choice == Choice::Skip) {
                    markSkip(f.path);
                } else if (f.choice == Choice::EndProcess) {
                    for (const auto& h : f.holders) {
                        endProcess(h);
                    }
                    if (!waitForRelease(f.path, [this] { return cancelled(); }, 100, 5000, fs)) {
                        markSkip(f.path);
                    }
                } else if (f.choice == Choice::Wait) {
                    if (ctl && ctl->waiting) {
                        ctl->waiting(f.detail);
                    }
                    const bool ok = waitForRelease(f.path, [this] { return cancelled(); }, 500, -1, fs);
                    if (ctl && ctl->waiting) {
                        ctl->waiting({});
                    }
                    if (!ok) {
                        return false;
                    }
                }
                break;
            case FindingKind::CloudOnly:
            case FindingKind::LinkOutside:
            case FindingKind::NameCollision:
            case FindingKind::CannotRecycle:
                if (f.choice == Choice::Skip) {
                    markSkip(f.path);
                }
                break;
            case FindingKind::Permanent:
                break;
            }
        }
        return true;
    }

    QString skipReason(const QString& path) const
    {
        if (const Finding* f = FindingFor(plan, path, FindingKind::Locked)) {
            return QStringLiteral("held by ") + f->detail;
        }
        if (const Finding* f = FindingFor(plan, path, FindingKind::CloudOnly)) {
            return QStringLiteral("only in ") + f->detail;
        }
        return QStringLiteral("chosen");
    }

    QString skipHow(const QString& path) const
    {
        if (FindingFor(plan, path, FindingKind::Locked)) {
            return QStringLiteral("locked");
        }
        if (FindingFor(plan, path, FindingKind::CloudOnly)) {
            return QStringLiteral("cloud");
        }
        return QStringLiteral("chosen");
    }

    // ---- delete ----

    void deleteItem(const QString& path, const QString& source)
    {
        if (cancelled()) {
            return;
        }
        pausePoint();
        const QString k = Key(path);
        if (skip.contains(k)) {
            add(path, StepStatus::Skipped, skipHow(path), skipReason(path));
            return;
        }
        const ItemInfo info = fs.stat(path);
        if (!info.exists) {
            add(path, StepStatus::Failed, QStringLiteral("missing"));
            return;
        }
        if (info.isDir && info.link == LinkKind::None && blocked.contains(k)) {
            for (const QString& c : fs.list(path)) {
                deleteItem(c, source);
            }
            add(path, StepStatus::Skipped, QStringLiteral("kept"), QStringLiteral("holds items left in place"));
            return;
        }
        progress.current = path;
        report();

        Choice how = plan.op == OpKind::DeletePermanently ? Choice::DeletePermanently : Choice::Proceed;
        if (const Finding* f = FindingFor(plan, source, FindingKind::CannotRecycle)) {
            how = f->choice;
        }
        QString error;
        QString stored;
        if (how == Choice::DeletePermanently) {
            if (fs.removePermanently(path, &error)) {
                add(path, StepStatus::Done, info.link != LinkKind::None ? QStringLiteral("link-removed")
                                                                          : QStringLiteral("deleted"));
            } else {
                add(path, StepStatus::Failed, QStringLiteral("deleted"), error);
            }
        } else if (how == Choice::SextonTrash) {
            if (trash::put(path, fs.trashRoot(path), &stored, &error)) {
                add(path, StepStatus::Done, QStringLiteral("trashed"));
                result.undo.entries.push_back({UndoEntry::SextonTrash, cleanPath(path), stored});
            } else {
                add(path, StepStatus::Failed, QStringLiteral("trashed"), error);
            }
        } else {
            if (fs.recycle(path, &stored, &error)) {
                add(path, StepStatus::Done, QStringLiteral("recycled"));
                result.undo.entries.push_back({UndoEntry::RecycleBin, cleanPath(path), stored});
            } else {
                add(path, StepStatus::Failed, QStringLiteral("recycled"), error);
            }
        }
        progress.doneFiles += 1;
        report();
    }

    // ---- copy / move ----

    bool copyFile(const QString& src, const QString& dst, qint64 size, QString* error)
    {
        HANDLE in = CreateFileW(Wide(src), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING,
                                FILE_FLAG_SEQUENTIAL_SCAN, nullptr);
        if (in == INVALID_HANDLE_VALUE) {
            return SetError(error, src, GetLastError());
        }
        HANDLE out = CreateFileW(Wide(dst), GENERIC_WRITE, 0, nullptr, CREATE_NEW, FILE_FLAG_SEQUENTIAL_SCAN, nullptr);
        if (out == INVALID_HANDLE_VALUE) {
            const DWORD code = GetLastError();
            CloseHandle(in);
            return SetError(error, dst, code);
        }
        if (size > 0) {
            LARGE_INTEGER li;
            li.QuadPart = size;
            SetFilePointerEx(out, li, nullptr, FILE_BEGIN);
            SetEndOfFile(out);
            li.QuadPart = 0;
            SetFilePointerEx(out, li, nullptr, FILE_BEGIN);
        }
        constexpr DWORD kChunk = 4 << 20;
        std::vector<char> buf(kChunk);
        Hasher h(plan.verify, plan.sha256);
        DWORD got = 0;
        bool ok = true;
        while (!cancelled()) {
            pausePoint();
            if (!ReadFile(in, buf.data(), kChunk, &got, nullptr)) {
                ok = SetError(error, src, GetLastError());
                break;
            }
            if (!got) {
                break;
            }
            h.update(buf.data(), got);
            DWORD put = 0;
            if (!WriteFile(out, buf.data(), got, &put, nullptr) || put != got) {
                ok = SetError(error, dst, GetLastError());
                break;
            }
            progress.doneBytes += got;
            report();
        }
        FILETIME c{}, a{}, w{};
        if (GetFileTime(in, &c, &a, &w)) {
            SetFileTime(out, &c, &a, &w);
        }
        FlushFileBuffers(out);
        CloseHandle(in);
        CloseHandle(out);
        if (cancelled()) {
            DeleteFileW(Wide(dst));
            if (error) {
                *error = QStringLiteral("cancelled");
            }
            return false;
        }
        if (!ok) {
            DeleteFileW(Wide(dst));
            return false;
        }
        SetFileAttributesW(Wide(dst), fs.stat(src).attributes & ~FILE_ATTRIBUTE_REPARSE_POINT);
        // Read back from the disk, not the cache, and compare.
        if (plan.verify && hashFile(dst, HashKind::Blake3, true) != h.blake3()) {
            if (error) {
                *error = dst + QStringLiteral(": blake3 differs after copying");
            }
            return false;
        }
        if (plan.sha256 && hashFile(dst, HashKind::Sha256, true) != h.sha256()) {
            if (error) {
                *error = dst + QStringLiteral(": sha-256 differs after copying");
            }
            return false;
        }
        return true;
    }

    bool copyLink(const QString& src, const ItemInfo& info, const QString& dst, QString* error)
    {
        if (info.link == LinkKind::Symlink) {
            const DWORD flags = (info.isDir ? SYMBOLIC_LINK_FLAG_DIRECTORY : 0)
                | SYMBOLIC_LINK_FLAG_ALLOW_UNPRIVILEGED_CREATE;
            return CreateSymbolicLinkW(Wide(dst), Wide(info.linkTarget), flags) || SetError(error, dst, GetLastError());
        }
        // Junction: an empty folder carrying the same mount point data.
        if (!CreateDirectoryW(Wide(dst), nullptr)) {
            return SetError(error, dst, GetLastError());
        }
        HANDLE sh = CreateFileW(Wide(src), FILE_READ_ATTRIBUTES, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr,
                                OPEN_EXISTING, FILE_FLAG_OPEN_REPARSE_POINT | FILE_FLAG_BACKUP_SEMANTICS, nullptr);
        HANDLE dh = CreateFileW(Wide(dst), GENERIC_WRITE, 0, nullptr, OPEN_EXISTING,
                                FILE_FLAG_OPEN_REPARSE_POINT | FILE_FLAG_BACKUP_SEMANTICS, nullptr);
        alignas(8) unsigned char buf[MAXIMUM_REPARSE_DATA_BUFFER_SIZE];
        DWORD got = 0;
        DWORD dummy = 0;
        const bool ok = sh != INVALID_HANDLE_VALUE && dh != INVALID_HANDLE_VALUE
            && DeviceIoControl(sh, FSCTL_GET_REPARSE_POINT, nullptr, 0, buf, sizeof(buf), &got, nullptr)
            && DeviceIoControl(dh, FSCTL_SET_REPARSE_POINT, buf, got, nullptr, 0, &dummy, nullptr);
        const DWORD code = GetLastError();
        if (sh != INVALID_HANDLE_VALUE) {
            CloseHandle(sh);
        }
        if (dh != INVALID_HANDLE_VALUE) {
            CloseHandle(dh);
        }
        if (!ok) {
            RemoveDirectoryW(Wide(dst));
            return SetError(error, dst, code);
        }
        return true;
    }

    // Copies `src` to `dst`. False if anything inside failed or was skipped,
    // so a move never removes a source that was not fully copied.
    bool copyTree(const QString& src, const QString& dst)
    {
        if (cancelled()) {
            return false;
        }
        pausePoint();
        if (skip.contains(Key(src))) {
            add(src, StepStatus::Skipped, skipHow(src), skipReason(src));
            return false;
        }
        const ItemInfo info = fs.stat(src);
        progress.current = src;
        QString error;
        if (info.link != LinkKind::None) {
            const bool ok = copyLink(src, info, dst, &error);
            ++progress.doneFiles;
            if (!ok) {
                add(src, StepStatus::Failed, QStringLiteral("copied"), error);
            }
            return ok;
        }
        if (info.isDir) {
            if (!CreateDirectoryW(Wide(dst), nullptr) && GetLastError() != ERROR_ALREADY_EXISTS) {
                add(src, StepStatus::Failed, QStringLiteral("copied"), dst);
                return false;
            }
            bool all = true;
            for (const QString& c : fs.list(src)) {
                all = copyTree(c, dst + u'\\' + QFileInfo(c).fileName()) && all;
            }
            return all;
        }
        const bool ok = copyFile(src, dst, info.size, &error);
        ++progress.doneFiles;
        report();
        if (!ok) {
            add(src, StepStatus::Failed, QStringLiteral("copied"), error);
        }
        return ok;
    }

    QString uniqueName(const QString& folder, const QString& name, bool is_folder)
    {
        const qsizetype dot = is_folder ? -1 : name.lastIndexOf(u'.');
        const QString stem = dot > 0 ? name.left(dot) : name;
        const QString ext = dot > 0 ? name.mid(dot) : QString();
        for (int n = 2; n < 10000; ++n) {
            const QString c = QStringLiteral("%1 (%2)%3").arg(stem).arg(n).arg(ext);
            if (!fs.stat(folder + u'\\' + c).exists) {
                return c;
            }
        }
        return name;
    }

    void transfer(const QString& source)
    {
        const bool move = plan.op == OpKind::Move;
        const QString dest_dir = cleanPath(plan.destination);
        const ItemInfo info = fs.stat(source);
        QString name = QFileInfo(source).fileName();
        QString dst = dest_dir + u'\\' + name;
        if (const Finding* f = FindingFor(plan, source, FindingKind::NameCollision)) {
            if (f->choice == Choice::Skip) {
                add(source, StepStatus::Skipped, QStringLiteral("chosen"), QStringLiteral("name taken"));
                return;
            }
            if (f->choice == Choice::KeepBoth) {
                dst = dest_dir + u'\\' + uniqueName(dest_dir, name, info.isDir);
            } else if (f->choice == Choice::Replace) {
                // The replaced item goes to the bin, so even replace undoes.
                QString stored;
                QString error;
                if (!fs.recycle(dst, &stored, &error)) {
                    add(source, StepStatus::Failed, QStringLiteral("replaced"), error);
                    return;
                }
                result.undo.entries.push_back({UndoEntry::RecycleBin, dst, stored});
            }
        }
        const bool whole = !blocked.contains(Key(source)) && !skip.contains(Key(source));
        if (move && whole && Key(fs.trashRoot(source)) == Key(fs.trashRoot(dest_dir))) {
            // Same volume: a rename, instant and link-preserving.
            if (MoveFileExW(Wide(source), Wide(dst), 0)) {
                add(source, StepStatus::Done, QStringLiteral("moved"));
                result.undo.entries.push_back({UndoEntry::MoveBack, cleanPath(source), dst});
            } else {
                QString error;
                SetError(&error, source, GetLastError());
                add(source, StepStatus::Failed, QStringLiteral("moved"), error);
            }
            return;
        }
        const bool all = copyTree(source, dst);
        if (fs.stat(dst).exists) {
            result.undo.entries.push_back({UndoEntry::RemoveCreated, cleanPath(source), dst});
        }
        if (!all) {
            if (!cancelled()) {
                add(source, StepStatus::Skipped, QStringLiteral("partial"), QStringLiteral("some items stayed behind"));
            }
            return;
        }
        if (move) {
            // Verified copy, so the source can go for good.
            QString error;
            if (fs.removePermanently(source, &error)) {
                result.undo.entries.back() = {UndoEntry::MoveBack, cleanPath(source), dst};
                add(source, StepStatus::Done, QStringLiteral("moved"));
            } else {
                add(source, StepStatus::Failed, QStringLiteral("moved"), error);
            }
        } else {
            add(source, StepStatus::Done, QStringLiteral("copied"));
        }
    }

    void run()
    {
        progress.totalBytes = plan.bytes;
        progress.totalFiles = plan.files;
        if (!prepare()) {
            result.cancelled = true;
            return;
        }
        const bool deleting = plan.op == OpKind::Recycle || plan.op == OpKind::DeletePermanently;
        for (const QString& s : plan.sources) {
            if (cancelled()) {
                break;
            }
            if (deleting) {
                deleteItem(cleanPath(s), cleanPath(s));
            } else {
                transfer(cleanPath(s));
            }
        }
        result.cancelled = cancelled();
        report(true);
        switch (plan.op) {
        case OpKind::Recycle:
            result.undo.text = QStringLiteral("undo delete");
            break;
        case OpKind::Copy:
            result.undo.text = QStringLiteral("undo copy");
            break;
        case OpKind::Move:
            result.undo.text = QStringLiteral("undo move");
            break;
        case OpKind::DeletePermanently:
            break;
        }
    }
};

}  // namespace

bool Finding::loss() const
{
    switch (kind) {
    case FindingKind::Locked:
    case FindingKind::Permanent:
        return true;
    case FindingKind::CannotRecycle:
        return choice == Choice::DeletePermanently;
    default:
        return false;
    }
}

int Plan::permanentCount() const
{
    if (op == OpKind::DeletePermanently) {
        return static_cast<int>(sources.size());
    }
    int n = 0;
    for (const auto& f : findings) {
        n += f.kind == FindingKind::CannotRecycle && f.choice == Choice::DeletePermanently;
    }
    return n;
}

bool Plan::reversible() const
{
    return permanentCount() == 0;
}

QString Plan::heading() const
{
    const QString dest = QDir::toNativeSeparators(destination);
    switch (op) {
    case OpKind::Recycle:
        return QStringLiteral("delete ") + Count(sources.size(), "item", "items");
    case OpKind::DeletePermanently:
        return QStringLiteral("delete ") + Count(sources.size(), "item", "items") + QStringLiteral(" permanently");
    case OpKind::Copy:
        return QStringLiteral("copy ") + Count(files, "file", "files") + QStringLiteral(" to ") + dest;
    case OpKind::Move:
        return QStringLiteral("move ") + Count(files, "file", "files") + QStringLiteral(" to ") + dest;
    }
    return {};
}

QString Plan::acceptLabel() const
{
    switch (op) {
    case OpKind::Recycle: {
        const int perm = permanentCount();
        if (perm) {
            return QStringLiteral("delete ") + Count(perm, "item", "items") + QStringLiteral(" permanently");
        }
        return QStringLiteral("move ") + Count(sources.size(), "item", "items") + QStringLiteral(" to the recycle bin");
    }
    case OpKind::DeletePermanently:
        return QStringLiteral("delete ") + Count(sources.size(), "item", "items") + QStringLiteral(" permanently");
    case OpKind::Copy:
        return files == 1 ? QStringLiteral("copy file") : QStringLiteral("copy files");
    case OpKind::Move:
        return files == 1 ? QStringLiteral("move file") : QStringLiteral("move files");
    }
    return {};
}

QString Plan::cancelLabel() const
{
    return reversible() ? QStringLiteral("cancel") : QStringLiteral("keep them");
}

bool ExecResult::ok() const
{
    if (cancelled) {
        return false;
    }
    for (const auto& s : steps) {
        if (s.status == StepStatus::Failed) {
            return false;
        }
    }
    return true;
}

Plan buildPlan(OpKind op, const QStringList& sources, const QString& destination, FileSystem& fs)
{
    Plan plan;
    plan.op = op;
    for (const QString& s : sources) {
        plan.sources << cleanPath(s);
    }
    plan.destination = destination.isEmpty() ? QString() : cleanPath(destination);

    Walker w{fs, plan, plan.sources, {}};
    for (const QString& s : plan.sources) {
        w.walk(s);
    }
    w.locks();

    if (op == OpKind::Recycle) {
        for (const QString& s : plan.sources) {
            const ItemInfo info = fs.stat(s);
            qint64 bytes = info.size;
            if (info.isDir && info.link == LinkKind::None) {
                Plan sub;
                Walker sw{fs, sub, {s}, {}};
                sw.walk(s);
                bytes = sub.bytes;
            }
            const RecycleSupport rs = fs.recycleSupport(s, bytes);
            if (rs == RecycleSupport::Yes) {
                continue;
            }
            Finding f;
            f.kind = FindingKind::CannotRecycle;
            f.path = s;
            const QString root = fs.trashRoot(s);
            f.detail = rs == RecycleSupport::NoBin ? root + QStringLiteral(" has no recycle bin")
                                                   : QStringLiteral("too big for the recycle bin");
            f.choices = {Choice::SextonTrash, Choice::DeletePermanently, Choice::Skip};
            f.choice = Choice::SextonTrash;
            plan.findings.push_back(f);
        }
    } else if (op == OpKind::DeletePermanently) {
        Finding f;
        f.kind = FindingKind::Permanent;
        f.detail = QStringLiteral("no copy is kept anywhere");
        f.choices = {Choice::Proceed};
        f.choice = Choice::Proceed;
        plan.findings.push_back(f);
    } else {
        for (const QString& s : plan.sources) {
            const QString dst = plan.destination + u'\\' + QFileInfo(s).fileName();
            if (Key(dst) == Key(s) && op == OpKind::Move) {
                continue;
            }
            if (fs.stat(dst).exists) {
                Finding f;
                f.kind = FindingKind::NameCollision;
                f.path = s;
                f.detail = dst;
                f.choices = {Choice::KeepBoth, Choice::Replace, Choice::Skip};
                f.choice = Choice::KeepBoth;
                plan.findings.push_back(f);
            }
        }
    }
    return plan;
}

ExecResult execute(const Plan& plan, FileSystem& fs, Control* control)
{
    Executor e{plan, fs, control, {}, {}, {}, {}};
    e.run();
    return std::move(e.result);
}

bool undo(const UndoRecord& record, FileSystem& fs, QStringList* errors)
{
    bool all = true;
    // Newest first, so a replace is undone after the copy that displaced it.
    for (auto it = record.entries.rbegin(); it != record.entries.rend(); ++it) {
        QString error;
        bool ok = false;
        switch (it->kind) {
        case UndoEntry::RecycleBin:
            ok = fs.unrecycle(it->stored, it->original, &error);
            break;
        case UndoEntry::SextonTrash:
            ok = trash::restore(it->stored, &error);
            break;
        case UndoEntry::RemoveCreated: {
            // Never destroys: what a copy made goes to the bin.
            QString stored;
            ok = fs.recycle(it->stored, &stored, &error);
            break;
        }
        case UndoEntry::MoveBack:
            ok = MoveFileExW(Wide(it->stored), Wide(it->original), MOVEFILE_COPY_ALLOWED)
                || SetError(&error, it->stored, GetLastError());
            break;
        }
        if (!ok) {
            all = false;
            if (errors) {
                *errors << error;
            }
        }
    }
    return all;
}

}  // namespace sexton::core
