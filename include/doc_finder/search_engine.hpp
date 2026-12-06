#pragma once

#include "doc_finder/inverted_index.hpp"
#include "doc_finder/query_parser.hpp"
#include "doc_finder/snippet_extractor.hpp"

#include <cstddef>
#include <string_view>
#include <vector>

namespace doc_finder {

struct SearchOptions {
    std::size_t limit{10};
    bool include_snippets{false};
    std::size_t max_snippets{2};
    bool use_wand{true};
};

class SearchEngine {
public:
    explicit SearchEngine(InvertedIndex index);
    std::vector<SearchResult> search(std::string_view query, std::size_t limit) const;
    std::vector<SearchResult> search(std::string_view query, const SearchOptions& options) const;
    std::vector<SearchResult> search(std::string_view query,
                                     const SearchOptions& options,
                                     SearchStats* stats) const;

    const InvertedIndex& index() const noexcept { return index_; }

private:
    InvertedIndex index_;
    QueryParser parser_;
    SnippetExtractor snippet_extractor_;
};

} // namespace doc_finder
