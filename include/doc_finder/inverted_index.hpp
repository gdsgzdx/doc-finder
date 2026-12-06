#pragma once

#include "doc_finder/document.hpp"
#include "doc_finder/query_parser.hpp"

#include <cstddef>
#include <cstdint>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <vector>

namespace doc_finder {

class InvertedIndex {
public:
    void add(Document document, const std::vector<std::string>& tokens);
    void remove_documents(const std::unordered_set<std::uint32_t>& document_ids);
    std::uint32_t next_document_id() const;

    std::vector<SearchResult> search(const std::vector<std::string>& terms, std::size_t limit) const;
    std::vector<SearchResult> search_query(const QueryNode& query, std::size_t limit) const;

    std::size_t document_count() const;
    std::size_t term_count() const;
    std::size_t total_word_count() const;
    double average_document_length() const;
    const std::vector<Document>& documents() const;
    const std::unordered_map<std::string, std::vector<Posting>>& postings() const;

    static InvertedIndex from_serialized(std::vector<Document> documents,
                                         std::unordered_map<std::string, std::vector<Posting>> postings);

private:
    void rebuild_lookup();

    std::vector<Document> documents_;
    std::unordered_map<std::uint32_t, std::size_t> doc_id_to_index_;
    std::unordered_map<std::string, std::vector<Posting>> postings_;
    std::size_t total_words_{0};
};

} // namespace doc_finder
