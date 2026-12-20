// SPDX-License-Identifier: GPL-3.0-or-later
#include "sexton/collections.h"

#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QRegularExpression>
#include <QSaveFile>

#include <windows.h>

#include <vector>

namespace sexton::collections {

QString quoteArgument(const QString &arg)
{
    if (!arg.isEmpty() && !arg.contains(QRegularExpression(QStringLiteral("[ \t\n\v\"]"))))
        return arg;
    QString out = QStringLiteral("\"");
    int backslashes = 0;
    for (const QChar c : arg) {
        if (c == QLatin1Char('\\')) {
            ++backslashes;
            continue;
        }
        if (c == QLatin1Char('"')) {
            out += QString(backslashes * 2 + 1, QLatin1Char('\\'));
            out += c;
        } else {
            out += QString(backslashes, QLatin1Char('\\'));
            out += c;
        }
        backslashes = 0;
    }
    // Backslashes before the closing quote must be doubled or they escape it.
    out += QString(backslashes * 2, QLatin1Char('\\'));
    out += QLatin1Char('"');
    return out;
}

QString expandArguments(const QString &tmpl, const QStringList &paths, int current)
{
    const QString item = QDir::toNativeSeparators(paths.value(current));
    const QFileInfo fi(item);
    auto value = [&](QStringView token) -> std::optional<QString> {
        if (token == u"paths") {
            QStringList q;
            for (const auto &p : paths)
                q << quoteArgument(QDir::toNativeSeparators(p));
            return q.join(QLatin1Char(' '));
        }
        if (token == u"path")
            return quoteArgument(item);
        if (token == u"dir")
            return quoteArgument(QDir::toNativeSeparators(fi.absolutePath()));
        if (token == u"name")
            return quoteArgument(fi.fileName());
        return std::nullopt;
    };

    QString out;
    for (qsizetype i = 0; i < tmpl.size();) {
        if (tmpl.at(i) == QLatin1Char('{')) {
            const qsizetype close = tmpl.indexOf(QLatin1Char('}'), i);
            if (close > i) {
                if (auto v = value(QStringView(tmpl).mid(i + 1, close - i - 1))) {
                    // "{path}" written by the user: drop their quotes, ours replace them.
                    const bool wrapped = i > 0 && tmpl.at(i - 1) == QLatin1Char('"') && close + 1 < tmpl.size()
                                      && tmpl.at(close + 1) == QLatin1Char('"') && out.endsWith(QLatin1Char('"'));
                    if (wrapped)
                        out.chop(1);
                    out += *v;
                    i = close + 1 + (wrapped ? 1 : 0);
                    continue;
                }
            }
        }
        out += tmpl.at(i++);
    }
    return out;
}

std::vector<Invocation> buildInvocations(const CustomAction &action, const QStringList &paths)
{
    std::vector<Invocation> out;
    if (action.program.isEmpty() || paths.isEmpty())
        return out;
    const QString program = quoteArgument(QDir::toNativeSeparators(action.program));
    auto make = [&](int current) {
        Invocation inv;
        const QString args = expandArguments(action.arguments, paths, current);
        inv.commandLine = args.isEmpty() ? program : program + QLatin1Char(' ') + args;
        inv.workingDir = action.workingDir.isEmpty()
            ? QDir::toNativeSeparators(QFileInfo(paths.value(current)).absolutePath())
            : QDir::toNativeSeparators(action.workingDir);
        out.push_back(std::move(inv));
    };
    if (action.perItem)
        for (int i = 0; i < paths.size(); ++i)
            make(i);
    else
        make(0);
    return out;
}

namespace {

bool processIsElevated()
{
    HANDLE token = nullptr;
    if (!OpenProcessToken(GetCurrentProcess(), TOKEN_QUERY, &token))
        return false;
    TOKEN_ELEVATION e{};
    DWORD len = 0;
    const bool ok = GetTokenInformation(token, TokenElevation, &e, sizeof e, &len);
    CloseHandle(token);
    return ok && e.TokenIsElevated;
}

// The desktop shell runs with the user's filtered token; borrowing it is the
// documented way for an elevated process to start something unelevated.
HANDLE shellPrimaryToken()
{
    HWND shell = GetShellWindow();
    if (!shell)
        return nullptr;
    DWORD pid = 0;
    GetWindowThreadProcessId(shell, &pid);
    HANDLE proc = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid);
    if (!proc)
        return nullptr;
    HANDLE tok = nullptr, dup = nullptr;
    if (OpenProcessToken(proc, TOKEN_DUPLICATE, &tok)) {
        DuplicateTokenEx(tok, TOKEN_QUERY | TOKEN_ASSIGN_PRIMARY | TOKEN_DUPLICATE | TOKEN_ADJUST_DEFAULT
                                  | TOKEN_ADJUST_SESSIONID,
                         nullptr, SecurityImpersonation, TokenPrimary, &dup);
        CloseHandle(tok);
    }
    CloseHandle(proc);
    return dup;
}

QString lastError()
{
    wchar_t *msg = nullptr;
    const DWORD code = GetLastError();
    FormatMessageW(FORMAT_MESSAGE_ALLOCATE_BUFFER | FORMAT_MESSAGE_FROM_SYSTEM | FORMAT_MESSAGE_IGNORE_INSERTS,
                   nullptr, code, 0, reinterpret_cast<LPWSTR>(&msg), 0, nullptr);
    QString s = msg ? QString::fromWCharArray(msg).trimmed() : QString::number(code);
    LocalFree(msg);
    return s.toLower();
}

} // namespace

int launch(const CustomAction &action, const QStringList &paths, QStringList *errors)
{
    int started = 0;
    const bool elevated = processIsElevated();
    HANDLE token = elevated ? shellPrimaryToken() : nullptr;
    if (elevated && !token) {
        if (errors)
            *errors << QStringLiteral("%1: no unelevated shell to launch through").arg(action.name.toLower());
        return 0;
    }
    for (const auto &inv : buildInvocations(action, paths)) {
        // CreateProcessW may write into lpCommandLine, so it needs its own buffer.
        std::vector<wchar_t> cmd(inv.commandLine.size() + 1, 0);
        inv.commandLine.toWCharArray(cmd.data());
        STARTUPINFOW si{sizeof si};
        PROCESS_INFORMATION pi{};
        const auto cwd = reinterpret_cast<LPCWSTR>(inv.workingDir.utf16());
        const BOOL ok = token
            ? CreateProcessWithTokenW(token, 0, nullptr, cmd.data(), CREATE_UNICODE_ENVIRONMENT, nullptr, cwd, &si, &pi)
            : CreateProcessW(nullptr, cmd.data(), nullptr, nullptr, FALSE, CREATE_UNICODE_ENVIRONMENT, nullptr, cwd, &si, &pi);
        if (ok) {
            CloseHandle(pi.hThread);
            CloseHandle(pi.hProcess);
            ++started;
        } else if (errors) {
            *errors << QStringLiteral("%1: %2").arg(action.name.toLower(), lastError());
        }
    }
    if (token)
        CloseHandle(token);
    return started;
}

QJsonObject toJson(const CustomAction &a)
{
    return {
        {QStringLiteral("name"), a.name},
        {QStringLiteral("program"), a.program},
        {QStringLiteral("arguments"), a.arguments},
        {QStringLiteral("perItem"), a.perItem},
        {QStringLiteral("workingDir"), a.workingDir},
    };
}

CustomAction actionFromJson(const QJsonObject &o)
{
    CustomAction a;
    a.name = o.value(QStringLiteral("name")).toString();
    a.program = o.value(QStringLiteral("program")).toString();
    a.arguments = o.value(QStringLiteral("arguments")).toString();
    a.perItem = o.value(QStringLiteral("perItem")).toBool(true);
    a.workingDir = o.value(QStringLiteral("workingDir")).toString();
    return a;
}

ActionStore::ActionStore(QString storePath) : m_store(std::move(storePath)) {}

bool ActionStore::load()
{
    actions.clear();
    QFile f(m_store);
    if (!f.exists())
        return true;
    if (!f.open(QIODevice::ReadOnly))
        return false;
    const auto doc = QJsonDocument::fromJson(f.readAll());
    if (!doc.isObject())
        return false;
    for (const auto &v : doc.object().value(QStringLiteral("actions")).toArray()) {
        auto a = actionFromJson(v.toObject());
        if (!a.name.isEmpty() && !a.program.isEmpty())
            actions.push_back(std::move(a));
    }
    return true;
}

bool ActionStore::save() const
{
    QJsonArray arr;
    for (const auto &a : actions)
        arr.append(toJson(a));
    QSaveFile f(m_store);
    if (!f.open(QIODevice::WriteOnly))
        return false;
    f.write(QJsonDocument(QJsonObject{{QStringLiteral("version"), 1}, {QStringLiteral("actions"), arr}})
                .toJson(QJsonDocument::Indented));
    return f.commit();
}

} // namespace sexton::collections
