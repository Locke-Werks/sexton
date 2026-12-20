// SPDX-License-Identifier: GPL-3.0-or-later
#include "drag_drop.h"

#include "com_util.h"

#include <QCoreApplication>
#include <QCursor>
#include <QDebug>
#include <QFont>
#include <QFontMetrics>
#include <QGuiApplication>
#include <QImage>
#include <QMouseEvent>
#include <QPainter>
#include <QPainterPath>
#include <QTimer>

#include <shellapi.h>
#include <shlobj.h>
#include <shobjidl.h>

#include <algorithm>
#include <cstring>
#include <vector>

using Microsoft::WRL::ComPtr;

namespace sexton::files {

namespace {

// Only a window on the Windows platform plugin has a handle OLE can use.
bool NativeWindows()
{
    return !qobject_cast<QGuiApplication*>(QCoreApplication::instance())
        || QGuiApplication::platformName() == QLatin1String("windows");
}

CLIPFORMAT Format(const wchar_t* name)
{
    return static_cast<CLIPFORMAT>(RegisterClipboardFormatW(name));
}

QString Trimmed(const QString& path)
{
    QString p = path;
    p.replace(u'/', u'\\');
    while (p.size() > 3 && p.endsWith(u'\\')) {
        p.chop(1);
    }
    return p;
}

bool IsSameOrInside(const QString& path, const QString& folder)
{
    const QString p = NameKey(Trimmed(path));
    const QString f = NameKey(Trimmed(folder));
    return p == f || p.startsWith(f.endsWith(u'\\') ? f : f + u'\\');
}

// A volume root from the path alone, for when the file system cannot be
// asked (a path that does not exist yet): a drive letter or \\server\share.
QString LexicalRoot(const QString& path)
{
    const QString p = Trimmed(path);
    if (p.size() >= 2 && p[1] == u':') {
        return p.left(2).toUpper() + u'\\';
    }
    if (p.startsWith(QLatin1String("\\\\"))) {
        const QStringList parts = p.mid(2).split(u'\\');
        if (parts.size() >= 2) {
            return NameKey(QStringLiteral("\\\\") + parts[0] + u'\\' + parts[1] + u'\\');
        }
    }
    return {};
}

QString VolumeOf(const QString& path)
{
    // Asked on every mouse move of a drag, on the GUI thread: a share is
    // told apart by its name alone, since asking the file system about one
    // can wait on the network.
    if (path.startsWith(QLatin1String("\\\\")) || path.startsWith(QLatin1String("//"))) {
        return LexicalRoot(path);
    }
    const std::wstring w = Trimmed(path).toStdWString();
    wchar_t volume[MAX_PATH + 1] = {};
    if (GetVolumePathNameW(w.c_str(), volume, MAX_PATH)) {
        return NameKey(QString::fromWCharArray(volume));
    }
    return LexicalRoot(path);
}

void SetDword(IDataObject* data, const wchar_t* format, DWORD value)
{
    HGLOBAL mem = GlobalAlloc(GMEM_MOVEABLE, sizeof(DWORD));
    if (!mem) {
        return;
    }
    if (auto* p = static_cast<DWORD*>(GlobalLock(mem))) {
        *p = value;
        GlobalUnlock(mem);
    }
    FORMATETC fe{Format(format), nullptr, DVASPECT_CONTENT, -1, TYMED_HGLOBAL};
    STGMEDIUM sm{};
    sm.tymed = TYMED_HGLOBAL;
    sm.hGlobal = mem;
    if (FAILED(data->SetData(&fe, &sm, TRUE))) {
        GlobalFree(mem);
    }
}

bool GetDword(IDataObject* data, const wchar_t* format, DWORD& out)
{
    FORMATETC fe{Format(format), nullptr, DVASPECT_CONTENT, -1, TYMED_HGLOBAL};
    STGMEDIUM sm{};
    if (FAILED(data->GetData(&fe, &sm))) {
        return false;
    }
    bool ok = false;
    if (sm.tymed == TYMED_HGLOBAL && GlobalSize(sm.hGlobal) >= sizeof(DWORD)) {
        if (const auto* p = static_cast<const DWORD*>(GlobalLock(sm.hGlobal))) {
            out = *p;
            ok = true;
            GlobalUnlock(sm.hGlobal);
        }
    }
    ReleaseStgMedium(&sm);
    return ok;
}

HGLOBAL MakeHdrop(const QStringList& paths)
{
    std::wstring list;
    for (const QString& p : paths) {
        list += p.toStdWString();
        list.push_back(L'\0');
    }
    list.push_back(L'\0');
    const SIZE_T bytes = sizeof(DROPFILES) + list.size() * sizeof(wchar_t);
    HGLOBAL mem = GlobalAlloc(GMEM_MOVEABLE | GMEM_ZEROINIT, bytes);
    if (!mem) {
        return nullptr;
    }
    auto* df = static_cast<DROPFILES*>(GlobalLock(mem));
    df->pFiles = sizeof(DROPFILES);
    df->fWide = TRUE;
    std::memcpy(reinterpret_cast<char*>(df) + sizeof(DROPFILES), list.data(), list.size() * sizeof(wchar_t));
    GlobalUnlock(mem);
    return mem;
}

void SetHglobal(IDataObject* data, CLIPFORMAT format, HGLOBAL mem)
{
    if (!mem) {
        return;
    }
    FORMATETC fe{format, nullptr, DVASPECT_CONTENT, -1, TYMED_HGLOBAL};
    STGMEDIUM sm{};
    sm.tymed = TYMED_HGLOBAL;
    sm.hGlobal = mem;
    if (FAILED(data->SetData(&fe, &sm, TRUE))) {
        GlobalFree(mem);
    }
}

// What the drag image shows: the first item's name, or how many.
HBITMAP DragBitmap(const QStringList& paths, SIZE& size)
{
    const QString text = paths.size() == 1 ? LeafName(paths.front())
                                           : QCoreApplication::translate("DragSource", "%1 items").arg(paths.size());
    QFont font = QGuiApplication::font();
    font.setPixelSize(14);
    const QFontMetrics fm(font);
    const int w = std::min(360, fm.horizontalAdvance(text) + 28);
    const int h = fm.height() + 14;
    QImage image(w, h, QImage::Format_ARGB32_Premultiplied);
    image.fill(Qt::transparent);
    {
        QPainter p(&image);
        p.setRenderHint(QPainter::Antialiasing);
        QPainterPath box;
        box.addRoundedRect(QRectF(0.5, 0.5, w - 1, h - 1), 6, 6);
        p.fillPath(box, QColor(20, 26, 44, 225));
        p.setPen(QColor(34, 211, 238, 200));
        p.drawPath(box);
        p.setPen(QColor(214, 236, 255));
        p.setFont(font);
        p.drawText(QRect(14, 0, w - 28, h), Qt::AlignVCenter | Qt::AlignLeft, fm.elidedText(text, Qt::ElideMiddle, w - 28));
    }
    BITMAPINFO bi{};
    bi.bmiHeader.biSize = sizeof(bi.bmiHeader);
    bi.bmiHeader.biWidth = w;
    bi.bmiHeader.biHeight = -h;  // top-down
    bi.bmiHeader.biPlanes = 1;
    bi.bmiHeader.biBitCount = 32;
    bi.bmiHeader.biCompression = BI_RGB;
    void* bits = nullptr;
    HBITMAP bitmap = CreateDIBSection(nullptr, &bi, DIB_RGB_COLORS, &bits, nullptr, 0);
    if (!bitmap || !bits) {
        return nullptr;
    }
    for (int y = 0; y < h; ++y) {
        std::memcpy(static_cast<char*>(bits) + static_cast<std::size_t>(y) * w * 4, image.constScanLine(y),
                    static_cast<std::size_t>(w) * 4);
    }
    size = SIZE{w, h};
    return bitmap;
}

class DropSourceImpl final : public IDropSource {
public:
    IFACEMETHODIMP QueryInterface(REFIID riid, void** out) override
    {
        if (!out) {
            return E_POINTER;
        }
        if (riid == __uuidof(IUnknown) || riid == __uuidof(IDropSource)) {
            *out = static_cast<IDropSource*>(this);
            AddRef();
            return S_OK;
        }
        *out = nullptr;
        return E_NOINTERFACE;
    }
    // Lives on the stack for the length of DoDragDrop.
    IFACEMETHODIMP_(ULONG) AddRef() override { return 2; }
    IFACEMETHODIMP_(ULONG) Release() override { return 1; }

    IFACEMETHODIMP QueryContinueDrag(BOOL escape, DWORD keys) override
    {
        if (escape) {
            return DRAGDROP_S_CANCEL;
        }
        return (keys & (MK_LBUTTON | MK_RBUTTON)) ? S_OK : DRAGDROP_S_DROP;
    }
    IFACEMETHODIMP GiveFeedback(DWORD) override { return DRAGDROP_S_USEDEFAULTCURSORS; }
};

}  // namespace

// ---------------------------------------------------------------------------
// Decisions and data objects
// ---------------------------------------------------------------------------

namespace dnd {

int DecideEffect(DWORD keys, int allowed, bool sameVolume)
{
    const bool ctrl = (keys & MK_CONTROL) != 0;
    const bool shift = (keys & MK_SHIFT) != 0;
    const bool alt = (keys & MK_ALT) != 0;
    int want = kNone;
    if (alt || (ctrl && shift)) {
        want = kLink;
    } else if (ctrl) {
        want = kCopy;
    } else if (shift) {
        want = kMove;
    } else {
        want = sameVolume ? kMove : kCopy;
    }
    if (allowed & want) {
        return want;
    }
    if (ctrl || shift || alt) {
        return kNone;
    }
    for (const int fallback : {kCopy, kMove, kLink}) {
        if (allowed & fallback) {
            return fallback;
        }
    }
    return kNone;
}

bool SameVolume(const QString& a, const QString& b)
{
    const QString va = VolumeOf(a);
    return !va.isEmpty() && va == VolumeOf(b);
}

int DropEffectFor(DWORD keys, int allowed, const QStringList& sources, const QString& target)
{
    if (sources.isEmpty() || target.isEmpty()) {
        return kNone;
    }
    bool all_from_target = true;
    for (const QString& s : sources) {
        // A folder into itself or anything inside it.
        if (IsSameOrInside(target, s)) {
            return kNone;
        }
        all_from_target = all_from_target && NameKey(Trimmed(ParentPath(s))) == NameKey(Trimmed(target));
    }
    const int effect = DecideEffect(keys, allowed, SameVolume(sources.front(), target));
    // Back into the folder they came from: nothing to do, unless copies
    // (or shortcuts) were asked for.
    if (all_from_target && effect == kMove) {
        return kNone;
    }
    if (all_from_target && effect == kCopy && !(keys & MK_CONTROL)) {
        return kNone;
    }
    return effect;
}

QStringList PathsFromDataObject(IDataObject* data, int* virtualItems)
{
    QStringList out;
    int virtuals = 0;
    if (!data) {
        return out;
    }
    FORMATETC hdrop{CF_HDROP, nullptr, DVASPECT_CONTENT, -1, TYMED_HGLOBAL};
    STGMEDIUM sm{};
    if (SUCCEEDED(data->GetData(&hdrop, &sm))) {
        if (sm.tymed == TYMED_HGLOBAL && sm.hGlobal) {
            auto drop = static_cast<HDROP>(sm.hGlobal);
            const UINT n = DragQueryFileW(drop, 0xFFFFFFFF, nullptr, 0);
            for (UINT i = 0; i < n; ++i) {
                const UINT len = DragQueryFileW(drop, i, nullptr, 0);
                std::wstring path(len + 1, L'\0');
                DragQueryFileW(drop, i, path.data(), len + 1);
                path.resize(len);
                if (!path.empty()) {
                    out.push_back(QString::fromStdWString(path));
                }
            }
        }
        ReleaseStgMedium(&sm);
        if (!out.isEmpty()) {
            if (virtualItems) {
                *virtualItems = 0;
            }
            return out;
        }
    }
    FORMATETC idlist{Format(CFSTR_SHELLIDLIST), nullptr, DVASPECT_CONTENT, -1, TYMED_HGLOBAL};
    sm = {};
    if (SUCCEEDED(data->GetData(&idlist, &sm))) {
        if (sm.tymed == TYMED_HGLOBAL && sm.hGlobal) {
            const SIZE_T size = GlobalSize(sm.hGlobal);
            const auto* base = static_cast<const BYTE*>(GlobalLock(sm.hGlobal));
            const auto* cida = reinterpret_cast<const CIDA*>(base);
            // Every offset checked against the block before it is read.
            auto valid = [&](UINT offset) {
                if (offset + sizeof(USHORT) > size) {
                    return false;
                }
                SIZE_T at = offset;
                for (;;) {
                    if (at + sizeof(USHORT) > size) {
                        return false;
                    }
                    const USHORT cb = *reinterpret_cast<const USHORT*>(base + at);
                    if (cb == 0) {
                        return true;
                    }
                    at += cb;
                }
            };
            if (base && size >= sizeof(UINT) * 2 && size >= sizeof(UINT) * (cida->cidl + 2)
                && valid(cida->aoffset[0])) {
                const auto parent = reinterpret_cast<PCIDLIST_ABSOLUTE>(base + cida->aoffset[0]);
                for (UINT i = 1; i <= cida->cidl; ++i) {
                    if (!valid(cida->aoffset[i])) {
                        ++virtuals;
                        continue;
                    }
                    const auto child = reinterpret_cast<PCUIDLIST_RELATIVE>(base + cida->aoffset[i]);
                    PIDLIST_ABSOLUTE full = ILCombine(parent, child);
                    wchar_t path[MAX_PATH * 8] = {};
                    if (full && SHGetPathFromIDListEx(full, path, static_cast<DWORD>(std::size(path)), GPFIDL_DEFAULT)
                        && path[0]) {
                        out.push_back(QString::fromWCharArray(path));
                    } else {
                        ++virtuals;
                    }
                    ILFree(full);
                }
            }
            GlobalUnlock(sm.hGlobal);
        }
        ReleaseStgMedium(&sm);
    }
    if (virtualItems) {
        *virtualItems = virtuals;
    }
    return out;
}

QByteArray IdListFromDataObject(IDataObject* data)
{
    QByteArray out;
    if (!data) {
        return out;
    }
    FORMATETC fe{Format(CFSTR_SHELLIDLIST), nullptr, DVASPECT_CONTENT, -1, TYMED_HGLOBAL};
    STGMEDIUM sm{};
    if (FAILED(data->GetData(&fe, &sm))) {
        return out;
    }
    if (sm.tymed == TYMED_HGLOBAL && sm.hGlobal) {
        const SIZE_T size = GlobalSize(sm.hGlobal);
        // The helper refuses anything larger; so does this.
        if (size > 0 && size <= 4u * 1024u * 1024u) {
            if (const void* p = GlobalLock(sm.hGlobal)) {
                out = QByteArray(static_cast<const char*>(p), static_cast<qsizetype>(size));
                GlobalUnlock(sm.hGlobal);
            }
        }
    }
    ReleaseStgMedium(&sm);
    return out;
}

ComPtr<IDataObject> MakeDataObject(const QStringList& paths)
{
    std::vector<PIDLIST_ABSOLUTE> lists;
    QStringList parsed;
    for (const QString& p : paths) {
        PIDLIST_ABSOLUTE list = nullptr;
        SFGAOF attrs = 0;
        const std::wstring w = p.toStdWString();
        if (SUCCEEDED(SHParseDisplayName(w.c_str(), nullptr, &list, 0, &attrs)) && list) {
            lists.push_back(list);
            parsed.push_back(p);
        }
    }
    ComPtr<IDataObject> data;
    if (!lists.empty()) {
        // Children of one folder when they share it, as Explorer's are;
        // otherwise (search results) full lists under the desktop.
        PIDLIST_ABSOLUTE parent = ILCloneFull(lists[0]);
        ILRemoveLastID(parent);
        bool shared = parent != nullptr;
        for (PIDLIST_ABSOLUTE l : lists) {
            shared = shared && ILIsParent(parent, l, TRUE);
        }
        std::vector<PCUITEMID_CHILD> children;
        for (PIDLIST_ABSOLUTE l : lists) {
            children.push_back(shared ? ILFindLastID(l) : reinterpret_cast<PCUITEMID_CHILD>(l));
        }
        SHCreateDataObject(shared ? parent : nullptr, static_cast<UINT>(children.size()), children.data(), nullptr,
                           IID_PPV_ARGS(&data));
        ILFree(parent);
    }
    for (PIDLIST_ABSOLUTE l : lists) {
        ILFree(l);
    }
    if (!data) {
        return nullptr;
    }
    SetHglobal(data.Get(), CF_HDROP, MakeHdrop(parsed));
    const std::wstring first = parsed.front().toStdWString();
    if (HGLOBAL name = GlobalAlloc(GMEM_MOVEABLE, (first.size() + 1) * sizeof(wchar_t))) {
        std::memcpy(GlobalLock(name), first.c_str(), (first.size() + 1) * sizeof(wchar_t));
        GlobalUnlock(name);
        SetHglobal(data.Get(), Format(CFSTR_FILENAMEW), name);
    }
    return data;
}

}  // namespace dnd

// ---------------------------------------------------------------------------
// DragSource
// ---------------------------------------------------------------------------

DragSource::DragSource(QObject* parent) : QObject(parent) {}

DragSource* DragSource::instance()
{
    static DragSource* source = new DragSource(nullptr);
    return source;
}

DragSource* DragSource::create(QQmlEngine*, QJSEngine*)
{
    DragSource* source = instance();
    QJSEngine::setObjectOwnership(source, QJSEngine::CppOwnership);
    return source;
}

void DragSource::start(QWindow* window, const QStringList& paths)
{
    if (dragging_ || paths.isEmpty()) {
        return;
    }
    dragging_ = true;
    Q_EMIT draggingChanged();
    // Out of the press or move handler that asked, so its event is done
    // before DoDragDrop's own loop takes over the thread.
    QTimer::singleShot(0, this, [this, w = QPointer<QWindow>(window), paths] { run(w, paths); });
}

void DragSource::run(QPointer<QWindow> window, QStringList paths)
{
    DWORD effect = DROPEFFECT_NONE;
    ComPtr<IDataObject> data = NativeWindows() ? dnd::MakeDataObject(paths) : nullptr;
    if (data) {
        ComPtr<IDragSourceHelper> helper;
        if (SUCCEEDED(CoCreateInstance(CLSID_DragDropHelper, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&helper)))) {
            SHDRAGIMAGE image{};
            image.hbmpDragImage = DragBitmap(paths, image.sizeDragImage);
            image.ptOffset = POINT{-12, -12};
            image.crColorKey = CLR_NONE;
            // The helper owns the bitmap once it has taken it.
            if (image.hbmpDragImage && FAILED(helper->InitializeFromBitmap(&image, data.Get()))) {
                DeleteObject(image.hbmpDragImage);
            }
        }
        DropSourceImpl source;
        const HRESULT hr = DoDragDrop(data.Get(), &source, DROPEFFECT_COPY | DROPEFFECT_MOVE | DROPEFFECT_LINK, &effect);
        if (hr != DRAGDROP_S_DROP) {
            effect = DROPEFFECT_NONE;
        }
        // A target that moved the items itself (Files, Explorer) says so
        // here and answers the drop with no effect, so the source never
        // deletes what was already moved.
        DWORD logical = 0;
        if (dnd::kNone == static_cast<int>(effect) && hr == DRAGDROP_S_DROP
            && GetDword(data.Get(), CFSTR_LOGICALPERFORMEDDROPEFFECT, logical) && (logical & DROPEFFECT_MOVE)) {
            effect = DROPEFFECT_MOVE;
        }
    }
    // DoDragDrop swallowed the button release; the item that pressed is
    // still waiting for it.
    if (window) {
        const QPointF global = QCursor::pos();
        const QPointF local = window->mapFromGlobal(global);
        QMouseEvent release(QEvent::MouseButtonRelease, local, local, global, Qt::LeftButton, Qt::NoButton,
                            QGuiApplication::keyboardModifiers());
        QCoreApplication::sendEvent(window, &release);
    }
    dragging_ = false;
    Q_EMIT draggingChanged();
    Q_EMIT finished(static_cast<int>(effect), paths);
}

// ---------------------------------------------------------------------------
// DropSite
// ---------------------------------------------------------------------------

class DropTargetImpl final : public IDropTarget {
public:
    explicit DropTargetImpl(DropSite* site) : site_(site) {}

    IFACEMETHODIMP QueryInterface(REFIID riid, void** out) override
    {
        if (!out) {
            return E_POINTER;
        }
        if (riid == __uuidof(IUnknown) || riid == __uuidof(IDropTarget)) {
            *out = static_cast<IDropTarget*>(this);
            AddRef();
            return S_OK;
        }
        *out = nullptr;
        return E_NOINTERFACE;
    }
    IFACEMETHODIMP_(ULONG) AddRef() override { return ++refs_; }
    IFACEMETHODIMP_(ULONG) Release() override
    {
        const ULONG left = --refs_;
        if (left == 0) {
            delete this;
        }
        return left;
    }

    IFACEMETHODIMP DragEnter(IDataObject* data, DWORD keys, POINTL pt, DWORD* effect) override
    {
        helper(data, pt, effect, 0);
        return site_ ? site_->dragEnter(data, keys, pt, effect) : none(effect);
    }
    IFACEMETHODIMP DragOver(DWORD keys, POINTL pt, DWORD* effect) override
    {
        const HRESULT hr = site_ ? site_->dragOver(keys, pt, effect) : none(effect);
        helper(nullptr, pt, effect, 1);
        return hr;
    }
    IFACEMETHODIMP DragLeave() override
    {
        if (helper_) {
            helper_->DragLeave();
            helper_.Reset();
        }
        return site_ ? site_->dragLeave() : S_OK;
    }
    IFACEMETHODIMP Drop(IDataObject* data, DWORD keys, POINTL pt, DWORD* effect) override
    {
        DWORD shown = effect ? *effect : 0;
        const HRESULT hr = site_ ? site_->drop(data, keys, pt, effect) : none(effect);
        if (helper_) {
            POINT p{pt.x, pt.y};
            helper_->Drop(data, &p, shown);
            helper_.Reset();
        }
        return hr;
    }

    void detach() { site_ = nullptr; }
    void setHwnd(HWND hwnd) { hwnd_ = hwnd; }

private:
    static HRESULT none(DWORD* effect)
    {
        if (effect) {
            *effect = DROPEFFECT_NONE;
        }
        return S_OK;
    }

    // The drag image, drawn over Files by the shell's helper.
    void helper(IDataObject* data, POINTL pt, DWORD* effect, int step)
    {
        POINT p{pt.x, pt.y};
        if (step == 0) {
            helper_.Reset();
            if (SUCCEEDED(CoCreateInstance(CLSID_DragDropHelper, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&helper_)))) {
                helper_->DragEnter(hwnd_, data, &p, effect ? *effect : 0);
            }
        } else if (helper_) {
            helper_->DragOver(&p, effect ? *effect : 0);
        }
    }

    QPointer<DropSite> site_;
    HWND hwnd_ = nullptr;
    ComPtr<IDropTargetHelper> helper_;
    ULONG refs_ = 1;
};

DropSite::DropSite(QObject* parent) : QObject(parent) {}

DropSite::~DropSite()
{
    revokeTarget();
}

void DropSite::setWindow(QWindow* window)
{
    if (window_ == window) {
        return;
    }
    if (window_) {
        disconnect(window_, nullptr, this, nullptr);
        revokeTarget();
    }
    window_ = window;
    Q_EMIT windowChanged();
    if (window_) {
        connect(window_, &QWindow::visibleChanged, this, &DropSite::registerTarget);
        registerTarget();
    }
}

void DropSite::registerTarget()
{
    if (!window_ || !window_->isVisible() || hwnd_ || !NativeWindows()) {
        return;
    }
    hwnd_ = reinterpret_cast<HWND>(window_->winId());
    target_ = new DropTargetImpl(this);
    target_->setHwnd(hwnd_);
    // Qt registered its own target for the window; this one replaces it,
    // so every drop, from Files or anywhere else, comes here.
    RevokeDragDrop(hwnd_);
    const HRESULT hr = RegisterDragDrop(hwnd_, target_);
    if (FAILED(hr)) {
        qInfo().noquote() << "files: RegisterDragDrop failed:" << ErrorText(hr);
    }
}

void DropSite::revokeTarget()
{
    if (hwnd_) {
        RevokeDragDrop(hwnd_);
        hwnd_ = nullptr;
    }
    if (target_) {
        target_->detach();
        target_->Release();
        target_ = nullptr;
    }
}

void DropSite::setTarget(const QString& folder, const QString& kind)
{
    target_folder_ = folder;
    target_kind_ = kind;
}

QPointF DropSite::toWindow(POINTL pt) const
{
    if (!hwnd_ || !window_) {
        return QPointF(pt.x, pt.y);
    }
    // Device pixels to the window's own logical coordinates, which is what
    // the page's items use, whatever the monitor's scale.
    POINT p{pt.x, pt.y};
    ScreenToClient(hwnd_, &p);
    const qreal dpr = window_->devicePixelRatio();
    return QPointF(p.x / dpr, p.y / dpr);
}

int DropSite::effectAt(DWORD keys, POINTL pt)
{
    target_folder_.clear();
    target_kind_.clear();
    Q_EMIT hovered(toWindow(pt));
    if (forShell()) {
        // Where it goes is the target's business; a zip or a phone is never
        // the source's volume, so no key copies, as Explorer does there.
        return dnd::DecideEffect(keys & (MK_CONTROL | MK_SHIFT | MK_ALT), allowed_, false);
    }
    if (paths_.isEmpty() || target_kind_.isEmpty()) {
        return dnd::kNone;
    }
    if (target_kind_ == u"recycle") {
        return (allowed_ & dnd::kMove) ? dnd::kMove : dnd::kNone;
    }
    if (target_kind_ == u"pin") {
        return (allowed_ & dnd::kLink) ? dnd::kLink : (allowed_ & dnd::kCopy) ? dnd::kCopy : dnd::kNone;
    }
    return dnd::DropEffectFor(keys & (MK_CONTROL | MK_SHIFT | MK_ALT), allowed_, paths_, target_folder_);
}

bool DropSite::forShell() const
{
    if (target_folder_.isEmpty()) {
        return false;
    }
    // A place Files cannot write, or items only the shell can read.
    return target_kind_ == u"virtual" || (target_kind_ == u"folder" && paths_.isEmpty() && !id_list_.isEmpty());
}

HRESULT DropSite::dragEnter(IDataObject* data, DWORD keys, POINTL pt, DWORD* effect)
{
    allowed_ = effect ? static_cast<int>(*effect) : (dnd::kCopy | dnd::kMove | dnd::kLink);
    paths_ = dnd::PathsFromDataObject(data, &virtual_items_);
    id_list_ = dnd::IdListFromDataObject(data);
    last_keys_ = keys;
    active_ = true;
    Q_EMIT activeChanged();
    const int e = effectAt(keys, pt);
    if (effect) {
        *effect = static_cast<DWORD>(e);
    }
    return S_OK;
}

HRESULT DropSite::dragOver(DWORD keys, POINTL pt, DWORD* effect)
{
    last_keys_ = keys;
    const int e = effectAt(keys, pt);
    if (effect) {
        *effect = static_cast<DWORD>(e);
    }
    return S_OK;
}

HRESULT DropSite::dragLeave()
{
    active_ = false;
    paths_.clear();
    id_list_.clear();
    Q_EMIT activeChanged();
    Q_EMIT left();
    return S_OK;
}

HRESULT DropSite::drop(IDataObject* data, DWORD keys, POINTL pt, DWORD* effect)
{
    // The buttons are up by now; which one dragged was seen on the way.
    const bool right = (last_keys_ & MK_RBUTTON) != 0;
    const int e = effectAt(right ? (keys & ~static_cast<DWORD>(MK_SHIFT | MK_CONTROL | MK_ALT)) : keys, pt);
    const bool shell = forShell();
    const QStringList paths = paths_;
    const QByteArray id_list = id_list_;
    const QString target = target_folder_;
    const QString kind = shell ? QStringLiteral("shell") : target_kind_;
    const int allowed = allowed_;
    const QPointF pos = toWindow(pt);
    active_ = false;
    paths_.clear();
    id_list_.clear();
    Q_EMIT activeChanged();
    Q_EMIT left();

    DWORD answer = DROPEFFECT_NONE;
    if (!shell && paths.isEmpty() && virtual_items_ > 0) {
        Q_EMIT refused(tr("These items are not files on a disk, and this place cannot take them."));
    } else if (!shell && target_kind_ == u"virtual") {
        Q_EMIT refused(tr("Files cannot drop items into this location."));
    } else if (right && (kind == u"folder" || kind == u"shell") && !target.isEmpty()) {
        // Nothing happens yet: the page asks, then does it.
        Q_EMIT menuRequested(paths, target, kind, allowed, pos, id_list);
    } else if (e != dnd::kNone) {
        answer = static_cast<DWORD>(e);
        if (e == dnd::kMove && data) {
            // Files (or the target, in the helper) moves or recycles the
            // items itself, so the source must not delete them: an
            // optimized move, as the shell defines it.
            SetDword(data, CFSTR_PERFORMEDDROPEFFECT, DROPEFFECT_NONE);
            SetDword(data, CFSTR_LOGICALPERFORMEDDROPEFFECT, DROPEFFECT_MOVE);
            answer = DROPEFFECT_NONE;
        }
        Q_EMIT dropped(paths, target, kind, e, id_list);
    }
    if (effect) {
        *effect = answer;
    }
    return S_OK;
}

}  // namespace sexton::files
