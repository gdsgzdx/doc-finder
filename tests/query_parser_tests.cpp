#include "doc_finder/query_parser.hpp"
#ifdef NDEBUG
#undef NDEBUG
#endif

#include <cassert>
#include <iostream>

using doc_finder::QueryNode;
using doc_finder::QueryParser;

int main() {
    const QueryParser parser;

    // Empty / punctuation / stop-word-only queries
    assert(!parser.parse("").has_value());
    assert(!parser.parse("   !!! ").has_value());
    assert(!parser.parse("the and to").has_value());

    // Implicit AND
    const auto implicit_and = parser.parse("modern cpp");
    assert(implicit_and.has_value());
    assert(implicit_and->type == QueryNode::Type::And);
    assert(implicit_and->children.size() == 2);

    // Boolean OR + NOT shorthand with parentheses
    const auto complex = parser.parse("(cpp OR rust) -legacy");
    assert(complex.has_value());
    assert(complex->type == QueryNode::Type::And);
    assert(complex->children[0].type == QueryNode::Type::Or);
    assert(complex->children[1].type == QueryNode::Type::Not);

    // Exact phrase
    const auto phrase = parser.parse("\"inverted index\"");
    assert(phrase.has_value());
    assert(phrase->type == QueryNode::Type::Phrase);
    assert(phrase->tokens.size() == 2);
    assert(phrase->tokens[0] == "inverted");
    assert(phrase->tokens[1] == "index");

    // Multi-char CJK query becomes a bigram phrase
    const auto cjk = parser.parse("倒排索引");
    assert(cjk.has_value());
    assert(cjk->type == QueryNode::Type::Phrase);
    assert(cjk->tokens.size() == 3);

    // Malformed queries do not crash
    assert(!parser.parse("OR").has_value());
    assert(!parser.parse("AND NOT").has_value());
    assert(parser.parse("((cpp").has_value());

    std::cout << "query_parser_tests: passed\n";
    return 0;
}
