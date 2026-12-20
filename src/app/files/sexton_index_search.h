// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include "search_model.h"
#include "windows_search.h"

#include <functional>

namespace sexton::files {

// Searches through sexton-indexd (\\.\pipe\sexton-index), which reads the
// NTFS change journal and so knows about a file within a second of it
// landing. When the service is not reachable the query goes to the Windows
// Search provider, which in turn falls back to the walk.
//
// The service has no scope operator, so hits are filtered to the root here,
// and every hit is checked on disk for the same reasons the Windows Search
// provider checks them.
class SextonIndexProvider final : public SearchProvider {
public:
    // For roots on the agent-server share: names from the agent's mirrored
    // index, or nothing when it is offline. Called on a pool thread; the
    // callee marshals to wherever the agent lives.
    using ShareSearch = std::function<std::vector<QString>(const QString& root, const QString& text, int limit)>;
    static void SetShareSearch(ShareSearch fn);

    long run(const SearchQuery& query, const sexton::CancelToken& cancel, const HitSink& sink) override;

    // The words handed to the service: wildcards are a name pattern here
    // but mean nothing to the index, so they split the text into words.
    [[nodiscard]] static QString IndexText(const QString& text);
    // The query the service gets: the words plus an in: filter for the root.
    [[nodiscard]] static QString ScopedText(const QString& root, const QString& words);
    // The on-disk recheck for an index hit: every word is in the name (a
    // ".x" word matches the extension), as the service matched it. The
    // whole text as one substring would drop "report pdf".
    [[nodiscard]] static bool WordsMatch(const QString& name, const QString& text);

private:
    WindowsSearchProvider fallback_;
    NameSearchProvider walk_;
};

}  // namespace sexton::files
