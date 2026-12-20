// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include "shellhost/protocol.h"

#include <QImage>
#include <QQuickAsyncImageProvider>
#include <QString>

class QQmlEngine;

namespace sexton::files {

class ShellHostClient;

// image://ossfiles/...: icons and thumbnails for Files (grammar in
// image_ids.h). Pixels come from sexton-shellhost.exe, since icon handlers
// and thumbnail providers are third-party code; while the helper is down, or
// when it has nothing for an item, a generic icon from shell32's stock set
// stands in, so a view never shows a hole.
class FilesImageProvider : public QQuickAsyncImageProvider {
public:
    // Null: the process-wide client.
    explicit FilesImageProvider(ShellHostClient* client = nullptr);

    QQuickImageResponse* requestImageResponse(const QString& id, const QSize& requested) override;

private:
    ShellHostClient* client_;
};

// Adds the provider to `engine` once; later calls do nothing. Files' models
// call it when QML creates them, so no one else has to.
void InstallImageProvider(QQmlEngine* engine);

// Pixels already delivered by the helper (menu and Open with icons), served
// as image://ossfiles/cache/<key>. Bounded; the oldest go first.
void CacheImage(const QString& key, const QImage& image);
[[nodiscard]] QImage CachedImage(const QString& key);

[[nodiscard]] QImage ImageFromPixels(const wire::Pixels& pixels);
// shell32's generic icon for a fallback name (folder, file, drive, ...).
// Safe from any thread; cached per name and size.
[[nodiscard]] QImage StockIcon(const QString& fallback, int size);

}  // namespace sexton::files
