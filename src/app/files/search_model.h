// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include "folder_item.h"

#include "app/worker.h"

#include <QAbstractListModel>
#include <QRegularExpression>
#include <QString>
#include <QtQml/qqmlregistration.h>

#include <functional>
#include <memory>
#include <vector>

namespace sexton::files {

enum class SearchMode { Name, Regex, Meaning };

struct SearchHit {
    FolderItem item;
    QString folder;  // the directory holding it
};

struct SearchQuery {
    QString root;         // a folder on disk
    QString text;         // words of the name, a pattern with * and ?, or a regex (mode)
    bool includeHidden = false;
    bool recursive = true;
    SearchMode mode = SearchMode::Name;
};

struct SearchProgress {
    int folders = 0;
    QString current;
    bool indexed = false;  // the system index answered, not the walk
    bool partial = false;  // regex over the index ran out of time: hits so far
    QString error;         // lowercase, shown under the search box
};

// The seam for ways to search. NameSearchProvider walks the tree;
// WindowsSearchProvider (windows_search.h) asks the system index and is the
// default, falling back to the walk for roots the index does not cover.
class SearchProvider {
public:
    using HitSink = std::function<void(std::vector<SearchHit>&&, const SearchProgress&)>;
    virtual ~SearchProvider() = default;
    // Pool thread. Streams hits in batches; returns when done or cancelled.
    virtual long run(const SearchQuery& query, const sexton::CancelToken& cancel, const HitSink& sink) = 0;
};

// Names only, by walking the tree with FindFirstFileEx. Does not follow
// junctions or symbolic links to directories, which is how a walk ends up in
// a loop (or on another volume the user did not ask about).
class NameSearchProvider final : public SearchProvider {
public:
    long run(const SearchQuery& query, const sexton::CancelToken& cancel, const HitSink& sink) override;
};

// Every space-separated word is in the name, case-insensitively; a word
// starting with "." matches the start of the extension. A text holding * or
// ? is one wildcard pattern over the whole name instead.
[[nodiscard]] bool NameMatches(const QString& name, const QString& text);

// A regex for the walk (the index has its own engine). Path mode when the
// pattern holds / or an escaped backslash: it then sees the full path.
struct RegexMatcher {
    QRegularExpression re;
    bool pathMode = false;
    QString error;  // "pattern doesn't parse: ..." when invalid
    explicit RegexMatcher(const QString& pattern);
    [[nodiscard]] bool matches(const QString& folder, const QString& name) const;
};

// Search within a folder tree by name, as a model of the hits found so far.
class FolderSearch : public QAbstractListModel {
    Q_OBJECT
    QML_ELEMENT
    // A folder on disk.
    Q_PROPERTY(QString root READ root WRITE setRoot NOTIFY rootChanged FINAL)
    Q_PROPERTY(QString query READ query WRITE setQuery NOTIFY queryChanged FINAL)
    Q_PROPERTY(bool includeHidden READ includeHidden WRITE setIncludeHidden NOTIFY includeHiddenChanged FINAL)
    Q_PROPERTY(bool running READ running NOTIFY runningChanged FINAL)
    Q_PROPERTY(int count READ count NOTIFY countChanged FINAL)
    Q_PROPERTY(int foldersSearched READ foldersSearched NOTIFY progressChanged FINAL)
    Q_PROPERTY(QString currentFolder READ currentFolder NOTIFY progressChanged FINAL)
    // The running or last search was answered by the system index.
    Q_PROPERTY(bool indexed READ indexed NOTIFY progressChanged FINAL)
    // "name", "regex" or "meaning".
    Q_PROPERTY(QString mode READ mode WRITE setMode NOTIFY modeChanged FINAL)
    Q_PROPERTY(QString error READ error NOTIFY progressChanged FINAL)
    Q_PROPERTY(bool partial READ partial NOTIFY progressChanged FINAL)

public:
    enum Role {
        NameRole = Qt::UserRole + 1,
        DisplayNameRole,
        ParsingPathRole,
        FolderRole,
        TypeRole,
        SizeRole,
        DateModifiedRole,
        IsFolderRole,
        IconSourceRole,
    };
    Q_ENUM(Role)

    explicit FolderSearch(QObject* parent = nullptr);
    ~FolderSearch() override;

    int rowCount(const QModelIndex& parent = {}) const override;
    QVariant data(const QModelIndex& index, int role) const override;
    QHash<int, QByteArray> roleNames() const override;

    [[nodiscard]] QString root() const { return root_; }
    void setRoot(const QString& root);
    [[nodiscard]] QString query() const { return query_; }
    void setQuery(const QString& query);
    [[nodiscard]] bool includeHidden() const { return include_hidden_; }
    void setIncludeHidden(bool on);
    [[nodiscard]] bool running() const { return running_; }
    [[nodiscard]] int count() const { return static_cast<int>(hits_.size()); }
    [[nodiscard]] int foldersSearched() const { return progress_.folders; }
    [[nodiscard]] QString currentFolder() const { return progress_.current; }
    [[nodiscard]] bool indexed() const { return progress_.indexed; }
    [[nodiscard]] QString mode() const;
    void setMode(const QString& mode);
    [[nodiscard]] QString error() const { return progress_.error; }
    [[nodiscard]] bool partial() const { return progress_.partial; }

    // Clears the hits and searches root for query; a search in flight is
    // cancelled first.
    Q_INVOKABLE void start();
    Q_INVOKABLE void cancel();
    // Every role of one hit, by role name, as FolderModel::get.
    Q_INVOKABLE QVariantMap get(int row) const;
    Q_INVOKABLE QStringList parsingPaths(const QList<int>& rows) const;
    Q_INVOKABLE qint64 totalSize(const QList<int>& rows) const;

    // WindowsSearchProvider unless the tests say otherwise.
    void setProvider(std::shared_ptr<SearchProvider> provider);

Q_SIGNALS:
    void rootChanged();
    void queryChanged();
    void modeChanged();
    void includeHiddenChanged();
    void runningChanged();
    void countChanged();
    void progressChanged();
    void finished();

private:
    void setRunning(bool on);

    QString root_;
    QString query_;
    SearchMode mode_ = SearchMode::Name;
    bool include_hidden_ = false;
    bool running_ = false;
    SearchProgress progress_;
    std::vector<SearchHit> hits_;
    std::shared_ptr<SearchProvider> provider_;
    sexton::CancelToken cancel_;
    quint64 generation_ = 0;
};

}  // namespace sexton::files
