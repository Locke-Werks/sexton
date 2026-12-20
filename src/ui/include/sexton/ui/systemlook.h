// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include <QAbstractNativeEventFilter>
#include <QColor>
#include <QObject>
#include <QtQml/qqmlregistration.h>

namespace sexton::ui {

// The two Windows settings the design system defers to: "animation effects"
// (Settings > Accessibility > Visual effects) and contrast themes. Re-read on
// WM_SETTINGCHANGE / WM_SYSCOLORCHANGE, so toggling either applies live.
class SystemLook : public QObject, public QAbstractNativeEventFilter {
    Q_OBJECT
    QML_ELEMENT
    QML_SINGLETON
    Q_PROPERTY(bool animations READ animations NOTIFY changed)
    Q_PROPERTY(bool highContrast READ highContrast NOTIFY changed)
    // System colours, meaningful when highContrast is true.
    Q_PROPERTY(QColor window READ window NOTIFY changed)
    Q_PROPERTY(QColor windowText READ windowText NOTIFY changed)
    Q_PROPERTY(QColor highlight READ highlight NOTIFY changed)
    Q_PROPERTY(QColor highlightText READ highlightText NOTIFY changed)
    Q_PROPERTY(QColor grayText READ grayText NOTIFY changed)
    Q_PROPERTY(QColor buttonFace READ buttonFace NOTIFY changed)
    Q_PROPERTY(QColor hotlight READ hotlight NOTIFY changed)
public:
    explicit SystemLook(QObject *parent = nullptr);
    ~SystemLook() override;

    bool animations() const { return animations_; }
    bool highContrast() const { return highContrast_; }
    QColor window() const { return window_; }
    QColor windowText() const { return windowText_; }
    QColor highlight() const { return highlight_; }
    QColor highlightText() const { return highlightText_; }
    QColor grayText() const { return grayText_; }
    QColor buttonFace() const { return buttonFace_; }
    QColor hotlight() const { return hotlight_; }

    bool nativeEventFilter(const QByteArray &eventType, void *message, qintptr *result) override;

    // Shared instance for C++ users (FileListItem).
    static SystemLook *instance();

Q_SIGNALS:
    void changed();

private:
    void read();

    bool animations_ = true;
    bool highContrast_ = false;
    QColor window_, windowText_, highlight_, highlightText_, grayText_, buttonFace_, hotlight_;
};

} // namespace sexton::ui
