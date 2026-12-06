#pragma once

#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

namespace doc_finder {

class Tokenizer {
public:
    std::vector<std::string> tokenize(std::string_view text) const;
    static bool is_stop_word(std::string_view word);
    static bool is_cjk(std::uint32_t codepoint);
};

} // namespace doc_finder
