#pragma once

#include "doc_finder/document.hpp"

#include <cstddef>
#include <string>
#include <string_view>
#include <vector>

namespace doc_finder {

class SnippetExtractor {
public:
    std::vector<Snippet> extract(const std::string& utf8_path,
                                 const std::vector<std::string>& matched_terms,
                                 std::size_t max_snippets = 2,
                                 std::size_t max_chars = 140) const;

    std::vector<Snippet> extract_from_text(std::string_view content,
                                           const std::vector<std::string>& matched_terms,
                                           std::size_t max_snippets = 2,
                                           std::size_t max_chars = 140) const;
};

} // namespace doc_finder
