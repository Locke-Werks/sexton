// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include <QAbstractItemModel>
#include <QElapsedTimer>
#include <QPointer>
#include <QQuickItem>
#include <QtQml/qqmlregistration.h>

namespace sexton::ui {

// The file list drawn as one scene graph item: every visible row's selection
// wash and bar, kind mark, name, core, size and date are nodes under this one
// item, rebuilt for the visible rows only. A folder of 200,000 entries costs
// what the 30 rows on screen cost, and nothing is instantiated per row.
//
// Columns follow the MainWindow preview: name (fills), made of, size,
// modified. The model is any QAbstractItemModel; the item reads the roles
// named below from column 0.
//
//   nameRole    QString   display name; kind comes from its extension
//   folderRole  bool      true draws a plot in bone instead of a headstone
//   sizeRole    qint64    bytes; < 0 for unknown
//   dateRole    QDateTime modified; ISO date, or "today HH:mm"
//   coreRole    QVariantList of 8 numbers, bytes per kind in Theme.kinds
//               order; absent or empty draws a single band of the row's own
//               kind (files) or an empty faint track (folders)
class FileListItem : public QQuickItem {
    Q_OBJECT
    QML_ELEMENT
    Q_PROPERTY(QAbstractItemModel *model READ model WRITE setModel NOTIFY modelChanged)
    Q_PROPERTY(QString nameRole MEMBER nameRole_ NOTIFY rolesChanged)
    Q_PROPERTY(QString folderRole MEMBER folderRole_ NOTIFY rolesChanged)
    Q_PROPERTY(QString sizeRole MEMBER sizeRole_ NOTIFY rolesChanged)
    Q_PROPERTY(QString dateRole MEMBER dateRole_ NOTIFY rolesChanged)
    Q_PROPERTY(QString coreRole MEMBER coreRole_ NOTIFY rolesChanged)
    Q_PROPERTY(int rowHeight READ rowHeight WRITE setRowHeight NOTIFY rowHeightChanged)
    Q_PROPERTY(qreal contentY READ contentY WRITE setContentY NOTIFY contentYChanged)
    Q_PROPERTY(qreal contentHeight READ contentHeight NOTIFY contentHeightChanged)
    Q_PROPERTY(int rowCount READ rowCount NOTIFY contentHeightChanged)
    Q_PROPERTY(int currentRow READ currentRow WRITE setCurrentRow NOTIFY currentRowChanged)
    Q_PROPERTY(QList<int> selectedRows READ selectedRows WRITE setSelectedRows NOTIFY selectedRowsChanged)
    Q_PROPERTY(qreal coreWidth MEMBER coreWidth_ NOTIFY layoutChanged)
    Q_PROPERTY(qreal sizeWidth MEMBER sizeWidth_ NOTIFY layoutChanged)
    Q_PROPERTY(qreal dateWidth MEMBER dateWidth_ NOTIFY layoutChanged)
    // Time spent in the last updatePaintNode, for the perf test and a debug overlay.
    Q_PROPERTY(double lastSyncMs READ lastSyncMs NOTIFY synced)
public:
    explicit FileListItem(QQuickItem *parent = nullptr);
    ~FileListItem() override;

    QAbstractItemModel *model() const { return model_; }
    void setModel(QAbstractItemModel *model);
    int rowHeight() const { return rowHeight_; }
    void setRowHeight(int h);
    qreal contentY() const { return contentY_; }
    void setContentY(qreal y);
    qreal contentHeight() const;
    int rowCount() const;
    int currentRow() const { return currentRow_; }
    void setCurrentRow(int row);
    QList<int> selectedRows() const { return selected_; }
    void setSelectedRows(const QList<int> &rows);
    double lastSyncMs() const { return lastSyncMs_; }

    Q_INVOKABLE int rowAt(qreal y) const;
    Q_INVOKABLE void positionAtRow(int row);

    // Size and date as the design system writes them: "88.2 GB", "today 20:14".
    static QString FormatSize(qint64 bytes);
    static QString FormatDate(const QDateTime &when, const QDateTime &now);

Q_SIGNALS:
    void modelChanged();
    void rolesChanged();
    void rowHeightChanged();
    void contentYChanged();
    void contentHeightChanged();
    void currentRowChanged();
    void selectedRowsChanged();
    void layoutChanged();
    void synced();
    void clicked(int row, int modifiers);
    void activated(int row);
    void contextMenuRequested(int row, QPointF globalPos);

protected:
    QSGNode *updatePaintNode(QSGNode *old, UpdatePaintNodeData *) override;
    void geometryChange(const QRectF &newGeometry, const QRectF &oldGeometry) override;
    void hoverMoveEvent(QHoverEvent *e) override;
    void hoverLeaveEvent(QHoverEvent *e) override;
    void mousePressEvent(QMouseEvent *e) override;
    void mouseDoubleClickEvent(QMouseEvent *e) override;
    void wheelEvent(QWheelEvent *e) override;
    void keyPressEvent(QKeyEvent *e) override;

private:
    void resolveRoles();
    void modelReset();
    void clampContentY();
    void recomputeLargest();

    QPointer<QAbstractItemModel> model_;
    QList<QMetaObject::Connection> modelConns_;
    QString nameRole_ = QStringLiteral("displayName");
    QString folderRole_ = QStringLiteral("isFolder");
    QString sizeRole_ = QStringLiteral("size");
    QString dateRole_ = QStringLiteral("dateModified");
    QString coreRole_ = QStringLiteral("core");
    int nameId_ = -1, folderId_ = -1, sizeId_ = -1, dateId_ = -1, coreId_ = -1;
    int rowHeight_ = 28;
    qreal contentY_ = 0;
    int currentRow_ = -1;
    QList<int> selected_;
    int hovered_ = -1;
    qreal coreWidth_ = 170, sizeWidth_ = 84, dateWidth_ = 130;
    double largest_ = 0;
    double lastSyncMs_ = 0;
};

} // namespace sexton::ui
