// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include <QAbstractItemModel>
#include <QColor>
#include <QObject>
#include <QString>
#include <QStringView>
#include <QVariantList>
#include <QtQml/qqmlregistration.h>

namespace sexton::ui {

// The eight file kinds, in the order a core draws its bands. The order is part
// of the design: it lets two folders' cores be compared by eye.
enum class Kind : int { Code, Docs, Image, Video, Audio, Archive, Program, Data };
inline constexpr int kKindCount = 8;

// The single extension-to-kind table. QML reaches it through `Kinds`; the
// list item and anything in C++ call this directly.
Kind KindOfName(QStringView fileName);
// "code", "docs", ... as used in Theme.kinds.
QString KindKey(Kind kind);
// The kind's hue in the Night theme (contrast themes are handled by Theme).
QColor KindHue(Kind kind);

class Kinds : public QObject {
    Q_OBJECT
    QML_ELEMENT
    QML_SINGLETON
public:
    using QObject::QObject;
    // Index into Theme.kinds for a file name.
    Q_INVOKABLE int kindOf(const QString &fileName) const;
    Q_INVOKABLE QString keyOf(const QString &fileName) const;
    // Bytes per kind over a model's files (folders skipped, their sizes are
    // not known here), in Theme.kinds order. Runs in C++ so a 200,000 row
    // folder costs milliseconds, not a JS loop.
    Q_INVOKABLE QVariantList totals(QAbstractItemModel *model, const QString &nameRole = QStringLiteral("name"),
                                    const QString &sizeRole = QStringLiteral("size"),
                                    const QString &folderRole = QStringLiteral("isFolder")) const;
    // The extensions of one kind (an index into Theme.kinds) present among a
    // model's files, most bytes first, without the dot. Files with no
    // extension are left out: an ext: search cannot name them.
    Q_INVOKABLE QStringList extensionsIn(QAbstractItemModel *model, int kind,
                                         const QString &nameRole = QStringLiteral("name"),
                                         const QString &sizeRole = QStringLiteral("size"),
                                         const QString &folderRole = QStringLiteral("isFolder")) const;
    // The largest size in the model, for core lengths.
    Q_INVOKABLE double largest(QAbstractItemModel *model, const QString &sizeRole = QStringLiteral("size")) const;
};

} // namespace sexton::ui
