#pragma once

#include <cstdint>
#include <filesystem>
#include <string>
#include <vector>

namespace doc_finder {

struct Document {
    std::uint32_t id{};
    std::string path;
    std::uint32_t word_count{};
    std::int64_t mtime_ns{};
    std::uint64_t file_size{};
};

struct Posting {
    std::uint32_t document_id{};
    std::uint32_t term_frequency{};
    std::vector<std::uint32_t> positions;
};

struct Snippet {
    std::uint32_t line_number{};
    std::string text;
};

struct SearchResult {
    std::string path;
    double score{};
    std::vector<std::string> matched_terms;
    std::vector<Snippet> snippets;
};

inline std::string path_to_utf8(const std::filesystem::path& path) {
    return path.generic_u8string();
}

inline std::filesystem::path utf8_to_path(const std::string& utf8_path) {
    return std::filesystem::u8path(utf8_path);
}

} // namespace doc_finder
