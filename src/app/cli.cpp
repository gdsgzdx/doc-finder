#include "doc_finder/cli.hpp"

#include "doc_finder/document_scanner.hpp"
#include "doc_finder/index_store.hpp"
#include "doc_finder/search_engine.hpp"
#include "doc_finder/tokenizer.hpp"

#include <algorithm>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <iomanip>
#include <iostream>
#include <limits>
#include <sstream>
#include <stdexcept>
#include <string>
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
    std::size_t bench_docs{2000};
    std::size_t bench_queries{200};
};

void usage(std::ostream& output) {
    output << "doc_finder " << kVersion << " - Fast, zero-dependency C++17 full-text search CLI\n\n"
           << "Usage:\n"
           << "  doc_finder index <documents-dir> [--store <index-file>] [--ext <md,txt,...>] [--full]\n"
           << "  doc_finder search <query> [--store <index-file>] [--limit <n>] [--no-snippet] [--json]\n"
           << "  doc_finder stats [--store <index-file>] [--json]\n"
           << "  doc_finder clear [--store <index-file>]\n"
           << "  doc_finder bench [--docs <n>] [--queries <n>]\n"
           << "  doc_finder --help | -h\n"
           << "  doc_finder --version | -v\n\n"
           << "Query syntax:\n"
           << "  word1 word2            Implicit AND (BM25 ranked)\n"
           << "  word1 OR word2         Boolean OR\n"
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

int run_benchmark(std::size_t doc_count, std::size_t query_count, std::ostream& out) {
    using Clock = std::chrono::steady_clock;

    static constexpr const char* kTopics[] = {
        "inverted index bm25 ranking fulltext search engine modern cpp17 cmake performance ",
        "incremental indexing filesystem checksum crc32 binary serialization deterministic ",
        "boolean query parser exact phrase matching posting list intersection optimization ",
        "全文检索 倒排索引 相关性排序 增量更新 二进制持久化 中文检索 性能优化 ",
        "architecture memory cache locality standard library zero dependency portable ",
        "snippet extraction highlighting markdown documentation developer cli workflow "
    };

    std::vector<std::string> docs;
    docs.reserve(doc_count);
    std::size_t total_bytes = 0;
    for (std::size_t i = 0; i < doc_count; ++i) {
        std::string content;
        content.reserve(1200);
        for (int repeat = 0; repeat < 14; ++repeat) {
            content += kTopics[(i + static_cast<std::size_t>(repeat)) % 6];
        }
        content += "doc" + std::to_string(i) + " batch" + std::to_string(i % 25);
        total_bytes += content.size();
        docs.push_back(std::move(content));
    }

    const Tokenizer tokenizer;
    InvertedIndex index;
    const auto idx_start = Clock::now();
    for (std::size_t i = 0; i < doc_count; ++i) {
        const auto tokens = tokenizer.tokenize(docs[i]);
        index.add({static_cast<std::uint32_t>(i + 1),
                   "bench/doc_" + std::to_string(i) + ".md",
                   static_cast<std::uint32_t>(tokens.size()),
                   0,
                   static_cast<std::uint64_t>(docs[i].size())},
                  tokens);
    }
    const auto idx_end = Clock::now();
    const double index_ms = std::chrono::duration<double, std::milli>(idx_end - idx_start).count();
    const double mb_indexed = static_cast<double>(total_bytes) / (1024.0 * 1024.0);
    const double mb_per_sec = index_ms > 0.0 ? (mb_indexed / (index_ms / 1000.0)) : 0.0;

    const auto tmp_store = std::filesystem::temp_directory_path() / "doc_finder_bench_tmp.bin";
    const IndexStore store;
    const auto save_start = Clock::now();
    store.save(tmp_store, index);
    const auto save_end = Clock::now();
    const double save_ms = std::chrono::duration<double, std::milli>(save_end - save_start).count();

    std::error_code ec;
    const auto store_bytes = std::filesystem::file_size(tmp_store, ec);

    const auto load_start = Clock::now();
    InvertedIndex loaded = store.load(tmp_store);
    const auto load_end = Clock::now();
    const double load_ms = std::chrono::duration<double, std::milli>(load_end - load_start).count();
    store.clear(tmp_store);

    const SearchEngine engine{std::move(loaded)};
    const std::vector<std::string> sample_queries{
        "bm25 ranking",
        "\"inverted index\"",
        "cpp17 OR cmake",
        "search -legacy",
        "倒排索引",
        "\"exact phrase\" AND performance"
    };

    std::vector<double> latencies_ms;
    latencies_ms.reserve(query_count);
    std::size_t total_hits = 0;
    for (std::size_t q = 0; q < query_count; ++q) {
        const auto& query = sample_queries[q % sample_queries.size()];
        const auto q_start = Clock::now();
        const auto results = engine.search(query, 10);
        const auto q_end = Clock::now();
        total_hits += results.size();
        latencies_ms.push_back(std::chrono::duration<double, std::milli>(q_end - q_start).count());
    }

    std::sort(latencies_ms.begin(), latencies_ms.end());
    double sum_ms = 0.0;
    for (const double v : latencies_ms) {
        sum_ms += v;
    }
    const double avg_q_ms = latencies_ms.empty() ? 0.0 : sum_ms / static_cast<double>(latencies_ms.size());
    const double p95_q_ms = latencies_ms.empty()
                                ? 0.0
                                : latencies_ms[std::min(latencies_ms.size() - 1,
                                                        (latencies_ms.size() * 95) / 100)];

    out << std::fixed << std::setprecision(2)
        << "Benchmark Summary\n"
        << "  Corpus:      " << doc_count << " docs, " << index.total_word_count() << " tokens ("
        << mb_indexed << " MB), " << index.term_count() << " unique terms\n"
        << "  Indexing:    " << index_ms << " ms (" << mb_per_sec << " MB/s)\n"
        << "  DFI2 Save:   " << save_ms << " ms (" << (static_cast<double>(store_bytes) / 1024.0) << " KB)\n"
        << "  DFI2 Load:   " << load_ms << " ms (with CRC32 verification)\n"
        << std::setprecision(3)
        << "  Search (" << query_count << " queries, " << total_hits << " hits): avg "
        << avg_q_ms << " ms, p95 " << p95_q_ms << " ms\n";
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
            return run_benchmark(options.bench_docs, options.bench_queries, out);
        }

        const IndexStore store;
        if (options.command == "index") {
            using Clock = std::chrono::steady_clock;
            const auto start_time = Clock::now();

            DocumentScanner scanner{Tokenizer{}};
            ScanOptions scan_opts;
            scan_opts.extensions = options.extensions;
            const std::filesystem::path root_path = utf8_to_path(options.value);

            InvertedIndex index;
            IncrementalUpdateStats stats;
            const bool incremental = !options.full_rebuild && store.exists(options.store);

            if (incremental) {
                index = store.load(options.store);
                stats = scanner.update_index(root_path, index, scan_opts);
                for (const auto& warning : stats.errors) {
                    err << "Warning: " << warning << '\n';
                }
                if (index.document_count() == 0) {
                    throw std::runtime_error("no readable documents found");
                }
            } else {
                const auto report = scanner.scan(root_path, scan_opts);
                for (const auto& warning : report.errors) {
                    err << "Warning: " << warning << '\n';
                }
                if (report.documents.empty()) {
                    throw std::runtime_error("no readable documents found");
                }
                for (const auto& entry : report.tokenized_documents) {
                    index.add(entry.first, entry.second);
                }
                stats.added = index.document_count();
            }

            store.save(options.store, index);
            const double elapsed_ms =
                std::chrono::duration<double, std::milli>(Clock::now() - start_time).count();
            out << std::fixed << std::setprecision(1)
                << "Indexed " << index.document_count() << " document(s) "
                << "(added: " << stats.added
                << ", updated: " << stats.updated
                << ", unchanged: " << stats.unchanged
                << ", removed: " << stats.removed << "), "
                << index.term_count() << " term(s) in " << elapsed_ms << " ms.\n";
            return 0;
        }

        if (options.command == "search") {
            const SearchEngine engine{store.load(options.store)};
            SearchOptions search_opts;
            search_opts.limit = options.limit;
            search_opts.include_snippets = options.include_snippets;
            search_opts.max_snippets = 2;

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
            const auto index = store.load(options.store);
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
