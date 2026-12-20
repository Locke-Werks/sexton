// SPDX-License-Identifier: GPL-3.0-or-later
#include "search_model.h"
#include "sexton_index_search.h"

#include "com_util.h"
#include "gui_post.h"
#include "image_ids.h"
#include "windows_search.h"

#include <QDateTime>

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
    return name.contains(text, Qt::CaseInsensitive);
}

long NameSearchProvider::run(const SearchQuery& query, const sexton::CancelToken& cancel, const HitSink& sink)
{
    std::vector<QString> pending{query.root};
    std::vector<SearchHit> batch;
    SearchProgress progress;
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
            if (NameMatches(name, query.text)) {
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
    const SearchQuery query{root_, query_.trimmed(), include_hidden_, true};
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
