#include "doc_finder/cli.hpp"
#include "doc_finder/document.hpp"
#ifdef NDEBUG
#undef NDEBUG
#endif

#include <cassert>
#include <filesystem>
#include <fstream>
#include <iostream>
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

} // namespace

int main() {
    const auto base = fs::temp_directory_path() / doc_finder::utf8_to_path("doc_finder_cli_测试");
    const auto root = base / "docs";
    const auto store = base / doc_finder::utf8_to_path("索引.bin");

    fs::remove_all(base);
    fs::create_directories(root);
    {
        std::ofstream(root / "guide.md") << "Modern cpp inverted index search engine\nSecond line about BM25 ranking.\n";
        std::ofstream(root / "zh.txt") << "本地全文检索工具支持中文倒排索引与增量更新。\n";
    }

    const std::string root_utf8 = doc_finder::path_to_utf8(root);
    const std::string store_utf8 = doc_finder::path_to_utf8(store);

    std::string output;
    std::string errors;

    // --help and --version
    assert(run({"doc_finder", "--help"}, output, errors) == 0);
    assert(output.find("Usage:") != std::string::npos);
    assert(run({"doc_finder", "-v"}, output, errors) == 0);
    assert(output.find(doc_finder::kVersion) != std::string::npos);

    // Initial index
    assert(run({"doc_finder", "index", root_utf8, "--store", store_utf8}, output, errors) == 0);
    assert(output.find("Indexed 2 document(s)") != std::string::npos);
    assert(output.find("added: 2") != std::string::npos);

    // Incremental index with no changes -> unchanged: 2
    assert(run({"doc_finder", "index", root_utf8, "--store", store_utf8}, output, errors) == 0);
    assert(output.find("unchanged: 2") != std::string::npos);

    // Full rebuild
    assert(run({"doc_finder", "index", root_utf8, "--store", store_utf8, "--full"}, output, errors) == 0);
    assert(output.find("added: 2") != std::string::npos);

    // Phrase search with snippet
    assert(run({"doc_finder", "search", "\"inverted index\"", "--store", store_utf8}, output, errors) == 0);
    assert(output.find("guide.md") != std::string::npos);
    assert(output.find("L1:") != std::string::npos);
    assert(output.find("[inverted index]") != std::string::npos);

    // Chinese search + JSON output
    assert(run({"doc_finder", "search", "倒排索引", "--store", store_utf8, "--json"}, output, errors) == 0);
    assert(output.find("\"count\":1") != std::string::npos);
    assert(output.find("zh.txt") != std::string::npos);

    // Stats text and JSON
    assert(run({"doc_finder", "stats", "--store", store_utf8}, output, errors) == 0);
    assert(output.find("Documents: 2") != std::string::npos);
    assert(run({"doc_finder", "stats", "--store", store_utf8, "--json"}, output, errors) == 0);
    assert(output.find("\"documents\":2") != std::string::npos);

    // Benchmark command
    assert(run({"doc_finder", "bench", "--docs", "40", "--queries", "10"}, output, errors) == 0);
    assert(output.find("Benchmark Summary") != std::string::npos);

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

    fs::remove_all(base);
    std::cout << "cli_tests: passed\n";
    return 0;
}
