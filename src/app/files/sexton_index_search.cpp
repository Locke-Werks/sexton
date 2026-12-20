// SPDX-License-Identifier: GPL-3.0-or-later
#include "sexton_index_search.h"

#include "sexton/index_client.h"

#include <QDir>
#include <QMutex>

#include <windows.h>

namespace sexton::files {

namespace {

constexpr uint32_t kLimit = 5000;
constexpr std::size_t kBatch = 200;

QMutex g_share_mutex;
SextonIndexProvider::ShareSearch g_share;

QString Key(const QString& path)
{
    QString k = QDir::toNativeSeparators(path).toCaseFolded();
    while (k.endsWith(u'\\')) {
        k.chop(1);
    }
    return k;
}

QString Parent(const QString& path)
{
    const qsizetype i = path.lastIndexOf(u'\\');
    if (i < 0) {
        return {};
    }
    return i == 2 && path.at(1) == u':' ? path.left(3) : path.left(i);
}

// FindFirstFileEx on one path: the hit as a folder listing would show it, or
// nothing when it has gone since the index saw it.
bool Probe(const QString& path, const SearchQuery& query, std::vector<SearchHit>& out)
{
    const std::wstring wide = path.toStdWString();
    WIN32_FIND_DATAW fd{};
    HANDLE find = FindFirstFileExW(wide.c_str(), FindExInfoBasic, &fd, FindExSearchNameMatch, nullptr, 0);
    if (find == INVALID_HANDLE_VALUE) {
        return false;
    }
    FindClose(find);
    if (!query.includeHidden && (fd.dwFileAttributes & FILE_ATTRIBUTE_HIDDEN)) {
        return false;
    }
    const QString folder = Parent(path);
    FolderItem item = ItemFromFindData(fd, folder);
    // Regex and meaning hits were matched by the service; re-matching here
    // would need its engine. Existence and hidden still are checked.
    if (query.mode == SearchMode::Name && !SextonIndexProvider::WordsMatch(item.name, query.text)) {
        return false;
    }
    out.push_back({std::move(item), folder});
    return true;
}

}  // namespace

void SextonIndexProvider::SetShareSearch(ShareSearch fn)
{
    QMutexLocker lock(&g_share_mutex);
    g_share = std::move(fn);
}

QString SextonIndexProvider::ScopedText(const QString& root, const QString& words)
{
    QString r = QDir::toNativeSeparators(root);
    // A drive root is the whole volume: no in: filter needed.
    if (r.size() <= 3 && r.size() >= 2 && r.at(1) == u':') {
        return words;
    }
    r.remove(u'"');
    return QStringLiteral("\"in:%1\" %2").arg(r, words);
}

bool SextonIndexProvider::WordsMatch(const QString& name, const QString& text)
{
    if (text.contains(u'*') || text.contains(u'?')) {
        return NameMatches(name, text);
    }
    const qsizetype dot = name.lastIndexOf(u'.');
    const QString ext = dot > 0 ? name.mid(dot) : QString();
    const QStringList words = text.split(u' ', Qt::SkipEmptyParts);
    for (const QString& w : words) {
        // Filters (ext:, size:, in:) were applied by the service.
        if (w.contains(u':') && !w.startsWith(u'.')) {
            continue;
        }
        if (w.startsWith(u'.') && w.size() > 1) {
            if (!ext.startsWith(w, Qt::CaseInsensitive)) {
                return false;
            }
        } else if (!name.contains(w, Qt::CaseInsensitive)) {
            return false;
        }
    }
    return !words.isEmpty();
}

QString SextonIndexProvider::IndexText(const QString& text)
{
    QString t = text;
    t.replace(u'*', u' ').replace(u'?', u' ');
    return t.simplified();
}

long SextonIndexProvider::run(const SearchQuery& query, const sexton::CancelToken& cancel, const HitSink& sink)
{
    const bool byName = query.mode == SearchMode::Name;
    const QString words = byName ? IndexText(query.text) : query.text.trimmed();
    // Windows Search only does LIKE on names; a regex or meaning query without
    // the service walks (regex) or explains itself (meaning).
    auto fallback = [&] { return byName ? fallback_.run(query, cancel, sink) : walk_.run(query, cancel, sink); };
    // The files tests pin the walk: they assert on walk progress and on
    // files made a moment earlier, which the journal may not have shown yet.
    static const bool pinned = qEnvironmentVariableIsSet("SEXTON_SEARCH_NO_SERVICE");
    if (pinned || !query.recursive || words.isEmpty()) {
        return fallback();
    }
    const QString root = Key(query.root);
    const QString prefix = root + u'\\';

    SearchProgress progress;
    progress.indexed = true;
    std::vector<SearchHit> batch;

    // The share is not NTFS-local to this machine: the agent's index covers it.
    if (root.startsWith(u"s:") && !byName) {
        return walk_.run(query, cancel, sink);  // the agent's mirror only matches names
    }
    if (root.startsWith(u"s:")) {
        ShareSearch share;
        {
            QMutexLocker lock(&g_share_mutex);
            share = g_share;
        }
        const std::vector<QString> paths = share ? share(query.root, words, int(kLimit)) : std::vector<QString>{};
        if (paths.empty()) {
            return fallback_.run(query, cancel, sink);  // agent offline: SMB walk
        }
        for (const QString& p : paths) {
            if (cancel.cancelled()) {
                return E_ABORT;
            }
            Probe(QDir::toNativeSeparators(p), query, batch);
            if (batch.size() >= kBatch) {
                sink(std::move(batch), progress);
                batch = {};
            }
        }
        sink(std::move(batch), progress);
        return S_OK;
    }

    index::IndexClient client;
    if (!client.connect(500)) {
        return fallback();
    }
    const index::ClientMode mode = query.mode == SearchMode::Regex     ? index::ClientMode::regex
                                   : query.mode == SearchMode::Meaning ? index::ClientMode::meaning
                                                                       : index::ClientMode::name;
    // Scoped in the service: filtering a global top-N here left a subfolder
    // search with nothing whenever its hits ranked below the rest of the disk.
    auto reply = client.search(ScopedText(query.root, words).toStdWString(), mode, kLimit);
    if (!reply && query.mode == SearchMode::Meaning) {
        // Connected, so the service is there: saying it isn't would send the
        // user to restart something that is running.
        progress.error = QStringLiteral("the sexton index service didn't answer the meaning search; try again");
        sink({}, progress);
        return S_OK;
    }
    if (!reply) {
        return fallback();  // also an older service without opSearchEx
    }
    if (!reply->error.empty()) {
        progress.error = QString::fromStdWString(reply->error);
        sink({}, progress);
        return S_OK;
    }
    progress.partial = reply->partial;
    for (const index::ClientResult& r : reply->results) {
        if (cancel.cancelled()) {
            return E_ABORT;
        }
        const QString path = QString::fromStdWString(r.path);
        const QString key = Key(path);
        if (key == root || !key.startsWith(prefix)) {
            continue;
        }
        Probe(path, query, batch);
        if (batch.size() >= kBatch) {
            sink(std::move(batch), progress);
            batch = {};
        }
    }
    sink(std::move(batch), progress);
    return S_OK;
}

}  // namespace sexton::files
