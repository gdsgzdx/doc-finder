#pragma once

#include "doc_finder/document.hpp"
#include "doc_finder/mapped_file.hpp"
#include "doc_finder/query_parser.hpp"

#include <cstddef>
#include <cstdint>
#include <memory>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <vector>

namespace doc_finder {

struct TermDictionaryEntry {
    std::uint64_t file_offset{};
    std::uint32_t byte_len{};
    std::uint32_t df{};
    double max_bm25{};
};

struct SearchStats {
    std::size_t evaluated_docs{0};
    std::size_t skipped_docs{0};
    std::size_t skipped_postings{0};
    std::size_t decoded_terms{0};
    bool used_wand{false};
};

struct IndexShard {
    std::vector<Document> documents;
    std::unordered_map<std::string, std::vector<Posting>> postings;
    std::size_t total_words{0};
};

class InvertedIndex {
public:
    void add(Document document, const std::vector<std::string>& tokens);
    static void add_to_shard(IndexShard& shard, Document document, const std::vector<std::string>& tokens);
    void merge_shards(std::vector<IndexShard>&& shards);

    void remove_documents(const std::unordered_set<std::uint32_t>& document_ids);
    std::uint32_t next_document_id() const;

    std::vector<SearchResult> search(const std::vector<std::string>& terms, std::size_t limit) const;
    std::vector<SearchResult> search_or(const std::vector<std::string>& terms,
                                        std::size_t limit,
                                        SearchStats* stats = nullptr,
                                        bool use_wand = true) const;
    std::vector<SearchResult> search_query(const QueryNode& query,
                                           std::size_t limit,
                                           SearchStats* stats = nullptr,
                                           bool use_wand = true) const;

    bool is_mapped() const noexcept { return mapped_file_ != nullptr; }
    void detach_mapped_file();
    void prepare_upper_bounds() const;

    std::size_t document_count() const;
    std::size_t term_count() const;
    std::size_t decoded_term_count() const;
    std::size_t total_word_count() const;
    double average_document_length() const;
    double term_max_bm25(const std::string& term) const;

    const std::vector<Document>& documents() const;
    const std::unordered_map<std::string, std::vector<Posting>>& postings() const;
    const std::unordered_map<std::string, TermDictionaryEntry>& mapped_dictionary() const;

    static double compute_bm25(std::size_t total_docs,
                               double avg_doc_length,
                               std::size_t doc_frequency,
                               std::uint32_t term_frequency,
                               std::uint32_t doc_word_count);

    static InvertedIndex from_serialized(std::vector<Document> documents,
                                         std::unordered_map<std::string, std::vector<Posting>> postings);

    static InvertedIndex from_mapped(std::shared_ptr<const MappedFile> mapped_file,
                                     std::vector<Document> documents,
                                     std::unordered_map<std::string, TermDictionaryEntry> dictionary);

private:
    void rebuild_lookup();
    std::vector<Posting> decode_term_postings_full(const std::string& term) const;

    std::vector<Document> documents_;
    std::unordered_map<std::uint32_t, std::size_t> doc_id_to_index_;
    std::unordered_map<std::string, std::vector<Posting>> postings_;
    std::size_t total_words_{0};

    // Optional mmap backing for DFI3 on-demand posting decoding.
    std::shared_ptr<const MappedFile> mapped_file_;
    std::unordered_map<std::string, TermDictionaryEntry> mapped_dict_;

    // Lazy upper-bound cache for in-memory WAND execution.
    mutable bool upper_bounds_dirty_{true};
    mutable std::unordered_map<std::string, double> in_memory_max_bm25_;
};

} // namespace doc_finder
