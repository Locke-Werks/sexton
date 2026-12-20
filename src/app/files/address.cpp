// SPDX-License-Identifier: GPL-3.0-or-later
#include "address.h"

#include "com_util.h"
#include "shell_namespace.h"

#include <QRegularExpression>
#include <QStringList>
#include <QUrl>

#include <windows.h>

#include <shlobj.h>

namespace sexton::files::address {

namespace {

bool IsDriveLetter(QChar c)
{
    return (c >= u'A' && c <= u'Z') || (c >= u'a' && c <= u'z');
}

bool StartsWithDrive(const QString& t)
{
    return t.size() >= 2 && IsDriveLetter(t[0]) && t[1] == u':';
}

// Splits off the root ("C:\" or "\\server\share") and folds the rest.
QString Fold(const QString& root, const QString& rest)
{
    QStringList out;
    for (const QString& seg : rest.split(u'\\', Qt::SkipEmptyParts)) {
        if (seg == u".") {
            continue;
        }
        if (seg == u"..") {
            if (!out.isEmpty()) {
                out.removeLast();
            }
            continue;
        }
        out.push_back(seg);
    }
    if (out.isEmpty()) {
        return root;
    }
    QString joined = out.join(u'\\');
    return root.endsWith(u'\\') ? root + joined : root + u'\\' + joined;
}

QString NotFound(const QString& text)
{
    return QStringLiteral("Sexton can't find \u201C%1\u201D. Check the spelling and try again.").arg(text);
}

}  // namespace

QString ExpandEnvironment(const QString& text, bool* complete)
{
    QString out = text;
    if (text.contains(u'%')) {
        const std::wstring in = text.toStdWString();
        const DWORD needed = ExpandEnvironmentStringsW(in.c_str(), nullptr, 0);
        if (needed > 0) {
            std::wstring buffer(needed, L'\0');
            const DWORD n = ExpandEnvironmentStringsW(in.c_str(), buffer.data(), needed);
            if (n > 0 && n <= needed) {
                buffer.resize(n - 1);
                out = QString::fromStdWString(buffer);
            }
        }
    }
    if (complete) {
        // Anything still shaped like %NAME% was not a set variable.
        static const QRegularExpression kLeft(QStringLiteral("%[^%\\\\/:*?\"<>|\\s]+%"));
        *complete = !kLeft.match(out).hasMatch();
    }
    return out;
}

QString NormalizePath(const QString& path)
{
    QString t = path;
    t.replace(u'/', u'\\');
    // Win32 long path and device prefixes name the same places.
    if (t.startsWith(QLatin1String("\\\\?\\UNC\\"), Qt::CaseInsensitive)) {
        t = QStringLiteral("\\\\") + t.mid(8);
    } else if (t.startsWith(QLatin1String("\\\\?\\")) || t.startsWith(QLatin1String("\\\\.\\"))) {
        if (StartsWithDrive(t.mid(4))) {
            t = t.mid(4);
        }
    }
    if (StartsWithDrive(t)) {
        const QString root = t.left(1).toUpper() + QStringLiteral(":\\");
        return Fold(root, t.mid(2));
    }
    if (t.startsWith(QLatin1String("\\\\"))) {
        const QStringList parts = t.mid(2).split(u'\\', Qt::SkipEmptyParts);
        if (parts.isEmpty()) {
            return QStringLiteral("\\\\");
        }
        if (parts.size() == 1) {
            return QStringLiteral("\\\\") + parts[0];
        }
        const QString root = QStringLiteral("\\\\") + parts[0] + u'\\' + parts[1];
        return Fold(root, parts.mid(2).join(u'\\'));
    }
    return t;
}

QString JoinRelative(const QString& base, const QString& relative)
{
    QString rel = relative;
    rel.replace(u'/', u'\\');
    if (rel.startsWith(u'\\')) {
        const QString b = NormalizePath(base);
        QString root;
        if (StartsWithDrive(b)) {
            root = b.left(3);
        } else if (b.startsWith(QLatin1String("\\\\"))) {
            const QStringList parts = b.mid(2).split(u'\\', Qt::SkipEmptyParts);
            root = parts.size() >= 2 ? QStringLiteral("\\\\") + parts[0] + u'\\' + parts[1] : b;
        } else {
            return rel;
        }
        return NormalizePath(root + rel);
    }
    return NormalizePath(JoinPath(base, rel));
}

Parsed Classify(const QString& input)
{
    Parsed p;
    QString t = input.trimmed();
    if (t.size() >= 2 && t.startsWith(u'"') && t.endsWith(u'"')) {
        t = t.mid(1, t.size() - 2).trimmed();
    }
    if (t.isEmpty()) {
        return p;
    }
    bool complete = true;
    t = ExpandEnvironment(t, &complete);
    p.unresolvedVariable = !complete;

    if (t.startsWith(QLatin1String("shell:"), Qt::CaseInsensitive)) {
        p.kind = Kind::ShellName;
        p.text = t;
        p.text.replace(u'/', u'\\');
        return p;
    }
    if (t.startsWith(QLatin1String("::{"))) {
        p.kind = Kind::Clsid;
        p.text = t;
        return p;
    }
    if (t.startsWith(QLatin1String("file:"), Qt::CaseInsensitive)) {
        const QUrl url(t);
        const QString local = url.isLocalFile() ? url.toLocalFile() : QString();
        if (!local.isEmpty()) {
            t = local;
        }
    }
    t.replace(u'/', u'\\');
    if (t.startsWith(QLatin1String("\\\\"))) {
        p.text = NormalizePath(t);
        p.kind = StartsWithDrive(p.text) ? Kind::DrivePath : Kind::Unc;
        return p;
    }
    if (StartsWithDrive(t)) {
        p.kind = Kind::DrivePath;
        p.text = NormalizePath(t);
        return p;
    }
    if (t.startsWith(u'\\') || t.contains(u'\\') || t == u"." || t == u"..") {
        p.kind = Kind::Relative;
        p.text = t;
        return p;
    }
    p.kind = Kind::Name;
    p.text = t;
    return p;
}

Resolution Resolve(const QString& input, const Location& current)
{
    Resolution r;
    const Parsed p = Classify(input);
    if (p.kind == Kind::Empty) {
        r.error = QStringLiteral("Type a location.");
        return r;
    }
    if (p.unresolvedVariable) {
        r.error = NotFound(p.text);
        return r;
    }

    Location loc;
    switch (p.kind) {
    case Kind::ShellName:
    case Kind::Clsid:
    case Kind::DrivePath:
    case Kind::Unc:
        loc = shell::FromParsingName(p.text);
        break;
    case Kind::Relative:
        if (current.isFileSystem()) {
            loc = shell::FromParsingName(JoinRelative(current.path(), p.text));
        }
        break;
    case Kind::Name:
        // A child of the current folder wins over a known folder of the same
        // name, the way Explorer resolves "Downloads" typed in C:\Users\me.
        if (current.isFileSystem()) {
            loc = shell::FromParsingName(JoinPath(current.path(), p.text));
        }
        if (!loc.valid()) {
            loc = shell::KnownFolderByName(p.text);
        }
        break;
    case Kind::Empty:
        break;
    }
    if (!loc.valid()) {
        r.error = NotFound(p.text);
        return r;
    }
    if (!(loc.attributes() & SFGAO_FOLDER)) {
        // A file: open its folder with the file selected.
        const Location parent = shell::Parent(loc);
        if (!parent.valid()) {
            r.error = NotFound(p.text);
            return r;
        }
        r.select = loc.isFileSystem() ? LeafName(loc.path()) : loc.displayName();
        loc = parent;
    }
    r.location = loc;
    return r;
}

}  // namespace sexton::files::address
