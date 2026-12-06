#include "doc_finder/document_scanner.hpp"

#include <algorithm>
#include <chrono>
#include <fstream>
#include <iterator>
#include <stdexcept>
#include <unordered_map>
#include <unordered_set>
#include <utility>

namespace doc_finder {
namespace {

std::string to_lower_ascii(std::string value) {
    for (char& ch : value) {
        if (ch >= 'A' && ch <= 'Z') {
            ch = static_cast<char>(ch - 'A' + 'a');
        }
    }
    return value;
}

std::string normalize_extension(std::string ext) {
    ext = to_lower_ascii(std::move(ext));
    if (!ext.empty() && ext.front() != '.') {
        ext.insert(ext.begin(), '.');
    }
    return ext;
}

bool should_ignore_directory(const std::string& name, const std::vector<std::string>& ignore_dirs) {
    const std::string lower = to_lower_ascii(name);
    if (lower.rfind("build-", 0) == 0) {
        return true;
    }
    for (const auto& ignored : ignore_dirs) {
        if (lower == to_lower_ascii(ignored)) {
            return true;
        }
    }
    return false;
}

std::int64_t get_mtime_ns(const std::filesystem::path& path) {
    std::error_code ec;
    const auto ftime = std::filesystem::last_write_time(path, ec);
    if (ec) {
        return 0;
    }
    return std::chrono::duration_cast<std::chrono::nanoseconds>(ftime.time_since_epoch()).count();
}

std::uint64_t get_file_size(const std::filesystem::path& path) {
    std::error_code ec;
    const auto sz = std::filesystem::file_size(path, ec);
    return ec ? 0u : static_cast<std::uint64_t>(sz);
}

} // namespace

DocumentScanner::DocumentScanner(Tokenizer tokenizer) : tokenizer_(std::move(tokenizer)) {}

std::vector<ScannedFile> DocumentScanner::list_files(const std::filesystem::path& root,
                                                     const ScanOptions& options) const {
    if (!std::filesystem::exists(root) || !std::filesystem::is_directory(root)) {
        throw std::runtime_error("document root is not a directory: " + path_to_utf8(root));
    }

    std::unordered_set<std::string> allowed_extensions;
    for (const auto& ext : options.extensions) {
        const std::string normalized = normalize_extension(ext);
        if (!normalized.empty()) {
            allowed_extensions.insert(normalized);
        }
    }

    std::vector<ScannedFile> files;
    std::error_code ec;
    std::filesystem::recursive_directory_iterator it(
        root, std::filesystem::directory_options::skip_permission_denied, ec);
    const std::filesystem::recursive_directory_iterator end;

    while (!ec && it != end) {
        const auto& entry = *it;
        std::error_code status_ec;
        if (entry.is_directory(status_ec)) {
            const std::string dir_name = path_to_utf8(entry.path().filename());
            if (should_ignore_directory(dir_name, options.ignore_dirs)) {
                it.disable_recursion_pending();
            }
        } else if (entry.is_regular_file(status_ec)) {
            const std::string ext = normalize_extension(path_to_utf8(entry.path().extension()));
            if (allowed_extensions.find(ext) != allowed_extensions.end()) {
                files.push_back({
                    entry.path(),
                    path_to_utf8(entry.path()),
                    get_mtime_ns(entry.path()),
                    get_file_size(entry.path())
                });
            }
        }
        it.increment(ec);
    }

    std::sort(files.begin(), files.end(), [](const ScannedFile& a, const ScannedFile& b) {
        return a.utf8_path < b.utf8_path;
    });
    return files;
}

ScanReport DocumentScanner::scan(const std::filesystem::path& root, const ScanOptions& options) const {
    const auto files = list_files(root, options);

    ScanReport report;
    std::uint32_t id = 1;
    for (const auto& file : files) {
        std::ifstream input(file.fs_path, std::ios::binary);
        if (!input) {
            report.errors.push_back("cannot read: " + file.utf8_path);
            continue;
        }
        const std::string content((std::istreambuf_iterator<char>(input)), std::istreambuf_iterator<char>());
        const auto tokens = tokenizer_.tokenize(content);
        Document document{
            id++,
            file.utf8_path,
            static_cast<std::uint32_t>(tokens.size()),
            file.mtime_ns,
            file.file_size
        };
        report.documents.push_back(document);
        report.tokenized_documents.emplace_back(std::move(document), tokens);
    }
    return report;
}

IncrementalUpdateStats DocumentScanner::update_index(const std::filesystem::path& root,
                                                     InvertedIndex& index,
                                                     const ScanOptions& options) const {
    const auto files = list_files(root, options);

    std::unordered_map<std::string, const Document*> existing_by_path;
    existing_by_path.reserve(index.documents().size());
    for (const auto& doc : index.documents()) {
        existing_by_path[doc.path] = &doc;
    }

    std::unordered_set<std::string> seen_paths;
    seen_paths.reserve(files.size());

    std::unordered_set<std::uint32_t> ids_to_remove;
    struct PendingDocument {
        ScannedFile file;
        std::vector<std::string> tokens;
        bool is_update{false};
    };
    std::vector<PendingDocument> pending;
    IncrementalUpdateStats stats;

    for (const auto& file : files) {
        seen_paths.insert(file.utf8_path);
        const auto it = existing_by_path.find(file.utf8_path);
        if (it != existing_by_path.end()) {
            const Document* existing = it->second;
            if (existing->mtime_ns == file.mtime_ns && existing->file_size == file.file_size) {
                ++stats.unchanged;
                continue;
            }
            std::ifstream input(file.fs_path, std::ios::binary);
            if (!input) {
                stats.errors.push_back("cannot read: " + file.utf8_path);
                continue;
            }
            const std::string content((std::istreambuf_iterator<char>(input)), std::istreambuf_iterator<char>());
            auto tokens = tokenizer_.tokenize(content);
            ids_to_remove.insert(existing->id);
            pending.push_back({file, std::move(tokens), true});
        } else {
            std::ifstream input(file.fs_path, std::ios::binary);
            if (!input) {
                stats.errors.push_back("cannot read: " + file.utf8_path);
                continue;
            }
            const std::string content((std::istreambuf_iterator<char>(input)), std::istreambuf_iterator<char>());
            auto tokens = tokenizer_.tokenize(content);
            pending.push_back({file, std::move(tokens), false});
        }
    }

    for (const auto& doc : index.documents()) {
        if (seen_paths.find(doc.path) == seen_paths.end()) {
            ids_to_remove.insert(doc.id);
            ++stats.removed;
        }
    }

    if (!ids_to_remove.empty()) {
        index.remove_documents(ids_to_remove);
    }

    std::uint32_t next_id = index.next_document_id();
    for (auto& item : pending) {
        Document doc{
            next_id++,
            item.file.utf8_path,
            static_cast<std::uint32_t>(item.tokens.size()),
            item.file.mtime_ns,
            item.file.file_size
        };
        index.add(std::move(doc), item.tokens);
        if (item.is_update) {
            ++stats.updated;
        } else {
            ++stats.added;
        }
    }

    return stats;
}

} // namespace doc_finder
