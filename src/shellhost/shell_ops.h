// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

// What the helper does with the shell: every call here may run another
// vendor's code (icon handlers, thumbnail providers, context menu handlers,
// property sheet extensions), which is the whole reason it runs in
// sexton-shellhost.exe and never in Sexton.
//
// Image calls run on the helper's image threads, each in its own STA. Menu,
// Open with, Properties and Execute run on the helper's main thread, which
// pumps messages, because those handlers create windows and expect a loop.

#include "protocol.h"

#include <windows.h>

#include <cstdint>
#include <map>
#include <memory>

namespace sexton::files::shellhost {

HRESULT GetImage(const wire::ImageRequest& request, wire::Pixels& out);

// State that lives between a Menu request and the InvokeMenu that follows.
class MenuStore {
public:
    explicit MenuStore(HWND owner);
    ~MenuStore();
    MenuStore(const MenuStore&) = delete;
    MenuStore& operator=(const MenuStore&) = delete;

    HRESULT build(const wire::MenuRequest& request, wire::MenuReply& out);
    HRESULT invoke(const wire::InvokeMenuRequest& request);
    void release(std::uint64_t token);

    HRESULT openWithList(const std::wstring& path, wire::OpenWithReply& out);
    HRESULT openWithInvoke(const wire::OpenWithInvokeRequest& request);

private:
    struct Menu;
    struct OpenWith;

    HWND owner_;
    std::uint64_t next_ = 0;
    // A handful are kept, oldest dropped first: a menu that closed without a
    // choice is simply gone, as it is in Explorer, and nobody holds a token
    // for long.
    std::map<std::uint64_t, std::unique_ptr<Menu>> menus_;
    std::map<std::uint64_t, std::unique_ptr<OpenWith>> open_with_;
};

HRESULT OpenWithDialog(HWND owner, const std::wstring& path);
HRESULT ShowProperties(HWND owner, const std::vector<std::wstring>& paths);
HRESULT Execute(HWND owner, const wire::ExecuteRequest& request);
// Runs one context menu verb on items sharing a parent, as the menu would.
HRESULT InvokeVerb(HWND owner, const wire::VerbRequest& request);
// Carries a drop out with the target's own IDropTarget: DragEnter, DragOver,
// then Drop, offering only the effect Files decided. Handlers that copy on
// a thread of their own (the zip folder) are still running when this
// returns.
HRESULT DropInto(HWND owner, const wire::DropRequest& request);

// Shared with the image path and the tests' expectations: HBITMAP and HICON
// to top-down premultiplied BGRA.
bool PixelsFromBitmap(HBITMAP bitmap, wire::Pixels& out);
bool PixelsFromIcon(HICON icon, wire::Pixels& out);

}  // namespace sexton::files::shellhost
