// SPDX-License-Identifier: GPL-3.0-or-later
#include "sexton/ui/systemlook.h"

#include <QCoreApplication>

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>

namespace sexton::ui {
namespace {

SystemLook *g_instance = nullptr;

QColor Sys(int index)
{
    const DWORD c = GetSysColor(index);
    return QColor(GetRValue(c), GetGValue(c), GetBValue(c));
}

} // namespace

SystemLook::SystemLook(QObject *parent) : QObject(parent)
{
    read();
    if (QCoreApplication::instance())
        QCoreApplication::instance()->installNativeEventFilter(this);
    if (!g_instance)
        g_instance = this;
}

SystemLook::~SystemLook()
{
    if (QCoreApplication::instance())
        QCoreApplication::instance()->removeNativeEventFilter(this);
    if (g_instance == this)
        g_instance = nullptr;
}

SystemLook *SystemLook::instance()
{
    // The QML engine makes its own singleton; C++ users outside QML (tests)
    // get one owned by the application.
    if (!g_instance)
        g_instance = new SystemLook(QCoreApplication::instance());
    return g_instance;
}

void SystemLook::read()
{
    BOOL anim = TRUE;
    if (!SystemParametersInfoW(SPI_GETCLIENTAREAANIMATION, 0, &anim, 0))
        anim = TRUE;
    HIGHCONTRASTW hc{};
    hc.cbSize = sizeof(hc);
    bool contrast = false;
    if (SystemParametersInfoW(SPI_GETHIGHCONTRAST, sizeof(hc), &hc, 0))
        contrast = (hc.dwFlags & HCF_HIGHCONTRASTON) != 0;

    animations_ = anim != FALSE;
    highContrast_ = contrast;
    window_ = Sys(COLOR_WINDOW);
    windowText_ = Sys(COLOR_WINDOWTEXT);
    highlight_ = Sys(COLOR_HIGHLIGHT);
    highlightText_ = Sys(COLOR_HIGHLIGHTTEXT);
    grayText_ = Sys(COLOR_GRAYTEXT);
    buttonFace_ = Sys(COLOR_BTNFACE);
    hotlight_ = Sys(COLOR_HOTLIGHT);
}

bool SystemLook::nativeEventFilter(const QByteArray &eventType, void *message, qintptr *)
{
    if (eventType != "windows_generic_MSG")
        return false;
    const MSG *msg = static_cast<const MSG *>(message);
    // Every top-level window gets the broadcast; re-reading is cheap and the
    // notify is coalesced by comparing first.
    if (msg->message == WM_SETTINGCHANGE || msg->message == WM_SYSCOLORCHANGE) {
        const bool a = animations_, h = highContrast_;
        const QColor w = window_, t = windowText_, hl = highlight_;
        read();
        if (a != animations_ || h != highContrast_ || w != window_ || t != windowText_ || hl != highlight_)
            Q_EMIT changed();
    }
    return false;
}

} // namespace sexton::ui
