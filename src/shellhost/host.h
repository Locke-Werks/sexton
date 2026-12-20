// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include "protocol.h"
#include "shell_ops.h"

#include <windows.h>

#include <condition_variable>
#include <cstdint>
#include <deque>
#include <memory>
#include <mutex>
#include <thread>
#include <vector>

namespace sexton::files::shellhost {

// Serves one admitted client over one pipe instance until the pipe closes or
// the client process exits, then lingers only while a window this process
// opened (a Properties sheet, an Open with dialog) is still on screen.
//
// Threads: a reader that parses frames and routes them, a few image threads
// (one STA each) for icons and thumbnails so a slow thumbnail provider does
// not hold up the icons behind it, and the main thread, which owns the
// menus and anything that shows UI, and pumps messages for it.
class Host {
public:
    Host(HANDLE pipe, HANDLE client_process);
    ~Host();
    Host(const Host&) = delete;
    Host& operator=(const Host&) = delete;

    int run();

private:
    struct Request {
        std::uint32_t id = 0;
        wire::Op op = wire::Op::Hello;
        std::vector<std::uint8_t> payload;
    };

    static LRESULT CALLBACK WndProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp);

    void readerLoop();
    void imageLoop();
    bool readExact(std::uint8_t* buffer, std::size_t size);
    void send(const std::vector<std::uint8_t>& frame);
    void reply(const Request& r, HRESULT status, const wire::Writer* body = nullptr);
    void handleOnMain(Request& r);
    bool ownWindowsOpen() const;
    void stopWorkers();

    HANDLE pipe_;
    HANDLE client_;
    HANDLE stop_ = nullptr;        // manual reset: the pipe is finished
    HANDLE read_event_ = nullptr;
    HANDLE write_event_ = nullptr;
    HWND window_ = nullptr;
    ULONGLONG last_ui_ = 0;        // GetTickCount64 of the last op that may open a window

    std::mutex write_mutex_;
    std::mutex queue_mutex_;
    std::condition_variable queue_cv_;
    std::deque<Request> images_;
    bool quitting_ = false;

    std::thread reader_;
    std::vector<std::thread> image_threads_;
    std::unique_ptr<MenuStore> menus_;
};

}  // namespace sexton::files::shellhost
