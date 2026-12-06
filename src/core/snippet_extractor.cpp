#include "doc_finder/snippet_extractor.hpp"

#include <algorithm>
#include <fstream>
#include <iterator>
#include <string>
#include <utility>
#include <vector>

namespace doc_finder {
namespace {

std::string to_lower_ascii_preserve_utf8(std::string_view input) {
    std::string out;
    out.reserve(input.size());
    for (const char ch : input) {
        if (ch >= 'A' && ch <= 'Z') {
            out.push_back(static_cast<char>(ch - 'A' + 'a'));
        } else {
            out.push_back(ch);
        }
    }
    return out;
}

bool is_utf8_continuation(unsigned char byte) {
    return (byte & 0xC0u) == 0x80u;
}

std::size_t align_utf8_start(std::string_view text, std::size_t pos) {
    while (pos < text.size() && is_utf8_continuation(static_cast<unsigned char>(text[pos]))) {
        ++pos;
    }
    return pos;
}

std::size_t align_utf8_end(std::string_view text, std::size_t pos) {
    if (pos >= text.size()) {
        return text.size();
    }
    while (pos > 0 && is_utf8_continuation(static_cast<unsigned char>(text[pos]))) {
        --pos;
    }
    return pos;
}

std::string trim_spaces(std::string_view text) {
    std::size_t start = 0;
    while (start < text.size() && (text[start] == ' ' || text[start] == '\t')) {
        ++start;
    }
    std::size_t end = text.size();
    while (end > start && (text[end - 1] == ' ' || text[end - 1] == '\t' || text[end - 1] == '\r')) {
        --end;
    }
    return std::string(text.substr(start, end - start));
}

std::string highlight_window(std::string_view line,
                             const std::vector<std::string>& needles,
                             std::size_t first_match,
                             std::size_t max_chars) {
    std::size_t win_start = 0;
    std::size_t win_end = line.size();
    if (line.size() > max_chars) {
        const std::size_t lead = max_chars / 3;
        win_start = first_match > lead ? first_match - lead : 0;
        win_start = align_utf8_start(line, win_start);
        win_end = std::min(line.size(), win_start + max_chars);
        win_end = align_utf8_end(line, win_end);
        if (win_end <= win_start) {
            win_end = line.size();
        }
    }

    const std::string_view slice = line.substr(win_start, win_end - win_start);
    const std::string lower_slice = to_lower_ascii_preserve_utf8(slice);

    std::vector<std::pair<std::size_t, std::size_t>> spans;
    for (const auto& needle : needles) {
        if (needle.empty()) {
            continue;
        }
        std::size_t pos = 0;
        while ((pos = lower_slice.find(needle, pos)) != std::string::npos) {
            spans.emplace_back(pos, pos + needle.size());
            pos += needle.size();
        }
    }

    std::sort(spans.begin(), spans.end(), [](const auto& a, const auto& b) {
        if (a.first != b.first) {
            return a.first < b.first;
        }
        return a.second > b.second;
    });

    std::vector<std::pair<std::size_t, std::size_t>> merged;
    for (const auto& span : spans) {
        if (merged.empty() || span.first >= merged.back().second) {
            merged.push_back(span);
        } else if (span.second > merged.back().second) {
            merged.back().second = span.second;
        }
    }

    std::string result;
    if (win_start > 0) {
        result += "...";
    }
    std::size_t cursor = 0;
    for (const auto& [begin, end] : merged) {
        result.append(slice.substr(cursor, begin - cursor));
        result.push_back('[');
        result.append(slice.substr(begin, end - begin));
        result.push_back(']');
        cursor = end;
    }
    result.append(slice.substr(cursor));
    if (win_end < line.size()) {
        result += "...";
    }
    return result;
}

} // namespace

std::vector<Snippet> SnippetExtractor::extract(const std::string& utf8_path,
                                               const std::vector<std::string>& matched_terms,
                                               std::size_t max_snippets,
                                               std::size_t max_chars) const {
    if (max_snippets == 0 || matched_terms.empty()) {
        return {};
    }
    std::ifstream input(utf8_to_path(utf8_path), std::ios::binary);
    if (!input) {
        return {};
    }
    const std::string content((std::istreambuf_iterator<char>(input)), std::istreambuf_iterator<char>());
    return extract_from_text(content, matched_terms, max_snippets, max_chars);
}

std::vector<Snippet> SnippetExtractor::extract_from_text(std::string_view content,
                                                         const std::vector<std::string>& matched_terms,
                                                         std::size_t max_snippets,
                                                         std::size_t max_chars) const {
    if (max_snippets == 0 || matched_terms.empty() || content.empty()) {
        return {};
    }

    std::vector<std::string> needles;
    needles.reserve(matched_terms.size());
    for (const auto& term : matched_terms) {
        const std::string lower = to_lower_ascii_preserve_utf8(term);
        if (!lower.empty()) {
            needles.push_back(lower);
        }
    }
    if (needles.empty()) {
        return {};
    }

    struct ScoredLine {
        std::uint32_t line_number{};
        std::size_t distinct_hits{};
        std::size_t first_match{};
        std::string text;
    };

    std::vector<ScoredLine> candidates;
    std::uint32_t line_number = 0;
    std::size_t pos = 0;

    while (pos <= content.size()) {
        const std::size_t newline = content.find('\n', pos);
        const std::size_t line_end = newline == std::string_view::npos ? content.size() : newline;
        ++line_number;

        const std::string trimmed = trim_spaces(content.substr(pos, line_end - pos));
        if (!trimmed.empty()) {
            const std::string lower = to_lower_ascii_preserve_utf8(trimmed);
            std::size_t distinct = 0;
            std::size_t first_match = std::string::npos;
            for (const auto& needle : needles) {
                const std::size_t found = lower.find(needle);
                if (found != std::string::npos) {
                    ++distinct;
                    if (found < first_match) {
                        first_match = found;
                    }
                }
            }
            if (distinct > 0) {
                candidates.push_back({line_number, distinct, first_match, trimmed});
            }
        }

        if (newline == std::string_view::npos) {
            break;
        }
        pos = newline + 1;
    }

    std::sort(candidates.begin(), candidates.end(), [](const ScoredLine& a, const ScoredLine& b) {
        if (a.distinct_hits != b.distinct_hits) {
            return a.distinct_hits > b.distinct_hits;
        }
        return a.line_number < b.line_number;
    });

    if (candidates.size() > max_snippets) {
        candidates.resize(max_snippets);
    }

    std::sort(candidates.begin(), candidates.end(), [](const ScoredLine& a, const ScoredLine& b) {
        return a.line_number < b.line_number;
    });

    std::vector<Snippet> snippets;
    snippets.reserve(candidates.size());
    for (const auto& item : candidates) {
        snippets.push_back({
            item.line_number,
            highlight_window(item.text, needles, item.first_match, max_chars)
        });
    }
    return snippets;
}

} // namespace doc_finder
