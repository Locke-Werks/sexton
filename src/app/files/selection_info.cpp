// SPDX-License-Identifier: GPL-3.0-or-later
#include "selection_info.h"

#include "com_util.h"
#include "folder_item.h"
#include "gui_post.h"

#include <windows.h>

#include <memory>
#include <vector>

namespace sexton::files {

namespace {

constexpr ULONGLONG kProgressMs = 150;

int Tri(int set, int total)
{
    return set == 0 ? 0 : set == total ? 1 : 2;
}

}  // namespace

SelectionInfo::SelectionInfo(QObject* parent) : QObject(parent) {}

SelectionInfo::~SelectionInfo()
{
    cancel_.cancel();
}

void SelectionInfo::setPaths(const QStringList& paths)
{
    if (paths_ != paths) {
        paths_ = paths;
        Q_EMIT pathsChanged();
        refresh();
    }
}

void SelectionInfo::cancel()
{
    cancel_.cancel();
    ++generation_;
    if (running_) {
        running_ = false;
        Q_EMIT changed();
    }
}

SelectionInfo::Summary SelectionInfo::Measure(const QStringList& paths, const sexton::CancelToken& cancel,
                                              const std::function<void(const Summary&)>& progress)
{
    Summary s;
    int read_only = 0;
    int hidden = 0;
    int seen = 0;
    QString type;
    bool one_type = true;
    bool one_place = true;
    ULONGLONG last = GetTickCount64();
    std::vector<QString> pending;
    for (const QString& path : paths) {
        const std::wstring w = path.toStdWString();
        WIN32_FILE_ATTRIBUTE_DATA d{};
        if (!GetFileAttributesExW(w.c_str(), GetFileExInfoStandard, &d)) {
            continue;
        }
        ++seen;
        read_only += (d.dwFileAttributes & FILE_ATTRIBUTE_READONLY) ? 1 : 0;
        hidden += (d.dwFileAttributes & FILE_ATTRIBUTE_HIDDEN) ? 1 : 0;
        const bool dir = (d.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) != 0;
        const QString this_type =
            TypeInfoFor(dir ? QStringLiteral("folder") : [&] {
                const QString leaf = LeafName(path);
                const qsizetype dot = leaf.lastIndexOf(u'.');
                return dot > 0 ? leaf.mid(dot).toLower() : QString();
            }()).typeText;
        if (seen == 1) {
            type = this_type;
            s.location = ParentPath(path);
        } else {
            one_type = one_type && this_type == type;
            one_place = one_place && SameName(ParentPath(path), s.location);
        }
        if (dir) {
            ++s.folders;
            // A junction's contents are somewhere else; Explorer does not
            // count them either.
            if (!(d.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT)) {
                pending.push_back(path);
            }
        } else {
            ++s.files;
            s.bytes += static_cast<qint64>((static_cast<quint64>(d.nFileSizeHigh) << 32) | d.nFileSizeLow);
        }
    }
    s.typeText = one_type ? type : QString();
    if (!one_place) {
        s.location.clear();
    }
    s.readOnly = Tri(read_only, seen);
    s.hidden = Tri(hidden, seen);

    while (!pending.empty() && !cancel.cancelled()) {
        const QString dir = std::move(pending.back());
        pending.pop_back();
        const std::wstring pattern = JoinPath(dir, QStringLiteral("*")).toStdWString();
        WIN32_FIND_DATAW fd{};
        HANDLE find = FindFirstFileExW(pattern.c_str(), FindExInfoBasic, &fd, FindExSearchNameMatch, nullptr,
                                       FIND_FIRST_EX_LARGE_FETCH);
        if (find == INVALID_HANDLE_VALUE) {
            continue;
        }
        do {
            if (fd.cFileName[0] == L'.'
                && (fd.cFileName[1] == 0 || (fd.cFileName[1] == L'.' && fd.cFileName[2] == 0))) {
                continue;
            }
            if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) {
                ++s.folders;
                if (!(fd.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT)) {
                    pending.push_back(JoinPath(dir, QString::fromWCharArray(fd.cFileName)));
                }
            } else {
                ++s.files;
                s.bytes += static_cast<qint64>((static_cast<quint64>(fd.nFileSizeHigh) << 32) | fd.nFileSizeLow);
            }
        } while (!cancel.cancelled() && FindNextFileW(find, &fd));
        FindClose(find);
        if (progress && GetTickCount64() - last >= kProgressMs) {
            last = GetTickCount64();
            progress(s);
        }
    }
    return s;
}

QStringList SelectionInfo::ApplyAttributes(const QStringList& paths, int readOnly, int hidden)
{
    QStringList errors;
    for (const QString& path : paths) {
        const std::wstring w = path.toStdWString();
        const DWORD before = GetFileAttributesW(w.c_str());
        if (before == INVALID_FILE_ATTRIBUTES) {
            errors << QStringLiteral("%1: %2").arg(LeafName(path), ErrorText(HRESULT_FROM_WIN32(GetLastError())));
            continue;
        }
        DWORD after = before;
        if (readOnly == 0) {
            after &= ~static_cast<DWORD>(FILE_ATTRIBUTE_READONLY);
        } else if (readOnly == 1) {
            after |= FILE_ATTRIBUTE_READONLY;
        }
        if (hidden == 0) {
            after &= ~static_cast<DWORD>(FILE_ATTRIBUTE_HIDDEN);
        } else if (hidden == 1) {
            after |= FILE_ATTRIBUTE_HIDDEN;
        }
        if (after == before) {
            continue;
        }
        // SetFileAttributes takes only the settable bits.
        const DWORD settable = after
            & (FILE_ATTRIBUTE_READONLY | FILE_ATTRIBUTE_HIDDEN | FILE_ATTRIBUTE_SYSTEM | FILE_ATTRIBUTE_ARCHIVE
               | FILE_ATTRIBUTE_NOT_CONTENT_INDEXED | FILE_ATTRIBUTE_OFFLINE | FILE_ATTRIBUTE_TEMPORARY);
        if (!SetFileAttributesW(w.c_str(), settable ? settable : FILE_ATTRIBUTE_NORMAL)) {
            errors << QStringLiteral("%1: %2").arg(LeafName(path), ErrorText(HRESULT_FROM_WIN32(GetLastError())));
        }
    }
    return errors;
}

void SelectionInfo::refresh()
{
    cancel_.cancel();
    cancel_ = sexton::CancelToken();
    const quint64 generation = ++generation_;
    s_ = {};
    running_ = !paths_.isEmpty();
    Q_EMIT changed();
    if (paths_.isEmpty()) {
        return;
    }
    const QStringList paths = paths_;
    const sexton::CancelToken cancel = cancel_;
    const QPointer<QObject> guard(this);
    sexton::RunAsync(
        this,
        [paths, cancel, guard, generation]() {
            return Measure(paths, cancel, [guard, generation](const Summary& partial) {
                PostToGui(guard, [guard, generation, partial]() {
                    auto* self = static_cast<SelectionInfo*>(guard.data());
                    if (generation == self->generation_ && self->running_) {
                        self->s_ = partial;
                        Q_EMIT self->changed();
                    }
                });
            });
        },
        [this, generation](Summary s) {
            if (generation != generation_) {
                return;
            }
            s_ = std::move(s);
            running_ = false;
            Q_EMIT changed();
        });
}

void SelectionInfo::setAttributes(int readOnly, int hidden)
{
    const QStringList paths = paths_;
    sexton::RunAsync(
        this, [paths, readOnly, hidden]() { return ApplyAttributes(paths, readOnly, hidden); },
        [this](QStringList errors) {
            Q_EMIT attributesApplied(errors.isEmpty(), errors);
            refresh();
        });
}

}  // namespace sexton::files
