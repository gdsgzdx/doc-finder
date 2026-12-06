#include "doc_finder/inverted_index.hpp"

#include <algorithm>
#include <cmath>
#include <unordered_map>
#include <utility>

namespace doc_finder {
namespace {

constexpr double kBm25K1 = 1.2;
constexpr double kBm25B = 0.75;

struct EvalHit {
    std::uint32_t doc_id{};
    double score{};
    std::vector<std::string> matched_terms;
};

void merge_terms(std::vector<std::string>& dest, const std::vector<std::string>& src) {
    for (const auto& term : src) {
        if (std::find(dest.begin(), dest.end(), term) == dest.end()) {
            dest.push_back(term);
        }
    }
}

double compute_bm25(std::size_t total_docs,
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

const Posting* find_posting(const std::vector<Posting>& postings, std::uint32_t doc_id) {
    const auto it = std::lower_bound(
        postings.begin(), postings.end(), doc_id,
        [](const Posting& posting, std::uint32_t id) { return posting.document_id < id; });
    if (it != postings.end() && it->document_id == doc_id) {
        return &(*it);
    }
    return nullptr;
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

} // namespace

void InvertedIndex::rebuild_lookup() {
    doc_id_to_index_.clear();
    doc_id_to_index_.reserve(documents_.size());
    total_words_ = 0;
    for (std::size_t i = 0; i < documents_.size(); ++i) {
        doc_id_to_index_[documents_[i].id] = i;
        total_words_ += documents_[i].word_count;
    }
}

void InvertedIndex::add(Document document, const std::vector<std::string>& tokens) {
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
}

void InvertedIndex::remove_documents(const std::unordered_set<std::uint32_t>& document_ids) {
    if (document_ids.empty()) {
        return;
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

    std::vector<std::pair<std::string, const std::vector<Posting>*>> term_lists;
    term_lists.reserve(unique_terms.size());
    for (const auto& term : unique_terms) {
        const auto it = postings_.find(term);
        if (it == postings_.end() || it->second.empty()) {
            return {};
        }
        term_lists.emplace_back(term, &it->second);
    }

    // Start intersection from the shortest posting list for optimal throughput.
    std::sort(term_lists.begin(), term_lists.end(),
              [](const auto& a, const auto& b) { return a.second->size() < b.second->size(); });

    std::vector<std::uint32_t> candidates;
    candidates.reserve(term_lists.front().second->size());
    for (const auto& posting : *term_lists.front().second) {
        candidates.push_back(posting.document_id);
    }

    for (std::size_t idx = 1; idx < term_lists.size() && !candidates.empty(); ++idx) {
        const auto& next_list = *term_lists[idx].second;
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
        for (const auto& [term, list_ptr] : term_lists) {
            (void)term;
            const Posting* posting = find_posting(*list_ptr, doc_id);
            if (posting != nullptr) {
                score += compute_bm25(documents_.size(), avgdl, list_ptr->size(),
                                      posting->term_frequency, doc.word_count);
            }
        }
        results.push_back({doc.path, score, unique_terms, {}});
    }

    std::sort(results.begin(), results.end(), [](const SearchResult& left, const SearchResult& right) {
        if (std::abs(left.score - right.score) > 1e-12) {
            return left.score > right.score;
        }
        return left.path < right.path;
    });
    if (results.size() > limit) {
        results.resize(limit);
    }
    return results;
}

std::vector<SearchResult> InvertedIndex::search_query(const QueryNode& query, std::size_t limit) const {
    if (limit == 0 || documents_.empty()) {
        return {};
    }

    const double avgdl = average_document_length();

    std::vector<std::uint32_t> all_doc_ids;
    all_doc_ids.reserve(documents_.size());
    for (const auto& doc : documents_) {
        all_doc_ids.push_back(doc.id);
    }
    std::sort(all_doc_ids.begin(), all_doc_ids.end());

    const auto eval_term = [&](const std::string& token, const std::string& label) -> std::vector<EvalHit> {
        const auto it = postings_.find(token);
        if (it == postings_.end() || it->second.empty()) {
            return {};
        }
        const auto& list = it->second;
        std::vector<EvalHit> hits;
        hits.reserve(list.size());
        for (const auto& posting : list) {
            const auto doc_it = doc_id_to_index_.find(posting.document_id);
            if (doc_it == doc_id_to_index_.end()) {
                continue;
            }
            const Document& doc = documents_[doc_it->second];
            const double score = compute_bm25(documents_.size(), avgdl, list.size(),
                                              posting.term_frequency, doc.word_count);
            hits.push_back({posting.document_id, score, {label}});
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

        std::vector<const std::vector<Posting>*> lists;
        lists.reserve(tokens.size());
        for (const auto& token : tokens) {
            const auto it = postings_.find(token);
            if (it == postings_.end() || it->second.empty()) {
                return {};
            }
            lists.push_back(&it->second);
        }

        // Order posting lists by length to narrow candidates quickly.
        std::vector<std::size_t> order(lists.size());
        for (std::size_t i = 0; i < lists.size(); ++i) {
            order[i] = i;
        }
        std::sort(order.begin(), order.end(),
                  [&](std::size_t a, std::size_t b) { return lists[a]->size() < lists[b]->size(); });

        std::vector<std::uint32_t> candidates;
        candidates.reserve(lists[order[0]]->size());
        for (const auto& p : *lists[order[0]]) {
            candidates.push_back(p.document_id);
        }

        for (std::size_t idx = 1; idx < order.size() && !candidates.empty(); ++idx) {
            const auto& next_list = *lists[order[idx]];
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
                term_postings[k] = find_posting(*lists[k], doc_id);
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
                const std::string label = node.raw_text.empty() && !node.tokens.empty() ? node.tokens[0] : node.raw_text;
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
        if (std::abs(left.score - right.score) > 1e-12) {
            return left.score > right.score;
        }
        return left.path < right.path;
    });
    if (results.size() > limit) {
        results.resize(limit);
    }
    return results;
}

std::size_t InvertedIndex::document_count() const { return documents_.size(); }
std::size_t InvertedIndex::term_count() const { return postings_.size(); }
std::size_t InvertedIndex::total_word_count() const { return total_words_; }

double InvertedIndex::average_document_length() const {
    if (documents_.empty()) {
        return 0.0;
    }
    return static_cast<double>(total_words_) / static_cast<double>(documents_.size());
}

const std::vector<Document>& InvertedIndex::documents() const { return documents_; }
const std::unordered_map<std::string, std::vector<Posting>>& InvertedIndex::postings() const { return postings_; }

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
    return index;
}

} // namespace doc_finder
