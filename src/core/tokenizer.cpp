#include "doc_finder/tokenizer.hpp"

#include <array>
#include <cstddef>
#include <cstdint>

namespace doc_finder {
namespace {

bool is_ascii_alnum(unsigned char ch) {
    return (ch >= 'a' && ch <= 'z') || (ch >= 'A' && ch <= 'Z') || (ch >= '0' && ch <= '9');
}

char to_ascii_lower(unsigned char ch) {
    if (ch >= 'A' && ch <= 'Z') {
        return static_cast<char>(ch - 'A' + 'a');
    }
    return static_cast<char>(ch);
}

// Decodes one UTF-8 codepoint starting at text[index].
// Advances index by the consumed byte count (>= 1). Returns 0 on invalid byte.
std::uint32_t decode_utf8(std::string_view text, std::size_t& index, std::size_t& byte_len) {
    const unsigned char lead = static_cast<unsigned char>(text[index]);
    if (lead < 0x80) {
        byte_len = 1;
        index += 1;
        return lead;
    }
    if ((lead & 0xE0) == 0xC0 && index + 1 < text.size()) {
        const unsigned char b1 = static_cast<unsigned char>(text[index + 1]);
        if ((b1 & 0xC0) == 0x80) {
            const std::uint32_t cp = ((static_cast<std::uint32_t>(lead & 0x1F)) << 6) |
                                     static_cast<std::uint32_t>(b1 & 0x3F);
            if (cp >= 0x80) {
                byte_len = 2;
                index += 2;
                return cp;
            }
        }
    } else if ((lead & 0xF0) == 0xE0 && index + 2 < text.size()) {
        const unsigned char b1 = static_cast<unsigned char>(text[index + 1]);
        const unsigned char b2 = static_cast<unsigned char>(text[index + 2]);
        if ((b1 & 0xC0) == 0x80 && (b2 & 0xC0) == 0x80) {
            const std::uint32_t cp = ((static_cast<std::uint32_t>(lead & 0x0F)) << 12) |
                                     ((static_cast<std::uint32_t>(b1 & 0x3F)) << 6) |
                                     static_cast<std::uint32_t>(b2 & 0x3F);
            if (cp >= 0x800 && !(cp >= 0xD800 && cp <= 0xDFFF)) {
                byte_len = 3;
                index += 3;
                return cp;
            }
        }
    } else if ((lead & 0xF8) == 0xF0 && index + 3 < text.size()) {
        const unsigned char b1 = static_cast<unsigned char>(text[index + 1]);
        const unsigned char b2 = static_cast<unsigned char>(text[index + 2]);
        const unsigned char b3 = static_cast<unsigned char>(text[index + 3]);
        if ((b1 & 0xC0) == 0x80 && (b2 & 0xC0) == 0x80 && (b3 & 0xC0) == 0x80) {
            const std::uint32_t cp = ((static_cast<std::uint32_t>(lead & 0x07)) << 18) |
                                     ((static_cast<std::uint32_t>(b1 & 0x3F)) << 12) |
                                     ((static_cast<std::uint32_t>(b2 & 0x3F)) << 6) |
                                     static_cast<std::uint32_t>(b3 & 0x3F);
            if (cp >= 0x10000 && cp <= 0x10FFFF) {
                byte_len = 4;
                index += 4;
                return cp;
            }
        }
    }
    byte_len = 1;
    index += 1;
    return 0;
}

} // namespace

bool Tokenizer::is_stop_word(std::string_view word) {
    static constexpr std::array<std::string_view, 18> kStopWords{
        "a", "an", "and", "are", "as", "at", "be", "by", "for",
        "from", "in", "is", "it", "of", "on", "or", "the", "to"};
    for (const auto stop_word : kStopWords) {
        if (word == stop_word) {
            return true;
        }
    }
    return false;
}

bool Tokenizer::is_cjk(std::uint32_t cp) {
    return (cp >= 0x3400 && cp <= 0x4DBF) ||  // CJK Unified Ideographs Extension A
           (cp >= 0x4E00 && cp <= 0x9FFF) ||  // CJK Unified Ideographs
           (cp >= 0xF900 && cp <= 0xFAFF) ||  // CJK Compatibility Ideographs
           (cp >= 0x3040 && cp <= 0x30FF) ||  // Hiragana & Katakana
           (cp >= 0xAC00 && cp <= 0xD7AF);    // Hangul Syllables
}

std::vector<std::string> Tokenizer::tokenize(std::string_view text) const {
    std::vector<std::string> result;
    std::string ascii_buf;
    std::vector<std::string_view> cjk_run;

    const auto flush_ascii = [&]() {
        if (ascii_buf.size() > 1 && !is_stop_word(ascii_buf)) {
            result.push_back(ascii_buf);
        }
        ascii_buf.clear();
    };

    const auto flush_cjk = [&]() {
        if (cjk_run.size() == 1) {
            result.emplace_back(cjk_run[0]);
        } else if (cjk_run.size() >= 2) {
            for (std::size_t i = 0; i + 1 < cjk_run.size(); ++i) {
                std::string bigram;
                bigram.reserve(cjk_run[i].size() + cjk_run[i + 1].size());
                bigram.append(cjk_run[i]);
                bigram.append(cjk_run[i + 1]);
                result.push_back(std::move(bigram));
            }
        }
        cjk_run.clear();
    };

    std::size_t index = 0;
    while (index < text.size()) {
        const std::size_t start = index;
        std::size_t byte_len = 0;
        const std::uint32_t cp = decode_utf8(text, index, byte_len);

        if (cp < 0x80 && is_ascii_alnum(static_cast<unsigned char>(cp))) {
            flush_cjk();
            ascii_buf.push_back(to_ascii_lower(static_cast<unsigned char>(cp)));
        } else if (is_cjk(cp)) {
            flush_ascii();
            cjk_run.push_back(text.substr(start, byte_len));
        } else {
            flush_ascii();
            flush_cjk();
        }
    }

    flush_ascii();
    flush_cjk();
    return result;
}

} // namespace doc_finder
