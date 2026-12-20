// SPDX-License-Identifier: GPL-3.0-or-later
#include "sexton/launcher.h"

#include <QFileInfo>
#include <QRegularExpression>

#include <algorithm>

using namespace Qt::StringLiterals;

namespace sexton::launcher {

namespace {

bool IsSeparator(QChar c)
{
    return !c.isLetterOrNumber();
}

bool AtWordStart(const QString& key, qsizetype i)
{
    return i == 0 || IsSeparator(key.at(i - 1));
}

QString Initials(const QString& key)
{
    QString out;
    for (qsizetype i = 0; i < key.size(); ++i) {
        if (!IsSeparator(key.at(i)) && AtWordStart(key, i)) {
            out.append(key.at(i));
        }
    }
    return out;
}

QStringList Words(const QString& s)
{
    QStringList out;
    QString cur;
    for (QChar c : s) {
        if (IsSeparator(c)) {
            if (!cur.isEmpty()) {
                out << cur;
                cur.clear();
            }
        } else {
            cur.append(c);
        }
    }
    if (!cur.isEmpty()) {
        out << cur;
    }
    return out;
}

}  // namespace

QString SearchKey(const QString& text)
{
    // Decomposed and stripped of combining marks, so "cafe" finds "Café".
    const QString decomposed = text.normalized(QString::NormalizationForm_KD).toCaseFolded();
    QString out;
    out.reserve(decomposed.size());
    for (QChar c : decomposed) {
        if (c.category() != QChar::Mark_NonSpacing) {
            out.append(c);
        }
    }
    return out.simplified();
}

int MatchScore(const QString& key, const QString& needle)
{
    if (needle.isEmpty()) {
        return match::kNone;
    }
    if (key == needle) {
        return match::kExact;
    }
    if (key.startsWith(needle)) {
        return match::kPrefix;
    }
    for (qsizetype i = key.indexOf(needle, 1); i > 0; i = key.indexOf(needle, i + 1)) {
        if (AtWordStart(key, i)) {
            return match::kWordPrefix;
        }
    }
    const QStringList words = Words(needle);
    if (words.size() > 1) {
        bool all = true;
        for (const QString& w : words) {
            if (!key.contains(w)) {
                all = false;
                break;
            }
        }
        if (all) {
            return match::kAllWords;
        }
    }
    if (key.contains(needle)) {
        return match::kSubstring;
    }
    // One letter would hit half the catalog through initials alone.
    if (needle.size() >= 2 && !needle.contains(u' ') && Initials(key).startsWith(needle)) {
        return match::kInitials;
    }
    return match::kNone;
}

bool IsStrongMatch(const QString& key, const QString& needle)
{
    const QStringList typed = Words(needle);
    if (typed.isEmpty()) {
        return false;
    }
    const QStringList name = Words(key);
    for (const QString& t : typed) {
        const bool hit = std::any_of(name.cbegin(), name.cend(), [&](const QString& w) { return w.startsWith(t); });
        if (!hit) {
            return false;
        }
    }
    return true;
}

bool LooksLikeQuestion(const QString& text)
{
    const QString t = text.trimmed();
    if (t.isEmpty()) {
        return false;
    }
    if (t.endsWith(u'?')) {
        return true;
    }
    static const QStringList kStarters = {u"how"_s,  u"what"_s,  u"why"_s, u"who"_s, u"when"_s,
                                          u"where"_s, u"can"_s, u"is"_s,  u"does"_s};
    const QString first = t.section(u' ', 0, 0).toCaseFolded();
    // A lone word is a name being typed ("is" could be the start of
    // "isolate"), not yet a question.
    return t.contains(u' ') && kStarters.contains(first);
}

QString AsWebAddress(const QString& text)
{
    const QString t = text.trimmed();
    if (t.isEmpty() || t.contains(u' ')) {
        return {};
    }
    static const QRegularExpression kScheme(u"^https?://\\S+$"_s, QRegularExpression::CaseInsensitiveOption);
    if (kScheme.match(t).hasMatch()) {
        return t;
    }
    // host.tld with a letters-only TLD of 2+ chars, optional port and path.
    // A file name like notes.md would also fit, so the TLD must not be a
    // common file extension.
    static const QRegularExpression kHost(
        u"^(www\\.)?([a-z0-9-]+\\.)+([a-z]{2,24})(:\\d+)?(/\\S*)?$"_s, QRegularExpression::CaseInsensitiveOption);
    const auto m = kHost.match(t);
    if (!m.hasMatch()) {
        return {};
    }
    static const QStringList kFileExt = {u"md"_s,  u"txt"_s, u"exe"_s, u"cpp"_s, u"py"_s,  u"js"_s,
                                         u"pdf"_s, u"doc"_s, u"zip"_s, u"png"_s, u"jpg"_s, u"json"_s,
                                         u"log"_s, u"h"_s,   u"rs"_s,  u"ts"_s,  u"lnk"_s, u"ini"_s};
    if (m.captured(5).isEmpty() && kFileExt.contains(m.captured(3).toLower())) {
        return {};
    }
    return u"https://"_s + t;
}

void ClassifyPath(Item& item, bool isDir)
{
    if (isDir) {
        item.kind = ItemKind::Folder;
        item.hueKey = u"folder"_s;
        return;
    }
    const QString ext = QFileInfo(item.target).suffix().toLower();
    static const QStringList kArchive = {u"zip"_s, u"7z"_s,  u"rar"_s, u"tar"_s, u"gz"_s,  u"tgz"_s,
                                         u"bz2"_s, u"xz"_s,  u"zst"_s, u"cab"_s, u"iso"_s, u"lzh"_s};
    static const QStringList kProgram = {u"exe"_s, u"lnk"_s, u"bat"_s, u"cmd"_s, u"msi"_s, u"ps1"_s,
                                         u"com"_s, u"appref-ms"_s};
    static const QStringList kCode = {u"c"_s,  u"cpp"_s, u"h"_s,    u"hpp"_s,  u"cs"_s, u"rs"_s,  u"py"_s,
                                      u"js"_s, u"ts"_s,  u"go"_s,   u"java"_s, u"qml"_s, u"html"_s, u"css"_s};
    static const QStringList kDocs = {u"md"_s, u"txt"_s, u"pdf"_s, u"doc"_s, u"docx"_s, u"rtf"_s, u"odt"_s};
    static const QStringList kImage = {u"png"_s, u"jpg"_s, u"jpeg"_s, u"gif"_s, u"webp"_s, u"bmp"_s, u"svg"_s, u"ico"_s};
    static const QStringList kVideo = {u"mp4"_s, u"mkv"_s, u"mov"_s, u"avi"_s, u"webm"_s};
    static const QStringList kAudio = {u"mp3"_s, u"wav"_s, u"flac"_s, u"ogg"_s, u"m4a"_s};
    item.kind = kArchive.contains(ext) ? ItemKind::Archive : ItemKind::File;
    item.program = kProgram.contains(ext);
    item.hueKey = item.kind == ItemKind::Archive ? u"archive"_s
                  : item.program                ? u"program"_s
                  : kCode.contains(ext)         ? u"code"_s
                  : kDocs.contains(ext)         ? u"docs"_s
                  : kImage.contains(ext)        ? u"image"_s
                  : kVideo.contains(ext)        ? u"video"_s
                  : kAudio.contains(ext)        ? u"audio"_s
                                                : u"data"_s;
}

Ranked Rank(const QString& text, const std::vector<Item>& candidates, const QString& browserName, int limit)
{
    Ranked out;
    const QString trimmed = text.trimmed();
    if (trimmed.isEmpty()) {
        return out;
    }
    const QString needle = SearchKey(trimmed);

    struct Scored {
        const Item* item;
        int score;
        int sortScore;
        int kindOrder;
    };
    std::vector<Scored> hits;
    bool anyApp = false;
    for (const Item& c : candidates) {
        const QString key = c.key.isEmpty() ? SearchKey(c.name) : c.key;
        const int s = MatchScore(key, needle);
        if (s < 0) {
            continue;
        }
        const int order = c.kind == ItemKind::App       ? 0
                          : c.kind == ItemKind::Setting ? 1
                          : c.kind == ItemKind::Folder  ? 2
                                                        : 3;
        hits.push_back({&c, s, s, order});
        anyApp = anyApp || c.kind == ItemKind::App;
    }
    if (anyApp) {
        // Installed apps always outrank loose program files: a stray
        // notepad.exe in Downloads must never beat Notepad. Pushing them
        // below every tier keeps the ordering a strict weak order.
        for (Scored& h : hits) {
            if (h.item->program && h.item->kind != ItemKind::App) {
                h.sortScore -= 1000;
            }
        }
    }
    std::stable_sort(hits.begin(), hits.end(), [](const Scored& a, const Scored& b) {
        if (a.sortScore != b.sortScore) {
            return a.sortScore > b.sortScore;
        }
        if (a.kindOrder != b.kindOrder) {
            return a.kindOrder < b.kindOrder;
        }
        return a.item->name.size() < b.item->name.size();
    });

    bool strong = false;
    bool wholePhrase = false;
    for (const Scored& h : hits) {
        const QString key = h.item->key.isEmpty() ? SearchKey(h.item->name) : h.item->key;
        strong = strong || IsStrongMatch(key, needle);
        wholePhrase = wholePhrase || key.contains(needle);
    }
    const bool webFirst = !strong || (LooksLikeQuestion(trimmed) && !wholePhrase);

    Item web;
    web.kind = ItemKind::Web;
    const QString url = AsWebAddress(trimmed);
    web.target = url.isEmpty() ? trimmed : url;
    web.name = url.isEmpty() ? u"search the web for \u201c%1\u201d"_s.arg(trimmed) : u"open %1"_s.arg(trimmed);
    web.meta = browserName;
    web.hueKey = u"web"_s;

    const int keep = std::min<int>(int(hits.size()), std::max(0, limit - 1));
    if (webFirst) {
        out.items.push_back(web);
        out.webRow = 0;
    }
    for (int i = 0; i < keep; ++i) {
        out.items.push_back(*hits[size_t(i)].item);
        if (out.items.back().key.isEmpty()) {
            out.items.back().key = SearchKey(out.items.back().name);
        }
    }
    if (!webFirst) {
        out.items.push_back(web);
        out.webRow = int(out.items.size()) - 1;
    }
    out.defaultSelection = 0;
    return out;
}

}  // namespace sexton::launcher
