#include "doc_finder/cli.hpp"
#include "doc_finder/document.hpp"
#ifdef NDEBUG
#undef NDEBUG
#endif

#include <cassert>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <iterator>
#include <sstream>
#include <string>
#include <vector>

namespace fs = std::filesystem;

namespace {

int run(const std::vector<std::string>& arguments, std::string& output, std::string& errors) {
    std::vector<char*> pointers;
    pointers.reserve(arguments.size());
    for (const auto& argument : arguments) {
        pointers.push_back(const_cast<char*>(argument.c_str()));
    }
    std::ostringstream out;
    std::ostringstream err;
    const int code = doc_finder::run_cli(static_cast<int>(pointers.size()), pointers.data(), out, err);
    output = out.str();
    errors = err.str();
    return code;
}

std::string read_bytes(const fs::path& p) {
    std::ifstream in(p, std::ios::binary);
    assert(in.good());
    return std::string((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
}

} // namespace

int main() {
    const auto base = fs::temp_directory_path() / doc_finder::utf8_to_path("doc_finder_cli_测试");
    const auto root = base / "docs";
    const auto store = base / doc_finder::utf8_to_path("索引.bin");
    const auto store_1t = base / "idx_1t.bin";
    const auto store_4t = base / "idx_4t.bin";

    fs::remove_all(base);
    fs::create_directories(root);
    {
        std::ofstream(root / "guide.md") << "Modern cpp inverted index search engine\nSecond line about BM25 ranking.\n";
        std::ofstream(root / "zh.txt") << "本地全文检索工具支持中文倒排索引与增量更新。\n";
        for (int i = 0; i < 16; ++i) {
            std::ofstream(root / ("extra_" + std::to_string(i) + ".md"))
                << "Extra document " << i << " discussing wand pruning varint compression mmap storage.\n";
        }
    }

    const std::string root_utf8 = doc_finder::path_to_utf8(root);
    const std::string store_utf8 = doc_finder::path_to_utf8(store);
    const std::string store_1t_utf8 = doc_finder::path_to_utf8(store_1t);
    const std::string store_4t_utf8 = doc_finder::path_to_utf8(store_4t);

    std::string output;
    std::string errors;

    // --help and --version (v2.0.0)
    assert(run({"doc_finder", "--help"}, output, errors) == 0);
    assert(output.find("Usage:") != std::string::npos);
    assert(output.find("--threads") != std::string::npos);
    assert(run({"doc_finder", "-v"}, output, errors) == 0);
    assert(output.find("2.0.0") != std::string::npos);

    // Parallel indexing determinism via CLI (--threads 1 vs --threads 4)
    assert(run({"doc_finder", "index", root_utf8, "--store", store_1t_utf8, "--threads", "1"}, output, errors) == 0);
    assert(run({"doc_finder", "index", root_utf8, "--store", store_4t_utf8, "--threads", "4"}, output, errors) == 0);
    assert(read_bytes(store_1t) == read_bytes(store_4t));

    // Initial index
    assert(run({"doc_finder", "index", root_utf8, "--store", store_utf8, "--threads", "2"}, output, errors) == 0);
    assert(output.find("Indexed 18 document(s)") != std::string::npos);
    assert(output.find("added: 18") != std::string::npos);

    // Incremental index with no changes -> unchanged: 18
    assert(run({"doc_finder", "index", root_utf8, "--store", store_utf8}, output, errors) == 0);
    assert(output.find("unchanged: 18") != std::string::npos);

    // Incremental update after modifying + adding a file (verifies Windows mmap handle release before .tmp/.bak swap)
    {
        std::ofstream(root / "extra_0.md", std::ios::trunc)
            << "Modified extra document zero with brandnewtoken and wand pruning.\n";
        std::ofstream(root / "added_live.md")
            << "Newly added file for incremental mmap replacement test.\n";
    }
    assert(run({"doc_finder", "index", root_utf8, "--store", store_utf8, "--threads", "4"}, output, errors) == 0);
    assert(output.find("added: 1") != std::string::npos);
    assert(output.find("updated: 1") != std::string::npos);
    assert(run({"doc_finder", "search", "brandnewtoken", "--store", store_utf8}, output, errors) == 0);
    assert(output.find("extra_0.md") != std::string::npos);

    // Full rebuild
    assert(run({"doc_finder", "index", root_utf8, "--store", store_utf8, "--full"}, output, errors) == 0);
    assert(output.find("added: 19") != std::string::npos);

    // Phrase search with snippet
    assert(run({"doc_finder", "search", "\"inverted index\"", "--store", store_utf8}, output, errors) == 0);
    assert(output.find("guide.md") != std::string::npos);
    assert(output.find("L1:") != std::string::npos);
    assert(output.find("[inverted index]") != std::string::npos);

    // WAND OR search
    assert(run({"doc_finder", "search", "bm25 OR wand OR mmap", "--store", store_utf8, "--limit", "5"}, output, errors) == 0);
    assert(output.find("guide.md") != std::string::npos);

    // Chinese search + JSON output
    assert(run({"doc_finder", "search", "倒排索引", "--store", store_utf8, "--json"}, output, errors) == 0);
    assert(output.find("\"count\":1") != std::string::npos);
    assert(output.find("zh.txt") != std::string::npos);

    // Stats text and JSON
    assert(run({"doc_finder", "stats", "--store", store_utf8}, output, errors) == 0);
    assert(output.find("Documents: 19") != std::string::npos);
    assert(run({"doc_finder", "stats", "--store", store_utf8, "--json"}, output, errors) == 0);
    assert(output.find("\"documents\":19") != std::string::npos);

    // Benchmark command with --threads
    assert(run({"doc_finder", "bench", "--docs", "120", "--queries", "20", "--threads", "2"}, output, errors) == 0);
    assert(output.find("Benchmark Summary") != std::string::npos);
    assert(output.find("DFI3 Save:") != std::string::npos);
    assert(output.find("DFI3 mmap Load:") != std::string::npos);
    assert(output.find("WAND Top-10") != std::string::npos);

    // Clear & verify missing index exit code 3
    assert(run({"doc_finder", "clear", "--store", store_utf8}, output, errors) == 0);
    assert(run({"doc_finder", "search", "cpp", "--store", store_utf8}, output, errors) == 3);

    // Missing directory exit code 2
    assert(run({"doc_finder", "index", doc_finder::path_to_utf8(root / "missing"), "--store", store_utf8}, output, errors) == 2);

    // Strict argument validation (exit code 1)
    assert(run({"doc_finder", "unknown"}, output, errors) == 1);
    assert(run({"doc_finder", "search", "cpp", "--limit", "-1"}, output, errors) == 1);
    assert(run({"doc_finder", "search", "cpp", "--limit", "0"}, output, errors) == 1);
    assert(run({"doc_finder", "search", "cpp", "--limit", "5abc"}, output, errors) == 1);
    assert(run({"doc_finder", "stats", "--limit", "5"}, output, errors) == 1);
    assert(run({"doc_finder", "index", root_utf8, "--threads", "0"}, output, errors) == 1);
    assert(run({"doc_finder", "index", root_utf8, "--threads", "-2"}, output, errors) == 1);
    assert(run({"doc_finder", "bench", "--threads", "abc"}, output, errors) == 1);
    assert(run({"doc_finder", "search", "cpp", "--threads", "2"}, output, errors) == 1);

    fs::remove_all(base);
    std::cout << "cli_tests: passed\n";
    return 0;
}
