#include "doc_finder/inverted_index.hpp"

#include "doc_finder/varint_codec.hpp"

#include <algorithm>
#include <cmath>
#include <queue>
#include <stdexcept>
#include <unordered_map>
#include <utility>

namespace doc_finder {
namespace {

constexpr double kBm25K1 = 1.2;
constexpr double kBm25B = 0.75;
constexpr double kScoreTieEpsilon = 1e-12;
constexpr double kWandSafetyMargin = 1e-9;

struct EvalHit {
    std::uint32_t doc_id{};
    double score{};
    std::vector<std::string> matched_terms;
};

struct LightPostingList {
    const std::vector<Posting>* mem_postings{nullptr};
    std::vector<LightPosting> decoded_postings;

    bool empty() const noexcept {
        return mem_postings != nullptr ? mem_postings->empty() : decoded_postings.empty();
    }
    std::size_t size() const noexcept {
        return mem_postings != nullptr ? mem_postings->size() : decoded_postings.size();
    }
    std::uint32_t doc_id(std::size_t idx) const noexcept {
        return mem_postings != nullptr ? (*mem_postings)[idx].document_id : decoded_postings[idx].document_id;
    }
    std::uint32_t tf(std::size_t idx) const noexcept {
        return mem_postings != nullptr ? (*mem_postings)[idx].term_frequency : decoded_postings[idx].term_frequency;
    }
};

struct FullPostingList {
    const std::vector<Posting>* mem_postings{nullptr};
    std::vector<Posting> decoded_postings;

    const std::vector<Posting>& vec() const noexcept {
        return mem_postings != nullptr ? *mem_postings : decoded_postings;
    }
};

void merge_terms(std::vector<std::string>& dest, const std::vector<std::string>& src) {
    for (const auto& term : src) {
        if (std::find(dest.begin(), dest.end(), term) == dest.end()) {
            dest.push_back(term);
        }
    }
}

const Posting* find_posting(const std::vector<Posting>& postings, std::uint32_t doc_id) {
    const auto it = std::lower_bound(
        postings.begin(), postings.end(), doc_id,
        [](const Posting& posting, std::uint32_t id) { return posting.document_id < id; });
    if (it != postings.end() && it->document_id == doc_id) {
        return &(*it);
    }
    return nullptr;
}

std::uint32_t find_light_tf(const LightPostingList& list, std::uint32_t doc_id) {
    std::size_t lo = 0;
    std::size_t hi = list.size();
    while (lo < hi) {
        const std::size_t mid = lo + (hi - lo) / 2;
        if (list.doc_id(mid) < doc_id) {
            lo = mid + 1;
        } else {
            hi = mid;
        }
    }
    if (lo < list.size() && list.doc_id(lo) == doc_id) {
        return list.tf(lo);
    }
    return 0;
}

std::vector<EvalHit> intersect_hits(const std::vector<EvalHit>& left, const std::vector<EvalHit>& right) {
    std::vector<EvalHit> out;
    out.reserve(std::min(left.size(), right.size()));
    std::size_t i = 0;
    std::size_t j = 0;
    while (i < left.size() && j < right.size()) {
        if (left[i].doc_id < right[j].doc_id) {
            ++i;
        } else if (right[j].doc_id < left[i].doc_id) {
            ++j;
        } else {
            EvalHit hit = left[i];
            hit.score += right[j].score;
            merge_terms(hit.matched_terms, right[j].matched_terms);
            out.push_back(std::move(hit));
            ++i;
            ++j;
        }
    }
    return out;
}

std::vector<EvalHit> union_hits(const std::vector<EvalHit>& left, const std::vector<EvalHit>& right) {
    std::vector<EvalHit> out;
    out.reserve(left.size() + right.size());
    std::size_t i = 0;
    std::size_t j = 0;
    while (i < left.size() && j < right.size()) {
        if (left[i].doc_id < right[j].doc_id) {
            out.push_back(left[i++]);
        } else if (right[j].doc_id < left[i].doc_id) {
            out.push_back(right[j++]);
        } else {
            EvalHit hit = left[i];
            hit.score += right[j].score;
            merge_terms(hit.matched_terms, right[j].matched_terms);
            out.push_back(std::move(hit));
            ++i;
            ++j;
        }
    }
    while (i < left.size()) {
        out.push_back(left[i++]);
    }
    while (j < right.size()) {
        out.push_back(right[j++]);
    }
    return out;
}

std::vector<EvalHit> subtract_hits(const std::vector<EvalHit>& base, const std::vector<EvalHit>& excluded) {
    std::vector<EvalHit> out;
    out.reserve(base.size());
    std::size_t i = 0;
    std::size_t j = 0;
    while (i < base.size() && j < excluded.size()) {
        if (base[i].doc_id < excluded[j].doc_id) {
            out.push_back(base[i++]);
        } else if (excluded[j].doc_id < base[i].doc_id) {
            ++j;
        } else {
            ++i;
            ++j;
        }
    }
    while (i < base.size()) {
        out.push_back(base[i++]);
    }
    return out;
}

std::uint32_t count_phrase_occurrences(const std::vector<const Posting*>& term_postings) {
    if (term_postings.empty()) {
        return 0;
    }
    const auto& first_positions = term_postings[0]->positions;
    if (first_positions.empty()) {
        return 0;
    }
    std::uint32_t matches = 0;
    for (const std::uint32_t start_pos : first_positions) {
        bool all_match = true;
        for (std::size_t offset = 1; offset < term_postings.size(); ++offset) {
            const auto& positions = term_postings[offset]->positions;
            const std::uint32_t target = start_pos + static_cast<std::uint32_t>(offset);
            if (!std::binary_search(positions.begin(), positions.end(), target)) {
                all_match = false;
                break;
            }
        }
        if (all_match) {
            ++matches;
        }
    }
    return matches;
}

struct WandTermSpec {
    std::string token;
    std::string label;
};

bool collect_pure_or_terms(const QueryNode& node, std::vector<WandTermSpec>& out) {
    if (node.type == QueryNode::Type::Term) {
        if (node.tokens.empty()) {
            return false;
        }
        const std::string label = node.raw_text.empty() ? node.tokens[0] : node.raw_text;
        out.push_back({node.tokens[0], label});
        return true;
    }
    if (node.type == QueryNode::Type::Or) {
        if (node.children.empty()) {
            return false;
        }
        for (const auto& child : node.children) {
            if (!collect_pure_or_terms(child, out)) {
                return false;
            }
        }
        return !out.empty();
    }
    return false;
}

struct WandCursor {
    LightPostingList list;
    std::size_t pos{0};
    double upper_bound{0.0};
    std::size_t multiplicity{1};
    std::vector<std::string> labels;
    std::size_t canonical_order{0};

    bool exhausted() const noexcept { return pos >= list.size(); }
    std::uint32_t current_doc_id() const noexcept { return list.doc_id(pos); }

    std::size_t advance_to(std::uint32_t target) noexcept {
        const std::size_t old_pos = pos;
        const std::size_t n = list.size();
        if (pos >= n || list.doc_id(pos) >= target) {
            return 0;
        }
        std::size_t step = 1;
        std::size_t hi = pos + 1;
        while (hi < n && list.doc_id(hi) < target) {
            pos = hi;
            step <<= 1;
            hi = (n - pos > step) ? (pos + step) : n;
        }
        std::size_t lo = pos + 1;
        std::size_t r = hi;
        while (lo < r) {
            const std::size_t mid = lo + (r - lo) / 2;
            if (list.doc_id(mid) < target) {
                lo = mid + 1;
            } else {
                r = mid;
            }
        }
        pos = lo;
        return pos - old_pos;
    }
};

struct WandCandidate {
    std::uint32_t doc_id{};
    double score{};
    std::string path;
    std::vector<std::string> matched_terms;
};

struct WandWorstFirst {
    bool operator()(const WandCandidate& a, const WandCandidate& b) const noexcept {
        if (a.score != b.score) {
            return a.score > b.score;
        }
        return a.path < b.path;
    }
};

} // namespace

double InvertedIndex::compute_bm25(std::size_t total_docs,
                                   double avg_doc_length,
                                   std::size_t doc_frequency,
                                   std::uint32_t term_frequency,
                                   std::uint32_t doc_word_count) {
    if (total_docs == 0 || term_frequency == 0) {
        return 0.0;
    }
    const double n = static_cast<double>(total_docs);
    const double df = static_cast<double>(doc_frequency);
    const double idf = std::log(1.0 + (n - df + 0.5) / (df + 0.5));
    const double tf = static_cast<double>(term_frequency);
    const double safe_avgdl = avg_doc_length > 0.0 ? avg_doc_length : 1.0;
    const double safe_dl = doc_word_count > 0 ? static_cast<double>(doc_word_count) : safe_avgdl;
    const double denom = tf + kBm25K1 * (1.0 - kBm25B + kBm25B * (safe_dl / safe_avgdl));
    if (denom <= 0.0) {
        return 0.0;
    }
    return idf * ((tf * (kBm25K1 + 1.0)) / denom);
}

void InvertedIndex::rebuild_lookup() {
    doc_id_to_index_.clear();
    doc_id_to_index_.reserve(documents_.size());
    total_words_ = 0;
    for (std::size_t i = 0; i < documents_.size(); ++i) {
        doc_id_to_index_[documents_[i].id] = i;
        total_words_ += documents_[i].word_count;
    }
}

void InvertedIndex::detach_mapped_file() {
    if (!mapped_file_) {
        return;
    }

    std::unordered_map<std::string, std::vector<Posting>> materialized;
    materialized.reserve(mapped_dict_.size());
    for (const auto& [term, entry] : mapped_dict_) {
        auto list = decode_posting_list_full(
            mapped_file_->data() + entry.file_offset,
            entry.byte_len,
            entry.df);
        for (const auto& posting : list) {
            if (doc_id_to_index_.find(posting.document_id) == doc_id_to_index_.end()) {
                throw std::runtime_error("posting references unknown document");
            }
        }
        materialized.emplace(term, std::move(list));
    }

    postings_ = std::move(materialized);
    in_memory_max_bm25_.clear();
    in_memory_max_bm25_.reserve(mapped_dict_.size());
    for (const auto& [term, entry] : mapped_dict_) {
        in_memory_max_bm25_.emplace(term, entry.max_bm25);
    }
    upper_bounds_dirty_ = false;

    mapped_dict_.clear();
    mapped_file_.reset();
}

void InvertedIndex::prepare_upper_bounds() const {
    if (mapped_file_ || !upper_bounds_dirty_) {
        return;
    }
    in_memory_max_bm25_.clear();
    in_memory_max_bm25_.reserve(postings_.size());
    const double avgdl = average_document_length();
    const std::size_t total_docs = documents_.size();

    for (const auto& [term, list] : postings_) {
        double max_score = 0.0;
        for (const auto& posting : list) {
            const auto doc_it = doc_id_to_index_.find(posting.document_id);
            const std::uint32_t wc = (doc_it != doc_id_to_index_.end()) ? documents_[doc_it->second].word_count : 0u;
            const double s = compute_bm25(total_docs, avgdl, list.size(), posting.term_frequency, wc);
            if (s > max_score) {
                max_score = s;
            }
        }
        in_memory_max_bm25_.emplace(term, max_score);
    }
    upper_bounds_dirty_ = false;
}

double InvertedIndex::term_max_bm25(const std::string& term) const {
    if (mapped_file_) {
        const auto it = mapped_dict_.find(term);
        return it == mapped_dict_.end() ? 0.0 : it->second.max_bm25;
    }
    prepare_upper_bounds();
    const auto it = in_memory_max_bm25_.find(term);
    return it == in_memory_max_bm25_.end() ? 0.0 : it->second;
}

std::vector<Posting> InvertedIndex::decode_term_postings_full(const std::string& term) const {
    if (!mapped_file_) {
        const auto it = postings_.find(term);
        return it == postings_.end() ? std::vector<Posting>{} : it->second;
    }
    const auto it = mapped_dict_.find(term);
    if (it == mapped_dict_.end()) {
        return {};
    }
    auto list = decode_posting_list_full(
        mapped_file_->data() + it->second.file_offset,
        it->second.byte_len,
        it->second.df);
    for (const auto& posting : list) {
        if (doc_id_to_index_.find(posting.document_id) == doc_id_to_index_.end()) {
            throw std::runtime_error("posting references unknown document");
        }
    }
    return list;
}

void InvertedIndex::add(Document document, const std::vector<std::string>& tokens) {
    if (mapped_file_) {
        detach_mapped_file();
    }
    const std::uint32_t doc_id = document.id;
    doc_id_to_index_[doc_id] = documents_.size();
    total_words_ += document.word_count;
    documents_.push_back(std::move(document));

    std::unordered_map<std::string, std::vector<std::uint32_t>> term_positions;
    term_positions.reserve(tokens.size());
    for (std::uint32_t pos = 0; pos < static_cast<std::uint32_t>(tokens.size()); ++pos) {
        term_positions[tokens[pos]].push_back(pos);
    }

    for (auto& [term, positions] : term_positions) {
        auto& list = postings_[term];
        Posting posting{doc_id, static_cast<std::uint32_t>(positions.size()), std::move(positions)};
        if (list.empty() || list.back().document_id < doc_id) {
            list.push_back(std::move(posting));
        } else {
            const auto insert_pos = std::lower_bound(
                list.begin(), list.end(), doc_id,
                [](const Posting& existing, std::uint32_t id) { return existing.document_id < id; });
            list.insert(insert_pos, std::move(posting));
        }
    }
    upper_bounds_dirty_ = true;
}

void InvertedIndex::add_to_shard(IndexShard& shard, Document document, const std::vector<std::string>& tokens) {
    const std::uint32_t doc_id = document.id;
    shard.total_words += document.word_count;
    shard.documents.push_back(std::move(document));

    std::unordered_map<std::string, std::vector<std::uint32_t>> term_positions;
    term_positions.reserve(tokens.size());
    for (std::uint32_t pos = 0; pos < static_cast<std::uint32_t>(tokens.size()); ++pos) {
        term_positions[tokens[pos]].push_back(pos);
    }

    for (auto& [term, positions] : term_positions) {
        auto& list = shard.postings[term];
        Posting posting{doc_id, static_cast<std::uint32_t>(positions.size()), std::move(positions)};
        if (list.empty() || list.back().document_id < doc_id) {
            list.push_back(std::move(posting));
        } else {
            const auto insert_pos = std::lower_bound(
                list.begin(), list.end(), doc_id,
                [](const Posting& existing, std::uint32_t id) { return existing.document_id < id; });
            list.insert(insert_pos, std::move(posting));
        }
    }
}

void InvertedIndex::merge_shards(std::vector<IndexShard>&& shards) {
    if (shards.empty()) {
        return;
    }
    if (mapped_file_) {
        detach_mapped_file();
    }

    std::size_t extra_docs = 0;
    for (const auto& shard : shards) {
        extra_docs += shard.documents.size();
    }
    documents_.reserve(documents_.size() + extra_docs);
    doc_id_to_index_.reserve(documents_.size() + extra_docs);

    for (auto& shard : shards) {
        total_words_ += shard.total_words;
        for (auto& doc : shard.documents) {
            doc_id_to_index_[doc.id] = documents_.size();
            documents_.push_back(std::move(doc));
        }
        for (auto& [term, src_list] : shard.postings) {
            if (src_list.empty()) {
                continue;
            }
            auto& dest_list = postings_[term];
            if (dest_list.empty()) {
                dest_list = std::move(src_list);
            } else if (dest_list.back().document_id < src_list.front().document_id) {
                dest_list.reserve(dest_list.size() + src_list.size());
                for (auto& p : src_list) {
                    dest_list.push_back(std::move(p));
                }
            } else {
                // General sorted merge fallback if doc_id ranges overlap.
                std::vector<Posting> merged;
                merged.reserve(dest_list.size() + src_list.size());
                std::size_t i = 0;
                std::size_t j = 0;
                while (i < dest_list.size() && j < src_list.size()) {
                    if (dest_list[i].document_id < src_list[j].document_id) {
                        merged.push_back(std::move(dest_list[i++]));
                    } else {
                        merged.push_back(std::move(src_list[j++]));
                    }
                }
                while (i < dest_list.size()) {
                    merged.push_back(std::move(dest_list[i++]));
                }
                while (j < src_list.size()) {
                    merged.push_back(std::move(src_list[j++]));
                }
                dest_list = std::move(merged);
            }
        }
    }
    upper_bounds_dirty_ = true;
}

void InvertedIndex::remove_documents(const std::unordered_set<std::uint32_t>& document_ids) {
    if (document_ids.empty()) {
        return;
    }
    if (mapped_file_) {
        detach_mapped_file();
    }
    documents_.erase(
        std::remove_if(documents_.begin(), documents_.end(),
                       [&](const Document& doc) { return document_ids.find(doc.id) != document_ids.end(); }),
        documents_.end());

    for (auto it = postings_.begin(); it != postings_.end();) {
        auto& list = it->second;
        list.erase(
            std::remove_if(list.begin(), list.end(),
                           [&](const Posting& posting) {
                               return document_ids.find(posting.document_id) != document_ids.end();
                           }),
            list.end());
        if (list.empty()) {
            it = postings_.erase(it);
        } else {
            ++it;
        }
    }
    rebuild_lookup();
    upper_bounds_dirty_ = true;
}

std::uint32_t InvertedIndex::next_document_id() const {
    std::uint32_t max_id = 0;
    for (const auto& doc : documents_) {
        if (doc.id > max_id) {
            max_id = doc.id;
        }
    }
    return max_id + 1;
}

std::vector<SearchResult> InvertedIndex::search(const std::vector<std::string>& terms, std::size_t limit) const {
    if (terms.empty() || limit == 0 || documents_.empty()) {
        return {};
    }
    std::vector<std::string> unique_terms = terms;
    std::sort(unique_terms.begin(), unique_terms.end());
    unique_terms.erase(std::unique(unique_terms.begin(), unique_terms.end()), unique_terms.end());

    const auto fetch_light = [&](const std::string& term, LightPostingList& out) -> bool {
        if (mapped_file_) {
            const auto it = mapped_dict_.find(term);
            if (it == mapped_dict_.end() || it->second.df == 0) {
                return false;
            }
            out.mem_postings = nullptr;
            out.decoded_postings = decode_posting_list_light(
                mapped_file_->data() + it->second.file_offset,
                it->second.byte_len,
                it->second.df);
            return !out.decoded_postings.empty();
        }
        const auto it = postings_.find(term);
        if (it == postings_.end() || it->second.empty()) {
            return false;
        }
        out.mem_postings = &it->second;
        return true;
    };

    std::vector<LightPostingList> term_lists;
    term_lists.reserve(unique_terms.size());
    for (const auto& term : unique_terms) {
        LightPostingList list;
        if (!fetch_light(term, list)) {
            return {};
        }
        term_lists.push_back(std::move(list));
    }

    // Start intersection from the shortest posting list for optimal throughput.
    std::sort(term_lists.begin(), term_lists.end(),
              [](const LightPostingList& a, const LightPostingList& b) { return a.size() < b.size(); });

    std::vector<std::uint32_t> candidates;
    candidates.reserve(term_lists.front().size());
    for (std::size_t i = 0; i < term_lists.front().size(); ++i) {
        candidates.push_back(term_lists.front().doc_id(i));
    }

    for (std::size_t idx = 1; idx < term_lists.size() && !candidates.empty(); ++idx) {
        const auto& next_list = term_lists[idx];
        std::vector<std::uint32_t> intersected;
        intersected.reserve(std::min(candidates.size(), next_list.size()));
        std::size_t i = 0;
        std::size_t j = 0;
        while (i < candidates.size() && j < next_list.size()) {
            const std::uint32_t next_id = next_list.doc_id(j);
            if (candidates[i] < next_id) {
                ++i;
            } else if (next_id < candidates[i]) {
                ++j;
            } else {
                intersected.push_back(candidates[i]);
                ++i;
                ++j;
            }
        }
        candidates = std::move(intersected);
    }

    if (candidates.empty()) {
        return {};
    }

    const double avgdl = average_document_length();
    std::vector<SearchResult> results;
    results.reserve(candidates.size());

    for (const std::uint32_t doc_id : candidates) {
        const auto doc_it = doc_id_to_index_.find(doc_id);
        if (doc_it == doc_id_to_index_.end()) {
            continue;
        }
        const Document& doc = documents_[doc_it->second];
        double score = 0.0;
        for (const auto& list : term_lists) {
            const std::uint32_t tf = find_light_tf(list, doc_id);
            if (tf > 0) {
                score += compute_bm25(documents_.size(), avgdl, list.size(), tf, doc.word_count);
            }
        }
        results.push_back({doc.path, score, unique_terms, {}});
    }

    std::sort(results.begin(), results.end(), [](const SearchResult& left, const SearchResult& right) {
        if (std::abs(left.score - right.score) > kScoreTieEpsilon) {
            return left.score > right.score;
        }
        return left.path < right.path;
    });
    if (results.size() > limit) {
        results.resize(limit);
    }
    return results;
}

std::vector<SearchResult> InvertedIndex::search_or(const std::vector<std::string>& terms,
                                                   std::size_t limit,
                                                   SearchStats* stats,
                                                   bool use_wand) const {
    if (terms.empty() || limit == 0 || documents_.empty()) {
        if (stats != nullptr) {
            *stats = {};
        }
        return {};
    }
    QueryNode node;
    if (terms.size() == 1) {
        node.type = QueryNode::Type::Term;
        node.raw_text = terms[0];
        node.tokens = {terms[0]};
    } else {
        QueryNode current;
        current.type = QueryNode::Type::Term;
        current.raw_text = terms[0];
        current.tokens = {terms[0]};
        for (std::size_t i = 1; i < terms.size(); ++i) {
            QueryNode next;
            next.type = QueryNode::Type::Term;
            next.raw_text = terms[i];
            next.tokens = {terms[i]};

            QueryNode combined;
            combined.type = QueryNode::Type::Or;
            combined.children.push_back(std::move(current));
            combined.children.push_back(std::move(next));
            current = std::move(combined);
        }
        node = std::move(current);
    }
    return search_query(node, limit, stats, use_wand);
}

std::vector<SearchResult> InvertedIndex::search_query(const QueryNode& query,
                                                      std::size_t limit,
                                                      SearchStats* stats,
                                                      bool use_wand) const {
    SearchStats local_stats{};
    if (limit == 0 || documents_.empty()) {
        if (stats != nullptr) {
            *stats = local_stats;
        }
        return {};
    }

    const double avgdl = average_document_length();

    const auto fetch_light = [&](const std::string& token, LightPostingList& out) -> bool {
        if (mapped_file_) {
            const auto it = mapped_dict_.find(token);
            if (it == mapped_dict_.end() || it->second.df == 0) {
                return false;
            }
            out.mem_postings = nullptr;
            out.decoded_postings = decode_posting_list_light(
                mapped_file_->data() + it->second.file_offset,
                it->second.byte_len,
                it->second.df);
            ++local_stats.decoded_terms;
            return !out.decoded_postings.empty();
        }
        const auto it = postings_.find(token);
        if (it == postings_.end() || it->second.empty()) {
            return false;
        }
        out.mem_postings = &it->second;
        return true;
    };

    const auto fetch_full = [&](const std::string& token, FullPostingList& out) -> bool {
        if (mapped_file_) {
            const auto it = mapped_dict_.find(token);
            if (it == mapped_dict_.end() || it->second.df == 0) {
                return false;
            }
            out.mem_postings = nullptr;
            out.decoded_postings = decode_term_postings_full(token);
            ++local_stats.decoded_terms;
            return !out.decoded_postings.empty();
        }
        const auto it = postings_.find(token);
        if (it == postings_.end() || it->second.empty()) {
            return false;
        }
        out.mem_postings = &it->second;
        return true;
    };

    // Fast path: WAND Top-K pruning for pure disjunctive (OR / single-term) queries.
    std::vector<WandTermSpec> wand_terms;
    if (use_wand && collect_pure_or_terms(query, wand_terms)) {
        local_stats.used_wand = true;
        if (!mapped_file_) {
            prepare_upper_bounds();
        }

        // Collapse duplicate tokens while preserving canonical left-to-right order and multiplicity.
        std::vector<WandCursor> cursors;
        std::unordered_map<std::string, std::size_t> token_to_cursor;
        cursors.reserve(wand_terms.size());

        for (std::size_t idx = 0; idx < wand_terms.size(); ++idx) {
            const auto& spec = wand_terms[idx];
            const auto existing = token_to_cursor.find(spec.token);
            if (existing != token_to_cursor.end()) {
                auto& cursor = cursors[existing->second];
                ++cursor.multiplicity;
                cursor.upper_bound += term_max_bm25(spec.token);
                if (std::find(cursor.labels.begin(), cursor.labels.end(), spec.label) == cursor.labels.end()) {
                    cursor.labels.push_back(spec.label);
                }
                continue;
            }

            LightPostingList list;
            if (!fetch_light(spec.token, list)) {
                continue;
            }
            WandCursor cursor;
            cursor.list = std::move(list);
            cursor.upper_bound = term_max_bm25(spec.token);
            cursor.multiplicity = 1;
            cursor.labels.push_back(spec.label);
            cursor.canonical_order = idx;

            token_to_cursor.emplace(spec.token, cursors.size());
            cursors.push_back(std::move(cursor));
        }

        if (cursors.empty()) {
            if (stats != nullptr) {
                *stats = local_stats;
            }
            return {};
        }

        std::vector<WandCursor*> active;
        active.reserve(cursors.size());
        for (auto& cursor : cursors) {
            if (!cursor.exhausted()) {
                active.push_back(&cursor);
            }
        }

        std::priority_queue<WandCandidate, std::vector<WandCandidate>, WandWorstFirst> top_k;
        std::vector<WandCandidate> near_ties;
        double threshold = -1.0;

        std::vector<WandCursor*> matched;
        matched.reserve(cursors.size());

        while (!active.empty()) {
            std::sort(active.begin(), active.end(), [](const WandCursor* a, const WandCursor* b) {
                const std::uint32_t da = a->current_doc_id();
                const std::uint32_t db = b->current_doc_id();
                if (da != db) {
                    return da < db;
                }
                return a->canonical_order < b->canonical_order;
            });

            double ub_sum = 0.0;
            std::size_t pivot = active.size();
            for (std::size_t i = 0; i < active.size(); ++i) {
                ub_sum += active[i]->upper_bound;
                if (ub_sum >= threshold) {
                    pivot = i;
                    break;
                }
            }

            if (pivot == active.size()) {
                std::size_t max_remaining = 0;
                for (const WandCursor* c : active) {
                    const std::size_t rem = c->list.size() - c->pos;
                    local_stats.skipped_postings += rem;
                    if (rem > max_remaining) {
                        max_remaining = rem;
                    }
                }
                local_stats.skipped_docs += max_remaining;
                break;
            }

            const std::uint32_t pivot_doc = active[pivot]->current_doc_id();
            if (active[0]->current_doc_id() == pivot_doc) {
                // Full evaluation of pivot_doc.
                matched.clear();
                std::size_t match_end = 0;
                while (match_end < active.size() && active[match_end]->current_doc_id() == pivot_doc) {
                    matched.push_back(active[match_end]);
                    ++match_end;
                }
                std::sort(matched.begin(), matched.end(), [](const WandCursor* a, const WandCursor* b) {
                    return a->canonical_order < b->canonical_order;
                });

                const auto doc_it = doc_id_to_index_.find(pivot_doc);
                if (doc_it != doc_id_to_index_.end()) {
                    const Document& doc = documents_[doc_it->second];
                    double score = 0.0;
                    std::vector<std::string> matched_terms;
                    for (WandCursor* c : matched) {
                        const double single_score = compute_bm25(
                            documents_.size(), avgdl, c->list.size(), c->list.tf(c->pos), doc.word_count);
                        for (std::size_t m = 0; m < c->multiplicity; ++m) {
                            score += single_score;
                        }
                        merge_terms(matched_terms, c->labels);
                    }
                    ++local_stats.evaluated_docs;

                    WandCandidate cand{pivot_doc, score, doc.path, std::move(matched_terms)};
                    if (top_k.size() < limit) {
                        top_k.push(std::move(cand));
                        if (top_k.size() == limit) {
                            threshold = top_k.top().score - kWandSafetyMargin;
                        }
                    } else {
                        const WandCandidate& worst = top_k.top();
                        const bool beats_worst = (cand.score > worst.score) ||
                                                 (cand.score == worst.score && cand.path < worst.path);
                        if (beats_worst) {
                            WandCandidate evicted = top_k.top();
                            top_k.pop();
                            top_k.push(std::move(cand));
                            threshold = top_k.top().score - kWandSafetyMargin;
                            if (evicted.score >= threshold) {
                                near_ties.push_back(std::move(evicted));
                            }
                            if (near_ties.size() > 64) {
                                near_ties.erase(
                                    std::remove_if(near_ties.begin(), near_ties.end(),
                                                   [threshold](const WandCandidate& item) {
                                                       return item.score < threshold;
                                                   }),
                                    near_ties.end());
                            }
                        } else if (cand.score >= threshold) {
                            near_ties.push_back(std::move(cand));
                        }
                    }
                }

                for (std::size_t i = 0; i < match_end; ++i) {
                    ++active[i]->pos;
                }
                active.erase(
                    std::remove_if(active.begin(), active.end(),
                                   [](const WandCursor* c) { return c->exhausted(); }),
                    active.end());
            } else {
                // Safe WAND skip: no doc_id < pivot_doc can reach threshold.
                std::size_t step_max_skipped = 0;
                for (std::size_t i = 0; i < pivot; ++i) {
                    if (active[i]->current_doc_id() < pivot_doc) {
                        const std::size_t jumped = active[i]->advance_to(pivot_doc);
                        local_stats.skipped_postings += jumped;
                        if (jumped > step_max_skipped) {
                            step_max_skipped = jumped;
                        }
                    }
                }
                local_stats.skipped_docs += step_max_skipped;
                active.erase(
                    std::remove_if(active.begin(), active.end(),
                                   [](const WandCursor* c) { return c->exhausted(); }),
                    active.end());
            }
        }

        std::vector<WandCandidate> finalists;
        finalists.reserve(top_k.size() + near_ties.size());
        while (!top_k.empty()) {
            finalists.push_back(top_k.top());
            top_k.pop();
        }
        for (auto& tie : near_ties) {
            if (tie.score >= threshold) {
                finalists.push_back(std::move(tie));
            }
        }

        std::sort(finalists.begin(), finalists.end(), [](const WandCandidate& left, const WandCandidate& right) {
            if (std::abs(left.score - right.score) > kScoreTieEpsilon) {
                return left.score > right.score;
            }
            return left.path < right.path;
        });
        if (finalists.size() > limit) {
            finalists.resize(limit);
        }

        std::vector<SearchResult> results;
        results.reserve(finalists.size());
        for (auto& item : finalists) {
            std::sort(item.matched_terms.begin(), item.matched_terms.end());
            item.matched_terms.erase(std::unique(item.matched_terms.begin(), item.matched_terms.end()),
                                     item.matched_terms.end());
            results.push_back({std::move(item.path), item.score, std::move(item.matched_terms), {}});
        }

        if (stats != nullptr) {
            *stats = local_stats;
        }
        return results;
    }

    // Exact AST evaluation path (AND / NOT / Phrase / brute-force OR).
    std::vector<std::uint32_t> all_doc_ids;

    const auto eval_term = [&](const std::string& token, const std::string& label) -> std::vector<EvalHit> {
        LightPostingList list;
        if (!fetch_light(token, list)) {
            return {};
        }
        std::vector<EvalHit> hits;
        hits.reserve(list.size());
        for (std::size_t i = 0; i < list.size(); ++i) {
            const std::uint32_t doc_id = list.doc_id(i);
            const auto doc_it = doc_id_to_index_.find(doc_id);
            if (doc_it == doc_id_to_index_.end()) {
                continue;
            }
            const Document& doc = documents_[doc_it->second];
            const double score = compute_bm25(documents_.size(), avgdl, list.size(), list.tf(i), doc.word_count);
            hits.push_back({doc_id, score, {label}});
        }
        return hits;
    };

    const auto eval_phrase = [&](const std::vector<std::string>& tokens,
                                 const std::string& label) -> std::vector<EvalHit> {
        if (tokens.empty()) {
            return {};
        }
        if (tokens.size() == 1) {
            return eval_term(tokens[0], label);
        }

        std::vector<FullPostingList> lists;
        lists.reserve(tokens.size());
        for (const auto& token : tokens) {
            FullPostingList list;
            if (!fetch_full(token, list)) {
                return {};
            }
            lists.push_back(std::move(list));
        }

        std::vector<std::size_t> order(lists.size());
        for (std::size_t i = 0; i < lists.size(); ++i) {
            order[i] = i;
        }
        std::sort(order.begin(), order.end(),
                  [&](std::size_t a, std::size_t b) { return lists[a].vec().size() < lists[b].vec().size(); });

        std::vector<std::uint32_t> candidates;
        candidates.reserve(lists[order[0]].vec().size());
        for (const auto& p : lists[order[0]].vec()) {
            candidates.push_back(p.document_id);
        }

        for (std::size_t idx = 1; idx < order.size() && !candidates.empty(); ++idx) {
            const auto& next_list = lists[order[idx]].vec();
            std::vector<std::uint32_t> intersected;
            intersected.reserve(std::min(candidates.size(), next_list.size()));
            std::size_t i = 0;
            std::size_t j = 0;
            while (i < candidates.size() && j < next_list.size()) {
                if (candidates[i] < next_list[j].document_id) {
                    ++i;
                } else if (next_list[j].document_id < candidates[i]) {
                    ++j;
                } else {
                    intersected.push_back(candidates[i]);
                    ++i;
                    ++j;
                }
            }
            candidates = std::move(intersected);
        }

        std::vector<std::pair<std::uint32_t, std::uint32_t>> matched_docs;
        matched_docs.reserve(candidates.size());
        std::vector<const Posting*> term_postings(lists.size(), nullptr);
        for (const std::uint32_t doc_id : candidates) {
            bool ok = true;
            for (std::size_t k = 0; k < lists.size(); ++k) {
                term_postings[k] = find_posting(lists[k].vec(), doc_id);
                if (term_postings[k] == nullptr) {
                    ok = false;
                    break;
                }
            }
            if (!ok) {
                continue;
            }
            const std::uint32_t phrase_tf = count_phrase_occurrences(term_postings);
            if (phrase_tf > 0) {
                matched_docs.emplace_back(doc_id, phrase_tf);
            }
        }

        std::vector<EvalHit> hits;
        hits.reserve(matched_docs.size());
        for (const auto& [doc_id, phrase_tf] : matched_docs) {
            const auto doc_it = doc_id_to_index_.find(doc_id);
            if (doc_it == doc_id_to_index_.end()) {
                continue;
            }
            const Document& doc = documents_[doc_it->second];
            const double score = compute_bm25(documents_.size(), avgdl, matched_docs.size(),
                                              phrase_tf, doc.word_count);
            hits.push_back({doc_id, score, {label}});
        }
        return hits;
    };

    const auto eval_node = [&](auto&& self, const QueryNode& node) -> std::vector<EvalHit> {
        switch (node.type) {
            case QueryNode::Type::Term: {
                if (node.tokens.empty()) {
                    return {};
                }
                const std::string label = node.raw_text.empty() ? node.tokens[0] : node.raw_text;
                return eval_term(node.tokens[0], label);
            }
            case QueryNode::Type::Phrase: {
                const std::string label =
                    node.raw_text.empty() && !node.tokens.empty() ? node.tokens[0] : node.raw_text;
                return eval_phrase(node.tokens, label);
            }
            case QueryNode::Type::And: {
                if (node.children.size() < 2) {
                    return node.children.empty() ? std::vector<EvalHit>{} : self(self, node.children[0]);
                }
                const auto& left = node.children[0];
                const auto& right = node.children[1];
                if (right.type == QueryNode::Type::Not && !right.children.empty() &&
                    left.type != QueryNode::Type::Not) {
                    return subtract_hits(self(self, left), self(self, right.children[0]));
                }
                if (left.type == QueryNode::Type::Not && !left.children.empty() &&
                    right.type != QueryNode::Type::Not) {
                    return subtract_hits(self(self, right), self(self, left.children[0]));
                }
                return intersect_hits(self(self, left), self(self, right));
            }
            case QueryNode::Type::Or: {
                if (node.children.size() < 2) {
                    return node.children.empty() ? std::vector<EvalHit>{} : self(self, node.children[0]);
                }
                return union_hits(self(self, node.children[0]), self(self, node.children[1]));
            }
            case QueryNode::Type::Not: {
                if (node.children.empty()) {
                    return {};
                }
                if (all_doc_ids.empty()) {
                    all_doc_ids.reserve(documents_.size());
                    for (const auto& doc : documents_) {
                        all_doc_ids.push_back(doc.id);
                    }
                    std::sort(all_doc_ids.begin(), all_doc_ids.end());
                }
                const auto excluded = self(self, node.children[0]);
                std::vector<EvalHit> all_hits;
                all_hits.reserve(all_doc_ids.size());
                for (const std::uint32_t id : all_doc_ids) {
                    all_hits.push_back({id, 0.0, {}});
                }
                return subtract_hits(all_hits, excluded);
            }
        }
        return {};
    };

    const auto hits = eval_node(eval_node, query);
    local_stats.evaluated_docs = hits.size();

    std::vector<SearchResult> results;
    results.reserve(hits.size());
    for (const auto& hit : hits) {
        const auto doc_it = doc_id_to_index_.find(hit.doc_id);
        if (doc_it == doc_id_to_index_.end()) {
            continue;
        }
        std::vector<std::string> terms = hit.matched_terms;
        std::sort(terms.begin(), terms.end());
        terms.erase(std::unique(terms.begin(), terms.end()), terms.end());
        results.push_back({documents_[doc_it->second].path, hit.score, std::move(terms), {}});
    }

    std::sort(results.begin(), results.end(), [](const SearchResult& left, const SearchResult& right) {
        if (std::abs(left.score - right.score) > kScoreTieEpsilon) {
            return left.score > right.score;
        }
        return left.path < right.path;
    });
    if (results.size() > limit) {
        results.resize(limit);
    }
    if (stats != nullptr) {
        *stats = local_stats;
    }
    return results;
}

std::size_t InvertedIndex::document_count() const { return documents_.size(); }
std::size_t InvertedIndex::term_count() const {
    return mapped_file_ ? mapped_dict_.size() : postings_.size();
}
std::size_t InvertedIndex::decoded_term_count() const { return postings_.size(); }
std::size_t InvertedIndex::total_word_count() const { return total_words_; }

double InvertedIndex::average_document_length() const {
    if (documents_.empty()) {
        return 0.0;
    }
    return static_cast<double>(total_words_) / static_cast<double>(documents_.size());
}

const std::vector<Document>& InvertedIndex::documents() const { return documents_; }
const std::unordered_map<std::string, std::vector<Posting>>& InvertedIndex::postings() const { return postings_; }
const std::unordered_map<std::string, TermDictionaryEntry>& InvertedIndex::mapped_dictionary() const {
    return mapped_dict_;
}

InvertedIndex InvertedIndex::from_serialized(std::vector<Document> documents,
                                             std::unordered_map<std::string, std::vector<Posting>> postings) {
    InvertedIndex index;
    index.documents_ = std::move(documents);
    index.postings_ = std::move(postings);
    for (auto& [term, list] : index.postings_) {
        (void)term;
        std::sort(list.begin(), list.end(), [](const Posting& a, const Posting& b) {
            return a.document_id < b.document_id;
        });
        for (auto& posting : list) {
            std::sort(posting.positions.begin(), posting.positions.end());
        }
    }
    index.rebuild_lookup();
    index.upper_bounds_dirty_ = true;
    return index;
}

InvertedIndex InvertedIndex::from_mapped(std::shared_ptr<const MappedFile> mapped_file,
                                         std::vector<Document> documents,
                                         std::unordered_map<std::string, TermDictionaryEntry> dictionary) {
    InvertedIndex index;
    index.mapped_file_ = std::move(mapped_file);
    index.documents_ = std::move(documents);
    index.mapped_dict_ = std::move(dictionary);
    index.rebuild_lookup();
    index.upper_bounds_dirty_ = false;
    return index;
}

} // namespace doc_finder
