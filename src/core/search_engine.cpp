#include "doc_finder/search_engine.hpp"

#include <utility>

namespace doc_finder {

SearchEngine::SearchEngine(InvertedIndex index) : index_(std::move(index)) {}

std::vector<SearchResult> SearchEngine::search(std::string_view query, std::size_t limit) const {
    SearchOptions options;
    options.limit = limit;
    options.include_snippets = false;
    return search(query, options, nullptr);
}

std::vector<SearchResult> SearchEngine::search(std::string_view query, const SearchOptions& options) const {
    return search(query, options, nullptr);
}

std::vector<SearchResult> SearchEngine::search(std::string_view query,
                                               const SearchOptions& options,
                                               SearchStats* stats) const {
    const auto parsed = parser_.parse(query);
    if (!parsed) {
        if (stats != nullptr) {
            *stats = {};
        }
        return {};
    }
    auto results = index_.search_query(*parsed, options.limit, stats, options.use_wand);
    if (options.include_snippets && options.max_snippets > 0) {
        for (auto& result : results) {
            result.snippets = snippet_extractor_.extract(result.path, result.matched_terms, options.max_snippets);
        }
    }
    return results;
}

} // namespace doc_finder
