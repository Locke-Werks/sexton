// SPDX-License-Identifier: GPL-3.0-or-later
#include "sexton/collections.h"

#include <QDir>

#include <windows.h>

#include <algorithm>
#include <map>

namespace sexton::collections {

namespace {

QDateTime fromFileTime(const FILETIME &ft)
{
    const qint64 ticks = (qint64(ft.dwHighDateTime) << 32) | ft.dwLowDateTime;
    // FILETIME counts 100 ns from 1601; Unix epoch is 11644473600 s later.
    return QDateTime::fromMSecsSinceEpoch(ticks / 10000 - 11644473600000LL, QTimeZone::UTC);
}

QString nativeJoin(const QString &root, const QString &rel)
{
    QString r = QDir::toNativeSeparators(root);
    while (r.endsWith(QLatin1Char('\\')))
        r.chop(1);
    return r + QLatin1Char('\\') + QDir::toNativeSeparators(rel);
}

int depth(const QString &rel) { return int(rel.count(QLatin1Char('/'))); }

bool under(const QString &rel, const QString &dir)
{
    return rel.size() > dir.size() && rel.startsWith(dir, Qt::CaseInsensitive) && rel.at(dir.size()) == QLatin1Char('/');
}

} // namespace

Listing listTree(const QString &root, const std::atomic_bool *cancel)
{
    Listing out;
    std::vector<QString> stack{QString()};
    const QString base = nativeJoin(root, QString()).chopped(1);
    while (!stack.empty()) {
        if (cancel && cancel->load())
            break;
        const QString rel = stack.back();
        stack.pop_back();
        const QString pattern = (rel.isEmpty() ? base : nativeJoin(base, rel)) + QStringLiteral("\\*");
        WIN32_FIND_DATAW fd;
        HANDLE h = FindFirstFileExW(reinterpret_cast<LPCWSTR>(pattern.utf16()), FindExInfoBasic, &fd,
                                    FindExSearchNameMatch, nullptr, FIND_FIRST_EX_LARGE_FETCH);
        if (h == INVALID_HANDLE_VALUE)
            continue;
        do {
            const QString name = QString::fromWCharArray(fd.cFileName);
            if (name == QLatin1String(".") || name == QLatin1String(".."))
                continue;
            const QString childRel = rel.isEmpty() ? name : rel + QLatin1Char('/') + name;
            ListingItem it;
            it.isDir = fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY;
            it.size = it.isDir ? 0 : (std::uint64_t(fd.nFileSizeHigh) << 32) | fd.nFileSizeLow;
            it.modified = fromFileTime(fd.ftLastWriteTime);
            out.emplace_back(childRel, it);
            if (it.isDir && !(fd.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT))
                stack.push_back(childRel);
        } while (FindNextFileW(h, &fd));
        FindClose(h);
    }
    return out;
}

std::vector<CompareEntry> compareListings(const Listing &left, const Listing &right,
                                          const CompareOptions &options,
                                          const std::function<bool(const QString &)> &hashEqual)
{
    // Case-insensitive keys: NTFS names differing only by case are the same file.
    std::map<QString, CompareEntry> merged;
    auto key = [](const QString &p) { return p.toCaseFolded(); };
    for (const auto &[rel, it] : left) {
        auto &e = merged[key(rel)];
        e.relPath = rel;
        e.left = it;
    }
    for (const auto &[rel, it] : right) {
        auto &e = merged[key(rel)];
        if (e.relPath.isEmpty())
            e.relPath = rel;
        e.right = it;
    }

    std::vector<CompareEntry> out;
    out.reserve(merged.size());
    for (auto &[k, e] : merged) {
        if (options.cancel && options.cancel->load())
            break;
        if (e.left && !e.right) {
            e.status = CompareStatus::LeftOnly;
            e.isDir = e.left->isDir;
        } else if (!e.left && e.right) {
            e.status = CompareStatus::RightOnly;
            e.isDir = e.right->isDir;
        } else if (e.left->isDir != e.right->isDir) {
            e.status = CompareStatus::Differ;  // a file on one side, a folder on the other
        } else if (e.left->isDir) {
            e.status = CompareStatus::Same;
            e.isDir = true;
        } else {
            const qint64 dt = e.left->modified.msecsTo(e.right->modified);
            if (dt < -options.timeToleranceMs)
                e.status = CompareStatus::LeftNewer;
            else if (dt > options.timeToleranceMs)
                e.status = CompareStatus::RightNewer;
            else if (e.left->size != e.right->size)
                e.status = CompareStatus::Differ;
            else if (options.hashContents && hashEqual && !hashEqual(e.relPath))
                e.status = CompareStatus::Differ;
            else
                e.status = CompareStatus::Same;
        }
        out.push_back(std::move(e));
    }
    std::sort(out.begin(), out.end(), [](const CompareEntry &a, const CompareEntry &b) {
        return a.relPath.compare(b.relPath, Qt::CaseInsensitive) < 0;
    });
    return out;
}

std::vector<CompareEntry> compareFolders(const QString &left, const QString &right, Hasher &hasher,
                                         const CompareOptions &options)
{
    const auto l = listTree(left, options.cancel);
    const auto r = listTree(right, options.cancel);
    return compareListings(l, r, options, [&](const QString &rel) {
        const auto a = hasher.full(nativeJoin(left, rel));
        const auto b = hasher.full(nativeJoin(right, rel));
        return a && b && *a == *b;
    });
}

SyncPlan planSync(const std::vector<CompareEntry> &entries, const QString &leftRoot,
                  const QString &rightRoot, SyncMode mode)
{
    SyncPlan plan;
    std::vector<SyncOperation> dirs, copies, deletes;
    std::vector<QString> deletedDirs;

    auto copyTo = [&](const CompareEntry &e, bool toRight) {
        const auto &src = toRight ? e.left : e.right;
        const auto &dst = toRight ? e.right : e.left;
        const QString from = nativeJoin(toRight ? leftRoot : rightRoot, e.relPath);
        const QString to = nativeJoin(toRight ? rightRoot : leftRoot, e.relPath);
        if (src->isDir) {
            dirs.push_back({SyncOperation::Kind::MakeDir, {}, to, e.relPath, true, false, 0});
            return;
        }
        copies.push_back({SyncOperation::Kind::Copy, from, to, e.relPath, false, dst.has_value(), src->size});
        plan.bytesToCopy += src->size;
    };
    auto removeRight = [&](const CompareEntry &e) {
        // One delete for a whole directory tree; its children are implied.
        for (const auto &d : deletedDirs)
            if (under(e.relPath, d))
                return;
        if (e.isDir)
            deletedDirs.push_back(e.relPath);
        deletes.push_back({SyncOperation::Kind::Delete, {}, nativeJoin(rightRoot, e.relPath), e.relPath, e.isDir, false, 0});
    };

    for (const auto &e : entries) {
        switch (e.status) {
        case CompareStatus::Same:
            break;
        case CompareStatus::LeftOnly:
            copyTo(e, true);
            break;
        case CompareStatus::RightOnly:
            if (mode == SyncMode::Mirror)
                removeRight(e);
            else if (mode == SyncMode::TwoWay)
                copyTo(e, false);
            break;
        case CompareStatus::LeftNewer:
            copyTo(e, true);
            break;
        case CompareStatus::RightNewer:
            if (mode == SyncMode::Mirror)
                copyTo(e, true);
            else if (mode == SyncMode::TwoWay)
                copyTo(e, false);
            break;
        case CompareStatus::Differ:
            if (mode == SyncMode::Mirror) {
                if (e.left->isDir != e.right->isDir) {
                    removeRight(CompareEntry{e.relPath, e.status, e.right->isDir, {}, e.right});
                    copyTo(CompareEntry{e.relPath, e.status, e.left->isDir, e.left, {}}, true);
                } else {
                    copyTo(e, true);
                }
            } else if (mode == SyncMode::TwoWay) {
                plan.conflicts.push_back({e.relPath, e});
            }
            // Update leaves equal-time differing files alone: neither is newer.
            break;
        }
    }

    // A deleted tree's descendants were listed before the tree itself only
    // when sorting put them first; drop any that slipped through.
    std::erase_if(deletes, [&](const SyncOperation &op) {
        return std::any_of(deletedDirs.begin(), deletedDirs.end(), [&](const QString &d) { return under(op.relPath, d); });
    });
    std::stable_sort(dirs.begin(), dirs.end(), [](const auto &a, const auto &b) { return depth(a.relPath) < depth(b.relPath); });
    std::stable_sort(deletes.begin(), deletes.end(), [](const auto &a, const auto &b) { return depth(a.relPath) > depth(b.relPath); });
    // Mirror replacing a folder with a file (or back) must delete first.
    std::vector<SyncOperation> typeSwaps;
    std::erase_if(deletes, [&](const SyncOperation &d) {
        const bool swap = std::any_of(copies.begin(), copies.end(), [&](const auto &c) { return c.relPath.compare(d.relPath, Qt::CaseInsensitive) == 0; })
                       || std::any_of(dirs.begin(), dirs.end(), [&](const auto &c) { return c.relPath.compare(d.relPath, Qt::CaseInsensitive) == 0; });
        if (swap)
            typeSwaps.push_back(d);
        return swap;
    });
    for (auto *v : {&typeSwaps, &dirs, &copies, &deletes})
        plan.operations.insert(plan.operations.end(), v->begin(), v->end());
    return plan;
}

} // namespace sexton::collections
