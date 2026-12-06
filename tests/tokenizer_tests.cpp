#include "doc_finder/tokenizer.hpp"
#ifdef NDEBUG
#undef NDEBUG
#endif

#include <cassert>
#include <iostream>
#include <string>
#include <vector>

using doc_finder::Tokenizer;

int main() {
    const Tokenizer tokenizer;

    // ASCII normalization, punctuation split, and stop-word filtering
    assert((tokenizer.tokenize("C++ Search ENGINE, index.") ==
            std::vector<std::string>{"search", "engine", "index"}));
    assert((tokenizer.tokenize("the A an document for in to") ==
            std::vector<std::string>{"document"}));
    assert(tokenizer.tokenize("--- !!! ___").empty());

    // CJK bigram tokenization
    assert((tokenizer.tokenize("倒排索引") ==
            std::vector<std::string>{"倒排", "排索", "索引"}));

    // Single CJK character boundary
    assert((tokenizer.tokenize("C++ 栈 队列") ==
            std::vector<std::string>{"栈", "队列"}));

    // Mixed ASCII + CJK text
    assert((tokenizer.tokenize("C++17倒排索引Engine") ==
            std::vector<std::string>{"17", "倒排", "排索", "索引", "engine"}));

    // Invalid UTF-8 bytes are skipped safely without crashing
    const std::string bad_utf8 = std::string("\xFF\xFE") + "valid" + std::string("\x80\xC0") + "token";
    assert((tokenizer.tokenize(bad_utf8) == std::vector<std::string>{"valid", "token"}));

    std::cout << "tokenizer_tests: passed\n";
    return 0;
}
