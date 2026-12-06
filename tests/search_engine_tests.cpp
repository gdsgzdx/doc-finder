#include "doc_finder/search_engine.hpp"
#ifdef NDEBUG
#undef NDEBUG
#endif

#include <cassert>
#include <cmath>
#include <iostream>

int main() {
    const doc_finder::Tokenizer tokenizer;
    doc_finder::InvertedIndex index;

    const auto add_doc = [&](std::uint32_t id, const std::string& path, const std::string& text) {
        const auto tokens = tokenizer.tokenize(text);
        index.add({id, path, static_cast<std::uint32_t>(tokens.size()), 0, text.size()}, tokens);
    };

    add_doc(1, "one.md", "Modern cpp inverted index search engine");
    add_doc(2, "two.md", "Modern rust memory safety guide");
    add_doc(3, "three.md", "中文全文检索与倒排索引实践");

    const doc_finder::SearchEngine engine{std::move(index)};

    assert(engine.search("modern cpp", 10).size() == 1);
    const auto result = engine.search("modern cpp", 10).at(0);
    assert(result.path == "one.md");
    assert(result.matched_terms.size() == 2);

    // WAND vs Brute-Force via SearchEngine
    doc_finder::SearchOptions opts_wand;
    opts_wand.limit = 10;
    opts_wand.use_wand = true;
    doc_finder::SearchOptions opts_brute = opts_wand;
    opts_brute.use_wand = false;

    doc_finder::SearchStats wand_stats{};
    doc_finder::SearchStats brute_stats{};
    const auto r_wand = engine.search("cpp OR rust", opts_wand, &wand_stats);
    const auto r_brute = engine.search("cpp OR rust", opts_brute, &brute_stats);
    assert(wand_stats.used_wand);
    assert(!brute_stats.used_wand);
    assert(r_wand.size() == 2 && r_brute.size() == 2);
    for (std::size_t i = 0; i < r_wand.size(); ++i) {
        assert(r_wand[i].path == r_brute[i].path);
        assert(std::abs(r_wand[i].score - r_brute[i].score) <= 1e-12);
    }

    assert(engine.search("modern -rust", 10).size() == 1);
    assert(engine.search("\"inverted index\"", 10).size() == 1);
    assert(engine.search("倒排索引", 10).size() == 1);
    assert(engine.search("   !!!", 10).empty());
    assert(engine.search("modern", 1).size() == 1);

    std::cout << "search_engine_tests: passed\n";
    return 0;
}
