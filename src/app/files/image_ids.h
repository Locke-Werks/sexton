// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

// URLs served by FilesImageProvider (image://ossfiles/...). The grammar:
//
//   type/<.ext>                   the icon registered for an extension
//   type/folder                   a plain folder
//   item/<fallback>/<id>          the icon of one item, by parsing name
//   thumb/<fallback>/<id>         its thumbnail, or its icon if it has none
//   stock/<fallback>              a generic icon from shell32's stock set
//   cache/<key>                   pixels already delivered (menu item icons)
//
// <id> is the parsing name in base64url; <fallback> names the stock icon
// shown while the helper is down or when it cannot produce one: folder, file,
// drive, network, recyclebin, computer, home, library, cloud.

#include "com_util.h"

#include <QString>

namespace sexton::files::ids {

inline constexpr char kProvider[] = "ossfiles";

inline QString Type(const QString& ext)
{
    return QStringLiteral("image://ossfiles/type/") + ext;
}

inline QString Item(const QString& fallback, const QString& parsing)
{
    return QStringLiteral("image://ossfiles/item/") + fallback + u'/' + EncodeId(parsing);
}

inline QString Thumb(const QString& fallback, const QString& parsing)
{
    return QStringLiteral("image://ossfiles/thumb/") + fallback + u'/' + EncodeId(parsing);
}

inline QString Stock(const QString& fallback)
{
    return QStringLiteral("image://ossfiles/stock/") + fallback;
}

inline QString Cache(const QString& key)
{
    return QStringLiteral("image://ossfiles/cache/") + key;
}

}  // namespace sexton::files::ids
