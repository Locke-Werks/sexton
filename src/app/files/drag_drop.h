// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

// OLE drag and drop between Files and every other program, and between
// Files windows: one implementation for both.
//
// Out: DragSource.start hands DoDragDrop a data object Files builds itself
// (the shell's own IDList array from SHCreateDataObject, plus CF_HDROP and
// FileNameW), never the parent folder's GetUIObjectOf, so no file type's
// third-party data handler is loaded into Sexton. A drag image comes from
// IDragSourceHelper.
//
// In: DropSite replaces Qt's drop target on a Files window with its own
// IDropTarget. It reads the paths being dragged (CF_HDROP, else the Shell
// IDList Array), asks the page what is under the pointer through
// `hovered`, decides the effect as Explorer does, and hands the result to
// the page to carry out with FileOperations. A destination folder's own
// IDropTarget is never called in Sexton: that is where third-party drop
// handlers load. A drop Files cannot write itself (into a zip, onto a
// phone or another virtual folder, or of items with no path) is handed to
// sexton-shellhost.exe, which runs the target's IDropTarget there.

#include <QByteArray>
#include <QObject>
#include <QPointF>
#include <QPointer>
#include <QQmlEngine>
#include <QString>
#include <QStringList>
#include <QWindow>
#include <QtQml/qqmlregistration.h>

#include <windows.h>

#include <objidl.h>
#include <wrl/client.h>

namespace sexton::files {

namespace dnd {

// DROPEFFECT values, by name.
inline constexpr int kNone = DROPEFFECT_NONE;
inline constexpr int kCopy = DROPEFFECT_COPY;
inline constexpr int kMove = DROPEFFECT_MOVE;
inline constexpr int kLink = DROPEFFECT_LINK;

// Explorer's rules for what a drop does. `keys` are MK_* flags as OLE
// passes them: Alt (or Ctrl+Shift) links, Ctrl copies, Shift moves, and with
// no key a drop moves within a volume and copies across volumes. The
// source's `allowed` effects have the last word: a key asking for an effect
// the source does not allow gives none, and a default the source does not
// allow falls back to copy, then move, then link.
[[nodiscard]] int DecideEffect(DWORD keys, int allowed, bool sameVolume);

// The whole decision for dropping `sources` into the folder `target`: none
// into a folder being dragged or one inside it, and none for a drop back
// into the folder the items came from unless Ctrl asks for copies.
[[nodiscard]] int DropEffectFor(DWORD keys, int allowed, const QStringList& sources, const QString& target);

// Whether two paths are on one volume (a drive, a mount point, a share).
[[nodiscard]] bool SameVolume(const QString& a, const QString& b);

// The file system paths a data object carries: CF_HDROP where it offers
// one, else the Shell IDList Array's items that have a path. `virtualItems`
// counts items with no path (in a zip, on a phone), which Files cannot drop.
[[nodiscard]] QStringList PathsFromDataObject(IDataObject* data, int* virtualItems = nullptr);

// The Shell IDList Array (a CIDA) a data object carries, as bytes; empty
// when it has none.
[[nodiscard]] QByteArray IdListFromDataObject(IDataObject* data);

// A data object for items on disk: the IDList array the shell reads, with
// CF_HDROP and FileNameW beside it for every other program. Null when no
// path parses.
[[nodiscard]] Microsoft::WRL::ComPtr<IDataObject> MakeDataObject(const QStringList& paths);

}  // namespace dnd

// Starts a drag of files out of Files. One per process.
class DragSource : public QObject {
    Q_OBJECT
    QML_ELEMENT
    QML_SINGLETON
    Q_PROPERTY(bool dragging READ dragging NOTIFY draggingChanged FINAL)

public:
    explicit DragSource(QObject* parent);

    static DragSource* instance();
    static DragSource* create(QQmlEngine*, QJSEngine*);

    [[nodiscard]] bool dragging() const { return dragging_; }

    // Runs the drag once the current input event is done (DoDragDrop runs a
    // modal loop of its own on this thread). `window` is where it started,
    // which gets the button release the drag swallowed. Answers with
    // finished(effect): what the target did, DROPEFFECT_* bits, 0 when
    // cancelled.
    Q_INVOKABLE void start(QWindow* window, const QStringList& paths);

Q_SIGNALS:
    void draggingChanged();
    void finished(int effect, const QStringList& paths);

private:
    void run(QPointer<QWindow> window, QStringList paths);
    bool dragging_ = false;
};

class DropTargetImpl;

// The drop target of one Files window. While something is dragged over the
// window, `hovered` asks the page what is under the pointer: the handler
// calls setTarget() with a folder and what kind of target it is, or leaves
// it empty for nothing. On a drop, `dropped` says what to do; a drag with
// the right button asks through `menuRequested` instead, as Explorer's
// Copy here / Move here / Create shortcut here menu does.
class DropSite : public QObject {
    Q_OBJECT
    QML_ELEMENT
    Q_PROPERTY(QWindow* window READ window WRITE setWindow NOTIFY windowChanged FINAL)
    // Something is being dragged over the window.
    Q_PROPERTY(bool active READ active NOTIFY activeChanged FINAL)
    // Its paths, while active.
    Q_PROPERTY(QStringList paths READ paths NOTIFY activeChanged FINAL)

public:
    explicit DropSite(QObject* parent = nullptr);
    ~DropSite() override;

    [[nodiscard]] QWindow* window() const { return window_; }
    void setWindow(QWindow* window);
    [[nodiscard]] bool active() const { return active_; }
    [[nodiscard]] QStringList paths() const { return paths_; }

    // From a `hovered` handler. kind: "folder" (a folder on disk), "recycle"
    // (the Recycle Bin: the items are deleted), "pin" (Quick access: the
    // folders are pinned), "virtual" (a place with no file system path,
    // `folder` being its parsing name; empty refuses it), or empty for no
    // target.
    Q_INVOKABLE void setTarget(const QString& folder, const QString& kind);

    // For the tests and DropTargetImpl: the OLE side, with screen points in
    // device pixels as OLE passes them.
    HRESULT dragEnter(IDataObject* data, DWORD keys, POINTL pt, DWORD* effect);
    HRESULT dragOver(DWORD keys, POINTL pt, DWORD* effect);
    HRESULT dragLeave();
    HRESULT drop(IDataObject* data, DWORD keys, POINTL pt, DWORD* effect);

Q_SIGNALS:
    void windowChanged();
    void activeChanged();
    // `pos` in the window's coordinates.
    void hovered(QPointF pos);
    void left();
    // effect is DROPEFFECT_COPY, _MOVE or _LINK; for "recycle" and "pin"
    // kinds it is what the page should do regardless. kind "shell" is a drop
    // for the helper (ShellActions.dropInto), with `idList` the source's
    // Shell IDList Array for items that have no path.
    void dropped(const QStringList& paths, const QString& target, const QString& kind, int effect,
                 const QByteArray& idList);
    // A right-button drag: the page asks what to do. `allowed` is the
    // source's DROPEFFECT_* bits; `pos` in the window's coordinates; kind
    // "folder" or "shell" as for `dropped`.
    void menuRequested(const QStringList& paths, const QString& target, const QString& kind, int allowed, QPointF pos,
                       const QByteArray& idList);
    // A drop Files cannot carry out, and why.
    void refused(const QString& message);

private:
    int effectAt(DWORD keys, POINTL pt);
    // The target is one only the helper can drop into.
    bool forShell() const;
    QPointF toWindow(POINTL pt) const;
    void registerTarget();
    void revokeTarget();

    QPointer<QWindow> window_;
    HWND hwnd_ = nullptr;
    DropTargetImpl* target_ = nullptr;
    bool active_ = false;
    QStringList paths_;
    int virtual_items_ = 0;
    QByteArray id_list_;  // the source's Shell IDList Array, when it offered one
    int allowed_ = DROPEFFECT_COPY | DROPEFFECT_MOVE | DROPEFFECT_LINK;
    DWORD last_keys_ = 0;
    QString target_folder_;
    QString target_kind_;
};

}  // namespace sexton::files
