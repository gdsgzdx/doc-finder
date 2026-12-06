#include "doc_finder/inverted_index.hpp"
#include "doc_finder/query_parser.hpp"
#ifdef NDEBUG
#undef NDEBUG
#endif

#include <cassert>
#include <cmath>
#include <iostream>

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

    std::cout << "inverted_index_tests: passed\n";
    return 0;
}
