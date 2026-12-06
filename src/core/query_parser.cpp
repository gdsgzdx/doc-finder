#include "doc_finder/query_parser.hpp"

#include <cstddef>
#include <string>
#include <utility>
#include <vector>

namespace doc_finder {
namespace {

enum class LexKind {
    Word,
    Phrase,
    And,
    Or,
    Not,
    LParen,
    RParen
};

struct LexToken {
    LexKind kind{LexKind::Word};
    std::string text;
};

bool is_whitespace(unsigned char ch) {
    return ch == ' ' || ch == '\t' || ch == '\r' || ch == '\n';
}

bool contains_non_ascii(std::string_view text) {
    for (const unsigned char ch : text) {
        if (ch >= 0x80) {
            return true;
        }
    }
    return false;
}

std::vector<LexToken> lex_query(std::string_view query) {
    std::vector<LexToken> tokens;
    std::size_t i = 0;
    while (i < query.size()) {
        while (i < query.size() && is_whitespace(static_cast<unsigned char>(query[i]))) {
            ++i;
        }
        if (i >= query.size()) {
            break;
        }

        const char ch = query[i];
        if (ch == '(') {
            tokens.push_back({LexKind::LParen, "("});
            ++i;
        } else if (ch == ')') {
            tokens.push_back({LexKind::RParen, ")"});
            ++i;
        } else if (ch == '"') {
            ++i;
            const std::size_t start = i;
            while (i < query.size() && query[i] != '"') {
                ++i;
            }
            tokens.push_back({LexKind::Phrase, std::string(query.substr(start, i - start))});
            if (i < query.size() && query[i] == '"') {
                ++i;
            }
        } else if (ch == '-' && i + 1 < query.size() && !is_whitespace(static_cast<unsigned char>(query[i + 1]))) {
            tokens.push_back({LexKind::Not, "-"});
            ++i;
        } else {
            const std::size_t start = i;
            while (i < query.size() &&
                   !is_whitespace(static_cast<unsigned char>(query[i])) &&
                   query[i] != '(' && query[i] != ')' && query[i] != '"') {
                ++i;
            }
            std::string word(query.substr(start, i - start));
            if (word == "AND") {
                tokens.push_back({LexKind::And, std::move(word)});
            } else if (word == "OR") {
                tokens.push_back({LexKind::Or, std::move(word)});
            } else if (word == "NOT") {
                tokens.push_back({LexKind::Not, std::move(word)});
            } else {
                tokens.push_back({LexKind::Word, std::move(word)});
            }
        }
    }
    return tokens;
}

class Parser {
public:
    Parser(const std::vector<LexToken>& tokens, const Tokenizer& tokenizer)
        : tokens_(tokens), tokenizer_(tokenizer) {}

    std::optional<QueryNode> parse_expression() {
        return parse_or();
    }

private:
    bool at_end() const { return pos_ >= tokens_.size(); }
    const LexToken& peek() const { return tokens_[pos_]; }

    std::optional<QueryNode> parse_or() {
        auto left = parse_and();
        while (!at_end() && peek().kind == LexKind::Or) {
            ++pos_;
            auto right = parse_and();
            if (!left) {
                left = std::move(right);
            } else if (right) {
                QueryNode node;
                node.type = QueryNode::Type::Or;
                node.children.push_back(std::move(*left));
                node.children.push_back(std::move(*right));
                left = std::move(node);
            }
        }
        return left;
    }

    std::optional<QueryNode> parse_and() {
        auto left = parse_not();
        while (!at_end()) {
            const LexKind kind = peek().kind;
            if (kind == LexKind::Or || kind == LexKind::RParen) {
                break;
            }
            if (kind == LexKind::And) {
                ++pos_;
            }
            auto right = parse_not();
            if (!left) {
                left = std::move(right);
            } else if (right) {
                QueryNode node;
                node.type = QueryNode::Type::And;
                node.children.push_back(std::move(*left));
                node.children.push_back(std::move(*right));
                left = std::move(node);
            }
        }
        return left;
    }

    std::optional<QueryNode> parse_not() {
        if (!at_end() && peek().kind == LexKind::Not) {
            ++pos_;
            auto operand = parse_not();
            if (!operand) {
                return std::nullopt;
            }
            QueryNode node;
            node.type = QueryNode::Type::Not;
            node.children.push_back(std::move(*operand));
            return node;
        }
        return parse_primary();
    }

    std::optional<QueryNode> parse_primary() {
        if (at_end()) {
            return std::nullopt;
        }
        const LexToken token = peek();
        if (token.kind == LexKind::LParen) {
            ++pos_;
            auto inner = parse_or();
            if (!at_end() && peek().kind == LexKind::RParen) {
                ++pos_;
            }
            return inner;
        }
        if (token.kind == LexKind::Phrase) {
            ++pos_;
            auto terms = tokenizer_.tokenize(token.text);
            if (terms.empty()) {
                return std::nullopt;
            }
            QueryNode node;
            node.type = terms.size() == 1 ? QueryNode::Type::Term : QueryNode::Type::Phrase;
            node.raw_text = token.text;
            node.tokens = std::move(terms);
            return node;
        }
        if (token.kind == LexKind::Word) {
            ++pos_;
            auto terms = tokenizer_.tokenize(token.text);
            if (terms.empty()) {
                return std::nullopt;
            }
            if (terms.size() == 1) {
                QueryNode node;
                node.type = QueryNode::Type::Term;
                node.raw_text = contains_non_ascii(token.text) ? terms[0] : terms[0];
                node.tokens = std::move(terms);
                return node;
            }
            if (contains_non_ascii(token.text)) {
                QueryNode node;
                node.type = QueryNode::Type::Phrase;
                node.raw_text = token.text;
                node.tokens = std::move(terms);
                return node;
            }
            // Compound ASCII token (e.g., "tf-idf" or "c++17"): combine with AND.
            QueryNode current;
            current.type = QueryNode::Type::Term;
            current.raw_text = terms[0];
            current.tokens = {terms[0]};
            for (std::size_t k = 1; k < terms.size(); ++k) {
                QueryNode next;
                next.type = QueryNode::Type::Term;
                next.raw_text = terms[k];
                next.tokens = {terms[k]};

                QueryNode combined;
                combined.type = QueryNode::Type::And;
                combined.children.push_back(std::move(current));
                combined.children.push_back(std::move(next));
                current = std::move(combined);
            }
            return current;
        }
        // Skip unexpected operator token to avoid infinite loop.
        ++pos_;
        return std::nullopt;
    }

    const std::vector<LexToken>& tokens_;
    const Tokenizer& tokenizer_;
    std::size_t pos_{0};
};

} // namespace

QueryParser::QueryParser(Tokenizer tokenizer) : tokenizer_(std::move(tokenizer)) {}

std::optional<QueryNode> QueryParser::parse(std::string_view query) const {
    const auto lex_tokens = lex_query(query);
    if (lex_tokens.empty()) {
        return std::nullopt;
    }
    Parser parser(lex_tokens, tokenizer_);
    return parser.parse_expression();
}

} // namespace doc_finder
