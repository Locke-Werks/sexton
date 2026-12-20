// SPDX-License-Identifier: GPL-3.0-or-later
#include "navigator.h"

#include "address.h"
#include "com_util.h"
#include "shell_namespace.h"

#include <QVariantMap>

namespace sexton::files {

namespace {

// Enough to walk back through a working session; older entries fall off.
constexpr std::size_t kMaxHistory = 100;

QVariantMap Describe(const Location& l)
{
    return {
        {QStringLiteral("title"), l.displayName()},
        {QStringLiteral("location"), QVariant::fromValue(l)},
        {QStringLiteral("iconSource"), l.iconSource()},
    };
}

}  // namespace

Navigator::Navigator(QObject* parent) : QObject(parent) {}

Navigator::~Navigator()
{
    crumb_cancel_.cancel();
}

QVariantList Navigator::breadcrumbs() const
{
    QVariantList out;
    int index = 0;
    for (const auto& c : current_.crumbs) {
        QVariantMap m = Describe(c);
        m.insert(QStringLiteral("index"), index++);
        out.push_back(m);
    }
    return out;
}

QVariantList Navigator::backHistory() const
{
    QVariantList out;
    int steps = 1;
    for (auto it = back_.rbegin(); it != back_.rend(); ++it) {
        QVariantMap m = Describe(it->location);
        m.insert(QStringLiteral("steps"), steps++);
        out.push_back(m);
    }
    return out;
}

QVariantList Navigator::forwardHistory() const
{
    QVariantList out;
    int steps = 1;
    for (auto it = forward_.rbegin(); it != forward_.rend(); ++it) {
        QVariantMap m = Describe(it->location);
        m.insert(QStringLiteral("steps"), steps++);
        out.push_back(m);
    }
    return out;
}

void Navigator::setBusy(bool busy)
{
    if (busy_ != busy) {
        busy_ = busy;
        Q_EMIT busyChanged();
    }
}

void Navigator::setError(const QString& error)
{
    if (error_ != error) {
        error_ = error;
        Q_EMIT errorChanged();
    }
}

void Navigator::start(std::function<Resolved()> work, const QString& text)
{
    const quint64 generation = ++generation_;
    setBusy(true);
    sexton::RunAsync(this, std::move(work), [this, generation, text](Resolved r) {
        if (generation != generation_) {
            return;  // superseded while the shell was answering
        }
        setBusy(false);
        if (!r.error.isEmpty() || !r.entry.location.valid()) {
            const QString why = r.error.isEmpty() ? QStringLiteral("That location is not available.") : r.error;
            setError(why);
            Q_EMIT navigationFailed(text, why);
            return;
        }
        commit(std::move(r.entry), r.select, true);
    });
}

void Navigator::commit(Entry entry, const QString& select, bool record)
{
    // Arriving where we already are (a refresh, a crumb for this folder)
    // updates names without growing the history.
    if (record && current_.location.valid() && !current_.location.equals(entry.location)) {
        back_.push_back(std::move(current_));
        if (back_.size() > kMaxHistory) {
            back_.erase(back_.begin());
        }
        forward_.clear();
    }
    current_ = std::move(entry);
    selection_ = select;
    crumb_cancel_.cancel();
    setError({});
    Q_EMIT locationChanged();
    Q_EMIT historyChanged();
}

void Navigator::navigate(const QString& text)
{
    const Location current = current_.location;
    start(
        [text, current]() {
            Resolved out;
            const address::Resolution r = address::Resolve(text, current);
            out.error = r.error;
            out.select = r.select;
            if (r.error.isEmpty()) {
                out.entry.location = r.location;
                out.entry.crumbs = shell::Ancestors(r.location);
            }
            return out;
        },
        text);
}

void Navigator::navigateTo(const Location& location)
{
    if (!location.valid()) {
        return;
    }
    start(
        [location]() {
            Resolved out;
            // Re-read from the ID list: names may have changed since the
            // Location was made, and a folder that has gone should fail here.
            const QByteArray bytes = location.idList();
            const Location fresh = shell::FromIdList(AsIdList(bytes));
            if (!fresh.valid()) {
                out.error = QStringLiteral("“%1” is no longer available.").arg(location.displayName());
                return out;
            }
            out.entry.location = fresh;
            out.entry.crumbs = shell::Ancestors(fresh);
            return out;
        },
        location.addressText());
}

void Navigator::goBack(int steps)
{
    if (steps < 1 || static_cast<std::size_t>(steps) > back_.size()) {
        return;
    }
    ++generation_;  // whatever was resolving is no longer wanted
    setBusy(false);
    for (int i = 0; i < steps; ++i) {
        forward_.push_back(std::move(current_));
        current_ = std::move(back_.back());
        back_.pop_back();
    }
    selection_.clear();
    setError({});
    Q_EMIT locationChanged();
    Q_EMIT historyChanged();
}

void Navigator::goForward(int steps)
{
    if (steps < 1 || static_cast<std::size_t>(steps) > forward_.size()) {
        return;
    }
    ++generation_;
    setBusy(false);
    for (int i = 0; i < steps; ++i) {
        back_.push_back(std::move(current_));
        current_ = std::move(forward_.back());
        forward_.pop_back();
    }
    selection_.clear();
    setError({});
    Q_EMIT locationChanged();
    Q_EMIT historyChanged();
}

void Navigator::goUp()
{
    goToCrumb(static_cast<int>(current_.crumbs.size()) - 2);
}

void Navigator::goToCrumb(int index)
{
    if (index < 0 || static_cast<std::size_t>(index) >= current_.crumbs.size()) {
        return;
    }
    if (static_cast<std::size_t>(index) == current_.crumbs.size() - 1) {
        return;  // already here
    }
    ++generation_;
    setBusy(false);
    Entry up;
    up.location = current_.crumbs[static_cast<std::size_t>(index)];
    up.crumbs.assign(current_.crumbs.begin(), current_.crumbs.begin() + index + 1);
    commit(std::move(up), {}, true);
}

void Navigator::goHome()
{
    start(
        []() {
            Resolved out;
            out.entry.location = shell::Home();
            out.entry.crumbs = shell::Ancestors(out.entry.location);
            return out;
        },
        QStringLiteral("Home"));
}

void Navigator::followLink(const QString& path)
{
    const quint64 generation = ++generation_;
    setBusy(true);
    sexton::RunAsync(
        this,
        [path]() {
            Resolved out;
            const Location target = shell::LinkTarget(path);
            if (target.valid() && (target.attributes() & SFGAO_FOLDER)) {
                out.entry.location = target;
                out.entry.crumbs = shell::Ancestors(target);
            } else {
                // Not a folder: the path it points at, if any, rides in select.
                out.select = target.path();
            }
            return out;
        },
        [this, generation, path](Resolved r) {
            if (generation != generation_) {
                return;
            }
            setBusy(false);
            if (!r.entry.location.valid()) {
                Q_EMIT linkNotFolder(path, r.select);
                return;
            }
            commit(std::move(r.entry), {}, true);
        });
}

void Navigator::requestCrumbChildren(int index)
{
    if (index < 0 || static_cast<std::size_t>(index) >= current_.crumbs.size()) {
        return;
    }
    crumb_cancel_.cancel();
    crumb_cancel_ = sexton::CancelToken();
    const sexton::CancelToken cancel = crumb_cancel_;
    const Location crumb = current_.crumbs[static_cast<std::size_t>(index)];
    sexton::RunAsync(
        this, [crumb, cancel]() { return shell::ChildFolders(crumb, cancel, false); },
        [this, index, cancel](std::vector<Location> children) {
            if (cancel.cancelled()) {
                return;
            }
            QVariantList list;
            for (const auto& c : children) {
                list.push_back(Describe(c));
            }
            Q_EMIT crumbChildrenReady(index, list);
        });
}

}  // namespace sexton::files
