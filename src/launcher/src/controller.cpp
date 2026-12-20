// SPDX-License-Identifier: GPL-3.0-or-later
#include "sexton/launcher.h"

#include <QTimer>

using namespace Qt::StringLiterals;

namespace sexton::launcher {

// ------------------------------------------------------------ ResultsModel

QVariant ResultsModel::data(const QModelIndex& index, int role) const
{
    if (!index.isValid() || index.row() >= int(items_.size())) {
        return {};
    }
    const Item& it = items_[size_t(index.row())];
    switch (role) {
    case NameRole:
        return it.name;
    case NameRichRole: {
        // Matched letters drawn in bone; everything else escaped.
        if (it.kind == ItemKind::Web || needle_.isEmpty()) {
            return it.name.toHtmlEscaped();
        }
        const qsizetype at = SearchKey(it.name).indexOf(needle_);
        // SearchKey can change length (decomposition); only highlight when it
        // maps one to one.
        if (at < 0 || SearchKey(it.name).size() != it.name.size()) {
            return it.name.toHtmlEscaped();
        }
        return it.name.left(at).toHtmlEscaped() + u"<font color=\"#e4d8bf\">"_s +
               it.name.mid(at, needle_.size()).toHtmlEscaped() + u"</font>"_s +
               it.name.mid(at + needle_.size()).toHtmlEscaped();
    }
    case DetailRole:
        return it.detail;
    case KindRole:
        return int(it.kind);
    case HueRole:
        return it.hueKey;
    case MetaRole:
        return it.meta;
    case IsWebRole:
        return it.kind == ItemKind::Web;
    default:
        return {};
    }
}

QHash<int, QByteArray> ResultsModel::roleNames() const
{
    return {{NameRole, "name"}, {NameRichRole, "nameRich"}, {DetailRole, "detail"}, {KindRole, "kind"},
            {HueRole, "hue"},   {MetaRole, "meta"},         {IsWebRole, "isWeb"}};
}

void ResultsModel::setItems(std::vector<Item> items, const QString& needle)
{
    beginResetModel();
    items_ = std::move(items);
    needle_ = needle;
    endResetModel();
    Q_EMIT countChanged();
}

// ------------------------------------------------------ LauncherController

LauncherController::LauncherController(LaunchSink* sink, QObject* parent) : QObject(parent), sink_(sink) {}

void LauncherController::setAppCatalog(AppCatalog* catalog)
{
    catalog_ = catalog;
    if (catalog_) {
        connect(catalog_, &AppCatalog::ready, this, &LauncherController::scheduleRefresh);
    }
    scheduleRefresh();
}

void LauncherController::setFileProvider(FileProvider* provider)
{
    files_ = provider;
    scheduleRefresh();
}

void LauncherController::setBrowserName(const QString& name)
{
    if (name != browser_) {
        browser_ = name;
        Q_EMIT browserNameChanged();
        scheduleRefresh();
    }
}

void LauncherController::setText(const QString& text)
{
    if (text == text_) {
        return;
    }
    text_ = text;
    ++textGen_;
    Q_EMIT textChanged();
    scheduleRefresh();
}

void LauncherController::scheduleRefresh()
{
    // Coalesced: a burst of keys typed faster than the event loop turns
    // costs one ranking, not one per key. Enter never sees the gap because
    // activate() catches up synchronously.
    if (refreshQueued_) {
        return;
    }
    refreshQueued_ = true;
    QTimer::singleShot(0, this, [this] {
        if (refreshQueued_) {
            refreshNow();
        }
    });
}

void LauncherController::refreshNow()
{
    refreshQueued_ = false;
    QString selectedTarget;
    ItemKind selectedKind = ItemKind::Web;
    if (userMoved_ && selected_ >= 0 && selected_ < model_.rowCount()) {
        selectedTarget = model_.items()[size_t(selected_)].target;
        selectedKind = model_.items()[size_t(selected_)].kind;
    }

    std::vector<Item> candidates;
    if (catalog_) {
        candidates = catalog_->items();
    }
    const QString trimmed = text_.trimmed();
    if (files_ && !trimmed.isEmpty()) {
        for (Item f : files_->query(trimmed, 16)) {
            ClassifyPath(f, f.kind == ItemKind::Folder);
            candidates.push_back(std::move(f));
        }
    }
    Ranked r = Rank(text_, candidates, browser_);
    int sel = r.defaultSelection;
    if (userMoved_) {
        // Once an arrow key has chosen, results arriving later cannot move
        // the selection: keep the same item, or the same row if it is gone.
        sel = std::clamp(selected_, 0, std::max(0, int(r.items.size()) - 1));
        for (size_t i = 0; i < r.items.size(); ++i) {
            if (r.items[i].kind == selectedKind && r.items[i].target == selectedTarget) {
                sel = int(i);
                break;
            }
        }
    }
    model_.setItems(std::move(r.items), SearchKey(trimmed));
    resultsGen_ = textGen_;
    if (sel != selected_) {
        selected_ = sel;
        Q_EMIT selectedIndexChanged();
    }
}

void LauncherController::moveSelection(int delta)
{
    const int n = model_.rowCount();
    if (n == 0) {
        return;
    }
    userMoved_ = true;
    const int next = std::clamp(selected_ + delta, 0, n - 1);
    if (next != selected_) {
        selected_ = next;
        Q_EMIT selectedIndexChanged();
    }
}

void LauncherController::activate(int modifiers)
{
    const auto mods = Qt::KeyboardModifiers(modifiers) & (Qt::ShiftModifier | Qt::ControlModifier);
    Q_EMIT aboutToActivate(text_, int(mods));
    if (resultsGen_ != textGen_ || refreshQueued_) {
        refreshNow();  // never act on results computed for older text
    }
    const QString trimmed = text_.trimmed();
    if (trimmed.isEmpty()) {
        return;
    }
    if (mods == Qt::ControlModifier) {
        Item web;
        web.kind = ItemKind::Web;
        web.target = trimmed;  // always a search, even for an address
        dispatch(web, mods);
    } else if (selected_ >= 0 && selected_ < model_.rowCount()) {
        dispatch(model_.items()[size_t(selected_)], mods);
    }
    reset();
    Q_EMIT closeRequested();
}

void LauncherController::dispatch(const Item& item, Qt::KeyboardModifiers mods)
{
    const bool shift = mods.testFlag(Qt::ShiftModifier);
    const bool ctrl = mods.testFlag(Qt::ControlModifier);
    Q_EMIT activated(int(item.kind), item.target, int(mods));
    const bool onDisk = item.kind == ItemKind::File || item.kind == ItemKind::Folder || item.kind == ItemKind::Archive;
    if (shift && !ctrl && onDisk) {
        Q_EMIT showInFolder(item.target);
        return;
    }
    const bool admin = shift && ctrl;
    switch (item.kind) {
    case ItemKind::App:
        sink_->launchApp(item.target, admin);
        break;
    case ItemKind::Setting:
        sink_->openUri(item.target);
        break;
    case ItemKind::File:
        sink_->openFile(item.target, admin && item.program);
        break;
    case ItemKind::Folder:
        Q_EMIT openFolder(item.target);
        break;
    case ItemKind::Archive:
        // Shown, never extracted.
        Q_EMIT showInFolder(item.target);
        break;
    case ItemKind::Web:
        if (!ctrl) {
            const QString url = AsWebAddress(item.target);
            if (!url.isEmpty()) {
                sink_->openUri(url);
                break;
            }
        }
        sink_->searchWeb(item.target);
        break;
    }
}

void LauncherController::escape()
{
    if (!text_.isEmpty()) {
        setText({});
        userMoved_ = false;
        refreshNow();
        return;
    }
    reset();
    Q_EMIT closeRequested();
}

void LauncherController::reset()
{
    userMoved_ = false;
    if (!text_.isEmpty()) {
        text_.clear();
        ++textGen_;
        Q_EMIT textChanged();
    }
    refreshNow();
}

}  // namespace sexton::launcher
