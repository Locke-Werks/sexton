// SPDX-License-Identifier: GPL-3.0-or-later
#include "sexton/launcher.h"

#include <QAbstractNativeEventFilter>
#include <QCoreApplication>

#include <windows.h>

#include <deque>
#include <future>

namespace sexton::launcher {

// ----------------------------------------------------------- WinKeyFilter

WinKeyFilter::Decision WinKeyFilter::onKey(Kind kind, bool down, bool canReplay)
{
    Decision d;
    if (kind == Kind::Other) {
        if (down && (left_ || right_)) {
            otherKey_ = true;  // a chord: Win+E and friends pass untouched
        }
        return d;
    }
    bool& self = kind == Kind::LeftWin ? left_ : right_;
    const bool other = kind == Kind::LeftWin ? right_ : left_;
    if (down) {
        if (self) {
            return d;  // auto-repeat
        }
        if (other) {
            otherKey_ = true;  // the second Win key counts as another key
        } else {
            otherKey_ = false;
        }
        self = true;
        return d;
    }
    if (!self) {
        return d;  // released a press that began before the hook
    }
    self = false;
    if (left_ || right_) {
        return d;
    }
    if (!otherKey_ && canReplay) {
        d.swallow = true;
        d.replayWinUp = true;
        d.start = true;
    }
    otherKey_ = false;
    return d;
}

// ---------------------------------------------------------------- KeyHook

namespace {

// Unassigned, so nothing acts on it; AutoHotkey masks the Start menu with it
// for the same reason.
constexpr WORD kMaskVk = 0xE8;
constexpr ULONG_PTR kMaskTag = 0x53455831;    // "SEX1": mask and Win replay
constexpr ULONG_PTR kReplayTag = 0x53455832;  // "SEX2": buffered keys
constexpr ULONG_PTR kMarkerTag = 0x53455833;  // "SEX3": end of a replay batch
constexpr UINT kEndBufferingMsg = WM_APP + 0x31;
constexpr UINT kMarkerSeenMsg = WM_APP + 0x32;
constexpr UINT kMarkerTimeoutMs = 500;
// Identifies the marker in the window's WM_KEYDOWN/UP lParam. Extra info alone
// is not enough: GetMessageExtraInfo reports the last message the thread
// retrieved, and Qt peeks others in between.
constexpr WORD kMarkerScan = 0x7E;

// Why a marker. The hook seeing a replayed key pass is not the same as the
// window receiving it: injected input and real input are posted to the
// target queue on different paths, so a real key let through the moment the
// last replayed one passed the hook could still overtake it. Measured: x up
// (replayed) then x down (real) reached the window as one WM_KEYDOWN with a
// repeat count of 2, and a character vanished. So each replay batch ends
// with a tagged marker key, real keys stay held until the window reports the
// marker, and only then does the hook let keys through.

DWORD IntegrityOf(HANDLE token)
{
    BYTE buf[64] = {};
    DWORD len = 0;
    if (!GetTokenInformation(token, TokenIntegrityLevel, buf, sizeof(buf), &len)) {
        return MAXDWORD;
    }
    const auto* label = reinterpret_cast<const TOKEN_MANDATORY_LABEL*>(buf);
    const DWORD count = *GetSidSubAuthorityCount(label->Label.Sid);
    return count ? *GetSidSubAuthority(label->Label.Sid, count - 1) : MAXDWORD;
}

DWORD OwnIntegrity()
{
    HANDLE token = nullptr;
    if (!OpenProcessToken(GetCurrentProcess(), TOKEN_QUERY, &token)) {
        return 0;
    }
    const DWORD level = IntegrityOf(token);
    CloseHandle(token);
    return level;
}

// Windows silently drops input we send to a window of higher integrity, so a
// replayed Win release there would leave Win stuck down. Without uiAccess
// this is the case for every elevated window.
bool ForegroundTakesOurInput(DWORD ours)
{
    const HWND fg = GetForegroundWindow();
    if (!fg) {
        return true;
    }
    DWORD pid = 0;
    GetWindowThreadProcessId(fg, &pid);
    if (pid == GetCurrentProcessId()) {
        return true;
    }
    HANDLE process = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid);
    if (!process) {
        return false;
    }
    bool takes = false;
    HANDLE token = nullptr;
    if (OpenProcessToken(process, TOKEN_QUERY, &token)) {
        takes = IntegrityOf(token) <= ours;
        CloseHandle(token);
    }
    CloseHandle(process);
    return takes;
}

bool ReplayWinUp(const KBDLLHOOKSTRUCT& ev)
{
    INPUT in[3] = {};
    for (INPUT& i : in) {
        i.type = INPUT_KEYBOARD;
        i.ki.dwExtraInfo = kMaskTag;
    }
    in[0].ki.wVk = kMaskVk;
    in[1].ki.wVk = kMaskVk;
    in[1].ki.dwFlags = KEYEVENTF_KEYUP;
    in[2].ki.wVk = static_cast<WORD>(ev.vkCode);
    in[2].ki.wScan = static_cast<WORD>(ev.scanCode);
    in[2].ki.dwFlags = KEYEVENTF_KEYUP | ((ev.flags & LLKHF_EXTENDED) ? KEYEVENTF_EXTENDEDKEY : 0);
    return SendInput(3, in, sizeof(INPUT)) == 3;
}

struct Held {
    DWORD vk;
    DWORD scan;
    DWORD flags;
    bool up;
};

}  // namespace

struct KeyHook::Impl {
    KeyHook* owner = nullptr;
    std::thread thread;
    std::atomic<DWORD> threadId = 0;
    std::atomic_bool installed = false;
    int timeoutMs = 1500;
    DWORD integrity = 0;
    // Everything below is touched only on the hook thread.
    WinKeyFilter filter;
    enum class State { Passing, Buffering, Draining } state = State::Passing;
    std::deque<Held> pending;  // swallowed, not yet re-sent
    size_t outstanding = 0;    // replay batches whose marker has not come back
    UINT_PTR timer = 0;
    UINT_PTR markerTimer = 0;

    void beginDrain(HWND target = nullptr);
    void postTo(HWND target);
    void injectPending();
    void markerSeen();
    LRESULT onEvent(int code, WPARAM wp, LPARAM lp);
};

namespace {
std::atomic<KeyHook::Impl*> g_owner = nullptr;

LRESULT CALLBACK HookProc(int code, WPARAM wp, LPARAM lp)
{
    KeyHook::Impl* self = code == HC_ACTION ? g_owner.load(std::memory_order_acquire) : nullptr;
    if (!self) {
        return CallNextHookEx(nullptr, code, wp, lp);
    }
    return self->onEvent(code, wp, lp);
}

void CALLBACK OnTimeout(HWND, UINT, UINT_PTR, DWORD)
{
    if (KeyHook::Impl* self = g_owner.load()) {
        self->beginDrain();
    }
}

// The marker went somewhere that does not report it (focus moved on).
void CALLBACK OnMarkerTimeout(HWND, UINT, UINT_PTR, DWORD)
{
    if (KeyHook::Impl* self = g_owner.load()) {
        self->markerSeen();
    }
}

// Runs on the GUI thread: reports the marker and keeps it from Qt.
class MarkerFilter : public QAbstractNativeEventFilter {
public:
    std::atomic<DWORD> hookThread = 0;
    bool nativeEventFilter(const QByteArray&, void* message, qintptr*) override
    {
        const MSG* m = static_cast<const MSG*>(message);
        if ((m->message == WM_KEYDOWN || m->message == WM_KEYUP) && m->wParam == kMaskVk &&
            ((m->lParam >> 16) & 0xFF) == kMarkerScan) {
            if (m->message == WM_KEYUP && hookThread) {
                PostThreadMessageW(hookThread, kMarkerSeenMsg, 0, 0);
            }
            return true;
        }
        return false;
    }
};
MarkerFilter g_marker;
}  // namespace

void KeyHook::Impl::injectPending()
{
    std::vector<INPUT> in;
    in.reserve(pending.size());
    for (const Held& h : pending) {
        INPUT i{};
        i.type = INPUT_KEYBOARD;
        i.ki.dwExtraInfo = kReplayTag;
        if (h.vk == VK_PACKET) {
            i.ki.wScan = static_cast<WORD>(h.scan);
            i.ki.dwFlags = KEYEVENTF_UNICODE;
        } else {
            i.ki.wVk = static_cast<WORD>(h.vk);
            i.ki.wScan = static_cast<WORD>(h.scan);
            i.ki.dwFlags = (h.flags & LLKHF_EXTENDED) ? KEYEVENTF_EXTENDEDKEY : 0;
        }
        if (h.up) {
            i.ki.dwFlags |= KEYEVENTF_KEYUP;
        }
        in.push_back(i);
    }
    for (bool up : {false, true}) {
        INPUT i{};
        i.type = INPUT_KEYBOARD;
        i.ki.dwExtraInfo = kMarkerTag;
        i.ki.wVk = kMaskVk;
        i.ki.wScan = kMarkerScan;
        i.ki.dwFlags = up ? KEYEVENTF_KEYUP : 0;
        in.push_back(i);
    }
    pending.clear();
    const UINT sent = SendInput(UINT(in.size()), in.data(), sizeof(INPUT));
    if (sent != in.size()) {
        // Blocked by UIPI (a higher-integrity window took focus). What was
        // not sent cannot be recovered, and no marker will come back.
        outstanding = 0;
        state = State::Passing;
        return;
    }
    outstanding = 1;
    markerTimer = SetTimer(nullptr, 0, kMarkerTimeoutMs, &OnMarkerTimeout);
}

void KeyHook::Impl::markerSeen()
{
    if (markerTimer) {
        KillTimer(nullptr, markerTimer);
        markerTimer = 0;
    }
    if (state != State::Draining || outstanding == 0) {
        return;
    }
    outstanding = 0;
    if (pending.empty()) {
        state = State::Passing;  // everything replayed has been delivered
    } else {
        injectPending();  // real keys held during the replay, then a marker
    }
}

void KeyHook::Impl::postTo(HWND target)
{
    // Posted messages are retrieved before input messages, and this runs on
    // the hook thread, so no hook callback can slip a real key in between:
    // every real key from here on is queued as input behind what is posted.
    // Characters are computed with a key state built from the held keys
    // themselves, since the real keyboard state never saw them.
    BYTE ks[256] = {};
    if (GetKeyState(VK_CAPITAL) & 1) {
        ks[VK_CAPITAL] = 1;
    }
    const HKL layout = GetKeyboardLayout(GetWindowThreadProcessId(target, nullptr));
    auto setMod = [&](DWORD vk, bool down) {
        ks[vk] = down ? 0x80 : 0;
        const DWORD generic = (vk == VK_LSHIFT || vk == VK_RSHIFT)       ? VK_SHIFT
                              : (vk == VK_LCONTROL || vk == VK_RCONTROL) ? VK_CONTROL
                              : (vk == VK_LMENU || vk == VK_RMENU)       ? VK_MENU
                                                                         : 0;
        if (generic) {
            ks[generic] = down ? 0x80 : 0;
        }
    };
    for (const Held& h : pending) {
        LPARAM lp = 1 | (LPARAM(h.scan & 0xFF) << 16) | ((h.flags & LLKHF_EXTENDED) ? (LPARAM(1) << 24) : 0);
        if (h.up) {
            lp |= (LPARAM(1) << 30) | (LPARAM(1) << 31);
        }
        if (h.vk == VK_PACKET) {
            if (!h.up) {
                PostMessageW(target, WM_CHAR, WPARAM(h.scan), lp);
            }
            continue;
        }
        const bool modifier = h.vk == VK_LSHIFT || h.vk == VK_RSHIFT || h.vk == VK_SHIFT ||
                              h.vk == VK_LCONTROL || h.vk == VK_RCONTROL || h.vk == VK_CONTROL ||
                              h.vk == VK_LMENU || h.vk == VK_RMENU || h.vk == VK_MENU;
        if (modifier) {
            setMod(h.vk, !h.up);  // shapes the characters below; not posted
            continue;
        }
        // A key that types text goes as WM_CHAR alone. Posting its
        // WM_KEYDOWN too would type it twice: the GUI loop's TranslateMessage
        // makes its own WM_CHAR from a posted key-down, and from the real
        // keyboard state rather than the held one.
        wchar_t buf[8] = {};
        const bool chord = (ks[VK_CONTROL] | ks[VK_MENU]) & 0x80;
        const int n = chord ? 0 : ToUnicodeEx(UINT(h.vk), UINT(h.scan), ks, buf, 8, 4, layout);
        const bool text = n > 0 && buf[0] >= 0x20;
        if (text) {
            if (!h.up) {
                for (int i = 0; i < n; ++i) {
                    PostMessageW(target, WM_CHAR, WPARAM(buf[i]), lp);
                }
            }
            continue;
        }
        // Enter, Esc, arrows and chords go as key messages, as typed.
        PostMessageW(target, h.up ? WM_KEYUP : WM_KEYDOWN, WPARAM(h.vk), lp);
    }
    pending.clear();
    state = State::Passing;
}

void KeyHook::Impl::beginDrain(HWND target)
{
    if (state != State::Buffering) {
        return;
    }
    if (timer) {
        KillTimer(nullptr, timer);
        timer = 0;
    }
    if (pending.empty()) {
        state = State::Passing;
        return;
    }
    if (target) {
        postTo(target);
        return;
    }
    state = State::Draining;
    injectPending();
}

LRESULT KeyHook::Impl::onEvent(int code, WPARAM wp, LPARAM lp)
{
    const auto* ev = reinterpret_cast<const KBDLLHOOKSTRUCT*>(lp);
    const bool down = wp == WM_KEYDOWN || wp == WM_SYSKEYDOWN;
    if (ev->dwExtraInfo == kMaskTag) {
        return CallNextHookEx(nullptr, code, wp, lp);
    }
    if (ev->dwExtraInfo == kReplayTag || ev->dwExtraInfo == kMarkerTag) {
        return CallNextHookEx(nullptr, code, wp, lp);
    }
    if (state != State::Passing) {
        // Held in memory only, for the moment between Win-up and the
        // launcher taking the keyboard; never logged or kept.
        pending.push_back({ev->vkCode, ev->scanCode, ev->flags, !down});
        return 1;
    }
    using K = WinKeyFilter::Kind;
    const K kind = ev->vkCode == VK_LWIN ? K::LeftWin : ev->vkCode == VK_RWIN ? K::RightWin : K::Other;
    const bool canReplay = down || kind == K::Other || ForegroundTakesOurInput(integrity);
    WinKeyFilter::Decision d = filter.onKey(kind, down, canReplay);
    if (d.start) {
        // Before the replay: keys typed right behind Win can be run nested
        // inside its SendInput, and must already be held.
        state = State::Buffering;
    }
    if (d.replayWinUp && !ReplayWinUp(*ev)) {
        // Nothing sent: let the real release through. A Start menu opening
        // beats a Win key stuck down.
        d.swallow = false;
        if (d.start) {
            d.start = false;
            PostThreadMessageW(GetCurrentThreadId(), kEndBufferingMsg, 0, 0);
        }
    }
    if (d.start) {
        timer = SetTimer(nullptr, 0, UINT(timeoutMs), &OnTimeout);
        QMetaObject::invokeMethod(owner, &KeyHook::startPressed, Qt::QueuedConnection);
    }
    return d.swallow ? 1 : CallNextHookEx(nullptr, code, wp, lp);
}

KeyHook::KeyHook(QObject* parent) : QObject(parent), d_(std::make_unique<Impl>())
{
    d_->owner = this;
}

KeyHook::~KeyHook()
{
    stop();
}

bool KeyHook::start(int bufferTimeoutMs)
{
    if (d_->installed) {
        return true;
    }
    if (ShouldStepAside()) {
        return false;
    }
    Impl* none = nullptr;
    if (!g_owner.compare_exchange_strong(none, d_.get())) {
        return false;  // one hook per process; the hook proc has no context
    }
    d_->timeoutMs = bufferTimeoutMs;
    d_->integrity = OwnIntegrity();
    d_->state = Impl::State::Passing;
    d_->filter = {};
    std::promise<bool> ready;
    auto result = ready.get_future();
    d_->thread = std::thread([this, p = std::move(ready)]() mutable {
        MSG m;
        PeekMessageW(&m, nullptr, WM_USER, WM_USER, PM_NOREMOVE);  // make the queue
        d_->threadId = GetCurrentThreadId();
        g_marker.hookThread = GetCurrentThreadId();
        const HHOOK hook = SetWindowsHookExW(WH_KEYBOARD_LL, &HookProc, GetModuleHandleW(nullptr), 0);
        p.set_value(hook != nullptr);
        if (!hook) {
            return;
        }
        while (GetMessageW(&m, nullptr, 0, 0) > 0) {
            if (m.message == kEndBufferingMsg && !m.hwnd) {
                d_->beginDrain(reinterpret_cast<HWND>(m.wParam));
                continue;
            }
            if (m.message == kMarkerSeenMsg && !m.hwnd) {
                d_->markerSeen();
                continue;
            }
            DispatchMessageW(&m);
        }
        UnhookWindowsHookEx(hook);
    });
    d_->installed = result.get();
    if (d_->installed && QCoreApplication::instance()) {
        QCoreApplication::instance()->installNativeEventFilter(&g_marker);
    }
    if (!d_->installed) {
        d_->thread.join();
        g_owner = nullptr;
    }
    return d_->installed;
}

void KeyHook::stop()
{
    if (d_->thread.joinable()) {
        PostThreadMessageW(d_->threadId, WM_QUIT, 0, 0);
        d_->thread.join();
        Impl* self = d_.get();
        g_owner.compare_exchange_strong(self, nullptr);
        if (QCoreApplication::instance()) {
            QCoreApplication::instance()->removeNativeEventFilter(&g_marker);
        }
        g_marker.hookThread = 0;
    }
    d_->installed = false;
}

bool KeyHook::running() const
{
    return d_->installed;
}

void KeyHook::endBuffering(quintptr window)
{
    if (d_->threadId) {
        PostThreadMessageW(d_->threadId, kEndBufferingMsg, WPARAM(window), 0);
    }
}

}  // namespace sexton::launcher
