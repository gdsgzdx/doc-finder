#include "doc_finder/index_store.hpp"
#include "doc_finder/inverted_index.hpp"
#include "doc_finder/query_parser.hpp"
#ifdef NDEBUG
#undef NDEBUG
#endif

#include <cassert>
#include <cmath>
#include <cstdint>
#include <filesystem>
#include <iostream>
#include <string>
#include <vector>

namespace {

std::uint64_t next_rand(std::uint64_t& s) {
    std::uint64_t z = (s += 0x9E3779B97F4A7C15ULL);
    z = (z ^ (z >> 30)) * 0xBF58476D1CE4E5B9ULL;
    z = (z ^ (z >> 27)) * 0x94D049BB133111EBULL;
    return z ^ (z >> 31);
}

void assert_results_equal(const std::vector<doc_finder::SearchResult>& a,
                          const std::vector<doc_finder::SearchResult>& b) {
    assert(a.size() == b.size());
    for (std::size_t i = 0; i < a.size(); ++i) {
        assert(a[i].path == b[i].path);
        assert(std::abs(a[i].score - b[i].score) <= 1e-12);
        assert(a[i].matched_terms == b[i].matched_terms);
    }
}

void verify_wand_equivalence(const doc_finder::InvertedIndex& idx, const doc_finder::QueryParser& parser) {
    const std::vector<std::string> queries{
        "bm25 OR wand",
        "bm25 OR wand OR varint OR mmap",
        "delta OR pruning OR parallel OR crc32",
        "bm25 OR bm25 OR wand",
        "nonexistent OR wand OR mmap",
        "nonexistent1 OR nonexistent2",
        "common0 OR common1 OR bm25 OR wand OR varint",
        "倒排 OR 索引 OR 压缩"
    };
    const std::vector<std::size_t> limits{1, 3, 5, 10, 25, 100};

    std::size_t total_pruned = 0;
    for (const auto& q_str : queries) {
        const auto parsed = parser.parse(q_str);
        assert(parsed.has_value());
        for (const std::size_t lim : limits) {
            doc_finder::SearchStats brute_stats{};
            doc_finder::SearchStats wand_stats{};
            const auto brute_res = idx.search_query(*parsed, lim, &brute_stats, /*use_wand=*/false);
            const auto wand_res = idx.search_query(*parsed, lim, &wand_stats, /*use_wand=*/true);
            assert_results_equal(wand_res, brute_res);
            assert(wand_stats.used_wand);
            assert(!brute_stats.used_wand);
            assert(wand_stats.evaluated_docs <= brute_stats.evaluated_docs);
            if (brute_stats.evaluated_docs > wand_stats.evaluated_docs) {
                total_pruned += (brute_stats.evaluated_docs - wand_stats.evaluated_docs);
                assert(wand_stats.skipped_docs > 0);
            }
        }
    }
    assert(total_pruned > 0);

    // Also verify search_or() directly
    doc_finder::SearchStats or_brute_stats{};
    doc_finder::SearchStats or_wand_stats{};
    const auto or_brute = idx.search_or({"bm25", "wand", "varint", "mmap"}, 10, &or_brute_stats, false);
    const auto or_wand = idx.search_or({"bm25", "wand", "varint", "mmap"}, 10, &or_wand_stats, true);
    assert_results_equal(or_wand, or_brute);
    assert(or_wand_stats.used_wand);
    assert(or_wand_stats.evaluated_docs < or_brute_stats.evaluated_docs);
}

} // namespace

int main() {
    doc_finder::InvertedIndex index;
    index.add({1, "b.md", 3, 100, 30}, {"alpha", "alpha", "beta"});
    index.add({2, "a.md", 2, 100, 20}, {"alpha", "beta"});
    index.add({3, "c.md", 1, 100, 10}, {"alpha"});

    assert(index.document_count() == 3);
    assert(index.term_count() == 2);
    assert(index.total_word_count() == 6);

    // Universal term ("alpha" in all 3 docs) MUST still yield positive BM25 scores (not 0.0)
    const auto universal = index.search({"alpha"}, 10);
    assert(universal.size() == 3);
    for (const auto& res : universal) {
        assert(std::isfinite(res.score) && res.score > 0.0);
    }

    // AND search
    const auto both = index.search({"alpha", "beta"}, 10);
    assert(both.size() == 2);
    assert(index.search({"alpha", "missing"}, 10).empty());
    assert(index.search({"missing", "alpha"}, 10).empty());
    assert(index.search({"alpha"}, 1).size() == 1);

    // Zero word_count document should not trigger NaN/inf divide-by-zero
    index.add({4, "zero.md", 0, 0, 0}, {"alpha"});
    const auto with_zero = index.search({"alpha"}, 10);
    for (const auto& res : with_zero) {
        assert(std::isfinite(res.score));
    }

    // Phrase, Boolean OR, Boolean NOT, and Chinese phrase search
    doc_finder::InvertedIndex rich;
    const doc_finder::Tokenizer tokenizer;
    const doc_finder::QueryParser parser(tokenizer);

    const auto add_doc = [&](std::uint32_t id, const std::string& path, const std::string& text) {
        const auto tokens = tokenizer.tokenize(text);
        rich.add({id, path, static_cast<std::uint32_t>(tokens.size()), 0, text.size()}, tokens);
    };

    add_doc(1, "doc1.md", "Modern inverted index supports fast BM25 search and C++17");
    add_doc(2, "doc2.md", "Index is inverted here so words are reversed legacy");
    add_doc(3, "doc3.md", "Rust compiler optimization and fast systems programming");
    add_doc(4, "zh.md", "本地倒排索引引擎支持中文检索与相关性排序");
    add_doc(5, "zh_scatter.md", "这里有倒排两个字，后面才提到索引结构");

    // Exact phrase matches doc1 only, not doc2
    const auto phrase_q = parser.parse("\"inverted index\"");
    assert(phrase_q.has_value());
    const auto phrase_res = rich.search_query(*phrase_q, 10);
    assert(phrase_res.size() == 1);
    assert(phrase_res[0].path == "doc1.md");

    // Boolean OR
    const auto or_q = parser.parse("bm25 OR rust");
    assert(or_q.has_value());
    const auto or_res = rich.search_query(*or_q, 10);
    assert(or_res.size() == 2);

    // Boolean NOT / -term
    const auto not_q = parser.parse("index -legacy");
    assert(not_q.has_value());
    const auto not_res = rich.search_query(*not_q, 10);
    assert(not_res.size() == 1);
    assert(not_res[0].path == "doc1.md");

    // Chinese contiguous phrase matches zh.md only, not zh_scatter.md
    const auto zh_q = parser.parse("倒排索引");
    assert(zh_q.has_value());
    const auto zh_res = rich.search_query(*zh_q, 10);
    assert(zh_res.size() == 1);
    assert(zh_res[0].path == "zh.md");

    // Document removal prunes documents and empty terms
    rich.remove_documents({3});
    assert(rich.document_count() == 4);
    assert(rich.search({"rust"}, 10).empty());

    // WAND Top-K vs Brute-Force BM25 100% equivalence regression test (in-memory & mmap DFI3)
    doc_finder::InvertedIndex wand_corpus;
    static constexpr const char* kTerms[] = {
        "bm25", "wand", "varint", "mmap", "delta", "pruning", "parallel", "crc32",
        "common0", "common1", "倒排", "索引", "压缩"
    };
    std::uint64_t rng = 0x123456789ABCDEF0ULL;
    for (std::uint32_t id = 1; id <= 600; ++id) {
        std::vector<std::string> toks;
        const std::size_t len = 25 + static_cast<std::size_t>(next_rand(rng) % 80);
        toks.reserve(len + 20);
        for (std::size_t w = 0; w < len; ++w) {
            toks.push_back("fill" + std::to_string(next_rand(rng) % 40));
        }
        // Add 2-4 terms from kTerms
        const std::size_t picks = 2 + static_cast<std::size_t>(next_rand(rng) % 3);
        for (std::size_t p = 0; p < picks; ++p) {
            toks.emplace_back(kTerms[next_rand(rng) % 13]);
        }
        // Specialist docs with high TF bursts
        if (id % 25 == 0) {
            for (int r = 0; r < 6; ++r) {
                toks.emplace_back("bm25");
                toks.emplace_back("wand");
                toks.emplace_back("varint");
            }
        }
        // Deliberate exact-tie docs (identical length & terms) to stress tie-breaking
        if (id >= 580 && id <= 595) {
            toks = {"bm25", "wand", "tiefiller0", "tiefiller1", "tiefiller2"};
        }
        wand_corpus.add({id, "docs/d_" + std::to_string(1000 - id) + ".md",
                         static_cast<std::uint32_t>(toks.size()), 0, toks.size() * 6},
                        toks);
    }

    // Verify on in-memory index
    verify_wand_equivalence(wand_corpus, parser);

    // Verify on mmap-backed DFI3 index
    const auto tmp_idx = std::filesystem::temp_directory_path() / "doc_finder_wand_equiv_test.bin";
    const doc_finder::IndexStore store;
    store.save(tmp_idx, wand_corpus);
    {
        const auto mapped = store.open_mapped(tmp_idx, true);
        assert(mapped.is_mapped());
        assert(mapped.decoded_term_count() == 0);
        verify_wand_equivalence(mapped, parser);
    }
    store.clear(tmp_idx);

    std::cout << "inverted_index_tests: passed\n";
    return 0;
}
