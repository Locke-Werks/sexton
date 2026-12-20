// SPDX-License-Identifier: GPL-3.0-or-later
#include "host.h"

#include <objbase.h>
#include <ole2.h>

namespace sexton::files::shellhost {

namespace {

constexpr UINT kMsgRequest = WM_APP + 1;     // lParam: Request*, owned by the receiver
constexpr UINT kMsgPipeClosed = WM_APP + 2;
constexpr int kImageThreads = 3;
// Sheets appear a moment after SHMultiFileProperties returns, so the helper
// does not take "no windows" at face value right after showing UI.
constexpr ULONGLONG kUiGraceMs = 5000;
constexpr wchar_t kWindowClass[] = L"SextonShellHostOwner";

struct EnumState {
    HWND owner;
    bool found = false;
};

BOOL CALLBACK FindOwnWindow(HWND hwnd, LPARAM lp)
{
    auto* state = reinterpret_cast<EnumState*>(lp);
    DWORD pid = 0;
    GetWindowThreadProcessId(hwnd, &pid);
    if (pid == GetCurrentProcessId() && hwnd != state->owner && IsWindowVisible(hwnd)) {
        state->found = true;
        return FALSE;
    }
    return TRUE;
}

}  // namespace

Host::Host(HANDLE pipe, HANDLE client_process) : pipe_(pipe), client_(client_process)
{
    stop_ = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    read_event_ = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    write_event_ = CreateEventW(nullptr, TRUE, FALSE, nullptr);
}

Host::~Host()
{
    stopWorkers();
    for (HANDLE h : {stop_, read_event_, write_event_}) {
        if (h) {
            CloseHandle(h);
        }
    }
}

LRESULT CALLBACK Host::WndProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp)
{
    auto* self = reinterpret_cast<Host*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
    if (msg == WM_NCCREATE) {
        const auto* cs = reinterpret_cast<const CREATESTRUCTW*>(lp);
        SetWindowLongPtrW(hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(cs->lpCreateParams));
    } else if (self && msg == kMsgRequest) {
        std::unique_ptr<Request> r(reinterpret_cast<Request*>(lp));
        self->handleOnMain(*r);
        return 0;
    }
    return DefWindowProcW(hwnd, msg, wp, lp);
}

bool Host::readExact(std::uint8_t* buffer, std::size_t size)
{
    std::size_t got = 0;
    while (got < size) {
        OVERLAPPED ov{};
        ov.hEvent = read_event_;
        DWORD bytes = 0;
        if (!ReadFile(pipe_, buffer + got, static_cast<DWORD>(size - got), nullptr, &ov)
            && GetLastError() != ERROR_IO_PENDING) {
            return false;
        }
        HANDLE waits[2] = {read_event_, stop_};
        if (WaitForMultipleObjects(2, waits, FALSE, INFINITE) != WAIT_OBJECT_0) {
            CancelIoEx(pipe_, &ov);
            GetOverlappedResult(pipe_, &ov, &bytes, TRUE);
            return false;
        }
        if (!GetOverlappedResult(pipe_, &ov, &bytes, FALSE) || bytes == 0) {
            return false;
        }
        got += bytes;
    }
    return true;
}

void Host::send(const std::vector<std::uint8_t>& frame)
{
    std::lock_guard lock(write_mutex_);
    OVERLAPPED ov{};
    ov.hEvent = write_event_;
    DWORD written = 0;
    if (!WriteFile(pipe_, frame.data(), static_cast<DWORD>(frame.size()), nullptr, &ov)
        && GetLastError() != ERROR_IO_PENDING) {
        return;
    }
    // A client that stops reading must not wedge the thread that writes to it.
    HANDLE waits[2] = {write_event_, stop_};
    if (WaitForMultipleObjects(2, waits, FALSE, INFINITE) != WAIT_OBJECT_0) {
        CancelIoEx(pipe_, &ov);
    }
    GetOverlappedResult(pipe_, &ov, &written, TRUE);
}

void Host::reply(const Request& r, HRESULT status, const wire::Writer* body)
{
    static const std::vector<std::uint8_t> kEmpty;
    send(wire::ReplyFrame(r.id, r.op, status, body ? body->data() : kEmpty));
}

void Host::readerLoop()
{
    std::uint8_t header[wire::kHeaderSize];
    for (;;) {
        if (!readExact(header, sizeof(header))) {
            break;
        }
        wire::Header h;
        // A malformed frame or a reply sent to the helper means the stream
        // can no longer be trusted to be in step: end the session.
        if (!wire::ParseHeader(header, sizeof(header), h) || (h.flags & wire::kReply)) {
            break;
        }
        auto r = std::make_unique<Request>();
        r->id = h.id;
        r->op = h.op;
        r->payload.resize(h.length - 8);
        if (!r->payload.empty() && !readExact(r->payload.data(), r->payload.size())) {
            break;
        }
        if (h.op == wire::Op::Hello) {
            wire::HelloReply hello;
            hello.pid = GetCurrentProcessId();
            wire::Writer w;
            hello.write(w);
            reply(*r, S_OK, &w);
        } else if (h.op == wire::Op::Image) {
            {
                std::lock_guard lock(queue_mutex_);
                images_.push_back(std::move(*r));
            }
            queue_cv_.notify_one();
        } else if (!PostMessageW(window_, kMsgRequest, 0, reinterpret_cast<LPARAM>(r.get()))) {
            reply(*r, HRESULT_FROM_WIN32(GetLastError()));
        } else {
            r.release();  // the window procedure owns it now
        }
    }
    PostMessageW(window_, kMsgPipeClosed, 0, 0);
}

void Host::imageLoop()
{
    const HRESULT com = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED | COINIT_DISABLE_OLE1DDE);
    for (;;) {
        Request r;
        {
            std::unique_lock lock(queue_mutex_);
            queue_cv_.wait(lock, [this] { return quitting_ || !images_.empty(); });
            if (quitting_) {
                break;
            }
            // Newest first: a view scrolling past a thousand files wants the
            // icons it is showing now, not the ones it asked for on the way.
            r = std::move(images_.back());
            images_.pop_back();
        }
        wire::ImageRequest request;
        wire::Reader reader(r.payload);
        if (!request.read(reader)) {
            reply(r, wire::kBadRequest);
            continue;
        }
        wire::Pixels pixels;
        const HRESULT hr = GetImage(request, pixels);
        if (FAILED(hr)) {
            reply(r, hr);
            continue;
        }
        wire::Writer w;
        wire::ImageReply{pixels}.write(w);
        reply(r, S_OK, &w);
    }
    if (SUCCEEDED(com)) {
        CoUninitialize();
    }
}

void Host::handleOnMain(Request& r)
{
    wire::Reader reader(r.payload);
    switch (r.op) {
    case wire::Op::Menu: {
        wire::MenuRequest request;
        if (!request.read(reader)) {
            reply(r, wire::kBadRequest);
            return;
        }
        wire::MenuReply out;
        const HRESULT hr = menus_->build(request, out);
        if (FAILED(hr)) {
            reply(r, hr);
            return;
        }
        wire::Writer w;
        out.write(w);
        reply(r, S_OK, &w);
        return;
    }
    case wire::Op::InvokeMenu: {
        wire::InvokeMenuRequest request;
        if (!request.read(reader)) {
            reply(r, wire::kBadRequest);
            return;
        }
        last_ui_ = GetTickCount64();
        reply(r, menus_->invoke(request));
        last_ui_ = GetTickCount64();
        return;
    }
    case wire::Op::ReleaseMenu: {
        std::uint64_t token = 0;
        if (!reader.u64(token) || !reader.atEnd()) {
            reply(r, wire::kBadRequest);
            return;
        }
        menus_->release(token);
        reply(r, S_OK);
        return;
    }
    case wire::Op::OpenWithList: {
        wire::PathsRequest request;
        if (!request.read(reader) || request.paths.size() != 1) {
            reply(r, wire::kBadRequest);
            return;
        }
        wire::OpenWithReply out;
        const HRESULT hr = menus_->openWithList(request.paths[0], out);
        if (FAILED(hr)) {
            reply(r, hr);
            return;
        }
        wire::Writer w;
        out.write(w);
        reply(r, S_OK, &w);
        return;
    }
    case wire::Op::OpenWithInvoke: {
        wire::OpenWithInvokeRequest request;
        if (!request.read(reader)) {
            reply(r, wire::kBadRequest);
            return;
        }
        last_ui_ = GetTickCount64();
        reply(r, menus_->openWithInvoke(request));
        return;
    }
    case wire::Op::OpenWithDialog: {
        wire::PathsRequest request;
        if (!request.read(reader) || request.paths.size() != 1) {
            reply(r, wire::kBadRequest);
            return;
        }
        // Modal for as long as the user looks at it: answer first so the
        // client is not left waiting on a person.
        reply(r, S_OK);
        last_ui_ = GetTickCount64();
        OpenWithDialog(window_, request.paths[0]);
        last_ui_ = GetTickCount64();
        return;
    }
    case wire::Op::Properties: {
        wire::PathsRequest request;
        if (!request.read(reader)) {
            reply(r, wire::kBadRequest);
            return;
        }
        last_ui_ = GetTickCount64();
        reply(r, ShowProperties(window_, request.paths));
        return;
    }
    case wire::Op::Execute: {
        wire::ExecuteRequest request;
        if (!request.read(reader)) {
            reply(r, wire::kBadRequest);
            return;
        }
        last_ui_ = GetTickCount64();
        reply(r, Execute(window_, request));
        return;
    }
    case wire::Op::DropInto: {
        wire::DropRequest request;
        if (!request.read(reader)) {
            reply(r, wire::kBadRequest);
            return;
        }
        last_ui_ = GetTickCount64();
        reply(r, DropInto(window_, request));
        return;
    }
    case wire::Op::InvokeVerb: {
        wire::VerbRequest request;
        if (!request.read(reader)) {
            reply(r, wire::kBadRequest);
            return;
        }
        last_ui_ = GetTickCount64();
        reply(r, InvokeVerb(window_, request));
        return;
    }
    case wire::Op::Hello:
    case wire::Op::Image:
        break;
    }
    reply(r, wire::kBadRequest);
}

bool Host::ownWindowsOpen() const
{
    EnumState state{window_};
    EnumWindows(FindOwnWindow, reinterpret_cast<LPARAM>(&state));
    return state.found;
}

void Host::stopWorkers()
{
    if (stop_) {
        SetEvent(stop_);
    }
    {
        std::lock_guard lock(queue_mutex_);
        quitting_ = true;
    }
    queue_cv_.notify_all();
    if (reader_.joinable()) {
        reader_.join();
    }
    for (auto& t : image_threads_) {
        if (t.joinable()) {
            t.join();
        }
    }
    image_threads_.clear();
}

int Host::run()
{
    // OLE, not plain COM, on the thread that runs menus and drops: drop
    // targets and the handlers they call expect OLE's drag and clipboard
    // support to be there.
    const HRESULT com = OleInitialize(nullptr);
    if (FAILED(com)) {
        return 10;
    }
    WNDCLASSEXW wc{};
    wc.cbSize = sizeof(wc);
    wc.lpfnWndProc = WndProc;
    wc.hInstance = GetModuleHandleW(nullptr);
    wc.lpszClassName = kWindowClass;
    RegisterClassExW(&wc);
    // A real (hidden) top-level window rather than a message-only one:
    // handlers parent their dialogs to it, and a dialog owned by a
    // message-only window can end up with no taskbar presence at all.
    window_ = CreateWindowExW(WS_EX_TOOLWINDOW, kWindowClass, L"Sexton shell host", WS_POPUP, 0, 0, 0, 0,
                              nullptr, nullptr, wc.hInstance, this);
    if (!window_) {
        OleUninitialize();
        return 11;
    }
    menus_ = std::make_unique<MenuStore>(window_);

    reader_ = std::thread([this] { readerLoop(); });
    for (int i = 0; i < kImageThreads; ++i) {
        image_threads_.emplace_back([this] { imageLoop(); });
    }

    bool connected = true;
    bool client_alive = true;
    bool quit = false;
    while (!quit) {
        const DWORD timeout = connected ? INFINITE : 500;
        const DWORD n = client_alive ? 1 : 0;
        const DWORD w = MsgWaitForMultipleObjectsEx(n, &client_, timeout, QS_ALLINPUT, MWMO_INPUTAVAILABLE);
        if (client_alive && w == WAIT_OBJECT_0) {
            // The client went without closing the pipe cleanly.
            client_alive = false;
            connected = false;
            SetEvent(stop_);
        }
        MSG msg;
        while (PeekMessageW(&msg, nullptr, 0, 0, PM_REMOVE)) {
            if (msg.message == WM_QUIT) {
                quit = true;
                break;
            }
            if (msg.message == kMsgPipeClosed && msg.hwnd == window_) {
                connected = false;
                SetEvent(stop_);
                continue;
            }
            TranslateMessage(&msg);
            DispatchMessageW(&msg);
        }
        if (!connected && GetTickCount64() - last_ui_ > kUiGraceMs && !ownWindowsOpen()) {
            quit = true;
        }
    }

    stopWorkers();
    menus_.reset();
    DestroyWindow(window_);
    window_ = nullptr;
    OleUninitialize();
    return 0;
}

}  // namespace sexton::files::shellhost
