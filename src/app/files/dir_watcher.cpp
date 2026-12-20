// SPDX-License-Identifier: GPL-3.0-or-later
#include "dir_watcher.h"

#include <windows.h>

#include <atomic>
#include <thread>

namespace sexton::files {

namespace {

// The largest buffer ReadDirectoryChangesW accepts for a network share.
constexpr DWORD kBufferSize = 64 * 1024;
constexpr DWORD kFilter = FILE_NOTIFY_CHANGE_FILE_NAME | FILE_NOTIFY_CHANGE_DIR_NAME | FILE_NOTIFY_CHANGE_ATTRIBUTES
    | FILE_NOTIFY_CHANGE_SIZE | FILE_NOTIFY_CHANGE_LAST_WRITE | FILE_NOTIFY_CHANGE_CREATION;

}  // namespace

struct DirWatcher::State {
    std::wstring path;
    Sink sink;
    HANDLE stop = nullptr;
    std::atomic_bool stopping{false};

    ~State()
    {
        if (stop) {
            CloseHandle(stop);
        }
    }

    void deliver(std::vector<Change>&& changes)
    {
        if (!changes.empty() && !stopping.load()) {
            sink(std::move(changes));
        }
    }

    void run()
    {
        HANDLE dir = CreateFileW(path.c_str(), FILE_LIST_DIRECTORY,
                                 FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING,
                                 FILE_FLAG_BACKUP_SEMANTICS | FILE_FLAG_OVERLAPPED, nullptr);
        if (dir == INVALID_HANDLE_VALUE) {
            deliver({{Change::Gone, {}}});
            return;
        }
        HANDLE event = CreateEventW(nullptr, TRUE, FALSE, nullptr);
        // DWORD-aligned, as the API requires.
        std::vector<DWORD> buffer(kBufferSize / sizeof(DWORD));
        while (!stopping.load()) {
            OVERLAPPED ov{};
            ov.hEvent = event;
            if (!ReadDirectoryChangesW(dir, buffer.data(), kBufferSize, FALSE, kFilter, nullptr, &ov, nullptr)) {
                deliver({{Change::Gone, {}}});
                break;
            }
            HANDLE waits[2] = {event, stop};
            const DWORD w = WaitForMultipleObjects(2, waits, FALSE, INFINITE);
            DWORD bytes = 0;
            if (w != WAIT_OBJECT_0) {
                CancelIoEx(dir, &ov);
                GetOverlappedResult(dir, &ov, &bytes, TRUE);
                break;
            }
            if (!GetOverlappedResult(dir, &ov, &bytes, FALSE)) {
                const DWORD err = GetLastError();
                if (err == ERROR_NOTIFY_ENUM_DIR) {
                    deliver({{Change::Overflow, {}}});
                    continue;
                }
                // ACCESS_DENIED here is the directory being deleted under us;
                // a share going away reports its own network error.
                deliver({{Change::Gone, {}}});
                break;
            }
            if (bytes == 0) {
                deliver({{Change::Overflow, {}}});
                continue;
            }
            std::vector<Change> changes;
            const auto* base = reinterpret_cast<const BYTE*>(buffer.data());
            DWORD offset = 0;
            for (;;) {
                const auto* info = reinterpret_cast<const FILE_NOTIFY_INFORMATION*>(base + offset);
                Change c{Change::Modified, QString::fromWCharArray(info->FileName,
                                                                   static_cast<qsizetype>(info->FileNameLength / sizeof(wchar_t)))};
                switch (info->Action) {
                case FILE_ACTION_ADDED:
                    c.kind = Change::Added;
                    break;
                case FILE_ACTION_REMOVED:
                    c.kind = Change::Removed;
                    break;
                case FILE_ACTION_RENAMED_OLD_NAME:
                    c.kind = Change::RenamedFrom;
                    break;
                case FILE_ACTION_RENAMED_NEW_NAME:
                    c.kind = Change::RenamedTo;
                    break;
                default:
                    c.kind = Change::Modified;
                    break;
                }
                changes.push_back(std::move(c));
                if (info->NextEntryOffset == 0 || offset + info->NextEntryOffset >= bytes) {
                    break;
                }
                offset += info->NextEntryOffset;
            }
            deliver(std::move(changes));
        }
        CloseHandle(event);
        CloseHandle(dir);
    }
};

DirWatcher::DirWatcher(const QString& path, Sink sink) : state_(std::make_shared<State>())
{
    state_->path = path.toStdWString();
    state_->sink = std::move(sink);
    state_->stop = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    std::thread([state = state_]() { state->run(); }).detach();
}

DirWatcher::~DirWatcher()
{
    state_->stopping.store(true);
    SetEvent(state_->stop);
}

}  // namespace sexton::files
