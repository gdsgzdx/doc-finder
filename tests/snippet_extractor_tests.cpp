#include "doc_finder/snippet_extractor.hpp"
#ifdef NDEBUG
#undef NDEBUG
#endif

#include <cassert>
#include <iostream>
#include <string>

int main() {
    const doc_finder::SnippetExtractor extractor;

    const std::string content =
        "Line one has nothing relevant.\n"
        "Line two talks about BM25 ranking briefly.\n"
        "Line three explains BM25 ranking and inverted index design in detail.\n"
        "第四行介绍本地倒排索引与中文检索高亮效果，并且包含很长很长的一段补充说明文字用于验证截断时不会切坏UTF8多字节字符边界。\n";

    // Line 3 matches both terms so it ranks ahead of line 2 when limit = 1
    const auto top1 = extractor.extract_from_text(content, {"bm25", "inverted index"}, 1, 120);
    assert(top1.size() == 1);
    assert(top1[0].line_number == 3);
    assert(top1[0].text.find("[BM25]") != std::string::npos);
    assert(top1[0].text.find("[inverted index]") != std::string::npos);

    // Chinese snippet with tight max_chars must stay valid UTF-8 and highlight term
    const auto zh = extractor.extract_from_text(content, {"倒排索引"}, 1, 40);
    assert(zh.size() == 1);
    assert(zh[0].line_number == 4);
    assert(zh[0].text.find("[倒排索引]") != std::string::npos);

    std::cout << "snippet_extractor_tests: passed\n";
    return 0;
}
