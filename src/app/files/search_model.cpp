// SPDX-License-Identifier: GPL-3.0-or-later
#include "search_model.h"
#include "sexton_index_search.h"

#include "com_util.h"
#include "gui_post.h"
#include "image_ids.h"
#include "windows_search.h"

#include <QDateTime>
#include <QDir>
#include <QRegularExpression>

#include <optional>

#include <windows.h>

#include <shlwapi.h>

namespace sexton::files {

namespace {

constexpr std::size_t kBatch = 200;
constexpr ULONGLONG kFlushMs = 100;

}  // namespace

bool NameMatches(const QString& name, const QString& text)
{
    if (text.isEmpty()) {
        return false;
    }
    if (text.contains(u'*') || text.contains(u'?')) {
        return PathMatchSpecW(reinterpret_cast<PCWSTR>(name.utf16()), reinterpret_cast<PCWSTR>(text.utf16()));
    }
    // Per word, so "report pdf" finds "Quarterly Report.pdf" the way the index does.
    const QStringList words = text.split(u' ', Qt::SkipEmptyParts);
    if (words.isEmpty()) {
        return false;
    }
    const qsizetype dot = name.lastIndexOf(u'.');
    const QStringView ext = dot > 0 ? QStringView(name).mid(dot) : QStringView();
    for (const QString& w : words) {
        // "ext:png,jpg" as the index service reads it, so a search started
        // from the strip means the same thing when the walk answers it.
        if (w.startsWith(u"ext:", Qt::CaseInsensitive)) {
            const QStringView have = ext.isEmpty() ? QStringView() : ext.mid(1);
            bool any = false;
            for (const QString& e : w.mid(4).split(QRegularExpression(QStringLiteral("[,;]")), Qt::SkipEmptyParts)) {
                QStringView want(e);
                while (want.startsWith(u'.')) {
                    want = want.mid(1);
                }
                if (!want.isEmpty() && have.compare(want, Qt::CaseInsensitive) == 0) {
                    any = true;
                    break;
                }
            }
            if (!any) {
                return false;
            }
        } else if (w.size() > 1 && w.startsWith(u'.')) {
            if (!ext.startsWith(w, Qt::CaseInsensitive)) {
                return false;
            }
        } else if (!name.contains(w, Qt::CaseInsensitive)) {
            return false;
        }
    }
    return true;
}

RegexMatcher::RegexMatcher(const QString& pattern)
{
    QString p;
    for (qsizetype k = 0; k < pattern.size(); ++k) {
        const QChar c = pattern.at(k);
        if (c == u'\\' && k + 1 < pattern.size()) {
            const QChar n = pattern.at(k + 1);
            if (n == u'\\' || n == u'/') {
                pathMode = true;
                p += QStringLiteral("\\\\");
            } else {
                p += c;
                p += n;
            }
            ++k;
        } else if (c == u'/') {
            pathMode = true;
            p += QStringLiteral("\\\\");
        } else {
            p += c;
        }
    }
    re = QRegularExpression(p, QRegularExpression::CaseInsensitiveOption | QRegularExpression::UseUnicodePropertiesOption);
    if (!re.isValid()) {
        error = QStringLiteral("pattern doesn't parse: %1").arg(re.errorString().toLower());
    }
}

bool RegexMatcher::matches(const QString& folder, const QString& name) const
{
    if (!error.isEmpty()) {
        return false;
    }
    if (pathMode) {
        QString full = folder;
        if (!full.endsWith(u'\\')) {
            full += u'\\';
        }
        return re.match(full + name).hasMatch();
    }
    return re.match(name).hasMatch();
}

long NameSearchProvider::run(const SearchQuery& query, const sexton::CancelToken& cancel, const HitSink& sink)
{
    std::vector<QString> pending{query.root};
    std::vector<SearchHit> batch;
    SearchProgress progress;
    if (query.mode == SearchMode::Meaning) {
        progress.error = QStringLiteral("meaning search needs the sexton index service, which can't be reached");
        sink({}, progress);
        return S_OK;
    }
    std::optional<RegexMatcher> regex;
    if (query.mode == SearchMode::Regex) {
        regex.emplace(query.text);
        if (!regex->error.isEmpty()) {
            progress.error = regex->error;
            sink({}, progress);
            return S_OK;
        }
    }
    ULONGLONG last = GetTickCount64();
    auto flush = [&](bool force) {
        if (force || batch.size() >= kBatch || GetTickCount64() - last >= kFlushMs) {
            sink(std::move(batch), progress);
            batch = {};
            last = GetTickCount64();
        }
    };
    while (!pending.empty()) {
        if (cancel.cancelled()) {
            return E_ABORT;
        }
        const QString dir = std::move(pending.back());
        pending.pop_back();
        ++progress.folders;
        progress.current = dir;
        const std::wstring pattern = JoinPath(dir, QStringLiteral("*")).toStdWString();
        WIN32_FIND_DATAW fd{};
        HANDLE find = FindFirstFileExW(pattern.c_str(), FindExInfoBasic, &fd, FindExSearchNameMatch, nullptr,
                                       FIND_FIRST_EX_LARGE_FETCH);
        if (find == INVALID_HANDLE_VALUE) {
            continue;  // access denied, gone since: not the search's failure
        }
        do {
            if (cancel.cancelled()) {
                FindClose(find);
                return E_ABORT;
            }
            if (fd.cFileName[0] == L'.'
                && (fd.cFileName[1] == 0 || (fd.cFileName[1] == L'.' && fd.cFileName[2] == 0))) {
                continue;
            }
            if (!query.includeHidden && (fd.dwFileAttributes & FILE_ATTRIBUTE_HIDDEN)) {
                continue;
            }
            const QString name = QString::fromWCharArray(fd.cFileName);
            const bool is_dir = (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) != 0;
            if (regex ? regex->matches(dir, name) : NameMatches(name, query.text)) {
                batch.push_back({ItemFromFindData(fd, dir), dir});
            }
            if (is_dir && query.recursive && !(fd.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT)) {
                pending.push_back(JoinPath(dir, name));
            }
            flush(false);
        } while (FindNextFileW(find, &fd));
        FindClose(find);
        flush(false);
    }
    flush(true);
    return S_OK;
}

FolderSearch::FolderSearch(QObject* parent)
    : QAbstractListModel(parent), provider_(std::make_shared<SextonIndexProvider>())
{
}

FolderSearch::~FolderSearch()
{
    cancel_.cancel();
}

void FolderSearch::setProvider(std::shared_ptr<SearchProvider> provider)
{
    provider_ = std::move(provider);
}

void FolderSearch::setRoot(const QString& root)
{
    if (root_ != root) {
        root_ = root;
        Q_EMIT rootChanged();
    }
}

void FolderSearch::setQuery(const QString& query)
{
    if (query_ != query) {
        query_ = query;
        Q_EMIT queryChanged();
    }
}

QString FolderSearch::mode() const
{
    switch (mode_) {
    case SearchMode::Regex:
        return QStringLiteral("regex");
    case SearchMode::Meaning:
        return QStringLiteral("meaning");
    default:
        return QStringLiteral("name");
    }
}

void FolderSearch::setMode(const QString& mode)
{
    const SearchMode m = mode == QLatin1StringView("regex")    ? SearchMode::Regex
                         : mode == QLatin1StringView("meaning")? SearchMode::Meaning
                                                 : SearchMode::Name;
    if (m != mode_) {
        mode_ = m;
        Q_EMIT modeChanged();
    }
}

void FolderSearch::setIncludeHidden(bool on)
{
    if (include_hidden_ != on) {
        include_hidden_ = on;
        Q_EMIT includeHiddenChanged();
    }
}

void FolderSearch::setRunning(bool on)
{
    if (running_ != on) {
        running_ = on;
        Q_EMIT runningChanged();
    }
}

void FolderSearch::cancel()
{
    cancel_.cancel();
    ++generation_;
    setRunning(false);
}

void FolderSearch::start()
{
    cancel();
    beginResetModel();
    hits_.clear();
    endResetModel();
    progress_ = {};
    Q_EMIT countChanged();
    Q_EMIT progressChanged();
    if (root_.isEmpty() || query_.trimmed().isEmpty()) {
        Q_EMIT finished();
        return;
    }
    cancel_ = sexton::CancelToken();
    const sexton::CancelToken cancel = cancel_;
    const quint64 generation = generation_;
    // A regex keeps its spaces; leading and trailing ones are still noise.
    // Virtual places such as Home have no path on disk; searching one means
    // searching the user's own folders.
    const bool onDisk = root_.size() >= 2 && (root_.at(1) == u':' || root_.startsWith(u"\\\\"));
    const QString root = onDisk ? root_ : QDir::toNativeSeparators(QDir::homePath());
    const SearchQuery query{root, query_.trimmed(), include_hidden_, true, mode_};
    const std::shared_ptr<SearchProvider> provider = provider_;
    const QPointer<QObject> guard(this);
    setRunning(true);
    sexton::RunAsync(
        this,
        [provider, query, cancel, guard, generation]() {
            return provider->run(query, cancel, [&](std::vector<SearchHit>&& hits, const SearchProgress& p) {
                auto shared = std::make_shared<std::vector<SearchHit>>(std::move(hits));
                PostToGui(guard, [guard, shared, p, generation]() {
                    auto* self = static_cast<FolderSearch*>(guard.data());
                    if (generation != self->generation_) {
                        return;
                    }
                    self->progress_ = p;
                    Q_EMIT self->progressChanged();
                    if (shared->empty()) {
                        return;
                    }
                    const int first = static_cast<int>(self->hits_.size());
                    self->beginInsertRows({}, first, first + static_cast<int>(shared->size()) - 1);
                    for (auto& h : *shared) {
                        self->hits_.push_back(std::move(h));
                    }
                    self->endInsertRows();
                    Q_EMIT self->countChanged();
                });
            });
        },
        [this, generation](long) {
            if (generation != generation_) {
                return;
            }
            setRunning(false);
            Q_EMIT finished();
        });
}

QVariantMap FolderSearch::get(int row) const
{
    QVariantMap out;
    if (row < 0 || static_cast<std::size_t>(row) >= hits_.size()) {
        return out;
    }
    const QModelIndex i = index(row, 0);
    const auto names = roleNames();
    for (auto it = names.begin(); it != names.end(); ++it) {
        out.insert(QString::fromUtf8(it.value()), data(i, it.key()));
    }
    out.insert(QStringLiteral("extension"), hits_[static_cast<std::size_t>(row)].item.extension());
    return out;
}

QStringList FolderSearch::parsingPaths(const QList<int>& rows) const
{
    QStringList out;
    for (int row : rows) {
        if (row >= 0 && static_cast<std::size_t>(row) < hits_.size()) {
            const SearchHit& h = hits_[static_cast<std::size_t>(row)];
            out.push_back(h.item.fullPath(h.folder));
        }
    }
    return out;
}

qint64 FolderSearch::totalSize(const QList<int>& rows) const
{
    qint64 total = 0;
    for (int row : rows) {
        if (row >= 0 && static_cast<std::size_t>(row) < hits_.size()) {
            const FolderItem& item = hits_[static_cast<std::size_t>(row)].item;
            if (!item.isFolder() && item.size > 0) {
                total += item.size;
            }
        }
    }
    return total;
}

int FolderSearch::rowCount(const QModelIndex& parent) const
{
    return parent.isValid() ? 0 : static_cast<int>(hits_.size());
}

QHash<int, QByteArray> FolderSearch::roleNames() const
{
    return {
        {NameRole, "name"},
        {DisplayNameRole, "displayName"},
        {ParsingPathRole, "parsingPath"},
        {FolderRole, "folder"},
        {TypeRole, "typeText"},
        {SizeRole, "size"},
        {DateModifiedRole, "dateModified"},
        {IsFolderRole, "isFolder"},
        {IconSourceRole, "iconSource"},
    };
}

QVariant FolderSearch::data(const QModelIndex& index, int role) const
{
    if (!index.isValid() || index.row() < 0 || static_cast<std::size_t>(index.row()) >= hits_.size()) {
        return {};
    }
    const SearchHit& h = hits_[static_cast<std::size_t>(index.row())];
    switch (role) {
    case Qt::DisplayRole:
    case NameRole:
        return h.item.name;
    case DisplayNameRole:
        return h.item.displayName;
    case ParsingPathRole:
        return h.item.fullPath(h.folder);
    case FolderRole:
        return h.folder;
    case TypeRole:
        return h.item.typeText;
    case SizeRole:
        return static_cast<qlonglong>(h.item.size);
    case DateModifiedRole:
        return h.item.modified ? QVariant(QDateTime::fromMSecsSinceEpoch(h.item.modified)) : QVariant();
    case IsFolderRole:
        return h.item.isFolder();
    case IconSourceRole: {
        if (h.item.is(FolderItem::OwnIcon)) {
            return ids::Item(h.item.isFolder() ? QStringLiteral("folder") : QStringLiteral("file"),
                             h.item.fullPath(h.folder));
        }
        if (h.item.isFolder()) {
            return ids::Type(QStringLiteral("folder"));
        }
        const QString ext = h.item.extension();
        return ext.size() > 1 ? ids::Type(ext) : ids::Stock(QStringLiteral("file"));
    }
    default:
        return {};
    }
}

}  // namespace sexton::files
