#include "doc_finder/document_scanner.hpp"

#include <algorithm>
#include <chrono>
#include <fstream>
#include <iterator>
#include <stdexcept>
#include <thread>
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

struct WorkItem {
    ScannedFile file;
    bool is_update{false};
    std::uint32_t old_doc_id{0};
};

struct WorkerShardOutput {
    IndexShard shard;
    std::vector<bool> is_update_flags;
    std::vector<std::uint32_t> replaced_old_ids;
    std::vector<std::string> errors;
};

void build_worker_shard(const std::vector<WorkItem>& items,
                        std::size_t begin_idx,
                        std::size_t end_idx,
                        const Tokenizer& tokenizer,
                        WorkerShardOutput& output) {
    output.shard.documents.reserve(end_idx - begin_idx);
    output.is_update_flags.reserve(end_idx - begin_idx);

    std::uint32_t local_slot = 0;
    for (std::size_t i = begin_idx; i < end_idx; ++i) {
        const auto& item = items[i];
        std::ifstream input(item.file.fs_path, std::ios::binary);
        if (!input) {
            output.errors.push_back("cannot read: " + item.file.utf8_path);
            continue;
        }
        const std::string content((std::istreambuf_iterator<char>(input)), std::istreambuf_iterator<char>());
        const auto tokens = tokenizer.tokenize(content);
        Document doc{
            local_slot++,
            item.file.utf8_path,
            static_cast<std::uint32_t>(tokens.size()),
            item.file.mtime_ns,
            item.file.file_size
        };
        InvertedIndex::add_to_shard(output.shard, std::move(doc), tokens);
        output.is_update_flags.push_back(item.is_update);
        if (item.is_update) {
            output.replaced_old_ids.push_back(item.old_doc_id);
        }
    }
}

void remap_shard_doc_ids(std::vector<WorkerShardOutput>& outputs, std::uint32_t start_doc_id) {
    std::uint32_t next_id = start_doc_id;
    for (auto& out : outputs) {
        const std::size_t count = out.shard.documents.size();
        if (count == 0) {
            continue;
        }
        const std::uint32_t base_id = next_id;
        for (std::size_t slot = 0; slot < count; ++slot) {
            out.shard.documents[slot].id = base_id + static_cast<std::uint32_t>(slot);
        }
        next_id += static_cast<std::uint32_t>(count);

        for (auto& [term, list] : out.shard.postings) {
            (void)term;
            for (auto& posting : list) {
                posting.document_id = base_id + posting.document_id;
            }
        }
    }
}

} // namespace

DocumentScanner::DocumentScanner(Tokenizer tokenizer) : tokenizer_(std::move(tokenizer)) {}

std::size_t DocumentScanner::resolve_thread_count(std::size_t requested, std::size_t work_items) {
    std::size_t n = requested;
    if (n == 0) {
        const unsigned int hc = std::thread::hardware_concurrency();
        n = hc > 0 ? static_cast<std::size_t>(hc) : 1u;
    }
    if (work_items == 0) {
        return 1;
    }
    return std::max<std::size_t>(1, std::min(n, work_items));
}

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
    const std::size_t thread_count = resolve_thread_count(options.threads, files.size());

    struct PerFileResult {
        bool ok{false};
        std::vector<std::string> tokens;
        std::string error;
    };
    std::vector<PerFileResult> per_file(files.size());

    const auto worker = [&](std::size_t begin_idx, std::size_t end_idx) {
        for (std::size_t i = begin_idx; i < end_idx; ++i) {
            std::ifstream input(files[i].fs_path, std::ios::binary);
            if (!input) {
                per_file[i].error = "cannot read: " + files[i].utf8_path;
                continue;
            }
            const std::string content((std::istreambuf_iterator<char>(input)), std::istreambuf_iterator<char>());
            per_file[i].tokens = tokenizer_.tokenize(content);
            per_file[i].ok = true;
        }
    };

    if (thread_count <= 1) {
        worker(0, files.size());
    } else {
        std::vector<std::thread> workers;
        workers.reserve(thread_count);
        const std::size_t base_chunk = files.size() / thread_count;
        const std::size_t remainder = files.size() % thread_count;
        std::size_t cursor = 0;
        for (std::size_t t = 0; t < thread_count; ++t) {
            const std::size_t chunk = base_chunk + (t < remainder ? 1 : 0);
            const std::size_t begin_idx = cursor;
            const std::size_t end_idx = cursor + chunk;
            cursor = end_idx;
            workers.emplace_back(worker, begin_idx, end_idx);
        }
        for (auto& th : workers) {
            th.join();
        }
    }

    ScanReport report;
    report.documents.reserve(files.size());
    report.tokenized_documents.reserve(files.size());
    std::uint32_t id = 1;

    for (std::size_t i = 0; i < files.size(); ++i) {
        if (!per_file[i].ok) {
            report.errors.push_back(std::move(per_file[i].error));
            continue;
        }
        Document document{
            id++,
            files[i].utf8_path,
            static_cast<std::uint32_t>(per_file[i].tokens.size()),
            files[i].mtime_ns,
            files[i].file_size
        };
        report.documents.push_back(document);
        report.tokenized_documents.emplace_back(std::move(document), std::move(per_file[i].tokens));
    }
    return report;
}

InvertedIndex DocumentScanner::build_index(const std::filesystem::path& root,
                                           const ScanOptions& options,
                                           std::vector<std::string>* errors) const {
    const auto files = list_files(root, options);
    InvertedIndex index;
    if (files.empty()) {
        return index;
    }

    std::vector<WorkItem> items;
    items.reserve(files.size());
    for (const auto& f : files) {
        items.push_back({f, false, 0});
    }

    const std::size_t thread_count = resolve_thread_count(options.threads, items.size());
    std::vector<WorkerShardOutput> outputs(thread_count);

    if (thread_count <= 1) {
        build_worker_shard(items, 0, items.size(), tokenizer_, outputs[0]);
    } else {
        std::vector<std::thread> workers;
        workers.reserve(thread_count);
        const std::size_t base_chunk = items.size() / thread_count;
        const std::size_t remainder = items.size() % thread_count;
        std::size_t cursor = 0;
        for (std::size_t t = 0; t < thread_count; ++t) {
            const std::size_t chunk = base_chunk + (t < remainder ? 1 : 0);
            const std::size_t begin_idx = cursor;
            const std::size_t end_idx = cursor + chunk;
            cursor = end_idx;
            workers.emplace_back(build_worker_shard,
                                 std::cref(items),
                                 begin_idx,
                                 end_idx,
                                 std::cref(tokenizer_),
                                 std::ref(outputs[t]));
        }
        for (auto& th : workers) {
            th.join();
        }
    }

    remap_shard_doc_ids(outputs, 1);

    std::vector<IndexShard> shards;
    shards.reserve(outputs.size());
    for (auto& out : outputs) {
        if (errors != nullptr) {
            for (auto& err : out.errors) {
                errors->push_back(std::move(err));
            }
        }
        shards.push_back(std::move(out.shard));
    }
    index.merge_shards(std::move(shards));
    return index;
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
    std::vector<WorkItem> items;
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
            items.push_back({file, true, existing->id});
        } else {
            items.push_back({file, false, 0});
        }
    }

    for (const auto& doc : index.documents()) {
        if (seen_paths.find(doc.path) == seen_paths.end()) {
            ids_to_remove.insert(doc.id);
            ++stats.removed;
        }
    }

    std::vector<WorkerShardOutput> outputs;
    if (!items.empty()) {
        const std::size_t thread_count = resolve_thread_count(options.threads, items.size());
        outputs.resize(thread_count);

        if (thread_count <= 1) {
            build_worker_shard(items, 0, items.size(), tokenizer_, outputs[0]);
        } else {
            std::vector<std::thread> workers;
            workers.reserve(thread_count);
            const std::size_t base_chunk = items.size() / thread_count;
            const std::size_t remainder = items.size() % thread_count;
            std::size_t cursor = 0;
            for (std::size_t t = 0; t < thread_count; ++t) {
                const std::size_t chunk = base_chunk + (t < remainder ? 1 : 0);
                const std::size_t begin_idx = cursor;
                const std::size_t end_idx = cursor + chunk;
                cursor = end_idx;
                workers.emplace_back(build_worker_shard,
                                     std::cref(items),
                                     begin_idx,
                                     end_idx,
                                     std::cref(tokenizer_),
                                     std::ref(outputs[t]));
            }
            for (auto& th : workers) {
                th.join();
            }
        }

        for (auto& out : outputs) {
            for (const std::uint32_t old_id : out.replaced_old_ids) {
                ids_to_remove.insert(old_id);
            }
            for (auto& err : out.errors) {
                stats.errors.push_back(std::move(err));
            }
            for (const bool is_upd : out.is_update_flags) {
                if (is_upd) {
                    ++stats.updated;
                } else {
                    ++stats.added;
                }
            }
        }
    }

    if (!ids_to_remove.empty()) {
        index.remove_documents(ids_to_remove);
    }

    if (!outputs.empty()) {
        const std::uint32_t start_id = index.next_document_id();
        remap_shard_doc_ids(outputs, start_id);

        std::vector<IndexShard> shards;
        shards.reserve(outputs.size());
        for (auto& out : outputs) {
            shards.push_back(std::move(out.shard));
        }
        index.merge_shards(std::move(shards));
    }

    return stats;
}

} // namespace doc_finder
