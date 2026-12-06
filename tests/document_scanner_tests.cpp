#include "doc_finder/document_scanner.hpp"
#include "doc_finder/index_store.hpp"
#include "doc_finder/query_parser.hpp"
#ifdef NDEBUG
#undef NDEBUG
#endif

#include <cassert>
#include <cmath>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <iterator>
#include <string>
#include <vector>

namespace fs = std::filesystem;

namespace {

std::string read_all_bytes(const fs::path& p) {
    std::ifstream in(p, std::ios::binary);
    assert(in.good());
    return std::string((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
}

} // namespace

int main() {
    const auto root = fs::temp_directory_path() / "doc_finder_scanner_test";
    fs::remove_all(root);
    fs::create_directories(root / "nested");
    fs::create_directories(root / ".git");
    fs::create_directories(root / "node_modules");
    fs::create_directories(root / "build-release");

    {
        std::ofstream(root / "b.txt") << "Alpha beta";
        std::ofstream(root / "nested" / "a.md") << "Gamma delta";
        std::ofstream(root / "ignore.csv") << "Alpha";
        std::ofstream(root / "code.cpp") << "int main() {}";
        std::ofstream(root / ".git" / "hidden.md") << "secret git";
        std::ofstream(root / "node_modules" / "pkg.md") << "ignored module";
        std::ofstream(root / "build-release" / "out.md") << "ignored build";
    }

    const doc_finder::DocumentScanner scanner{doc_finder::Tokenizer{}};
    const auto report = scanner.scan(root);
    assert(report.errors.empty());
    assert(report.documents.size() == 2);
    assert(report.documents[0].path < report.documents[1].path);
    assert(report.documents[0].word_count == 2);

    // Custom extensions
    doc_finder::ScanOptions custom_opts;
    custom_opts.extensions = {".cpp", "md"};
    const auto custom_report = scanner.scan(root, custom_opts);
    assert(custom_report.documents.size() == 2); // code.cpp + nested/a.md

    // Incremental update: initial -> unchanged -> add/modify/delete
    doc_finder::InvertedIndex index;
    const auto s1 = scanner.update_index(root, index);
    assert(s1.added == 2 && s1.updated == 0 && s1.unchanged == 0 && s1.removed == 0);
    assert(index.document_count() == 2);

    const auto s2 = scanner.update_index(root, index);
    assert(s2.added == 0 && s2.updated == 0 && s2.unchanged == 2 && s2.removed == 0);

    // Modify b.txt (change size so mtime/size definitely differs), add c.md, delete nested/a.md
    {
        std::ofstream(root / "b.txt", std::ios::trunc) << "Alpha beta updated content extra words";
        std::ofstream(root / "c.md") << "Epsilon zeta";
    }
    fs::remove(root / "nested" / "a.md");

    const auto s3 = scanner.update_index(root, index);
    assert(s3.added == 1 && s3.updated == 1 && s3.unchanged == 0 && s3.removed == 1);
    assert(index.document_count() == 2);
    assert(index.search({"gamma"}, 10).empty());
    assert(index.search({"updated"}, 10).size() == 1);
    assert(index.search({"epsilon"}, 10).size() == 1);

    // Parallel indexing determinism regression test: --threads 1 vs --threads 4
    const auto mt_root = root / "mt_corpus";
    fs::create_directories(mt_root / "sub_a");
    fs::create_directories(mt_root / "sub_b");
    for (int i = 0; i < 80; ++i) {
        const auto dir = (i % 2 == 0) ? (mt_root / "sub_a") : (mt_root / "sub_b");
        std::ofstream out(dir / ("doc_" + std::to_string(i) + ".md"), std::ios::binary);
        out << "Document " << i << " inverted index bm25 wand varint mmap compression\n";
        if (i % 3 == 0) {
            out << "Parallel indexing deterministic merge verification delta encoding\n";
        }
        if (i % 5 == 0) {
            out << "中文倒排索引多线程构建确定性测试\n";
        }
    }

    doc_finder::ScanOptions opts_1t;
    opts_1t.threads = 1;
    doc_finder::ScanOptions opts_4t;
    opts_4t.threads = 4;

    std::vector<std::string> err1;
    std::vector<std::string> err4;
    const auto idx1 = scanner.build_index(mt_root, opts_1t, &err1);
    const auto idx4 = scanner.build_index(mt_root, opts_4t, &err4);
    assert(err1.empty() && err4.empty());
    assert(idx1.document_count() == 80);
    assert(idx4.document_count() == 80);
    assert(idx1.term_count() == idx4.term_count());
    assert(idx1.total_word_count() == idx4.total_word_count());

    // Documents and doc_ids must match identically
    for (std::size_t i = 0; i < idx1.documents().size(); ++i) {
        assert(idx1.documents()[i].id == idx4.documents()[i].id);
        assert(idx1.documents()[i].path == idx4.documents()[i].path);
        assert(idx1.documents()[i].word_count == idx4.documents()[i].word_count);
    }

    // Serialized DFI3 binary files must be byte-for-byte identical
    const doc_finder::IndexStore store;
    const auto bin1 = root / "idx_1t.bin";
    const auto bin4 = root / "idx_4t.bin";
    store.save(bin1, idx1);
    store.save(bin4, idx4);
    assert(read_all_bytes(bin1) == read_all_bytes(bin4));

    // Query rankings & scores must be 100% identical
    const doc_finder::QueryParser parser;
    for (const char* q : {"bm25 OR parallel OR delta", "\"inverted index\"", "倒排索引"}) {
        const auto parsed = parser.parse(q);
        assert(parsed.has_value());
        const auto r1 = idx1.search_query(*parsed, 20);
        const auto r4 = idx4.search_query(*parsed, 20);
        assert(r1.size() == r4.size());
        for (std::size_t i = 0; i < r1.size(); ++i) {
            assert(r1[i].path == r4[i].path);
            assert(std::abs(r1[i].score - r4[i].score) <= 1e-12);
        }
    }

    bool threw = false;
    try {
        scanner.scan(root / "missing");
    } catch (const std::runtime_error&) {
        threw = true;
    }
    assert(threw);

    fs::remove_all(root);
    std::cout << "document_scanner_tests: passed\n";
    return 0;
}
