#include "doc_finder/document_scanner.hpp"
#ifdef NDEBUG
#undef NDEBUG
#endif

#include <cassert>
#include <chrono>
#include <filesystem>
#include <fstream>
#include <iostream>

namespace fs = std::filesystem;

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
