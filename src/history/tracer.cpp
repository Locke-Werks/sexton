// SPDX-License-Identifier: GPL-3.0-or-later
#include "sexton/history.h"

#include <windows.h>
#include <evntcons.h>
#include <evntrace.h>
#include <tdh.h>
#include <tlhelp32.h>

#include <atomic>
#include <cstdio>
#include <cstring>
#include <mutex>
#include <shared_mutex>
#include <thread>
#include <unordered_map>

// Session lifecycle (properties buffer, orphan stop-and-retry, OpenTrace before the
// consumer thread, stop ordering) is adapted from Ring0 src/core/etw_sampler.cpp. Ring0
// uses the NT Kernel Logger; this uses a private named session on the manifest
// providers instead, so it can coexist with Ring0 and any other kernel logger user.

namespace sexton::history {
namespace {

constexpr wchar_t kSessionName[] = L"Sexton-History";

// Microsoft-Windows-Kernel-File
constexpr GUID kKernelFile = {0xEDD08927, 0x9CC4, 0x4E65, {0xB9, 0x70, 0xC2, 0x56, 0x0F, 0xB5, 0xC2, 0x89}};
// Microsoft-Windows-Kernel-Process
constexpr GUID kKernelProcess = {0x22FB2CD6, 0x0E7B, 0x422B, {0xA0, 0xC7, 0x2F, 0xAD, 0x1F, 0xD0, 0xE7, 0x16}};

// Kernel-File keywords.
constexpr ULONGLONG kKwFileName = 0x10, kKwFileIo = 0x20, kKwCreate = 0x80, kKwWrite = 0x200,
                    kKwDeletePath = 0x400, kKwRenamePath = 0x800, kKwCreateNewFile = 0x1000;
constexpr ULONGLONG kKwProcess = 0x10;

// Kernel-File event ids.
enum : USHORT {
    kNameCreate = 10, kNameDelete = 11, kCreate = 12, kClose = 14, kWrite = 16,
    kDeletePath = 26, kRenamePath = 27, kCreateNewFile = 30,
};
// Kernel-Process event ids.
enum : USHORT { kProcessStart = 1 };

constexpr ULONG kPropsBytes = sizeof(EVENT_TRACE_PROPERTIES) + sizeof(kSessionName) + 16;

struct PropsBuf {
    alignas(EVENT_TRACE_PROPERTIES) BYTE bytes[kPropsBytes];
    EVENT_TRACE_PROPERTIES* get() { return reinterpret_cast<EVENT_TRACE_PROPERTIES*>(bytes); }
};

void fillProps(PropsBuf& buf) {
    std::memset(buf.bytes, 0, sizeof buf.bytes);
    auto* p = buf.get();
    p->Wnode.BufferSize = kPropsBytes;
    p->Wnode.ClientContext = 2; // system time, so EventHeader.TimeStamp is a FILETIME
    p->Wnode.Flags = WNODE_FLAG_TRACED_GUID;
    p->LogFileMode = EVENT_TRACE_REAL_TIME_MODE;
    p->FlushTimer = 1;
    p->BufferSize = 256; // KB; file I/O is bursty
    p->MinimumBuffers = 16;
    p->MaximumBuffers = 128;
    p->LoggerNameOffset = sizeof(EVENT_TRACE_PROPERTIES);
}

std::uint64_t ft64(const FILETIME& f) { return (std::uint64_t(f.dwHighDateTime) << 32) | f.dwLowDateTime; }

// TDH resolves fields by name so we do not depend on per-build payload layouts.
bool propBytes(PEVENT_RECORD ev, const wchar_t* name, std::vector<BYTE>& out) {
    PROPERTY_DATA_DESCRIPTOR d{};
    d.PropertyName = reinterpret_cast<ULONGLONG>(name);
    d.ArrayIndex = ULONG_MAX;
    ULONG size = 0;
    if (TdhGetPropertySize(ev, 0, nullptr, 1, &d, &size) != ERROR_SUCCESS || size == 0) return false;
    out.resize(size);
    return TdhGetProperty(ev, 0, nullptr, 1, &d, size, out.data()) == ERROR_SUCCESS;
}

bool propU64(PEVENT_RECORD ev, const wchar_t* name, std::uint64_t& v) {
    std::vector<BYTE> b;
    if (!propBytes(ev, name, b)) return false;
    v = 0;
    std::memcpy(&v, b.data(), std::min<std::size_t>(b.size(), 8));
    return true;
}

std::wstring propStr(PEVENT_RECORD ev, const wchar_t* name) {
    std::vector<BYTE> b;
    if (!propBytes(ev, name, b) || b.size() < 2) return {};
    std::wstring s(reinterpret_cast<const wchar_t*>(b.data()), b.size() / 2);
    while (!s.empty() && s.back() == 0) s.pop_back();
    return s;
}

// \Device\HarddiskVolume3\x -> C:\x
class DeviceMap {
public:
    std::wstring toDos(const std::wstring& nt) {
        if (nt.size() >= 2 && nt[1] == L':') return nt;
        {
            std::shared_lock lock(mu_);
            if (auto r = lookup(nt); !r.empty()) return r;
        }
        refresh();
        std::shared_lock lock(mu_);
        auto r = lookup(nt);
        return r.empty() ? nt : r;
    }

    void refresh() {
        std::vector<std::pair<std::wstring, std::wstring>> m;
        wchar_t target[1024];
        for (wchar_t l = L'A'; l <= L'Z'; ++l) {
            const wchar_t drive[3] = {l, L':', 0};
            if (QueryDosDeviceW(drive, target, 1024)) m.emplace_back(target, drive);
        }
        std::unique_lock lock(mu_);
        map_ = std::move(m);
    }

private:
    std::wstring lookup(const std::wstring& nt) const {
        for (const auto& [dev, drive] : map_)
            if (nt.size() > dev.size() && nt[dev.size()] == L'\\' &&
                CompareStringOrdinal(nt.data(), int(dev.size()), dev.data(), int(dev.size()), TRUE) == CSTR_EQUAL)
                return drive + nt.substr(dev.size());
        return {};
    }
    mutable std::shared_mutex mu_;
    std::vector<std::pair<std::wstring, std::wstring>> map_;
};

struct ProcInfo {
    std::wstring image;
    std::uint64_t start = 0;
};

} // namespace

struct Tracer::Impl {
    Store& store;
    TRACEHANDLE session = 0;
    TRACEHANDLE consumer = 0;
    std::jthread thread;
    std::atomic<std::uint64_t> events{0};
    Sink sink = nullptr;
    void* sinkCtx = nullptr;
    DWORD selfPid = GetCurrentProcessId();
    std::wstring storeRootLower;

    DeviceMap devices;
    // Only the consumer thread touches these, apart from the initial snapshot.
    std::unordered_map<std::uint64_t, std::wstring> byFileObject, byFileKey;
    std::unordered_map<std::uint32_t, ProcInfo> procs;
    // (pid, path) -> last recorded modify, to collapse a burst of writes into one row.
    std::unordered_map<std::wstring, std::uint64_t> lastModify;

    explicit Impl(Store& s) : store(s) {
        storeRootLower = s.root();
        CharLowerBuffW(storeRootLower.data(), DWORD(storeRootLower.size()));
    }

    static ProcInfo queryProcess(DWORD pid) {
        ProcInfo info;
        HANDLE h = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid);
        if (!h) return info;
        wchar_t buf[MAX_PATH * 4];
        DWORD n = DWORD(std::size(buf));
        if (QueryFullProcessImageNameW(h, 0, buf, &n)) info.image.assign(buf, n);
        FILETIME c, e, k, u;
        if (GetProcessTimes(h, &c, &e, &k, &u)) info.start = ft64(c);
        CloseHandle(h);
        return info;
    }

    void snapshotProcesses() {
        HANDLE s = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
        if (s == INVALID_HANDLE_VALUE) return;
        PROCESSENTRY32W pe{sizeof pe};
        for (BOOL ok = Process32FirstW(s, &pe); ok; ok = Process32NextW(s, &pe)) {
            auto info = queryProcess(pe.th32ProcessID);
            if (info.image.empty()) info.image = pe.szExeFile;
            procs[pe.th32ProcessID] = std::move(info);
        }
        CloseHandle(s);
    }

    const ProcInfo& proc(std::uint32_t pid) {
        auto it = procs.find(pid);
        if (it != procs.end()) return it->second;
        return procs[pid] = queryProcess(pid);
    }

    bool ignored(const std::wstring& path) const {
        if (path.empty() || path.size() < 3 || path[1] != L':') return true; // pipes, volumes, unmapped devices
        if (path.size() >= storeRootLower.size()) {
            std::wstring head = path.substr(0, storeRootLower.size());
            CharLowerBuffW(head.data(), DWORD(head.size()));
            if (head == storeRootLower) return true; // our own log writes would feed back
        }
        return false;
    }

    void record(Op op, PEVENT_RECORD ev, std::wstring path, std::wstring newPath = {}) {
        const std::uint32_t pid = ev->EventHeader.ProcessId;
        if (pid == selfPid || ignored(path)) return;
        const std::uint64_t t = std::uint64_t(ev->EventHeader.TimeStamp.QuadPart);
        if (op == Op::Modify) {
            std::wstring key = std::to_wstring(pid) + L"|" + path;
            auto& last = lastModify[key];
            if (last && t - last < 2 * 10'000'000ull) return;
            last = t;
            if (lastModify.size() > 65536) lastModify.clear();
        }
        const auto& p = proc(pid);
        Change c{op, pid, p.start, t, p.image, std::move(path), std::move(newPath)};
        store.append(c);
        if (sink) sink(c, sinkCtx);
    }

    void onFile(PEVENT_RECORD ev) {
        const USHORT id = ev->EventHeader.EventDescriptor.Id;
        std::uint64_t fo = 0, key = 0;
        switch (id) {
        case kNameCreate:
            if (propU64(ev, L"FileKey", key)) byFileKey[key] = devices.toDos(propStr(ev, L"FileName"));
            break;
        case kNameDelete:
            if (propU64(ev, L"FileKey", key)) byFileKey.erase(key);
            break;
        case kCreate:
            if (propU64(ev, L"FileObject", fo)) byFileObject[fo] = devices.toDos(propStr(ev, L"FileName"));
            break;
        case kClose:
            if (propU64(ev, L"FileObject", fo)) byFileObject.erase(fo);
            break;
        case kCreateNewFile:
            record(Op::Create, ev, devices.toDos(propStr(ev, L"FileName")));
            break;
        case kWrite: {
            std::wstring path;
            if (propU64(ev, L"FileObject", fo))
                if (auto it = byFileObject.find(fo); it != byFileObject.end()) path = it->second;
            if (path.empty() && propU64(ev, L"FileKey", key))
                if (auto it = byFileKey.find(key); it != byFileKey.end()) path = it->second;
            if (!path.empty()) record(Op::Modify, ev, std::move(path));
            break;
        }
        case kDeletePath:
            record(Op::Delete, ev, devices.toDos(propStr(ev, L"FilePath")));
            break;
        case kRenamePath: {
            // FilePath is the rename target (verified on 26300); the source name is
            // whatever the FileObject was opened as. Repoint the handle so later
            // writes and the delete land on the new name.
            std::wstring newPath = devices.toDos(propStr(ev, L"FilePath"));
            std::wstring oldPath;
            if (propU64(ev, L"FileObject", fo))
                if (auto it = byFileObject.find(fo); it != byFileObject.end()) {
                    oldPath = it->second;
                    it->second = newPath;
                }
            if (oldPath.empty()) record(Op::Rename, ev, std::move(newPath));
            else record(Op::Rename, ev, std::move(oldPath), std::move(newPath));
            break;
        }
        default:
            break;
        }
    }


    void onProcess(PEVENT_RECORD ev) {
        if (ev->EventHeader.EventDescriptor.Id != kProcessStart) return;
        std::uint64_t pid = 0, created = 0;
        if (!propU64(ev, L"ProcessID", pid)) return;
        propU64(ev, L"CreateTime", created);
        ProcInfo info{devices.toDos(propStr(ev, L"ImageName")), created};
        procs[std::uint32_t(pid)] = std::move(info);
    }

    static VOID WINAPI onEvent(PEVENT_RECORD ev) {
        auto* self = static_cast<Impl*>(ev->UserContext);
        if (!self) return;
        self->events.fetch_add(1, std::memory_order_relaxed);
        try {
            if (IsEqualGUID(ev->EventHeader.ProviderId, kKernelFile)) self->onFile(ev);
            else if (IsEqualGUID(ev->EventHeader.ProviderId, kKernelProcess)) self->onProcess(ev);
        } catch (...) {
            // A failed allocation drops one event; the consumer must keep running.
        }
    }
};

Tracer::Tracer(Store& store) : d_(std::make_unique<Impl>(store)) {}
Tracer::~Tracer() { stop(); }

bool Tracer::running() const noexcept { return d_->session != 0; }
std::uint64_t Tracer::eventsSeen() const noexcept { return d_->events.load(); }
void Tracer::setSink(Sink sink, void* ctx) { d_->sink = sink; d_->sinkCtx = ctx; }

bool Tracer::start(std::wstring* error) {
    if (d_->session) return true;
    const auto fail = [&](const wchar_t* what, ULONG code) {
        if (error) *error = std::wstring(what) + L" failed: " + std::to_wstring(code);
        stop();
        return false;
    };

    d_->devices.refresh();
    d_->snapshotProcesses();

    PropsBuf buf;
    fillProps(buf);
    TRACEHANDLE h = 0;
    ULONG r = StartTraceW(&h, kSessionName, buf.get());
    if (r == ERROR_ALREADY_EXISTS) {
        // An orphan from a crashed host: stop it and take the name back.
        fillProps(buf);
        ControlTraceW(0, kSessionName, buf.get(), EVENT_TRACE_CONTROL_STOP);
        fillProps(buf);
        r = StartTraceW(&h, kSessionName, buf.get());
    }
    if (r != ERROR_SUCCESS) return fail(L"StartTrace", r);
    d_->session = h;

    const ULONGLONG fileKw = kKwFileName | kKwFileIo | kKwCreate | kKwWrite | kKwDeletePath |
                             kKwRenamePath | kKwCreateNewFile;
    r = EnableTraceEx2(h, &kKernelFile, EVENT_CONTROL_CODE_ENABLE_PROVIDER, TRACE_LEVEL_VERBOSE, fileKw, 0, 0, nullptr);
    if (r != ERROR_SUCCESS) return fail(L"EnableTraceEx2(Kernel-File)", r);
    r = EnableTraceEx2(h, &kKernelProcess, EVENT_CONTROL_CODE_ENABLE_PROVIDER, TRACE_LEVEL_VERBOSE, kKwProcess, 0, 0, nullptr);
    if (r != ERROR_SUCCESS) return fail(L"EnableTraceEx2(Kernel-Process)", r);

    EVENT_TRACE_LOGFILEW lf{};
    lf.LoggerName = const_cast<LPWSTR>(kSessionName);
    lf.ProcessTraceMode = PROCESS_TRACE_MODE_REAL_TIME | PROCESS_TRACE_MODE_EVENT_RECORD;
    lf.EventRecordCallback = &Impl::onEvent;
    lf.Context = d_.get();
    // Opened here rather than on the consumer thread so stop() always has a handle to
    // close, which is what unblocks ProcessTrace.
    d_->consumer = OpenTraceW(&lf);
    if (d_->consumer == INVALID_PROCESSTRACE_HANDLE) {
        d_->consumer = 0;
        return fail(L"OpenTrace", GetLastError());
    }
    TRACEHANDLE c = d_->consumer;
    d_->thread = std::jthread([c] {
        TRACEHANDLE local = c;
        ProcessTrace(&local, 1, nullptr, nullptr);
    });
    return true;
}

void Tracer::stop() {
    if (d_->session) {
        PropsBuf buf;
        fillProps(buf);
        ControlTraceW(d_->session, kSessionName, buf.get(), EVENT_TRACE_CONTROL_STOP);
        d_->session = 0;
    }
    if (d_->consumer) {
        CloseTrace(d_->consumer);
        d_->consumer = 0;
    }
    if (d_->thread.joinable()) d_->thread.join();
}

} // namespace sexton::history
