#pragma once

#include "doc_finder/inverted_index.hpp"

#include <cstddef>
#include <cstdint>
#include <filesystem>

namespace doc_finder {

class IndexStore {
public:
    void save(const std::filesystem::path& path, const InvertedIndex& index) const;
    InvertedIndex load(const std::filesystem::path& path) const;
    InvertedIndex open_mapped(const std::filesystem::path& path, bool verify_crc = true) const;
    bool exists(const std::filesystem::path& path) const;
    void clear(const std::filesystem::path& path) const;

    static std::uint32_t crc32(const char* data, std::size_t length);
    static std::size_t estimate_uncompressed_size(const InvertedIndex& index);
};

} // namespace doc_finder
