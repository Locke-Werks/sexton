// SPDX-License-Identifier: GPL-3.0-or-later
#include "sexton/ui/filelistitem.h"

#include "sexton/ui/kinds.h"
#include "sexton/ui/systemlook.h"

#include <QDateTime>
#include <QFontMetricsF>
#include <QGuiApplication>
#include <QImage>
#include <QPainter>
#include <QPainterPath>
#include <QQuickWindow>
#include <QSGImageNode>
#include <QSGRectangleNode>
#include <QSGTextNode>
#include <QStyleHints>
#include <QTextLayout>
#include <QtMath>

#include <array>
#include <cmath>

namespace sexton::ui {
namespace {

constexpr qreal kGutter = 16;      // list gutter, and the gap between columns
constexpr qreal kRowInset = 4;     // rows sit 4px in from the list edge
constexpr qreal kMarkBox = 14;     // marks are centred in a 14px box
constexpr qreal kMarkGap = 10;     // mark to name
constexpr qreal kCoreHeight = 8;

// The root owns the mark textures: nine (eight kinds plus the plot), shared by
// every row's image node, so a frame uploads nothing new.
class RootNode : public QSGNode {
public:
    ~RootNode() override
    {
        for (QSGTexture *t : marks)
            delete t;
    }
    std::array<QSGTexture *, kKindCount + 1> marks{};
    qreal dpr = 0;
    bool contrast = false;
};

struct Colors {
    QColor text, dim, faint, bone, boneWash, hover, canvas;
    std::array<QColor, kKindCount> kinds;
};

Colors CurrentColors()
{
    Colors c;
    const SystemLook *look = SystemLook::instance();
    if (look && look->highContrast()) {
        // A contrast theme replaces every colour with the system's; kind is
        // still carried by the extension in the name.
        c.text = look->windowText();
        c.dim = look->windowText();
        c.faint = look->grayText();
        c.bone = look->highlight();
        c.boneWash = look->highlight();
        c.hover = look->window();
        c.canvas = look->window();
        c.kinds.fill(look->windowText());
        return c;
    }
    c.text = QColor(0xec, 0xec, 0xec);
    c.dim = QColor(0x8a, 0x8a, 0x8a);
    c.faint = QColor(0x4a, 0x4a, 0x4a);
    c.bone = QColor(0xe4, 0xd8, 0xbf);
    c.boneWash = QColor(0xe4, 0xd8, 0xbf, 0x24);
    c.hover = QColor(0x10, 0x10, 0x10);
    c.canvas = Qt::black;
    for (int k = 0; k < kKindCount; ++k)
        c.kinds[k] = KindHue(static_cast<Kind>(k));
    return c;
}

// A headstone (file) or a plot (folder), drawn as the bundle.css marks are:
// 1.5px outline in the hue, a 32% fill inside; the plot has a tab on top.
QImage DrawMark(int which, const QColor &hue, qreal dpr)
{
    const QSizeF logical(kMarkBox, kMarkBox);
    QImage img((logical * dpr).toSize(), QImage::Format_ARGB32_Premultiplied);
    img.setDevicePixelRatio(dpr);
    img.fill(Qt::transparent);
    QPainter p(&img);
    p.setRenderHint(QPainter::Antialiasing);
    const qreal pen = 1.5;
    if (which == kKindCount) {
        // Plot: 14x10 box, 2px down, with a 6x2.5 tab above its left corner.
        const QRectF box(pen / 2, 3 + pen / 2, 14 - pen, 10 - pen);
        p.setPen(QPen(hue, pen));
        p.setBrush(Qt::NoBrush);
        p.drawRoundedRect(box, 1, 1);
        p.setPen(Qt::NoPen);
        p.setBrush(hue);
        p.drawRect(QRectF(0, 0.5, 6, 2.5));
    } else {
        // Stone: 10x13, top corners radius 5, foot corners 1.
        const QRectF r(2 + pen / 2, 0.5 + pen / 2, 10 - pen, 13 - pen);
        QPainterPath path;
        const qreal rt = 4.25;
        path.moveTo(r.left(), r.bottom());
        path.lineTo(r.left(), r.top() + rt);
        path.arcTo(QRectF(r.left(), r.top(), 2 * rt, 2 * rt), 180, -90);
        path.lineTo(r.right() - rt, r.top());
        path.arcTo(QRectF(r.right() - 2 * rt, r.top(), 2 * rt, 2 * rt), 90, -90);
        path.lineTo(r.right(), r.bottom());
        path.closeSubpath();
        QColor fill = hue;
        fill.setAlphaF(0.32f);
        p.setPen(Qt::NoPen);
        p.setBrush(fill);
        p.drawPath(path);
        p.setPen(QPen(hue, pen));
        p.setBrush(Qt::NoBrush);
        p.drawPath(path);
    }
    p.end();
    return img;
}

void AddText(QSGTextNode *node, const QString &text, const QFont &font, const QPointF &baselineLeft)
{
    QTextLayout layout(text, font);
    layout.setCacheEnabled(true);
    layout.beginLayout();
    QTextLine line = layout.createLine();
    line.setLineWidth(1e6);
    layout.endLayout();
    node->addTextLayout(QPointF(baselineLeft.x(), baselineLeft.y() - line.ascent()), &layout);
}

QFont NameFont()
{
    QFont f(QStringLiteral("Segoe UI Variable Text"));
    f.setFamilies({QStringLiteral("Segoe UI Variable Text"), QStringLiteral("Segoe UI")});
    f.setPixelSize(13);
    return f;
}

QFont MonoFont()
{
    QFont f(QStringLiteral("Cascadia Mono"));
    f.setFamilies({QStringLiteral("Cascadia Mono"), QStringLiteral("Consolas")});
    f.setPixelSize(12);
    return f;
}

} // namespace

FileListItem::FileListItem(QQuickItem *parent) : QQuickItem(parent)
{
    setFlag(ItemHasContents, true);
    setFlag(ItemIsFocusScope, false);
    setActiveFocusOnTab(true);
    setAcceptHoverEvents(true);
    setAcceptedMouseButtons(Qt::LeftButton | Qt::RightButton);
    setClip(true);
    connect(this, &FileListItem::rolesChanged, this, [this] { resolveRoles(); recomputeLargest(); update(); });
    connect(this, &FileListItem::layoutChanged, this, &QQuickItem::update);
    if (SystemLook *look = SystemLook::instance())
        connect(look, &SystemLook::changed, this, [this] {
            if (QQuickWindow *w = window())
                w->update();
            update();
        });
}

FileListItem::~FileListItem() = default;

void FileListItem::setModel(QAbstractItemModel *model)
{
    if (model_ == model)
        return;
    for (const auto &c : modelConns_)
        disconnect(c);
    modelConns_.clear();
    model_ = model;
    if (model_) {
        auto reset = [this] { modelReset(); };
        modelConns_ << connect(model_, &QAbstractItemModel::modelReset, this, reset)
                    << connect(model_, &QAbstractItemModel::rowsInserted, this, reset)
                    << connect(model_, &QAbstractItemModel::rowsRemoved, this, reset)
                    << connect(model_, &QAbstractItemModel::layoutChanged, this, reset)
                    << connect(model_, &QAbstractItemModel::dataChanged, this, [this] { update(); });
    }
    resolveRoles();
    modelReset();
    Q_EMIT modelChanged();
}

void FileListItem::resolveRoles()
{
    nameId_ = folderId_ = sizeId_ = dateId_ = coreId_ = -1;
    if (!model_)
        return;
    const auto names = model_->roleNames();
    for (auto it = names.cbegin(); it != names.cend(); ++it) {
        const QString n = QString::fromUtf8(it.value());
        if (n == nameRole_) nameId_ = it.key();
        else if (n == folderRole_) folderId_ = it.key();
        else if (n == sizeRole_) sizeId_ = it.key();
        else if (n == dateRole_) dateId_ = it.key();
        else if (n == coreRole_) coreId_ = it.key();
    }
}

void FileListItem::modelReset()
{
    recomputeLargest();
    clampContentY();
    Q_EMIT contentHeightChanged();
    update();
}

void FileListItem::recomputeLargest()
{
    // One pass per reset, not per frame: core length is relative to the
    // largest item in the list.
    largest_ = 0;
    if (!model_ || sizeId_ < 0)
        return;
    const int n = model_->rowCount();
    for (int r = 0; r < n; ++r)
        largest_ = std::max(largest_, model_->index(r, 0).data(sizeId_).toDouble());
}

int FileListItem::rowCount() const
{
    return model_ ? model_->rowCount() : 0;
}

qreal FileListItem::contentHeight() const
{
    return qreal(rowCount()) * rowHeight_ + 8;
}

void FileListItem::setRowHeight(int h)
{
    if (h == rowHeight_ || h <= 0)
        return;
    rowHeight_ = h;
    clampContentY();
    Q_EMIT rowHeightChanged();
    Q_EMIT contentHeightChanged();
    update();
}

void FileListItem::clampContentY()
{
    const qreal maxY = std::max<qreal>(0, contentHeight() - height());
    const qreal y = std::clamp(contentY_, qreal(0), maxY);
    if (y != contentY_) {
        contentY_ = y;
        Q_EMIT contentYChanged();
    }
}

void FileListItem::setContentY(qreal y)
{
    const qreal maxY = std::max<qreal>(0, contentHeight() - height());
    y = std::clamp(y, qreal(0), maxY);
    if (qFuzzyCompare(y + 1, contentY_ + 1))
        return;
    contentY_ = y;
    Q_EMIT contentYChanged();
    update();
}

void FileListItem::setCurrentRow(int row)
{
    if (row == currentRow_)
        return;
    currentRow_ = row;
    Q_EMIT currentRowChanged();
    update();
}

void FileListItem::setSelectedRows(const QList<int> &rows)
{
    if (rows == selected_)
        return;
    selected_ = rows;
    std::sort(selected_.begin(), selected_.end());
    Q_EMIT selectedRowsChanged();
    update();
}

int FileListItem::rowAt(qreal y) const
{
    const int row = int(std::floor((y + contentY_ - 4) / rowHeight_));
    return row >= 0 && row < rowCount() ? row : -1;
}

void FileListItem::positionAtRow(int row)
{
    const qreal top = 4 + qreal(row) * rowHeight_;
    if (top < contentY_)
        setContentY(top);
    else if (top + rowHeight_ > contentY_ + height())
        setContentY(top + rowHeight_ - height());
}

void FileListItem::geometryChange(const QRectF &n, const QRectF &o)
{
    QQuickItem::geometryChange(n, o);
    clampContentY();
    update();
}

QString FileListItem::FormatSize(qint64 bytes)
{
    if (bytes < 0)
        return QString();
    if (bytes < 1024)
        return QStringLiteral("%1 B").arg(bytes);
    static const char *const units[] = {"KB", "MB", "GB", "TB", "PB"};
    double v = double(bytes) / 1024.0;
    int u = 0;
    while (v >= 1000.0 && u < 4) {
        v /= 1024.0;
        ++u;
    }
    // Three significant digits, as the readouts are written: 6.2 KB, 88.2 GB, 910 MB.
    // Kilobytes stop at one decimal: a 6.24 KB script is not that precise a thing.
    const int decimals = v >= 100 ? 0 : (v >= 10 || u == 0) ? 1 : 2;
    const QString num = QString::number(v, 'f', decimals);
    return num + QLatin1Char(' ') + QLatin1String(units[u]);
}

QString FileListItem::FormatDate(const QDateTime &when, const QDateTime &now)
{
    if (!when.isValid())
        return QString();
    const QDateTime local = when.toLocalTime();
    if (local.date() == now.date())
        return QStringLiteral("today ") + local.toString(QStringLiteral("HH:mm"));
    return local.toString(QStringLiteral("yyyy-MM-dd"));
}

QSGNode *FileListItem::updatePaintNode(QSGNode *old, UpdatePaintNodeData *)
{
    QElapsedTimer timer;
    timer.start();
    QQuickWindow *win = window();
    auto *root = static_cast<RootNode *>(old);
    if (!root)
        root = new RootNode;
    // Rebuilt every sync: only visible rows exist, so this is a few hundred
    // nodes however large the folder.
    while (QSGNode *child = root->firstChild()) {
        root->removeChildNode(child);
        delete child;
    }

    const Colors col = CurrentColors();
    const qreal dpr = win->effectiveDevicePixelRatio();
    const bool contrast = SystemLook::instance() && SystemLook::instance()->highContrast();
    if (root->dpr != dpr || root->contrast != contrast || !root->marks[0]) {
        for (QSGTexture *&t : root->marks) {
            delete t;
            t = nullptr;
        }
        for (int i = 0; i <= kKindCount; ++i) {
            const QColor hue = i == kKindCount ? col.bone : col.kinds[i];
            root->marks[i] = win->createTextureFromImage(DrawMark(i, hue, dpr));
        }
        root->dpr = dpr;
        root->contrast = contrast;
    }

    const int n = rowCount();
    if (!model_ || n == 0 || nameId_ < 0) {
        lastSyncMs_ = timer.nsecsElapsed() / 1e6;
        QMetaObject::invokeMethod(this, &FileListItem::synced, Qt::QueuedConnection);
        return root;
    }

    const qreal w = width();
    const qreal right = w - kGutter;
    const qreal dateX = right - dateWidth_;
    const qreal sizeX = dateX - kGutter - sizeWidth_;
    const qreal coreX = sizeX - kGutter - coreWidth_;
    const qreal nameX = kGutter + kMarkBox + kMarkGap;
    const qreal nameRight = coreX - kGutter;

    const QFont nameFont = NameFont();
    const QFont monoFont = MonoFont();
    const QFontMetricsF nameMetrics(nameFont);
    const QFontMetricsF monoMetrics(monoFont);
    const QDateTime now = QDateTime::currentDateTime();

    const int first = std::max(0, int(std::floor((contentY_ - 4) / rowHeight_)));
    const int last = std::min(n - 1, int(std::ceil((contentY_ + height() - 4) / rowHeight_)));

    // One text node per colour keeps the node count flat: all names in text,
    // all readouts in dim.
    QSGTextNode *names = win->createTextNode();
    names->setColor(col.text);
    names->setRenderType(QSGTextNode::QtRendering);
    QSGTextNode *readouts = win->createTextNode();
    readouts->setColor(col.dim);
    readouts->setRenderType(QSGTextNode::QtRendering);

    auto rect = [&](const QRectF &r, const QColor &c) {
        QSGRectangleNode *node = win->createRectangleNode();
        node->setRect(r);
        node->setColor(c);
        root->appendChildNode(node);
    };

    for (int row = first; row <= last; ++row) {
        const QModelIndex idx = model_->index(row, 0);
        const qreal y = 4 + qreal(row) * rowHeight_ - contentY_;
        const QRectF rowRect(kRowInset, y, w - 2 * kRowInset, rowHeight_);
        const bool sel = std::binary_search(selected_.cbegin(), selected_.cend(), row);
        if (sel) {
            rect(rowRect, col.boneWash);
            rect(QRectF(kRowInset, y + 5, 3, rowHeight_ - 10), col.bone);
        } else if (row == hovered_) {
            rect(rowRect, col.hover);
        }
        if (row == currentRow_ && hasActiveFocus()) {
            // The focus ring: 1px bone, drawn as four hairlines.
            rect(QRectF(rowRect.left(), rowRect.top(), rowRect.width(), 1), col.bone);
            rect(QRectF(rowRect.left(), rowRect.bottom() - 1, rowRect.width(), 1), col.bone);
            rect(QRectF(rowRect.left(), rowRect.top(), 1, rowRect.height()), col.bone);
            rect(QRectF(rowRect.right() - 1, rowRect.top(), 1, rowRect.height()), col.bone);
        }

        const QString name = idx.data(nameId_).toString();
        const bool folder = folderId_ >= 0 && idx.data(folderId_).toBool();
        const Kind kind = folder ? Kind::Data : KindOfName(name);

        QSGImageNode *mark = win->createImageNode();
        mark->setTexture(root->marks[folder ? kKindCount : static_cast<int>(kind)]);
        mark->setRect(QRectF(kGutter, y + (rowHeight_ - kMarkBox) / 2, kMarkBox, kMarkBox));
        mark->setFiltering(QSGTexture::Linear);
        root->appendChildNode(mark);

        const qreal baseline = y + (rowHeight_ + nameMetrics.ascent() - nameMetrics.descent()) / 2;
        const QString shownName = nameMetrics.elidedText(name, Qt::ElideRight, std::max<qreal>(0, nameRight - nameX));
        AddText(names, shownName, nameFont, QPointF(nameX, baseline));

        const qint64 size = sizeId_ >= 0 ? idx.data(sizeId_).toLongLong() : -1;
        const QString sizeText = FormatSize(size);
        const qreal monoBase = y + (rowHeight_ + monoMetrics.ascent() - monoMetrics.descent()) / 2;
        if (!sizeText.isEmpty())
            AddText(readouts, sizeText, monoFont, QPointF(sizeX + sizeWidth_ - monoMetrics.horizontalAdvance(sizeText), monoBase));
        if (dateId_ >= 0) {
            const QString dateText = FormatDate(idx.data(dateId_).toDateTime(), now);
            AddText(readouts, dateText, monoFont, QPointF(dateX + dateWidth_ - monoMetrics.horizontalAdvance(dateText), monoBase));
        }

        // The core: length is the square root of the share of the largest.
        const qreal coreY = y + (rowHeight_ - kCoreHeight) / 2;
        const QVariantList bands = coreId_ >= 0 ? idx.data(coreId_).toList() : QVariantList();
        const qreal share = largest_ > 0 && size > 0 ? std::sqrt(double(size) / largest_) : 0;
        const qreal len = std::max<qreal>(2, coreWidth_ * share);
        if (bands.size() == kKindCount) {
            double total = 0;
            for (const QVariant &b : bands)
                total += std::max(0.0, b.toDouble());
            int present = 0;
            for (const QVariant &b : bands)
                present += b.toDouble() > 0 ? 1 : 0;
            const qreal avail = len - std::max(0, present - 1);
            qreal x = coreX;
            for (int k = 0; k < kKindCount && total > 0; ++k) {
                const double v = bands[k].toDouble();
                if (v <= 0)
                    continue;
                const qreal bw = std::max<qreal>(2, avail * v / total);
                rect(QRectF(x, coreY, bw, kCoreHeight), col.kinds[k]);
                x += bw + 1;
            }
        } else if (folder) {
            // Totals not known yet: an empty faint track, never a guess.
            rect(QRectF(coreX, coreY + 2.5, coreWidth_, 3), col.faint);
        } else if (size >= 0) {
            rect(QRectF(coreX, coreY, len, kCoreHeight), col.kinds[static_cast<int>(kind)]);
        }
    }
    root->appendChildNode(names);
    root->appendChildNode(readouts);

    lastSyncMs_ = timer.nsecsElapsed() / 1e6;
    QMetaObject::invokeMethod(this, &FileListItem::synced, Qt::QueuedConnection);
    return root;
}

void FileListItem::hoverMoveEvent(QHoverEvent *e)
{
    const int row = rowAt(e->position().y());
    if (row != hovered_) {
        hovered_ = row;
        update();
    }
}

void FileListItem::hoverLeaveEvent(QHoverEvent *)
{
    if (hovered_ != -1) {
        hovered_ = -1;
        update();
    }
}

void FileListItem::mousePressEvent(QMouseEvent *e)
{
    forceActiveFocus(Qt::MouseFocusReason);
    const int row = rowAt(e->position().y());
    if (e->button() == Qt::LeftButton) {
        if (e->modifiers() & Qt::ControlModifier) {
            QList<int> s = selected_;
            if (s.contains(row)) s.removeAll(row); else if (row >= 0) s.append(row);
            setSelectedRows(s);
        } else if ((e->modifiers() & Qt::ShiftModifier) && currentRow_ >= 0 && row >= 0) {
            QList<int> s;
            for (int r = std::min(currentRow_, row); r <= std::max(currentRow_, row); ++r)
                s.append(r);
            setSelectedRows(s);
        } else {
            setSelectedRows(row >= 0 ? QList<int>{row} : QList<int>{});
        }
        if (row >= 0)
            setCurrentRow(row);
    } else if (e->button() == Qt::RightButton) {
        if (row >= 0 && !selected_.contains(row))
            setSelectedRows({row});
        Q_EMIT contextMenuRequested(row, e->globalPosition());
    }
    Q_EMIT clicked(row, int(e->modifiers()));
    e->accept();
}

void FileListItem::mouseDoubleClickEvent(QMouseEvent *e)
{
    const int row = rowAt(e->position().y());
    if (row >= 0 && e->button() == Qt::LeftButton)
        Q_EMIT activated(row);
    e->accept();
}

void FileListItem::wheelEvent(QWheelEvent *e)
{
    // Wheel notches scroll the Windows lines-per-notch setting; touchpad
    // pixel deltas apply 1:1. Navigation never animates, so neither does this.
    if (!e->pixelDelta().isNull()) {
        setContentY(contentY_ - e->pixelDelta().y());
    } else {
        const int lines = QGuiApplication::styleHints()->wheelScrollLines();
        setContentY(contentY_ - e->angleDelta().y() / 120.0 * lines * rowHeight_);
    }
    e->accept();
}

void FileListItem::keyPressEvent(QKeyEvent *e)
{
    const int n = rowCount();
    if (n == 0)
        return QQuickItem::keyPressEvent(e);
    const int page = std::max(1, int(height() / rowHeight_) - 1);
    int to = -1;
    switch (e->key()) {
    case Qt::Key_Down: to = std::min(n - 1, currentRow_ + 1); break;
    case Qt::Key_Up: to = std::max(0, currentRow_ - 1); break;
    case Qt::Key_PageDown: to = std::min(n - 1, currentRow_ + page); break;
    case Qt::Key_PageUp: to = std::max(0, currentRow_ - page); break;
    case Qt::Key_Home: to = 0; break;
    case Qt::Key_End: to = n - 1; break;
    case Qt::Key_Return:
    case Qt::Key_Enter:
        if (currentRow_ >= 0)
            Q_EMIT activated(currentRow_);
        e->accept();
        return;
    default:
        return QQuickItem::keyPressEvent(e);
    }
    setCurrentRow(to);
    setSelectedRows({to});
    positionAtRow(to);
    e->accept();
}

} // namespace sexton::ui
