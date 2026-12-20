// SPDX-License-Identifier: GPL-3.0-or-later
#include "location.h"

#include "image_ids.h"

namespace sexton::files {

namespace {

QString FallbackFor(const QString& kind)
{
    if (kind == u"drive") {
        return QStringLiteral("drive");
    }
    if (kind == u"thispc") {
        return QStringLiteral("computer");
    }
    if (kind == u"network") {
        return QStringLiteral("network");
    }
    if (kind == u"recyclebin") {
        return QStringLiteral("recyclebin");
    }
    if (kind == u"home") {
        return QStringLiteral("home");
    }
    if (kind == u"library" || kind == u"libraries") {
        return QStringLiteral("library");
    }
    return QStringLiteral("folder");
}

}  // namespace

QString Location::iconSource() const
{
    if (!valid()) {
        return {};
    }
    return ids::Item(FallbackFor(kind_), parsing_);
}

bool Location::equals(const Location& other) const
{
    if (!valid() || !other.valid()) {
        return valid() == other.valid();
    }
    return parsing_.compare(other.parsing_, Qt::CaseInsensitive) == 0;
}

Location Location::make(QByteArray id_list, QString parsing, QString display, QString path, QString kind,
                        quint32 attributes)
{
    Location l;
    l.id_list_ = std::move(id_list);
    l.parsing_ = std::move(parsing);
    l.display_ = std::move(display);
    l.path_ = std::move(path);
    l.kind_ = std::move(kind);
    l.attributes_ = attributes;
    return l;
}

}  // namespace sexton::files
