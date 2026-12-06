#pragma once

#include "doc_finder/document.hpp"
#include "doc_finder/inverted_index.hpp"
#include "doc_finder/tokenizer.hpp"

#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <string>
#include <utility>
#include <vector>

namespace doc_finder {

struct ScanOptions {
    std::vector<std::string> extensions{".md", ".txt"};
    std::vector<std::string> ignore_dirs{
        ".git", ".doc_finder", "node_modules", "build", "target", "dist", ".vs", ".idea", ".vscode"};
    std::size_t threads{0}; // 0 = auto (std::thread::hardware_concurrency())
};

struct ScannedFile {
    std::filesystem::path fs_path;
    std::string utf8_path;
    std::int64_t mtime_ns{};
    std::uint64_t file_size{};
};

struct ScanReport {
    std::vector<Document> documents;
    std::vector<std::pair<Document, std::vector<std::string>>> tokenized_documents;
    std::vector<std::string> errors;
};

struct IncrementalUpdateStats {
    std::size_t added{};
    std::size_t updated{};
    std::size_t unchanged{};
    std::size_t removed{};
    std::vector<std::string> errors;
};

class DocumentScanner {
public:
    explicit DocumentScanner(Tokenizer tokenizer = Tokenizer{});
    std::vector<ScannedFile> list_files(const std::filesystem::path& root,
                                        const ScanOptions& options = {}) const;
    ScanReport scan(const std::filesystem::path& root, const ScanOptions& options = {}) const;
    InvertedIndex build_index(const std::filesystem::path& root,
                              const ScanOptions& options = {},
                              std::vector<std::string>* errors = nullptr) const;
    IncrementalUpdateStats update_index(const std::filesystem::path& root,
                                        InvertedIndex& index,
                                        const ScanOptions& options = {}) const;

    static std::size_t resolve_thread_count(std::size_t requested, std::size_t work_items);

private:
    Tokenizer tokenizer_;
};

} // namespace doc_finder
