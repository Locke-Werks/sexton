// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include "search_model.h"

#include <QString>

namespace sexton::files {

// Searches through the Windows Search index: its OLE DB provider
// (Search.CollatorDSO) with SCOPE set to the root, so a whole drive answers
// in the time the walk takes to open its first folders.
//
// The index only knows what its crawl scope covers, so the provider first
// asks the catalog whether the root is in scope, and hands the query to the
// walker when it is not, when the service is stopped or disabled, or when
// the query fails before its first hit. Every hit is checked on disk before
// it is reported: the index can lag behind a delete or a rename, and the
// check is also what fills in attributes, size and type the same way a
// folder listing does.
//
// Differences from the walk that remain: folders the user excluded from the
// index under an included root are missing, and items inside hidden folders
// can appear when the index holds them.
class WindowsSearchProvider final : public SearchProvider {
public:
    long run(const SearchQuery& query, const sexton::CancelToken& cancel, const HitSink& sink) override;

    // Whether the system index covers `root` (a folder on disk) and the
    // service is there to answer. COM thread; talks to SearchIndexer.exe.
    [[nodiscard]] static bool Covers(const QString& root);

    // The SQL for one query, for the tests.
    [[nodiscard]] static QString BuildSql(const SearchQuery& query);
    // A name pattern as a LIKE operand: * and ? become % and _, the
    // characters LIKE treats specially are bracketed, plain text matches
    // anywhere in the name.
    [[nodiscard]] static QString LikePattern(const QString& text);

private:
    NameSearchProvider walker_;
};

}  // namespace sexton::files
