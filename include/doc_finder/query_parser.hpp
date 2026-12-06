#pragma once

#include "doc_finder/tokenizer.hpp"

#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace doc_finder {

struct QueryNode {
    enum class Type {
        Term,
        Phrase,
        And,
        Or,
        Not
    };

    Type type{Type::Term};
    std::string raw_text;
    std::vector<std::string> tokens;
    std::vector<QueryNode> children;
};

class QueryParser {
public:
    explicit QueryParser(Tokenizer tokenizer = Tokenizer{});
    std::optional<QueryNode> parse(std::string_view query) const;

private:
    Tokenizer tokenizer_;
};

} // namespace doc_finder
