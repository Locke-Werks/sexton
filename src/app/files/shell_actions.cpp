// SPDX-License-Identifier: GPL-3.0-or-later
#include "shell_actions.h"

#include "com_util.h"
#include "gui_post.h"
#include "image_ids.h"
#include "image_provider.h"
#include "shell_host_client.h"

#include <QQmlEngine>
#include <QVariantMap>

#include <windows.h>

#include <shellapi.h>

namespace sexton::files {

namespace {

constexpr DWORD kMenuTimeoutMs = 20000;

QString StatusText(std::int32_t status)
{
    if (status == wire::kHostGone) {
        return QStringLiteral("The shell helper is not running.");
    }
    if (status == wire::kTimedOut) {
        return QStringLiteral("The shell helper did not answer in time.");
    }
    if (status == wire::kUnknownToken) {
        return QStringLiteral("That menu has closed.");
    }
    return ErrorText(static_cast<HRESULT>(status));
}

bool NoAssociation(std::int32_t status)
{
    return status == HRESULT_FROM_WIN32(ERROR_NO_ASSOCIATION) || status == HRESULT_FROM_WIN32(SE_ERR_NOASSOC);
}

std::vector<std::wstring> Wide(const QStringList& list)
{
    std::vector<std::wstring> out;
    out.reserve(static_cast<std::size_t>(list.size()));
    for (const QString& s : list) {
        out.push_back(s.toStdWString());
    }
    return out;
}

QVariantList MenuToVariant(const std::vector<wire::MenuItem>& items, const QString& token, int& serial)
{
    QVariantList out;
    for (const auto& item : items) {
        QVariantMap m{
            {QStringLiteral("id"), static_cast<int>(item.id)},
            {QStringLiteral("text"), QString::fromStdWString(item.text)},
            {QStringLiteral("verb"), QString::fromStdWString(item.verb)},
            {QStringLiteral("separator"), (item.flags & wire::kItemSeparator) != 0},
            {QStringLiteral("disabled"), (item.flags & wire::kItemDisabled) != 0},
            {QStringLiteral("checked"), (item.flags & wire::kItemChecked) != 0},
            {QStringLiteral("radio"), (item.flags & wire::kItemRadio) != 0},
            {QStringLiteral("isDefault"), (item.flags & wire::kItemDefault) != 0},
        };
        if (item.icon.valid()) {
            const QString key = QStringLiteral("menu-%1-%2").arg(token).arg(serial++);
            CacheImage(key, ImageFromPixels(item.icon));
            m.insert(QStringLiteral("iconSource"), ids::Cache(key));
        } else {
            m.insert(QStringLiteral("iconSource"), QString());
        }
        m.insert(QStringLiteral("children"), MenuToVariant(item.children, token, serial));
        out.push_back(m);
    }
    return out;
}

}  // namespace

ShellActions::ShellActions(QObject* parent) : QObject(parent) {}

void ShellActions::classBegin()
{
    InstallImageProvider(qmlEngine(this));
}

ShellHostClient& ShellActions::client() const
{
    return client_ ? *client_ : ShellHostClient::instance();
}

bool ShellActions::hostRunning() const
{
    return client().helperPid() != 0;
}

void ShellActions::requestMenu(const QStringList& paths, bool extended)
{
    if (paths.isEmpty()) {
        return;
    }
    wire::MenuRequest request;
    request.paths = Wide(paths);
    request.flags = extended ? wire::kMenuExtended : 0u;
    wire::Writer w;
    request.write(w);
    fetchMenu(w.take());
}

void ShellActions::requestBackgroundMenu(const QString& folder, bool extended)
{
    if (folder.isEmpty()) {
        return;
    }
    wire::MenuRequest request;
    request.paths = {folder.toStdWString()};
    request.flags = wire::kMenuBackground | (extended ? wire::kMenuExtended : 0u);
    wire::Writer w;
    request.write(w);
    fetchMenu(w.take());
}

void ShellActions::fetchMenu(std::vector<std::uint8_t> payload)
{
    const QPointer<QObject> guard(this);
    client().request(
        wire::Op::Menu, std::move(payload),
        [guard](const wire::Reply& reply) {
            wire::MenuReply body;
            wire::Reader reader(reply.payload);
            const bool ok = reply.ok() && body.read(reader);
            const QString token = QString::number(body.token);
            int serial = 0;
            // Converted here, off the GUI thread: icons become cached images.
            const QVariantList items = ok ? MenuToVariant(body.items, token, serial) : QVariantList();
            const QString error = ok ? QString() : StatusText(reply.ok() ? wire::kBadRequest : reply.status);
            PostToGui(guard, [guard, ok, token, items, error]() {
                auto* self = static_cast<ShellActions*>(guard.data());
                Q_EMIT self->hostChanged();
                if (ok) {
                    Q_EMIT self->menuReady(token, items);
                } else {
                    Q_EMIT self->menuFailed(error);
                }
            });
        },
        kMenuTimeoutMs);
}

void ShellActions::simple(const QString& action, int op, std::vector<std::uint8_t> payload)
{
    const QPointer<QObject> guard(this);
    client().request(static_cast<wire::Op>(op), std::move(payload), [guard, action](const wire::Reply& reply) {
        const bool ok = reply.ok();
        const QString error = ok ? QString() : StatusText(reply.status);
        const bool no_assoc = NoAssociation(reply.status);
        PostToGui(guard, [guard, action, ok, error, no_assoc]() {
            auto* self = static_cast<ShellActions*>(guard.data());
            if (ok) {
                Q_EMIT self->actionDone(action);
            } else {
                Q_EMIT self->actionFailed(action, error, no_assoc);
            }
        });
    });
}

void ShellActions::invokeMenuItem(const QString& token, int id, const QPoint& screenPos)
{
    wire::InvokeMenuRequest request;
    request.token = token.toULongLong();
    request.id = static_cast<std::uint32_t>(id);
    request.x = screenPos.x();
    request.y = screenPos.y();
    wire::Writer w;
    request.write(w);
    simple(QStringLiteral("invoke"), static_cast<int>(wire::Op::InvokeMenu), w.take());
}

void ShellActions::releaseMenu(const QString& token)
{
    wire::Writer w;
    w.u64(token.toULongLong());
    client().request(wire::Op::ReleaseMenu, w.take(), nullptr);
}

void ShellActions::requestOpenWith(const QString& path)
{
    wire::PathsRequest request;
    request.paths = {path.toStdWString()};
    wire::Writer w;
    request.write(w);
    const QPointer<QObject> guard(this);
    client().request(
        wire::Op::OpenWithList, w.take(),
        [guard](const wire::Reply& reply) {
            wire::OpenWithReply body;
            wire::Reader reader(reply.payload);
            const bool ok = reply.ok() && body.read(reader);
            const QString token = QString::number(body.token);
            QVariantList handlers;
            for (const auto& h : body.handlers) {
                QString icon;
                if (h.icon.valid()) {
                    const QString key = QStringLiteral("openwith-%1-%2").arg(token).arg(h.index);
                    CacheImage(key, ImageFromPixels(h.icon));
                    icon = ids::Cache(key);
                }
                handlers.push_back(QVariantMap{
                    {QStringLiteral("index"), static_cast<int>(h.index)},
                    {QStringLiteral("name"), QString::fromStdWString(h.name)},
                    {QStringLiteral("id"), QString::fromStdWString(h.id)},
                    {QStringLiteral("recommended"), h.recommended},
                    {QStringLiteral("iconSource"), icon},
                });
            }
            const QString error = ok ? QString() : StatusText(reply.status);
            PostToGui(guard, [guard, ok, token, handlers, error]() {
                auto* self = static_cast<ShellActions*>(guard.data());
                if (ok) {
                    Q_EMIT self->openWithReady(token, handlers);
                } else {
                    Q_EMIT self->actionFailed(QStringLiteral("openWith"), error, false);
                }
            });
        },
        kMenuTimeoutMs);
}

void ShellActions::openWith(const QString& token, int index, const QStringList& paths)
{
    wire::OpenWithInvokeRequest request;
    request.token = token.toULongLong();
    request.index = static_cast<std::uint32_t>(index);
    request.paths = Wide(paths);
    wire::Writer w;
    request.write(w);
    simple(QStringLiteral("openWith"), static_cast<int>(wire::Op::OpenWithInvoke), w.take());
}

void ShellActions::chooseApp(const QString& path)
{
    wire::PathsRequest request;
    request.paths = {path.toStdWString()};
    wire::Writer w;
    request.write(w);
    simple(QStringLiteral("chooseApp"), static_cast<int>(wire::Op::OpenWithDialog), w.take());
}

void ShellActions::showProperties(const QStringList& paths)
{
    if (paths.isEmpty()) {
        return;
    }
    wire::PathsRequest request;
    request.paths = Wide(paths);
    wire::Writer w;
    request.write(w);
    simple(QStringLiteral("properties"), static_cast<int>(wire::Op::Properties), w.take());
}

void ShellActions::open(const QString& path, const QString& verb)
{
    wire::ExecuteRequest request;
    request.path = path.toStdWString();
    request.verb = verb.toStdWString();
    wire::Writer w;
    request.write(w);
    simple(QStringLiteral("open"), static_cast<int>(wire::Op::Execute), w.take());
}

void ShellActions::dropInto(const QString& target, const QStringList& paths, const QByteArray& idList, int effect)
{
    if (target.isEmpty() || (paths.isEmpty() && idList.isEmpty())) {
        return;
    }
    wire::DropRequest request;
    request.target = target.toStdWString();
    request.effect = static_cast<std::uint32_t>(effect);
    request.paths = Wide(paths);
    request.idList.assign(idList.begin(), idList.end());
    wire::Writer w;
    request.write(w);
    simple(QStringLiteral("drop"), static_cast<int>(wire::Op::DropInto), w.take());
}

void ShellActions::invokeVerb(const QStringList& paths, const QString& verb)
{
    if (paths.isEmpty() || verb.isEmpty()) {
        return;
    }
    wire::VerbRequest request;
    request.paths = Wide(paths);
    request.verb = verb.toStdWString();
    wire::Writer w;
    request.write(w);
    simple(QStringLiteral("verb:") + verb, static_cast<int>(wire::Op::InvokeVerb), w.take());
}

}  // namespace sexton::files
