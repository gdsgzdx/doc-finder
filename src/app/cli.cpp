#include "doc_finder/cli.hpp"

#include "doc_finder/document_scanner.hpp"
#include "doc_finder/index_store.hpp"
#include "doc_finder/search_engine.hpp"
#include "doc_finder/tokenizer.hpp"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <iomanip>
#include <iostream>
#include <limits>
#include <sstream>
#include <stdexcept>
#include <string>
#include <thread>
#include <vector>

namespace doc_finder {
namespace {

struct Options {
    std::string command;
    std::string value;
    std::filesystem::path store{std::filesystem::path(".doc_finder") / "index.bin"};
    std::size_t limit{10};
    bool include_snippets{true};
    bool json_output{false};
    bool full_rebuild{false};
    bool has_custom_ext{false};
    std::vector<std::string> extensions{".md", ".txt"};
    std::size_t threads{0}; // 0 = auto hardware_concurrency()
    std::size_t bench_docs{10000};
    std::size_t bench_queries{200};
};

void usage(std::ostream& output) {
    output << "doc_finder " << kVersion << " - Fast, zero-dependency C++17 full-text search CLI\n\n"
           << "Usage:\n"
           << "  doc_finder index <documents-dir> [--store <index-file>] [--ext <md,txt,...>] [--threads <n>] [--full]\n"
           << "  doc_finder search <query> [--store <index-file>] [--limit <n>] [--no-snippet] [--json]\n"
           << "  doc_finder stats [--store <index-file>] [--json]\n"
           << "  doc_finder clear [--store <index-file>]\n"
           << "  doc_finder bench [--docs <n>] [--queries <n>] [--threads <n>]\n"
           << "  doc_finder --help | -h\n"
           << "  doc_finder --version | -v\n\n"
           << "Query syntax:\n"
           << "  word1 word2            Implicit AND (BM25 ranked)\n"
           << "  word1 OR word2         Boolean OR (WAND Top-K pruned)\n"
           << "  word1 NOT word2        Exclude matches (shorthand: -word2)\n"
           << "  \"exact phrase\"         Exact phrase match\n"
           << "  (a OR b) AND -c        Parenthesized boolean expressions\n";
}

std::size_t parse_positive_size(const std::string& raw, const std::string& flag_name) {
    if (raw.empty()) {
        throw std::invalid_argument(flag_name + " requires a positive integer");
    }
    for (const unsigned char ch : raw) {
        if (ch < '0' || ch > '9') {
            throw std::invalid_argument("invalid " + flag_name + ": " + raw);
        }
    }
    std::size_t end_pos = 0;
    unsigned long long parsed = 0;
    try {
        parsed = std::stoull(raw, &end_pos, 10);
    } catch (const std::exception&) {
        throw std::invalid_argument("invalid " + flag_name + ": " + raw);
    }
    if (end_pos != raw.size() || parsed == 0 || parsed > std::numeric_limits<std::size_t>::max()) {
        throw std::invalid_argument("invalid " + flag_name + ": " + raw);
    }
    return static_cast<std::size_t>(parsed);
}

std::vector<std::string> parse_extensions_csv(const std::string& csv) {
    std::vector<std::string> extensions;
    std::size_t start = 0;
    while (start <= csv.size()) {
        const std::size_t comma = csv.find(',', start);
        const std::size_t end = comma == std::string::npos ? csv.size() : comma;
        std::string item = csv.substr(start, end - start);
        if (!item.empty()) {
            if (item.front() != '.') {
                item.insert(item.begin(), '.');
            }
            extensions.push_back(std::move(item));
        }
        if (comma == std::string::npos) {
            break;
        }
        start = comma + 1;
    }
    if (extensions.empty()) {
        throw std::invalid_argument("--ext requires at least one extension");
    }
    return extensions;
}

std::string json_escape(std::string_view input) {
    std::string out;
    out.reserve(input.size() + 8);
    for (const unsigned char ch : input) {
        switch (ch) {
            case '"': out += "\\\""; break;
            case '\\': out += "\\\\"; break;
            case '\b': out += "\\b"; break;
            case '\f': out += "\\f"; break;
            case '\n': out += "\\n"; break;
            case '\r': out += "\\r"; break;
            case '\t': out += "\\t"; break;
            default:
                if (ch < 0x20) {
                    std::ostringstream hex;
                    hex << "\\u" << std::hex << std::setw(4) << std::setfill('0') << static_cast<int>(ch);
                    out += hex.str();
                } else {
                    out.push_back(static_cast<char>(ch));
                }
                break;
        }
    }
    return out;
}

Options parse(int argc, char** argv) {
    if (argc < 2) {
        throw std::invalid_argument("missing command");
    }
    Options options;
    options.command = argv[1];

    if (options.command == "--help" || options.command == "-h" ||
        options.command == "--version" || options.command == "-v") {
        if (argc > 2) {
            throw std::invalid_argument("unexpected extra arguments");
        }
        return options;
    }

    if (options.command != "index" && options.command != "search" &&
        options.command != "stats" && options.command != "clear" &&
        options.command != "bench") {
        throw std::invalid_argument("unknown command: " + options.command);
    }

    int index = 2;
    if (options.command == "index" || options.command == "search") {
        if (index >= argc) {
            throw std::invalid_argument("missing command argument");
        }
        options.value = argv[index++];
    }

    while (index < argc) {
        const std::string option = argv[index++];
        if (option == "--store") {
            if (options.command == "bench") {
                throw std::invalid_argument("--store is not valid for bench");
            }
            if (index >= argc) {
                throw std::invalid_argument("--store requires a path");
            }
            options.store = utf8_to_path(argv[index++]);
        } else if (option == "--limit") {
            if (options.command != "search") {
                throw std::invalid_argument("--limit is only valid for search");
            }
            if (index >= argc) {
                throw std::invalid_argument("--limit requires a positive integer");
            }
            options.limit = parse_positive_size(argv[index++], "--limit");
        } else if (option == "--no-snippet") {
            if (options.command != "search") {
                throw std::invalid_argument("--no-snippet is only valid for search");
            }
            options.include_snippets = false;
        } else if (option == "--json") {
            if (options.command != "search" && options.command != "stats") {
                throw std::invalid_argument("--json is only valid for search and stats");
            }
            options.json_output = true;
        } else if (option == "--full") {
            if (options.command != "index") {
                throw std::invalid_argument("--full is only valid for index");
            }
            options.full_rebuild = true;
        } else if (option == "--ext") {
            if (options.command != "index") {
                throw std::invalid_argument("--ext is only valid for index");
            }
            if (index >= argc) {
                throw std::invalid_argument("--ext requires a comma-separated list");
            }
            options.extensions = parse_extensions_csv(argv[index++]);
            options.has_custom_ext = true;
        } else if (option == "--threads") {
            if (options.command != "index" && options.command != "bench") {
                throw std::invalid_argument("--threads is only valid for index and bench");
            }
            if (index >= argc) {
                throw std::invalid_argument("--threads requires a positive integer");
            }
            options.threads = parse_positive_size(argv[index++], "--threads");
        } else if (option == "--docs") {
            if (options.command != "bench") {
                throw std::invalid_argument("--docs is only valid for bench");
            }
            if (index >= argc) {
                throw std::invalid_argument("--docs requires a positive integer");
            }
            options.bench_docs = parse_positive_size(argv[index++], "--docs");
        } else if (option == "--queries") {
            if (options.command != "bench") {
                throw std::invalid_argument("--queries is only valid for bench");
            }
            if (index >= argc) {
                throw std::invalid_argument("--queries requires a positive integer");
            }
            options.bench_queries = parse_positive_size(argv[index++], "--queries");
        } else {
            throw std::invalid_argument("unknown option: " + option);
        }
    }
    return options;
}

std::uint64_t splitmix64(std::uint64_t& state) noexcept {
    std::uint64_t z = (state += 0x9E3779B97F4A7C15ULL);
    z = (z ^ (z >> 30)) * 0xBF58476D1CE4E5B9ULL;
    z = (z ^ (z >> 27)) * 0x94D049BB133111EBULL;
    return z ^ (z >> 31);
}

InvertedIndex build_synthetic_index(const std::vector<std::string>& docs,
                                    const Tokenizer& tokenizer,
                                    std::size_t thread_count) {
    const std::size_t effective = DocumentScanner::resolve_thread_count(thread_count, docs.size());
    std::vector<IndexShard> shards(effective);

    const auto worker = [&](std::size_t begin_idx, std::size_t end_idx, IndexShard& shard) {
        shard.documents.reserve(end_idx - begin_idx);
        for (std::size_t i = begin_idx; i < end_idx; ++i) {
            const auto tokens = tokenizer.tokenize(docs[i]);
            InvertedIndex::add_to_shard(
                shard,
                Document{static_cast<std::uint32_t>(i + 1),
                         "bench/doc_" + std::to_string(i) + ".md",
                         static_cast<std::uint32_t>(tokens.size()),
                         0,
                         static_cast<std::uint64_t>(docs[i].size())},
                tokens);
        }
    };

    if (effective <= 1) {
        worker(0, docs.size(), shards[0]);
    } else {
        std::vector<std::thread> workers;
        workers.reserve(effective);
        const std::size_t base_chunk = docs.size() / effective;
        const std::size_t remainder = docs.size() % effective;
        std::size_t cursor = 0;
        for (std::size_t t = 0; t < effective; ++t) {
            const std::size_t chunk = base_chunk + (t < remainder ? 1 : 0);
            const std::size_t begin_idx = cursor;
            const std::size_t end_idx = cursor + chunk;
            cursor = end_idx;
            workers.emplace_back(worker, begin_idx, end_idx, std::ref(shards[t]));
        }
        for (auto& th : workers) {
            th.join();
        }
    }

    InvertedIndex index;
    index.merge_shards(std::move(shards));
    return index;
}

int run_benchmark(std::size_t doc_count,
                  std::size_t query_count,
                  std::size_t requested_threads,
                  std::ostream& out) {
    using Clock = std::chrono::steady_clock;

    static constexpr const char* kCommonWords[] = {
        "system", "engine", "module", "design", "memory", "buffer", "record", "format",
        "stream", "vector", "string", "header", "lookup", "cursor", "offset", "metric",
        "update", "verify", "parser", "syntax", "client", "server", "worker", "merged",
        "sample", "report", "detail", "config", "policy", "layout", "schema", "binary"
    };
    static constexpr const char* kTopicTerms[] = {
        "bm25", "wand", "varint", "mmap",
        "compression", "delta", "pruning", "parallel",
        "inverted", "checksum", "crc32", "deterministic",
        "cpp17", "cmake", "snippet", "ranking",
        "全文检索", "倒排索引", "增量更新", "内存映射"
    };
    constexpr std::size_t kCommonCount = sizeof(kCommonWords) / sizeof(kCommonWords[0]);
    constexpr std::size_t kTopicCount = sizeof(kTopicTerms) / sizeof(kTopicTerms[0]);

    // Deterministic, realistic synthetic corpus with varying lengths and Zipfian term bursts.
    std::vector<std::string> docs;
    docs.reserve(doc_count);
    std::size_t total_bytes = 0;
    std::uint64_t rng = 0xD0CF1DE22026ULL;

    for (std::size_t i = 0; i < doc_count; ++i) {
        std::string content;
        const std::size_t base_words = 55 + static_cast<std::size_t>(splitmix64(rng) % 150);
        content.reserve(base_words * 9 + 64);

        // Background vocabulary (spread across corpus)
        for (std::size_t w = 0; w < base_words; ++w) {
            content += kCommonWords[splitmix64(rng) % kCommonCount];
            content.push_back(' ');
        }

        // Low-frequency mentions of 2-4 topic terms (creates long posting lists with varied TF)
        const std::size_t topic_mentions = 2 + static_cast<std::size_t>(splitmix64(rng) % 3);
        for (std::size_t m = 0; m < topic_mentions; ++m) {
            const std::size_t term_idx = static_cast<std::size_t>(splitmix64(rng) % kTopicCount);
            content += kTopicTerms[term_idx];
            content.push_back(' ');
        }

        // Rare high-relevance specialist documents (~3% of corpus) with high term bursts
        if ((splitmix64(rng) % 32) == 0) {
            const std::size_t primary_group = static_cast<std::size_t>(splitmix64(rng) % 5) * 4;
            for (std::size_t k = 0; k < 4; ++k) {
                const std::size_t repeats = 3 + static_cast<std::size_t>(splitmix64(rng) % 5);
                for (std::size_t r = 0; r < repeats; ++r) {
                    content += kTopicTerms[primary_group + k];
                    content.push_back(' ');
                }
            }
        }

        content += "doc" + std::to_string(i) + " cluster" + std::to_string(i % 64);
        total_bytes += content.size();
        docs.push_back(std::move(content));
    }

    const Tokenizer tokenizer;
    const double mb_indexed = static_cast<double>(total_bytes) / (1024.0 * 1024.0);

    // 1. Single-threaded indexing
    const auto idx1_start = Clock::now();
    InvertedIndex index_1t = build_synthetic_index(docs, tokenizer, 1);
    const auto idx1_end = Clock::now();
    const double idx1_ms = std::chrono::duration<double, std::milli>(idx1_end - idx1_start).count();
    const double mb_per_sec_1t = idx1_ms > 0.0 ? (mb_indexed / (idx1_ms / 1000.0)) : 0.0;

    // 2. Multi-threaded indexing
    const std::size_t mt_threads = DocumentScanner::resolve_thread_count(requested_threads, docs.size());
    const auto idxm_start = Clock::now();
    InvertedIndex index_mt = build_synthetic_index(docs, tokenizer, mt_threads);
    const auto idxm_end = Clock::now();
    const double idxm_ms = std::chrono::duration<double, std::milli>(idxm_end - idxm_start).count();
    const double mb_per_sec_mt = idxm_ms > 0.0 ? (mb_indexed / (idxm_ms / 1000.0)) : 0.0;
    const double mt_speedup = idxm_ms > 0.0 ? (idx1_ms / idxm_ms) : 1.0;

    // 3. DFI3 Varint+Delta compression & disk save
    const std::size_t raw_bytes = IndexStore::estimate_uncompressed_size(index_mt);
    const auto tmp_store = std::filesystem::temp_directory_path() / "doc_finder_bench_v2_tmp.bin";
    const IndexStore store;
    const auto save_start = Clock::now();
    store.save(tmp_store, index_mt);
    const auto save_end = Clock::now();
    const double save_ms = std::chrono::duration<double, std::milli>(save_end - save_start).count();

    std::error_code ec;
    const auto dfi3_bytes = static_cast<std::size_t>(std::filesystem::file_size(tmp_store, ec));
    const double reduction_pct = raw_bytes > 0
                                     ? (1.0 - static_cast<double>(dfi3_bytes) / static_cast<double>(raw_bytes)) * 100.0
                                     : 0.0;
    const double compress_ratio = dfi3_bytes > 0
                                      ? static_cast<double>(raw_bytes) / static_cast<double>(dfi3_bytes)
                                      : 1.0;

    // 4. mmap on-demand cold-start load + Brute-Force BM25 vs WAND Top-K comparison
    double mmap_load_ms = 0.0;
    std::size_t brute_eval_docs = 0;
    std::size_t wand_eval_docs = 0;
    std::size_t total_hits = 0;
    double brute_avg_ms = 0.0;
    double brute_p95_ms = 0.0;
    double wand_avg_ms = 0.0;
    double wand_p95_ms = 0.0;

    {
        const auto mmap_start = Clock::now();
        InvertedIndex mapped = store.open_mapped(tmp_store, true);
        const auto mmap_end = Clock::now();
        mmap_load_ms = std::chrono::duration<double, std::milli>(mmap_end - mmap_start).count();

        const SearchEngine engine{std::move(mapped)};
        const std::vector<std::string> or_queries{
            "bm25 OR wand OR varint OR mmap",
            "compression OR delta OR pruning OR parallel",
            "inverted OR checksum OR crc32 OR deterministic",
            "cpp17 OR cmake OR snippet OR ranking",
            "bm25 OR compression OR inverted OR ranking",
            "wand OR delta OR crc32 OR snippet"
        };

        std::vector<double> brute_lat_ms;
        std::vector<double> wand_lat_ms;
        brute_lat_ms.reserve(query_count);
        wand_lat_ms.reserve(query_count);

        SearchOptions brute_opts;
        brute_opts.limit = 10;
        brute_opts.include_snippets = false;
        brute_opts.use_wand = false;

        SearchOptions wand_opts = brute_opts;
        wand_opts.use_wand = true;

        for (std::size_t q = 0; q < query_count; ++q) {
            const auto& query = or_queries[q % or_queries.size()];

            SearchStats b_stats{};
            const auto b_start = Clock::now();
            const auto b_res = engine.search(query, brute_opts, &b_stats);
            const auto b_end = Clock::now();
            brute_eval_docs += b_stats.evaluated_docs;
            brute_lat_ms.push_back(std::chrono::duration<double, std::milli>(b_end - b_start).count());

            SearchStats w_stats{};
            const auto w_start = Clock::now();
            const auto w_res = engine.search(query, wand_opts, &w_stats);
            const auto w_end = Clock::now();
            wand_eval_docs += w_stats.evaluated_docs;
            total_hits += w_res.size();
            wand_lat_ms.push_back(std::chrono::duration<double, std::milli>(w_end - w_start).count());

            if (b_res.size() != w_res.size()) {
                throw std::runtime_error("WAND top-k result count mismatch during benchmark");
            }
        }

        const auto summarize = [](std::vector<double>& latencies, double& avg_out, double& p95_out) {
            if (latencies.empty()) {
                avg_out = 0.0;
                p95_out = 0.0;
                return;
            }
            std::sort(latencies.begin(), latencies.end());
            double sum = 0.0;
            for (const double v : latencies) {
                sum += v;
            }
            avg_out = sum / static_cast<double>(latencies.size());
            p95_out = latencies[std::min(latencies.size() - 1, (latencies.size() * 95) / 100)];
        };

        summarize(brute_lat_ms, brute_avg_ms, brute_p95_ms);
        summarize(wand_lat_ms, wand_avg_ms, wand_p95_ms);
    }

    // MappedFile handle is now closed; safe to remove temporary file on Windows.
    store.clear(tmp_store);

    const std::size_t pruned_docs = brute_eval_docs > wand_eval_docs ? (brute_eval_docs - wand_eval_docs) : 0;
    const double skip_rate_pct = brute_eval_docs > 0
                                     ? (100.0 * static_cast<double>(pruned_docs) / static_cast<double>(brute_eval_docs))
                                     : 0.0;
    const double wand_speedup = wand_avg_ms > 0.0 ? (brute_avg_ms / wand_avg_ms) : 1.0;

    const std::string mt_label = "Index (" + std::to_string(mt_threads) + "T):";
    const std::string brute_label = "Brute BM25 (" + std::to_string(query_count) + "q):";
    const std::string wand_label = "WAND Top-10 (" + std::to_string(query_count) + "q):";

    out << std::fixed << std::setprecision(2)
        << "Benchmark Summary (doc_finder " << kVersion << ")\n"
        << "  " << std::left << std::setw(21) << "Corpus:" << doc_count << " docs, "
        << index_mt.total_word_count() << " tokens (" << mb_indexed << " MB), "
        << index_mt.term_count() << " unique terms\n"
        << "  " << std::left << std::setw(21) << "Index (1T):" << idx1_ms << " ms (" << mb_per_sec_1t << " MB/s)\n"
        << "  " << std::left << std::setw(21) << mt_label << idxm_ms << " ms (" << mb_per_sec_mt << " MB/s, "
        << mt_speedup << "x speedup)\n"
        << "  " << std::left << std::setw(21) << "DFI3 Save:" << save_ms << " ms | "
        << (static_cast<double>(raw_bytes) / 1024.0) << " KB -> "
        << (static_cast<double>(dfi3_bytes) / 1024.0) << " KB (-" << reduction_pct << "%, "
        << compress_ratio << "x compression)\n"
        << "  " << std::left << std::setw(21) << "DFI3 mmap Load:" << mmap_load_ms
        << " ms (cold-start dict+meta + CRC32, 0 postings decoded)\n"
        << std::setprecision(3)
        << "  " << std::left << std::setw(21) << brute_label << "avg " << brute_avg_ms << " ms, p95 " << brute_p95_ms
        << " ms | eval " << brute_eval_docs << " docs\n"
        << "  " << std::left << std::setw(21) << wand_label << "avg " << wand_avg_ms << " ms, p95 " << wand_p95_ms
        << " ms | eval " << wand_eval_docs << " docs ("
        << std::setprecision(1) << skip_rate_pct << "% pruned, "
        << std::setprecision(2) << wand_speedup << "x faster, " << total_hits << " hits)\n";
    return 0;
}

} // namespace

int run_cli(int argc, char** argv, std::ostream& out, std::ostream& err) {
    Options options;
    try {
        options = parse(argc, argv);
    } catch (const std::exception& error) {
        err << "Argument error: " << error.what() << '\n';
        usage(err);
        return 1;
    }

    if (options.command == "--help" || options.command == "-h") {
        usage(out);
        return 0;
    }
    if (options.command == "--version" || options.command == "-v") {
        out << "doc_finder " << kVersion << '\n';
        return 0;
    }

    try {
        if (options.command == "bench") {
            return run_benchmark(options.bench_docs, options.bench_queries, options.threads, out);
        }

        const IndexStore store;
        if (options.command == "index") {
            using Clock = std::chrono::steady_clock;
            const auto start_time = Clock::now();

            DocumentScanner scanner{Tokenizer{}};
            ScanOptions scan_opts;
            scan_opts.extensions = options.extensions;
            scan_opts.threads = options.threads;
            const std::filesystem::path root_path = utf8_to_path(options.value);

            InvertedIndex index;
            IncrementalUpdateStats stats;
            const bool incremental = !options.full_rebuild && store.exists(options.store);
            bool need_save = true;

            if (incremental) {
                index = store.open_mapped(options.store, true);
                stats = scanner.update_index(root_path, index, scan_opts);
                for (const auto& warning : stats.errors) {
                    err << "Warning: " << warning << '\n';
                }
                if (index.document_count() == 0) {
                    throw std::runtime_error("no readable documents found");
                }
                need_save = (stats.added > 0 || stats.updated > 0 || stats.removed > 0);
            } else {
                std::vector<std::string> scan_errors;
                index = scanner.build_index(root_path, scan_opts, &scan_errors);
                for (const auto& warning : scan_errors) {
                    err << "Warning: " << warning << '\n';
                }
                if (index.document_count() == 0) {
                    throw std::runtime_error("no readable documents found");
                }
                stats.added = index.document_count();
            }

            if (need_save) {
                // Release any Windows mmap handle before atomic .tmp/.bak replacement.
                index.detach_mapped_file();
                store.save(options.store, index);
            }

            const std::size_t used_threads =
                DocumentScanner::resolve_thread_count(options.threads, index.document_count());
            const double elapsed_ms =
                std::chrono::duration<double, std::milli>(Clock::now() - start_time).count();
            out << std::fixed << std::setprecision(1)
                << "Indexed " << index.document_count() << " document(s) "
                << "(added: " << stats.added
                << ", updated: " << stats.updated
                << ", unchanged: " << stats.unchanged
                << ", removed: " << stats.removed << "), "
                << index.term_count() << " term(s) using " << used_threads << " thread(s) in "
                << elapsed_ms << " ms.\n";
            return 0;
        }

        if (options.command == "search") {
            const SearchEngine engine{store.open_mapped(options.store, true)};
            SearchOptions search_opts;
            search_opts.limit = options.limit;
            search_opts.include_snippets = options.include_snippets;
            search_opts.max_snippets = 2;
            search_opts.use_wand = true;

            const auto results = engine.search(options.value, search_opts);

            if (options.json_output) {
                out << std::fixed << std::setprecision(4) << "{\"query\":\"" << json_escape(options.value)
                    << "\",\"count\":" << results.size() << ",\"results\":[";
                for (std::size_t i = 0; i < results.size(); ++i) {
                    if (i != 0) {
                        out << ',';
                    }
                    const auto& result = results[i];
                    out << "{\"path\":\"" << json_escape(result.path) << "\",\"score\":" << result.score
                        << ",\"matched_terms\":[";
                    for (std::size_t t = 0; t < result.matched_terms.size(); ++t) {
                        if (t != 0) {
                            out << ',';
                        }
                        out << '"' << json_escape(result.matched_terms[t]) << '"';
                    }
                    out << "],\"snippets\":[";
                    for (std::size_t s = 0; s < result.snippets.size(); ++s) {
                        if (s != 0) {
                            out << ',';
                        }
                        out << "{\"line\":" << result.snippets[s].line_number
                            << ",\"text\":\"" << json_escape(result.snippets[s].text) << "\"}";
                    }
                    out << "]}";
                }
                out << "]}\n";
                return 0;
            }

            if (results.empty()) {
                out << "No results.\n";
                return 0;
            }

            out << std::fixed << std::setprecision(4);
            for (const auto& result : results) {
                out << result.score << "\t" << result.path << "\t";
                for (std::size_t i = 0; i < result.matched_terms.size(); ++i) {
                    if (i != 0) {
                        out << ',';
                    }
                    out << result.matched_terms[i];
                }
                out << '\n';
                for (const auto& snippet : result.snippets) {
                    out << "  L" << snippet.line_number << ": " << snippet.text << '\n';
                }
            }
            return 0;
        }

        if (options.command == "stats") {
            const auto index = store.open_mapped(options.store, true);
            std::error_code ec;
            const auto file_bytes = std::filesystem::file_size(options.store, ec);
            const std::uint64_t size_bytes = ec ? 0u : static_cast<std::uint64_t>(file_bytes);

            if (options.json_output) {
                out << std::fixed << std::setprecision(2)
                    << "{\"documents\":" << index.document_count()
                    << ",\"terms\":" << index.term_count()
                    << ",\"total_words\":" << index.total_word_count()
                    << ",\"avg_doc_length\":" << index.average_document_length()
                    << ",\"index_size_bytes\":" << size_bytes << "}\n";
                return 0;
            }

            out << "Documents: " << index.document_count() << '\n'
                << "Terms: " << index.term_count() << '\n'
                << "Total words: " << index.total_word_count() << '\n'
                << std::fixed << std::setprecision(2)
                << "Avg doc length: " << index.average_document_length() << '\n'
                << "Index size: " << size_bytes << " bytes\n";
            return 0;
        }

        store.clear(options.store);
        out << "Index cleared.\n";
        return 0;
    } catch (const std::filesystem::filesystem_error& error) {
        err << "Input error: " << error.what() << '\n';
        return options.command == "index" ? 2 : 3;
    } catch (const std::exception& error) {
        err << "Index error: " << error.what() << '\n';
        const std::string message = error.what();
        const bool input_error = options.command == "index" &&
            (message.find("document root") != std::string::npos ||
             message.find("no readable documents") != std::string::npos);
        return input_error ? 2 : 3;
    }
}

} // namespace doc_finder
